// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef __APPLE__
#define _POSIX_C_SOURCE 200809L
#endif
#include "nat.h"
#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static void input(int guest, struct mapping *map, struct flow *flows, uint64_t now)
{
    uint8_t frame[NAT_MAX + 1];
    ssize_t n = recv(guest, frame, sizeof frame, MSG_DONTWAIT);
    if (n < NAT_ETH || n > NAT_MAX) return;
    size_t len = n;
    if (nat_frame(frame, &len, NAT_MAX) == NAT_REPLY)
        send(guest, frame, len, MSG_DONTWAIT);
    else if (len >= NAT_ETH + 20 && frame[NAT_ETH + 9] == 6)
        tcp_out(flows, frame, len, now, guest);
    else
        udp_out(map, frame, len, now, guest);
}

void nat_close(struct forward *rule)
{
    if (rule->fd >= 0) close(rule->fd);
    rule->fd = -1;
}

int nat_loop(int guest, int (*stop)(void), struct forward *rule, int count, int wake)
{
    struct mapping map[UDP_SLOTS];
    struct flow *flows = calloc(TCP_SLOTS, sizeof *flows);
    if (!flows) {
        for (int i = 0; i < count; i++) nat_close(rule + i);
        return -1;
    }
    for (int i = 0; i < TCP_SLOTS; i++) flows[i].fd = -1;
    enum { LISTENER = 1 + UDP_SLOTS + TCP_SLOTS };
    struct pollfd p[LISTENER + NAT_FORWARDS + 1] = {{.fd = guest, .events = POLLIN}};
    for (int i = 0; i < count; i++)
        p[LISTENER + i] = (struct pollfd){rule[i].fd, POLLIN, 0};
    p[LISTENER + count] = (struct pollfd){wake, POLLIN, 0};
    for (int i = 0; i < UDP_SLOTS; i++) map[i].fd = -1;
    int status = -1;
    for (;;) {
        if (stop()) {
            status = 0;
            break;
        }
        struct timespec ts;
        if (clock_gettime(CLOCK_MONOTONIC, &ts)) break;
        uint64_t now = (uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
        // Keep the 100 ms child lifetime check from commit 05e06056.
        int timeout = 100;
        for (int i = 0; i < UDP_SLOTS; i++)
            p[i + 1] = (struct pollfd){.fd = map[i].fd, .events = POLLIN};
        for (int i = 0; i < TCP_SLOTS; i++) {
            int events = tcp_interest(&flows[i]);
            // An inactive socket can report POLLHUP indefinitely.
            p[1 + UDP_SLOTS + i] = (struct pollfd){events ? flows[i].fd : -1, events, 0};
            timeout = tcp_timeout(&flows[i], now, timeout);
        }
        if (poll(p, LISTENER + count + 1, timeout) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (p[0].revents & (POLLERR | POLLHUP | POLLNVAL)) break;
        if (clock_gettime(CLOCK_MONOTONIC, &ts)) break;
        now = (uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
        // One datagram per endpoint. Consume old events before reusing slots.
        for (int i = 0; i < UDP_SLOTS; i++) {
            struct mapping *m = &map[i];
            if (m->fd < 0) continue;
            int error = p[i + 1].revents & (POLLERR | POLLHUP | POLLNVAL);
            if (i >= UDP_PEERS) {
                int failed = error || now - m->last >= 5000000000ULL;
                if (failed || p[i + 1].revents & POLLIN) dns_in(m, guest, failed);
            } else if (error || now - m->last >= 60000000000ULL) {
                close(m->fd);
                m->fd = -1;
            } else if (p[i + 1].revents & POLLIN)
                udp_in(m, guest, now);
        }
        for (int i = 0; i < TCP_SLOTS; i++)
            tcp_event(&flows[i], p[1 + UDP_SLOTS + i].revents, now, guest);
        for (int i = 0; i < count; i++) {
            int events = p[LISTENER + i].revents;
            if (events & (POLLERR | POLLHUP | POLLNVAL)) goto done;
            if (events & POLLIN) tcp_accept(rule + i, flows, now, guest);
        }
        if (p[0].revents & POLLIN) input(guest, map, flows, now);
    }
done:
    for (int i = 0; i < UDP_SLOTS; i++)
        if (map[i].fd >= 0) close(map[i].fd);
    for (int i = 0; i < TCP_SLOTS; i++) {
        if (flows[i].fd >= 0) close(flows[i].fd);
        free(flows[i].dns);
    }
    for (int i = 0; i < count; i++) nat_close(rule + i);
    free(flows);
    return status;
}
