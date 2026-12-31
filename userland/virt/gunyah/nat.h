// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef GH_NAT_H
#define GH_NAT_H

#include <stddef.h>
#include <stdint.h>

// gh-linux net.h carries Ethernet without FCS on the fixed 10.0.2.0/24 LAN.
enum { NAT_ETH = 14, NAT_MTU = 1500, NAT_MAX = NAT_ETH + NAT_MTU };
enum nat_result { NAT_DROP, NAT_REPLY, NAT_DHCP };

// Only NAT_REPLY modifies the frame and its length, never growing it.
// NAT_DHCP needs service-level validation before acting on the request.
enum nat_result nat_frame(uint8_t *frame, size_t *len);

#endif
