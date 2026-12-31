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
    free(f->dns);
    f->dns = NULL;
    f->state = CLOSED;
}

static void refuse(struct flow *f, int guest)
{
    emit(guest, f->tuple, RST | ACK, f->snd_nxt, f->rcv_nxt, 0, NULL, 0);
    release(f);
}

// Stage 13g policy. One segment in flight, 250 ms to 4 s, six retries.
#define MS 1000000ULL
#define IDLE (1800000 * MS)
#define LINGER (60000 * MS)

int tcp_timeout(const struct flow *f, uint64_t now, int limit)
{
    if (f->state == CLOSED) return limit;
    if (f->dns && f->dns->ready && (tcp_interest(f) & POLLIN)) return 0;
    uint64_t next = f->expires;
    if (f->retry && f->retry < next) next = f->retry;
    if (next <= now) return 0;
    uint64_t delay = (next - now + MS - 1) / MS;
    return delay < (unsigned)limit ? (int)delay : limit;
}

static int receiving(const struct flow *f)
{
    return f->state == ESTABLISHED || f->state == CLOSE_WAIT;
}

static void arm(struct flow *f, uint64_t now)
{
    f->attempts = 0;
    f->retry = f->snd_nxt != f->snd_una || (receiving(f) && !f->peer_win)
               ? now + 250 * MS : 0;
}

static void retransmit(struct flow *f, int guest, uint64_t now)
{
    uint32_t seq = f->snd_una;
    size_t len = f->snd_nxt - seq;
    int flags = ACK;
    if (!len) {
        // Probe for a lost window update without consuming sequence space.
        seq--;
    } else {
        if (f->attempts == 6) {
            refuse(f, guest);
            return;
        }
        if (f->state == SYN_SENT) flags = SYN;
        else flags |= f->state == SYN_RCVD ? SYN : receiving(f) ? PSH : FIN;
        if (!(flags & PSH)) len = 0;
    }
    emit(guest, f->tuple, flags, seq, f->rcv_nxt, TCP_QUEUE - f->queued, f->flight, len);
    if (f->attempts < 6) f->attempts++;
    f->retry = now + ((250 * MS) << (f->attempts < 4 ? f->attempts : 4));
}

