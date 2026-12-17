// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

static constexpr uint32_t USBC_PAN_OWNER = 0x800cu;
struct UsbcPanState { uint8_t enable, pending, in_flight, port; bool enabling = false, subscribed = false; };
enum { UsbcPanIgnored, UsbcPanNotified };
static inline uint32_t usbc_pan_read(const uint8_t *b) {
    return uint32_t(b[0]) | uint32_t(b[1]) << 8 | uint32_t(b[2]) << 16 | uint32_t(b[3]) << 24;
}
static inline int usbc_pan_receive(UsbcPanState *s, const uint8_t *b, unsigned size) {
    if (size < 12 || usbc_pan_read(b) != USBC_PAN_OWNER) return UsbcPanIgnored;
    const uint32_t type = usbc_pan_read(b + 4), op = usbc_pan_read(b + 8);
    if ((type == 1 || type == 2) && (op & 0xffu) == 0x16u && size >= 13 && b[12] < 3) {
        if (!s->in_flight || s->enabling || s->port != b[12]) { s->pending = 1; s->port = b[12]; }
        return UsbcPanNotified;
    }
    if (s->in_flight && type == 1 && op == 0x15u) {
        if (size != 16 || usbc_pan_read(b+12)) s->subscribed = false;
        else if (s->enabling) s->subscribed = true;
        s->in_flight = 0;
    }
    return UsbcPanIgnored;
}
static inline unsigned usbc_pan_next(UsbcPanState *s, uint8_t *b) {
    if (s->in_flight || (!s->pending && !s->enable)) return 0;
    const uint32_t words[] = {USBC_PAN_OWNER, 1u, 0x15u,
                             s->pending ? 0x11u : 0x10u, s->pending ? uint32_t(s->port) : 0u, 0u};
    s->enabling = !s->pending;
    if (s->pending) s->pending = 0; else s->enable = 0;
    for (unsigned i = 0; i < 6; ++i)
        for (unsigned j = 0; j < 4; ++j) b[4*i+j] = uint8_t(words[i] >> (8*j));
    s->in_flight = 1;
    return 24;
}
