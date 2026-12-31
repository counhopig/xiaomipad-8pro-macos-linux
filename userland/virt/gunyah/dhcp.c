// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "nat.h"
#include <string.h>

// RFC 2131 sections 4.1 and 4.3, RFC 2132 options. One directly attached client.
enum { DISCOVER = 1, OFFER, REQUEST, ACK = 5, NAK };

static uint8_t *option4(uint8_t *p, uint8_t code, const uint8_t *value)
{
    *p++ = code;
    *p++ = 4;
    memcpy(p, value, 4);
    return p + 4;
}

const uint8_t *nat_dhcp(uint8_t *boot, size_t n, size_t capacity)
{
    const uint8_t *address = NULL, *server = NULL, *type = NULL;
    const uint8_t *ciaddr = boot + 12;
    static const uint8_t zero[4];
    if (memcmp(boot + 24, zero, 4)) return NULL; // No relay.

    size_t i = 240;
    while (i < n && boot[i] != 255) {
        unsigned code = boot[i++];
        if (!code) continue;
        if (i == n) return NULL;
        unsigned len = boot[i++];
        if (!len || len > n - i) return NULL;
        switch (code) {
        case 50:
            if (address || len != 4) return NULL;
            address = boot + i;
            break;
        case 52: // Option overload would require parsing file and sname.
            return NULL;
        case 53:
            if (type || len != 1) return NULL;
            type = boot + i;
            break;
        case 54:
            if (server || len != 4) return NULL;
            server = boot + i;
            break;
        }
        i += len;
    }
    if (i == n || !type || (server && memcmp(server, router_ip, 4))) return NULL;

    int bound = memcmp(ciaddr, zero, 4) != 0;
    uint8_t reply;
    if (*type == DISCOVER) {
        if (bound || server) return NULL;
        reply = OFFER;
    } else if (*type == REQUEST) {
        if (bound ? (address || server) : !address) return NULL;
        reply = memcmp(bound ? ciaddr : address, guest_ip, 4) ? NAK : ACK;
    } else {
        return NULL;
    }

    if (capacity < DHCP_SIZE) return NULL;
    // Preserve xid, flags, chaddr, cookie and only a validated ciaddr.
    boot[0] = 2;
    boot[3] = boot[8] = boot[9] = 0;
    memset(boot + 16, 0, 12);
    memset(boot + 34, 0, 202);
    memset(boot + 240, 0, DHCP_SIZE - 240);
    uint8_t *opt = boot + 240;
    *opt++ = 53;
    *opt++ = 1;
    *opt++ = reply;
    opt = option4(opt, 54, router_ip);
    if (reply == NAK) {
        memset(boot + 12, 0, 4);
        *opt = 255;
        return broadcast;
    }
    memcpy(boot + 16, guest_ip, 4);
    memcpy(boot + 20, router_ip, 4);
    // One-hour lease in seconds, /24 subnet, router and DNS.
    opt = option4(opt, 51, (uint8_t[]){0, 0, 3600 >> 8, 3600 & 255});
    opt = option4(opt, 1, (uint8_t[]){255, 255, 255, 0});
    opt = option4(opt, 3, router_ip);
    opt = option4(opt, 6, router_ip);
    *opt = 255;
    return !bound && (boot[10] & 0x80) ? broadcast : guest_ip;
}
