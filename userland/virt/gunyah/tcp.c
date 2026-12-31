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

enum { FIN = 1, SYN = 2, RST = 4, ACK = 16 };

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
    return mss > 1460 ? 1460 : mss;
}

static void emit(int guest, const uint8_t *key, int flags, uint32_t seq, uint32_t ack)
{
    uint8_t frame[NAT_ETH + 44] = {2,0,0,0,0,3, 2,0,0,0,0,2, 8,0, 0x45};
    uint8_t *ip = frame + NAT_ETH, *t = ip + 20;
    unsigned n = flags & SYN ? 24 : 20;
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
    t[12] = n << 2;
    t[13] = flags;
    if (flags & SYN) {
        put16(t + 14, 16384);
        put16(t + 20, 0x0204);
        put16(t + 22, 1460);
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
    emit(guest, f->tuple, RST | ACK, f->snd_nxt, f->rcv_nxt);
    release(f);
}

void tcp_event(struct flow *f, int events, uint64_t now, int guest)
{
    if (f->fd < 0 || f->state == ESTABLISHED) return;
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
    emit(guest, f->tuple, SYN | ACK, f->snd_una, f->rcv_nxt);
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
        if (seq != f->rcv_nxt) return;
        if (flags & RST) release(f);
        else if (f->state == SYN_RCVD && (flags & (ACK | SYN | FIN)) == ACK &&
                 before(f->snd_una, ack) && ack == f->snd_nxt) {
            f->snd_una = ack;
            f->window = get16(t + 14);
            f->state = ESTABLISHED;
        }
        return;
    }
    // RFC 9293 section 3.10.7.1. Never reset a reset.
    if (flags & RST) return;
    if ((flags & (SYN | ACK | FIN)) != SYN) {
        if (flags & ACK) emit(guest, key, RST, ack, 0);
        else emit(guest, key, RST | ACK, 0, seq + n - h + !!(flags & SYN) + !!(flags & FIN));
        return;
    }
    if (!slot) return;
    struct sockaddr_in peer = nat_peer(key);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    *slot = (struct flow){.fd = fd, .start = now, .state = CONNECTING,
                          .rcv_nxt = seq + 1, .mss = mss, .window = get16(t + 14)};
    memcpy(slot->tuple, key, 8);
    if (fd < 0 || fcntl(fd, F_SETFL, O_NONBLOCK) ||
        (connect(fd, (struct sockaddr *)&peer, sizeof peer) && errno != EINPROGRESS))
        refuse(slot, guest);
}