int tcp_interest(const struct flow *f)
{
    if (f->state == CONNECTING) return POLLOUT;
    if (f->state == CLOSED) return 0;
    // Keep one segment outstanding until its last byte is acknowledged.
    int can_read = receiving(f) && !f->eof && f->peer_win && f->snd_nxt == f->snd_una;
    if (f->dns && !f->dns->request.end) return 0;
    if (f->dns && f->queued) can_read = 0;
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

// One framed fallback per connection. Hold the entire question before sending
// and the entire response before exposing any bytes to the guest.
static int dns_write(struct flow *f)
{
    struct mapping *m = &f->dns->request;
    if (m->end) return 0;
    if (f->queued < 2) return 1;
    unsigned size = 2 + get16(f->tx);
    if (size > TCP_QUEUE || size < 19 || f->queued > size) return 0;
    if (f->queued < size) return 1;
    dns_question(m, f->tx + 2, size - 2);
    if (!m->end) return 0;
    arc4random_buf(&m->id, sizeof m->id);
    memcpy(f->tx + 2, &m->id, 2);
    return 1;
}

static ssize_t dns_read(struct flow *f, size_t limit)
{
    struct dns_stream *d = f->dns;
    if (!d->ready) {
        struct mapping *m = &d->request;
        ssize_t n = recv(f->fd, d->buf + d->used, TCP_QUEUE - d->used, 0);
        if (n < 0) return n;
        errno = EPROTO;
        if (!n) return -1;
        d->used += n;
        unsigned size = d->used < 2 ? 2 : 2 + get16(d->buf);
        if (size > TCP_QUEUE || (size < 2u + m->end && d->used >= 2)) return -1;
        if (d->used < size) {
            errno = EAGAIN;
            return -1;
        }
        uint8_t *q = d->buf + 2;
        if (size != d->used || memcmp(q, &m->id, 2) || (q[2] & 0xf8) != 0x80 ||
            get16(q + 4) != 1 || memcmp(q + 12, m->query + 12, m->end - 12)) return -1;
        memcpy(q, m->query, 2);
        d->ready = 1;
    }
    size_t n = d->used - d->offset;
    if (n > limit) n = limit;
    memcpy(f->flight, d->buf + d->offset, n);
    d->offset += n;
    return n;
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

static void drained(struct flow *f)
{
    shutdown(f->fd, SHUT_WR);
    if (f->state == TIME_WAIT) {
        close(f->fd);
        f->fd = -1;
    }
}

static void time_wait(struct flow *f, uint64_t now)
{
    f->state = TIME_WAIT;
    f->expires = now + LINGER;
    f->retry = 0;
    if (!f->queued) {
        close(f->fd);
        f->fd = -1;
    }
}

static int send_fin(struct flow *f, int guest, uint64_t now)
{
    // FIN consumes window credit. In LAST_ACK its ACK can discard queued writes.
    if (!f->eof || !receiving(f) || !f->peer_win) return 0;
    if (f->state == CLOSE_WAIT && f->queued) return 0;
    f->state = f->state == CLOSE_WAIT ? LAST_ACK : FIN_WAIT_1;
    emit(guest, f->tuple, FIN | ACK, f->snd_nxt++, f->rcv_nxt,
         TCP_QUEUE - f->queued, NULL, 0);
    f->expires = now + IDLE;
    arm(f, now);
    return 1;
}

static void stream_event(struct flow *f, int events, int guest, uint64_t now)
{
    if (events & (POLLERR | POLLNVAL)) {
        refuse(f, guest);
        return;
    }
    unsigned queued = f->queued;
    if ((events & (POLLOUT | POLLHUP)) && queued && !flush(f)) {
        refuse(f, guest);
        return;
    }
    if (queued && !f->queued && (f->state == CLOSE_WAIT || f->state == CLOSING ||
                                 f->state == TIME_WAIT))
        drained(f);
    if ((events & (POLLIN | POLLHUP)) && (tcp_interest(f) & POLLIN)) {
        size_t limit = f->peer_win < f->mss ? f->peer_win : f->mss;
        ssize_t n = f->dns ? dns_read(f, limit) : recv(f->fd, f->flight, limit, 0);
        if (n > 0) {
            reply(f, guest, n);
            f->expires = now + IDLE;
            arm(f, now);
            return;
        }
        if (!n) f->eof = 1;
        else if (!transient()) {
            refuse(f, guest);
            return;
        }
    }
    if (send_fin(f, guest, now)) return;
    if (queued != f->queued) reply(f, guest, 0); // Reopen receive window.
    else if (events & POLLHUP) refuse(f, guest); // Persistent hangup without progress.
}

static void stream_input(struct flow *f, int guest, const uint8_t *data, size_t len,
                         uint32_t seq, uint32_t ack, uint16_t win, int fin, uint64_t now)
{
    // A gap or a wholly duplicate segment cannot update the peer window.
    // The unsigned distance for a future sequence exceeds any MTU.
    uint32_t skip = f->rcv_nxt - seq;
    if (skip && skip >= len + fin) {
        if (len || fin) reply(f, guest, 0);
        return;
    }
    if (before(ack, f->snd_una) || before(f->snd_nxt, ack)) return;
    uint32_t consumed = ack - f->snd_una;
    if (!f->dns || f->dns->ready) f->expires = now + IDLE;
    if (consumed) {
        f->snd_una = ack;
        if (f->state == LAST_ACK) {
            release(f);
            return;
        }
        if (f->state == CLOSING) {
            time_wait(f, now);
            return;
        }
        if (f->state == FIN_WAIT_1) f->state = FIN_WAIT_2;
        else if (ack != f->snd_nxt)
            memmove(f->flight, f->flight + consumed, f->snd_nxt - ack);
    }
    int window_changed = (win == 0) != (f->peer_win == 0);
    f->peer_win = win;
    if (consumed || (window_changed && f->snd_nxt == ack)) arm(f, now);
    if (window_changed && send_fin(f, guest, now)) return;
    if (!len && !fin) return;
    if (f->state == CLOSE_WAIT || f->state == LAST_ACK || f->state == CLOSING) {
        reply(f, guest, 0);
        return;
    }

    uint32_t end = seq + len;
    size_t room = TCP_QUEUE - f->queued;
    len -= skip;
    if (len > room) len = room;
    memcpy(f->tx + f->queued, data + skip, len);
    f->queued += len;
    f->rcv_nxt += len;
    // A previously blocked send waits for POLLOUT, even if more data arrives.
    if (f->dns && len && !dns_write(f)) {
        refuse(f, guest);
        return;
    }
    if (len && (f->dns ? f->dns->request.end != 0 : room == TCP_QUEUE) && !flush(f)) {
        refuse(f, guest);
        return;
    }
    if (fin && end == f->rcv_nxt) {
        f->rcv_nxt++;
        if (!f->queued) drained(f);
        if (f->state == FIN_WAIT_2) time_wait(f, now);
        else f->state = f->state == FIN_WAIT_1 ? CLOSING : CLOSE_WAIT;
    }
    reply(f, guest, 0);
}

static void initial_sequence(struct flow *f)
{
#ifdef NAT_TEST
    extern uint32_t test_isn(uint16_t);
    f->snd_una = test_isn(f->mss);
#else
    f->snd_una = arc4random();
#endif
    f->snd_nxt = f->snd_una + 1;
}

static int configure(int fd)
{
    if (fd < 0 || fcntl(fd, F_SETFL, O_NONBLOCK) || fcntl(fd, F_SETFD, FD_CLOEXEC))
        return -1;
#ifdef __APPLE__
    return setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &(int){1}, sizeof(int));
#else
    return 0;
#endif
}

int nat_listen(struct forward *rule, uint16_t host, uint16_t port)
{
    if (rule->fd >= 0 || !port || (host && host < 1024)) return -1;
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(host),
                               .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (configure(fd) || setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &(int){1}, sizeof(int)) ||
        bind(fd, (struct sockaddr *)&addr, sizeof addr) || listen(fd, TCP_SLOTS)) {
        if (fd >= 0) close(fd);
        return -1;
    }
    *rule = (struct forward){.fd = fd, .port = port};
    return 0;
}

