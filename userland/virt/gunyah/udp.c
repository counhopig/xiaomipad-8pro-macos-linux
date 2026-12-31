// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "nat.h"
#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <string.h>
#include <unistd.h>

int nat_allowed(const uint8_t *a)
{
    // Exclude private, shared, link-local, special-use and documentation nets.
    if (!a[0] || a[0] == 10 || a[0] == 127 || a[0] >= 224 ||
        (a[0] == 100 && (a[1] & 192) == 64) ||
        (a[0] == 169 && a[1] == 254) || (a[0] == 172 && (a[1] & 0xf0) == 16) ||
        (a[0] == 192 && (a[1] == 168 || (!a[1] && (!a[2] || a[2] == 2)) ||
                         (a[1] == 88 && a[2] == 99))) ||
        (a[0] == 198 && ((a[1] & 0xfe) == 18 || (a[1] == 51 && a[2] == 100))) ||
        (a[0] == 203 && !a[1] && a[2] == 113))
        return 0;

    // Recheck even established destinations after interface changes.
    struct ifaddrs *list;
    if (getifaddrs(&list)) return 0;
    int ok = 1;
    for (struct ifaddrs *i = list; i; i = i->ifa_next) {
        const struct sockaddr_in *s = (const struct sockaddr_in *)i->ifa_addr;
        if (s && s->sin_family == AF_INET && !memcmp(&s->sin_addr, a, 4))
            ok = 0;
    }
    freeifaddrs(list);
    return ok;
}

struct sockaddr_in nat_peer(const uint8_t *key)
{
    struct sockaddr_in peer = {.sin_family = AF_INET};
    memcpy(&peer.sin_addr, key, 4);
    memcpy(&peer.sin_port, key + 6, 2);
#ifdef NAT_TEST
    extern void test_peer(struct sockaddr_in *);
    test_peer(&peer);
#endif
    return peer;
}

int udp_connect(struct sockaddr_in peer)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    if (fcntl(fd, F_SETFL, O_NONBLOCK) ||
        connect(fd, (struct sockaddr *)&peer, sizeof peer)) {
        close(fd);
        return -1;
    }
    return fd;
}

static uint16_t word(const uint8_t *p)
{
    return p[0] * 256 + p[1];
}

// Source and destination addresses immediately precede UDP on the wire.
static uint16_t sum(const uint8_t *p, size_t n, uint32_t acc)
{
    for (; n >= 2; n -= 2, p += 2) acc += word(p);
    if (n) acc += *p << 8;
    while (acc >> 16) acc = (acc & 65535) + (acc >> 16);
    return (uint16_t)~acc;
}

void udp_out(struct mapping *map, uint8_t *frame, size_t len, uint64_t now, int guest)
{
    static const uint8_t link[] = {2,0,0,0,0,2, 2,0,0,0,0,3, 8,0};
    if (len < UDP_HEADER || len > NAT_MAX || memcmp(frame, link, NAT_ETH)) return;
    const uint8_t *ip = frame + NAT_ETH, *udp = ip + 20, *key = ip + 16;
    size_t n = word(udp + 4);
    // NAT_DROP also covers malformed local traffic. Validate before forwarding.
    if (ip[0] != 0x45 || !ip[8] || ip[9] != 17 || (word(ip + 6) & 0xbfff) ||
        n < 8 || n + 20 != word(ip + 2) || NAT_ETH + 20 + n > len ||
        memcmp(ip + 12, guest_ip, 4) || sum(ip, 20, 0) ||
        !word(udp) || !word(udp + 2) ||
        (word(udp + 6) && sum(ip + 12, n + 8, 17 + n)))
        return;
    if (!memcmp(key, router_ip, 4) && word(udp + 2) == 53) {
        dns_out(map + UDP_PEERS, guest, frame + NAT_ETH + 16, n - 8, now);
        return;
    }
    if (!nat_allowed(key)) return;

    struct mapping *m = NULL;
    for (int i = 0; i < UDP_PEERS; i++) {
        if (map[i].fd < 0) m = &map[i];
        else if (!memcmp(map[i].tuple, key, 8)) {
            m = &map[i];
            break;
        }
    }
    if (!m) return;
    if (m->fd < 0) {
        m->fd = udp_connect(nat_peer(key));
        if (m->fd < 0) return;
        memcpy(m->tuple, key, 8);
    }
    if (send(m->fd, udp + 8, n - 8, 0) < 0) {
        close(m->fd);
        m->fd = -1;
    } else {
        m->last = now;
    }
}

static void put(uint8_t *p, uint16_t value)
{
    p[0] = value >> 8;
    p[1] = value;
}

void udp_in(struct mapping *m, int guest, uint64_t now)
{
    uint8_t data[NAT_MAX - UDP_HEADER + 1];
    ssize_t size = recv(m->fd, data, sizeof data, 0);
    if (size < 0 || size > NAT_MAX - UDP_HEADER) return;
    m->last = now;
    udp_reply(m, guest, data, size);
}

void udp_reply(struct mapping *m, int guest, const uint8_t *data, size_t size)
{
    uint8_t frame[NAT_MAX + 1] = {2,0,0,0,0,3, 2,0,0,0,0,2, 8,0, 0x45};
    uint8_t *ip = frame + NAT_ETH, *udp = ip + 20;
    memcpy(udp + 8, data, size);
    size_t n = size + 8;
    put(ip + 2, 20 + n);
    ip[8] = 64;
    ip[9] = 17;
    memcpy(ip + 12, m->tuple, 4);
    memcpy(ip + 16, guest_ip, 4);
    put(ip + 10, sum(ip, 20, 0));
    memcpy(udp, m->tuple + 6, 2);
    memcpy(udp + 2, m->tuple + 4, 2);
    put(udp + 4, n);
    uint16_t check = sum(ip + 12, n + 8, 17 + n);
    put(udp + 6, check ? check : 0xffff);
    send(guest, frame, UDP_HEADER + size, MSG_DONTWAIT);
}
