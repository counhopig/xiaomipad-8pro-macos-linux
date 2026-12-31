// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#include "nat.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { FIN = 1, SYN = 2, RST = 4, PSH = 8, ACK = 16 };

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)get16(p) << 16 | get16(p + 2);
}

static int before(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) < 0;
}

static unsigned peer_mss(const uint8_t *t, size_t end)
{
    unsigned mss = 536;
    for (size_t i = 20; i < end && t[i];) {
        unsigned kind = t[i++];
        if (kind == 1) continue;
        if (i == end || t[i] < 2 || i - 1 + t[i] > end) return 0;
        if (kind == 2) {
            if (t[i] != 4) return 0;
            mss = get16(t + i + 1);
            if (!mss) return 0;
        }
        i += t[i] - 1;
    }
    return mss > TCP_MSS ? TCP_MSS : mss;
}

static void emit(int guest, const uint8_t *key, int flags, uint32_t seq, uint32_t ack,
                 unsigned win, const uint8_t *data, size_t len)
{
    uint8_t frame[NAT_MAX] = {2,0,0,0,0,3, 2,0,0,0,0,2, 8,0, 0x45};
    uint8_t *ip = frame + NAT_ETH, *t = ip + 20;
    unsigned n = flags & SYN ? 24 : 20;
    t[12] = n << 2;
    if (len) memcpy(t + n, data, len);
    n += len;
    put16(ip + 2, 20 + n);
    ip[8] = 64;
    ip[9] = 6;
    memcpy(ip + 12, key, 4);
    memcpy(ip + 16, guest_ip, 4);
    put16(ip + 10, checksum(ip, 20, 0));
    memcpy(t, key + 6, 2);
    memcpy(t + 2, key + 4, 2);
    put16(t + 4, seq >> 16);
    put16(t + 6, seq);
    put16(t + 8, ack >> 16);
    put16(t + 10, ack);
    put16(t + 14, win);
    t[13] = flags;
    if (flags & SYN) {
        put16(t + 20, 0x0204);
        put16(t + 22, TCP_MSS);
    }
    put16(t + 16, checksum(ip + 12, n + 8, 6 + n));
    send(guest, frame, NAT_ETH + 20 + n, MSG_DONTWAIT);
}

static void release(struct flow *f)
{
    if (f->fd >= 0) close(f->fd);
    f->fd = -1;
}

static void refuse(struct flow *f, int guest)
{
    emit(guest, f->tuple, RST | ACK, f->snd_nxt, f->rcv_nxt, 0, NULL, 0);
    release(f);
}

int tcp_interest(const struct flow *f)
{
    if (f->state == CONNECTING) return POLLOUT;
    if (f->state != ESTABLISHED) return 0;
    // Keep one segment outstanding until its last byte is acknowledged.
    int can_read = f->peer_win && f->snd_nxt == f->snd_una;
    return (can_read ? POLLIN : 0) | (f->queued ? POLLOUT : 0);
}

static void reply(struct flow *f, int guest, size_t len)
{
    emit(guest, f->tuple, ACK | (len ? PSH : 0), f->snd_nxt, f->rcv_nxt,
         TCP_QUEUE - f->queued, f->flight, len);
    f->snd_nxt += len;
}

static int transient(void)
{
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
}

// At most one nonblocking write per event. Preserve any unsent suffix.
static int flush(struct flow *f)
{
#ifdef __APPLE__
    int flags = 0; // SO_NOSIGPIPE set at connect
#else
    int flags = MSG_NOSIGNAL;
#endif
    ssize_t n = send(f->fd, f->tx, f->queued, flags);
    if (n < 0) return transient();
    if (!n) return 0;
    f->queued -= n;
    memmove(f->tx, f->tx + n, f->queued);
    return 1;
}

static void stream_event(struct flow *f, int events, int guest)
{
    // Stage 13f resets on EOF. FIN, half-close and retransmission are 13g.
    if (events & (POLLERR | POLLNVAL)) {
        refuse(f, guest);
        return;
    }
    unsigned queued = f->queued;
    if ((events & POLLOUT) && queued && !flush(f)) {
        refuse(f, guest);
        return;
    }
    if (events & POLLIN) {
        size_t limit = f->peer_win < f->mss ? f->peer_win : f->mss;
        ssize_t n = recv(f->fd, f->flight, limit, 0);
        if (n > 0) {
            reply(f, guest, n);
            return;
        }
        if (!n || !transient()) {
            refuse(f, guest);
            return;
        }
    }
    if (events & POLLHUP) refuse(f, guest);
    else if (queued != f->queued) reply(f, guest, 0); // Reopen receive window.
}

