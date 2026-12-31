// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef GH_NAT_H
#define GH_NAT_H

#include <stddef.h>
#include <stdint.h>

// gh-linux net.h carries Ethernet without FCS on the fixed 10.0.2.0/24 LAN.
enum { NAT_ETH = 14, NAT_MTU = 1500, NAT_MAX = NAT_ETH + NAT_MTU };
enum nat_result { NAT_DROP, NAT_REPLY };

// Only NAT_REPLY modifies the frame and its length, up to capacity bytes.
enum nat_result nat_frame(uint8_t *frame, size_t *len, size_t capacity);

extern const uint8_t guest_ip[4], router_ip[4], broadcast[6];
// BOOTP-compatible reply size. Caller validates the fixed header.
enum { DHCP_SIZE = 300 };
const uint8_t *nat_dhcp(uint8_t *boot, size_t n, size_t capacity);

// Stage 13c. One fixed guest, 64 connected UDP peers, 60 seconds idle.
enum { UDP_PEERS = 64, UDP_SLOTS = UDP_PEERS + 32, UDP_HEADER = NAT_ETH + 28 };
struct mapping {
    uint8_t query[12 + 255 + 4]; // Original header and uncompressed question
    uint16_t end, limit, id;
    int fd;
    uint64_t last;
    uint8_t tuple[8]; // remote address, guest port, remote port in wire order
};
void udp_out(struct mapping *map, uint8_t *frame, size_t len, uint64_t now, int guest);
void udp_in(struct mapping *m, int guest, uint64_t now);
struct sockaddr_in;
int udp_connect(struct sockaddr_in peer);
void udp_reply(struct mapping *m, int guest, const uint8_t *data, size_t size);
void dns_out(struct mapping *slots, int guest, uint8_t *key, size_t n, uint64_t now);
void dns_in(struct mapping *m, int guest, int failed);
// Caller owns the connected Unix datagram endpoint.
int nat_loop(int guest, int (*stop)(void));

#endif
