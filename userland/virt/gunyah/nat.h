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

#endif
