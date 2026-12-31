// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#include "nat.h"
#include <arpa/inet.h>
#include <errno.h>
#include <resolv.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

uint32_t dns_server;

struct sockaddr_in dns_resolver(void)
{
    if (dns_server)
        return (struct sockaddr_in){.sin_family = AF_INET, .sin_port = htons(53),
                                    .sin_addr.s_addr = dns_server};
#ifdef NAT_TEST
    extern struct sockaddr_in test_resolver(void);
    struct sockaddr_in peer = test_resolver();
#else
    struct __res_state state = {0};
    if (res_ninit(&state)) return (struct sockaddr_in){0};
    struct sockaddr_in peer = {0};
#ifdef __APPLE__
    union res_sockaddr_union servers[MAXNS];
    int count = res_getservers(&state, servers, MAXNS);
    for (int i = 0; i < count && i < MAXNS; i++)
        if (servers[i].sin.sin_family == AF_INET) {
            peer = servers[i].sin;
            break;
        }
    res_ndestroy(&state);
#else
    for (int i = 0; i < state.nscount; i++)
        if (state.nsaddr_list[i].sin_family == AF_INET) {
            peer = state.nsaddr_list[i];
            break;
        }
    res_nclose(&state);
#endif
#endif
    return peer;
}

static unsigned word(const uint8_t *p)
{
    return p[0] * 256 + p[1];
}

static int gateway(const uint8_t *name, size_t n)
{
    static const char local[] = "\7gateway\5piano";
    if (n != sizeof local) return 0;
    for (size_t i = 0; i < n; i++) {
        int c = name[i];
        if ((c >= 'A' && c <= 'Z' ? c + 32 : c) != local[i]) return 0;
    }
    return 1;
}

// Construct local answers and errors from the saved question only.
static void answer(struct mapping *m, int guest, unsigned flags, int address)
{
    uint8_t buf[sizeof m->query + 16];
    memcpy(buf, m->query, m->end);
    buf[2] = 0x80 | (buf[2] & 1) | (flags >> 8);
    buf[3] = 0x80 | (flags & 15);
    memset(buf + 6, 0, 6);
    if (address) {
        static const uint8_t rr[] = {0xc0,12, 0,1, 0,1, 0,0,0,0, 0,4};
        buf[7] = 1;
        memcpy(buf + m->end, rr, sizeof rr);
        memcpy(buf + m->end + sizeof rr, router_ip, 4);
    }
    udp_reply(m, guest, buf, m->end + 16 * address);
}

void dns_question(struct mapping *req, const uint8_t *q, size_t n)
{
    if (n < 17 || (q[2] & 0xf8) || word(q + 4) != 1 || word(q + 6) || word(q + 8))
        return;
    size_t pos = 12;
    while (pos < n && q[pos]) {
        if (q[pos] > 63) return;
        pos += 1 + q[pos];
    }
    size_t end = pos + 5;
    if (end > n || end > sizeof req->query || word(q + end - 2) != 1) return;
    unsigned limit = 512;
    if (word(q + 10)) {
        // Only one EDNS0 OPT record, with a root owner and bounded RDATA.
        const uint8_t *opt = q + end;
        if (word(q + 10) != 1 || n < end + 11 || opt[0] || word(opt + 1) != 41 ||
            opt[6] || end + 11 + word(opt + 9) != n) return;
        unsigned size = word(opt + 3);
        if (size > limit) limit = size > 1232 ? 1232 : size;
    } else if (end != n) return;

    req->end = end;
    req->limit = limit;
    memcpy(req->query, q, end);
}

void dns_out(struct mapping *slots, int guest, uint8_t *key, size_t n, uint64_t now)
{
    uint8_t *q = key + 12; // Destination IP followed by UDP header
    struct mapping req = {.last = now};
    dns_question(&req, q, n);
    size_t end = req.end;
    if (!end) return;
    memcpy(req.tuple, key, 8);
    if (gateway(q + 12, end - 16)) {
        answer(&req, guest, 0, word(q + end - 4) == 1);
        return;
    }
    for (int i = 0; i < UDP_SLOTS - UDP_PEERS; i++) {
        if (slots[i].fd >= 0) continue;
        struct sockaddr_in peer = dns_resolver();
        if (!peer.sin_port || !peer.sin_addr.s_addr) break;
        req.fd = udp_connect(peer);
        if (req.fd < 0) break;
        arc4random_buf(&req.id, sizeof req.id);
        memcpy(q, &req.id, 2);
        if (send(req.fd, q, n, 0) == (ssize_t)n) {
            slots[i] = req;
            return;
        }
        close(req.fd);
        break;
    }
    answer(&req, guest, 2, 0);
}

void dns_in(struct mapping *m, int guest, int failed)
{
    uint8_t buf[1233]; // One extra byte detects datagram truncation.
    ssize_t n = failed ? -1 : recv(m->fd, buf, sizeof buf, 0);
    if (n < 0) {
        if (!failed && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return;
        answer(m, guest, 2, 0);
    } else {
        if (n < m->end || memcmp(buf, &m->id, 2) || (buf[2] & 0xf8) != 0x80 ||
            word(buf + 4) != 1 || memcmp(buf + 12, m->query + 12, m->end - 12)) return;
        if (n > m->limit)
            answer(m, guest, 0x200 | (buf[3] & 15), 0);
        else {
            memcpy(buf, m->query, 2);
            udp_reply(m, guest, buf, n);
        }
    }
    close(m->fd);
    m->fd = -1;
}