static void stream_input(struct flow *f, int guest, const uint8_t *data, size_t len,
                         uint32_t seq, uint32_t ack, uint16_t win)
{
    // A gap or a wholly duplicate segment cannot update the peer window.
    // The unsigned distance for a future sequence exceeds any MTU.
    uint32_t skip = f->rcv_nxt - seq;
    if (skip && skip >= len) {
        if (len) reply(f, guest, 0);
        return;
    }
    if (before(ack, f->snd_una) || before(f->snd_nxt, ack)) return;
    size_t consumed = ack - f->snd_una;
    if (consumed)
        memmove(f->flight, f->flight + consumed, f->snd_nxt - ack);
    f->snd_una = ack;
    f->peer_win = win;
    if (!len) return;

    size_t room = TCP_QUEUE - f->queued;
    len -= skip;
    if (len > room) len = room;
    memcpy(f->tx + f->queued, data + skip, len);
    f->queued += len;
    f->rcv_nxt += len;
    // A previously blocked send waits for POLLOUT, even if more data arrives.
    if (room == TCP_QUEUE && !flush(f)) refuse(f, guest);
    else reply(f, guest, 0);
}

void tcp_event(struct flow *f, int events, uint64_t now, int guest)
{
    if (f->fd < 0) return;
    if (f->state == ESTABLISHED) {
        if (events) stream_event(f, events, guest);
        return;
    }
    if (now - f->start >= 10000000000ULL) {
        refuse(f, guest);
        return;
    }
    if (f->state != CONNECTING || !events) return;
    int error;
    socklen_t size = sizeof error;
    if (getsockopt(f->fd, SOL_SOCKET, SO_ERROR, &error, &size) || error ||
        !(events & POLLOUT) || (events & (POLLERR | POLLHUP | POLLNVAL))) {
        refuse(f, guest);
        return;
    }
#ifdef NAT_TEST
    extern uint32_t test_isn(uint16_t);
    f->snd_una = test_isn(f->mss);
#else
    f->snd_una = arc4random();
#endif
    f->snd_nxt = f->snd_una + 1;
    f->state = SYN_RCVD;
    emit(guest, f->tuple, SYN | ACK, f->snd_una, f->rcv_nxt, TCP_QUEUE, NULL, 0);
}

void tcp_out(struct flow *flows, const uint8_t *frame, size_t len, uint64_t now, int guest)
{
    static const uint8_t link[] = {2,0,0,0,0,2, 2,0,0,0,0,3, 8,0};
    if (len < NAT_ETH + 40 || len > NAT_MAX || memcmp(frame, link, NAT_ETH)) return;
    const uint8_t *ip = frame + NAT_ETH, *key = ip + 16, *t = ip + 20;
    size_t total = get16(ip + 2), h = (t[12] >> 4) * 4;
    if (ip[0] != 0x45 || !ip[8] || ip[9] != 6 || (get16(ip + 6) & 0xbfff) ||
        h < 20 || total < 20 + h || total + NAT_ETH > len ||
        memcmp(ip + 12, guest_ip, 4) || checksum(ip, 20, 0))
        return;
    size_t n = total - 20;
    if (!get16(t) || !get16(t + 2) || checksum(ip + 12, n + 8, 6 + n))
        return;
    unsigned mss = peer_mss(t, h);
    if (!mss || !nat_allowed(key)) return;
    uint32_t seq = get32(t + 4), ack = get32(t + 8);
    unsigned flags = t[13];
    struct flow *slot = NULL;
    for (int i = 0; i < TCP_SLOTS; i++) {
        struct flow *f = flows + i;
        if (f->fd < 0) {
            slot = f;
            continue;
        }
        if (memcmp(f->tuple, key, 8)) continue;
        if (flags & RST) {
            if (seq == f->rcv_nxt) release(f);
            return;
        }
        if ((flags & (ACK | SYN | FIN)) != ACK) return;
        if (f->state == SYN_RCVD && seq == f->rcv_nxt && ack == f->snd_nxt) {
            f->snd_una = ack; // SYN is outside the stream buffer.
            f->state = ESTABLISHED;
        }
        if (f->state == ESTABLISHED)
            stream_input(f, guest, t + h, n - h, seq, ack, get16(t + 14));
        return;
    }
    // RFC 9293 section 3.10.7.1. Never reset a reset.
    if (flags & RST) return;
    if ((flags & (SYN | ACK | FIN)) != SYN) {
        if (flags & ACK) emit(guest, key, RST, ack, 0, 0, NULL, 0);
        else {
            uint32_t end = seq + n - h + !!(flags & SYN) + !!(flags & FIN);
            emit(guest, key, RST | ACK, 0, end, 0, NULL, 0);
        }
        return;
    }
    if (!slot) return;
    struct sockaddr_in peer = nat_peer(key);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    *slot = (struct flow){.fd = fd, .start = now, .state = CONNECTING,
                          .rcv_nxt = seq + 1, .mss = mss, .peer_win = get16(t + 14)};
    memcpy(slot->tuple, key, 8);
    if (fd < 0 || fcntl(fd, F_SETFL, O_NONBLOCK) ||
#ifdef __APPLE__
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &(int){1}, sizeof(int)) ||
#endif
        (connect(fd, (struct sockaddr *)&peer, sizeof peer) && errno != EINPROGRESS))
        refuse(slot, guest);
}
