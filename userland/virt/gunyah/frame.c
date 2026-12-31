// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "nat.h"
#include <string.h>

static const uint8_t guest_mac[] = {2, 0, 0, 0, 0, 3};
static const uint8_t router_mac[] = {2, 0, 0, 0, 0, 2};
static const uint8_t guest_ip[] = {10, 0, 2, 15};
static const uint8_t router_ip[] = {10, 0, 2, 2};
static const uint8_t zero[4], broadcast[] = {255, 255, 255, 255, 255, 255};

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

static int dhcp(const uint8_t *ip, size_t n)
{
    // RFC 2131 client to server, BOOTREQUEST through the magic cookie.
    const uint8_t *udp = ip + 20, *src = ip + 12, *dst = ip + 16;
    if (n < 8 + 240 || get16(udp) != 68 || get16(udp + 2) != 67 ||
        get16(udp + 4) != n || (memcmp(src, guest_ip, 4) && memcmp(src, zero, 4)) ||
        (memcmp(dst, router_ip, 4) && memcmp(dst, broadcast, 4)))
        return 0;
    uint32_t pseudo = get16(src) + get16(src + 2) + get16(dst) + get16(dst + 2) + 17 + n;
    return (!get16(udp + 6) || !checksum(udp, n, pseudo)) &&
           !memcmp(udp + 8, "\x01\x01\x06", 3) && !memcmp(udp + 36, guest_mac, 6) &&
           !memcmp(udp + 244, "\x63\x82\x53\x63", 4);
}

static enum nat_result ipv4(uint8_t *ip, size_t *len, int unicast)
{
    // RFC 791, fixed header, only DF allowed. Ignore Ethernet padding.
    if (*len < NAT_ETH + 20 || ip[0] != 0x45) return NAT_DROP;
    size_t total = get16(ip + 2);
    if (total < 20 || total > *len - NAT_ETH || !ip[8] ||
        (get16(ip + 6) & 0xbfff) || checksum(ip, 20, 0))
        return NAT_DROP;
    size_t n = total - 20;
    if (ip[9] == 17 && dhcp(ip, n)) return NAT_DHCP;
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
    ip[8] = 64;
    memcpy(ip + 12, router_ip, 4);
    memcpy(ip + 16, guest_ip, 4);
    put16(ip + 10, 0);
    put16(ip + 10, checksum(ip, 20, 0));
    *len = NAT_ETH + total;
    return NAT_REPLY;
}

enum nat_result nat_frame(uint8_t *frame, size_t *len)
{
    if (*len < NAT_ETH || *len > NAT_MAX || memcmp(frame + 6, guest_mac, 6))
        return NAT_DROP;
    int unicast = !memcmp(frame, router_mac, 6);
    if (!unicast && memcmp(frame, broadcast, 6)) return NAT_DROP;
    uint8_t *payload = frame + NAT_ETH;
    switch (get16(frame + 12)) {
    case 0x0806:
        if (!arp(payload, *len - NAT_ETH)) return NAT_DROP;
        *len = NAT_ETH + 28;
        break;
    case 0x0800: {
        enum nat_result result = ipv4(payload, len, unicast);
        if (result != NAT_REPLY) return result;
        break;
    }
    default:
        return NAT_DROP;
    }
    memcpy(frame, guest_mac, 6);
    memcpy(frame + 6, router_mac, 6);
    return NAT_REPLY;
}