void tcp_accept(struct forward *rule, struct flow *flows, uint64_t now, int guest)
{
    int fd = accept(rule->fd, NULL, NULL);
    if (fd < 0) return;
    // Rotate within each slot's disjoint set of dynamic ports on reconnect.
    int i = 0;
    while (i < TCP_SLOTS && flows[i].state != CLOSED) i++;
    if (i == TCP_SLOTS || configure(fd)) {
        close(fd);
        return;
    }
    struct flow *f = flows + i;
    *f = (struct flow){.fd = fd, .state = SYN_SENT, .expires = now + 10000 * MS};
    memcpy(f->tuple, router_ip, 4);
    put16(f->tuple + 4, rule->port);
    put16(f->tuple + 6, 49152 + i + TCP_SLOTS * rule->generation++);
    initial_sequence(f);
    arm(f, now);
    emit(guest, f->tuple, SYN, f->snd_una, 0, TCP_QUEUE, NULL, 0);
}

void tcp_event(struct flow *f, int events, uint64_t now, int guest)
{
    if (f->state == CLOSED) return;
    if (now >= f->expires) {
        if (f->state == TIME_WAIT) release(f);
        else refuse(f, guest);
        return;
    }
    if (f->retry && now >= f->retry) retransmit(f, guest, now);
    if (f->state >= ESTABLISHED) {
        if (f->dns && f->dns->ready && (tcp_interest(f) & POLLIN)) events = POLLIN;
        if (events) stream_event(f, events, guest, now);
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
    initial_sequence(f);
    f->state = SYN_RCVD;
    arm(f, now);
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
    int router = !memcmp(key, router_ip, 4);
    if (!mss || (!router && !nat_allowed(key))) return;
    uint32_t seq = get32(t + 4), ack = get32(t + 8);
    unsigned flags = t[13];
    struct flow *slot = NULL;
    for (int i = 0; i < TCP_SLOTS; i++) {
        struct flow *f = flows + i;
        if (f->state == CLOSED) {
            slot = f;
            continue;
        }
        if (memcmp(f->tuple, key, 8)) continue;
        if (f->state == SYN_SENT) {
            if (ack != f->snd_nxt) return;
            if (flags == (RST | ACK)) release(f);
            if (flags != (SYN | ACK) || n != h) return;
            f->mss = mss;
            f->rcv_nxt = seq + 1;
            f->state = ESTABLISHED;
            stream_input(f, guest, t + h, 0, seq + 1, ack, get16(t + 14), 0, now);
            reply(f, guest, 0);
            return;
        }
        if (f->state == TIME_WAIT) {
            if ((flags & (SYN | RST | FIN)) == FIN && (uint32_t)(seq + n - h + 1) == f->rcv_nxt) {
                reply(f, guest, 0);
                f->expires = now + LINGER;
            }
            return;
        }
        if (flags & RST) {
            if (seq == f->rcv_nxt) release(f);
            return;
        }
        // Recover a lost final ACK on a forwarded handshake.
        if (router && !f->dns && f->state == ESTABLISHED && flags == (SYN | ACK) &&
            seq + 1 == f->rcv_nxt && ack == f->snd_una && n == h)
            reply(f, guest, 0);
        if ((flags & (ACK | SYN)) != ACK) return;
        if (f->state == SYN_RCVD && seq == f->rcv_nxt && ack == f->snd_nxt) {
            f->state = ESTABLISHED;
            if (f->dns) f->expires = now + 5000 * MS; // Same budget as UDP DNS.
        }
        if (f->state >= ESTABLISHED)
            stream_input(f, guest, t + h, n - h, seq, ack, get16(t + 14), flags & FIN, now);
        return;
    }
    if (router && get16(key + 6) != 53) return;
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
    struct sockaddr_in peer = router ? dns_resolver() : nat_peer(key);
    if (!peer.sin_port || !peer.sin_addr.s_addr) {
        emit(guest, key, RST | ACK, 0, seq + 1, 0, NULL, 0);
        return;
    }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    *slot = (struct flow){.fd = fd, .expires = now + 10000 * MS, .state = CONNECTING,
                          .rcv_nxt = seq + 1, .mss = mss, .peer_win = get16(t + 14)};
    memcpy(slot->tuple, key, 8);
    if ((router && !(slot->dns = calloc(1, sizeof *slot->dns))) || configure(fd) ||
        (connect(fd, (struct sockaddr *)&peer, sizeof peer) && errno != EINPROGRESS))
        refuse(slot, guest);
}
