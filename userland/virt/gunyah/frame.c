// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "nat.h"
#include <string.h>

static const uint8_t guest_mac[] = {2, 0, 0, 0, 0, 3};
static const uint8_t router_mac[] = {2, 0, 0, 0, 0, 2};
const uint8_t guest_ip[] = {10, 0, 2, 15};
const uint8_t router_ip[] = {10, 0, 2, 2};
static const uint8_t zero[4];
const uint8_t broadcast[] = {255, 255, 255, 255, 255, 255};

static uint16_t get16(const uint8_t *p)
{
    return (p[0] << 8) | p[1];
}

static void put16(uint8_t *p, uint16_t value)
{
    p[0] = value >> 8;
    p[1] = value;
}

// RFC 1071. At most one MTU plus the UDP pseudo-header fits in 32 bits.
static uint16_t checksum(const uint8_t *p, size_t n, uint32_t sum)
{
    while (n >= 2) {
        sum += get16(p);
        p += 2;
        n -= 2;
    }
    if (n) sum += *p << 8;
    while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
    return (uint16_t)~sum;
}

static int arp(uint8_t *a, size_t n)
{
    // RFC 826 Ethernet/IPv4 request, including RFC 5227 probes.
    static const uint8_t request[] = {0, 1, 8, 0, 6, 4, 0, 1};
    if (n < 28 || memcmp(a, request, sizeof request) ||
        memcmp(a + 8, guest_mac, 6) || memcmp(a + 24, router_ip, 4) ||
        (memcmp(a + 14, guest_ip, 4) && memcmp(a + 14, zero, 4)))
        return 0;
    a[7] = 2;
    memcpy(a + 18, a + 8, 10);
    memcpy(a + 8, router_mac, 6);
    memcpy(a + 14, router_ip, 4);
    return 1;
}

static uint32_t pseudo_sum(const uint8_t *ip, size_t n)
{
    return get16(ip + 12) + get16(ip + 14) + get16(ip + 16) + get16(ip + 18) + 17 + n;
}

static int dhcp(const uint8_t *ip, size_t n)
{
    // RFC 2131 client to server, BOOTREQUEST through the magic cookie.
    const uint8_t *udp = ip + 20, *src = ip + 12, *dst = ip + 16;
    if (n < 8 + 240 || get16(udp) != 68 || get16(udp + 2) != 67 ||
        get16(udp + 4) != n || (memcmp(src, guest_ip, 4) && memcmp(src, zero, 4)) ||
        (memcmp(dst, router_ip, 4) && memcmp(dst, broadcast, 4)))
        return 0;
    return (!get16(udp + 6) || !checksum(udp, n, pseudo_sum(ip, n))) &&
           !memcmp(udp + 8, "\x01\x01\x06", 3) && !memcmp(udp + 36, guest_mac, 6) &&
           !memcmp(udp + 244, "\x63\x82\x53\x63", 4);
}

static void reply_ip(uint8_t *ip, const uint8_t *dst)
{
    ip[8] = 64;
    memcpy(ip + 12, router_ip, 4);
    memcpy(ip + 16, dst, 4);
    put16(ip + 10, 0);
    put16(ip + 10, checksum(ip, 20, 0));
}

static enum nat_result ipv4(uint8_t *ip, size_t *len, int unicast, size_t capacity)
{
    // RFC 791, fixed header, only DF allowed. Ignore Ethernet padding.
    if (*len < NAT_ETH + 20 || ip[0] != 0x45) return NAT_DROP;
    size_t total = get16(ip + 2);
    if (total < 20 || total > *len - NAT_ETH || !ip[8] ||
        (get16(ip + 6) & 0xbfff) || checksum(ip, 20, 0))
        return NAT_DROP;
    size_t n = total - 20;
    if (ip[9] == 17 && dhcp(ip, n)) {
        enum { UDP_SIZE = 8 + DHCP_SIZE };
        uint8_t *udp = ip + 20;
        const uint8_t *dst = nat_dhcp(udp + 8, n - 8, capacity - NAT_ETH - 28);
        if (!dst) return NAT_DROP;
        put16(ip + 2, 20 + UDP_SIZE);
        reply_ip(ip, dst);
        put16(udp, 67);
        put16(udp + 2, 68);
        put16(udp + 4, UDP_SIZE);
        put16(udp + 6, 0);
        uint16_t sum = checksum(udp, UDP_SIZE, pseudo_sum(ip, UDP_SIZE));
        put16(udp + 6, sum ? sum : 0xffff);
        *len = NAT_ETH + 20 + UDP_SIZE;
        return NAT_REPLY;
    }
    if (!unicast || ip[9] != 1 || memcmp(ip + 12, guest_ip, 4) ||
        memcmp(ip + 16, router_ip, 4))
        return NAT_DROP;

    // RFC 792 Echo. Preserve identifier, sequence and opaque payload.
    uint8_t *icmp = ip + 20;
    if (n < 8 || icmp[0] != 8 || icmp[1] || checksum(icmp, n, 0))
        return NAT_DROP;
    icmp[0] = 0;
    put16(icmp + 2, 0);
    put16(icmp + 2, checksum(icmp, n, 0));
    reply_ip(ip, guest_ip);
    *len = NAT_ETH + total;
    return NAT_REPLY;
}

enum nat_result nat_frame(uint8_t *frame, size_t *len, size_t capacity)
{
    if (*len > capacity || *len < NAT_ETH || *len > NAT_MAX || memcmp(frame + 6, guest_mac, 6))
        return NAT_DROP;
    int unicast = !memcmp(frame, router_mac, 6);
    if (!unicast && memcmp(frame, broadcast, 6)) return NAT_DROP;
    uint8_t *payload = frame + NAT_ETH;
    const uint8_t *guest = guest_mac;
    switch (get16(frame + 12)) {
    case 0x0806:
        if (!arp(payload, *len - NAT_ETH)) return NAT_DROP;
        *len = NAT_ETH + 28;
        break;
    case 0x0800: {
        enum nat_result result = ipv4(payload, len, unicast, capacity);
        if (result != NAT_REPLY) return result;
        if (!memcmp(payload + 16, broadcast, 4)) guest = broadcast;
        break;
    }
    default:
        return NAT_DROP;
    }
    memcpy(frame, guest, 6);
    memcpy(frame + 6, router_mac, 6);
    return NAT_REPLY;
}
