// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "TouchKeys.h"
#include <math.h>

// USB HID 1.11, Appendix B.2: Mouse, three buttons (the third stays up) and relative X and Y.
// Add a signed Generic Desktop Wheel (HID Usage Tables 1.4, 0x38).
static const uint8_t kPadDescriptor[] = {
    0x05, 0x01, 0x09, 0x02, 0xa1, 0x01,  // Generic Desktop, Mouse, Application
    0x09, 0x01, 0xa1, 0x00,              // Pointer, Physical
    0x05, 0x09, 0x19, 0x01, 0x29, 0x03,  // Buttons 1 to 3
    0x15, 0x00, 0x25, 0x01,              // Logical 0 to 1
    0x75, 0x01, 0x95, 0x03, 0x81, 0x02,  // Three absolute bits
    0x75, 0x05, 0x95, 0x01, 0x81, 0x01,  // Five constant bits
    0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x09, 0x38,
    0x15, 0x81, 0x25, 0x7f,              // Logical -127 to 127
    0x75, 0x08, 0x95, 0x03, 0x81, 0x06,  // Three relative bytes
    0xc0, 0xc0
};
typedef struct {
    uint8_t buttons;
    int8_t x, y, wheel;
} PadReport;
typedef enum { kPadNone, kPadMove, kPadPrimary, kPadSecondary, kPadReturn, kPadHide, kPadOther, kPadCount, kPadError } PadRole;
typedef enum { kPadBegan, kPadMoved, kPadEnded } PadPhase;

typedef struct {
    uint64_t owner[kPadCount];
    double x, y, otherX, otherY, scroll, began, startX, startY;
    uint8_t buttons;
    bool tap;
} TouchPad;

static inline TouchRect pad_rect(PadRole role, float w, float h) {
    // Return and Hide take the last two keys, Right and Hide. The mouse buttons meet at the split.
    const TouchRect back = touch_rect(kTouchKeyCount - 2, kTouchWhole, w, h);
    const float cut = w * kTouchCut[kTouchRows - 1] / kTouchRowQuarters;
    const TouchRect regions[] = {{0, 0, 0, 0}, {0, 0, w, back.y}, {0, back.y, cut, back.h},
                                 {cut, back.y, back.x - cut, back.h}, back, touch_rect(kTouchKeyCount - 1, kTouchWhole, w, h)};
    return regions[role >= kPadMove && role < kPadOther ? role : kPadNone];
}

static inline PadRole pad_hit(double x, double y, float w, float h) {
    for (unsigned i = kPadMove; i < kPadOther; ++i) {
        const TouchRect r = pad_rect((PadRole)i, w, h);
        if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) return (PadRole)i;
    }
    return kPadNone;
}

static inline PadRole pad_exit(PadRole down, PadRole hit) {
    return down == hit && (hit == kPadReturn || hit == kPadHide) ? hit : kPadNone;
}

static inline int8_t pad_axis(double d) {
    if (!isfinite(d)) return 0;
    return d > INT8_MAX ? INT8_MAX : d < -INT8_MAX ? -INT8_MAX : (int8_t)d;
}

typedef struct {
    uint64_t finger;
    PadPhase phase;
    PadRole hit;
    double x, y;
} PadSample;

// Allow 8128 counts per event. Reject implausible jumps before emitting partial motion.
enum { kPadMaxReports = 64 };
static inline bool pad_valid_delta(double d) {
    return isfinite(d) && fabs(d) <= kPadMaxReports * INT8_MAX;
}

// The moving contacts own the surface until lift, even across the button row.
static inline PadRole pad_touch(TouchPad *s, uint64_t finger, PadPhase phase, PadRole hit, double x, double y,
                                double time, double interval, bool (*send)(void *, PadReport), void *context) {
    if (!finger) return kPadNone;
    unsigned role = kPadMove;
    while (role < kPadCount && s->owner[role] != finger) ++role;
    if (phase == kPadBegan) {
        if (role != kPadCount || hit <= kPadNone || hit >= kPadOther) return kPadNone;
        if (hit == kPadMove && s->owner[kPadMove]) hit = kPadOther;
        if (s->owner[hit]) return kPadNone;
        s->owner[hit] = finger;
        s->tap = hit == kPadMove && !s->buttons;
        if (hit == kPadMove) {
            s->startX = s->x = x;
            s->startY = s->y = y;
            s->began = time;
        }
        if (hit == kPadOther) { s->otherX = x; s->otherY = y; }
    } else if (role == kPadCount) {
        return kPadNone;
    } else if (role == kPadMove || role == kPadOther) {
        if (s->owner[kPadOther]) {
            if (phase == kPadEnded) {
                s->scroll = 0;
                if (role == kPadMove) {
                    s->owner[kPadMove] = s->owner[kPadOther];
                    s->x = s->otherX;
                    s->y = s->otherY;
                }
                s->owner[kPadOther] = 0;
            }
        } else {
            // Accumulate from touchdown until motion wins. Keep the latest position
            // for a second finger so a drag or scroll never inherits tap jitter.
            double dx = x - (s->tap ? s->startX : s->x), dy = y - (s->tap ? s->startY : s->y);
            if (!pad_valid_delta(dx) || !pad_valid_delta(dy)) return kPadError;
            if (s->tap && time - s->began < interval && dx * dx + dy * dy <= 25) dx = dy = 0;
            while (pad_axis(dx) || pad_axis(dy)) {
                const PadReport move = {s->buttons, pad_axis(dx), pad_axis(dy), 0};
                if (!send(context, move)) return kPadError;
                s->tap = false;
                dx -= move.x;
                dy -= move.y;
            }
            s->x = x - dx;
            s->y = y - dy;
            if (phase == kPadEnded && s->tap && hit == kPadMove && time - s->began < interval) {
                const PadReport down = {1, 0, 0, 0};
                s->buttons = 1;
                if (!send(context, down)) return kPadError;
            }
        }
    }
    if (phase == kPadEnded) {
        if (s->owner[role] == finger) s->owner[role] = 0;
        if (pad_exit((PadRole)role, hit)) return hit;
    }
    const uint8_t buttons = (s->owner[kPadPrimary] ? 1 : 0) | (s->owner[kPadSecondary] ? 2 : 0);
    const PadReport report = {buttons, 0, 0, 0};
    if (s->buttons != buttons) {
        // A failed send may still have pressed a button. Only retire confirmed releases.
        s->buttons |= buttons;
        if (!send(context, report)) return kPadError;
        s->buttons = buttons;
    }
    return kPadNone;
}

// Samples arrive in end, move, begin order so a new contact can reuse a vacated role.
static inline PadRole pad_frame(TouchPad *s, const PadSample *samples, size_t count, double time, double interval,
                                double line, bool (*send)(void *, PadReport), void *context) {
    const bool scrolling = s->owner[kPadOther] != 0;
    double dy = 0;
    for (size_t i = 0; i < count; ++i) {
        const PadSample t = samples[i];
        if (!isfinite(t.x) || !isfinite(t.y)) return kPadError;
        if (!scrolling || t.phase == kPadBegan) continue;
        if (t.finger == s->owner[kPadMove]) {
            dy += s->y - t.y;
            s->x = t.x;
            s->y = t.y;
        } else if (t.finger == s->owner[kPadOther]) {
            dy += s->otherY - t.y;
            s->otherX = t.x;
            s->otherY = t.y;
        }
    }
    // Consume both final positions before either lift promotes the surviving contact.
    if (scrolling) {
        if (!isfinite(line) || line <= 0) return kPadError;
        double steps = s->scroll + dy * 0.5 / line;
        if (!pad_valid_delta(steps)) return kPadError;
        while (pad_axis(steps)) {
            const PadReport wheel = {s->buttons, 0, 0, pad_axis(steps)};
            if (!send(context, wheel)) return kPadError;
            steps -= wheel.wheel;
        }
        s->scroll = steps;
    }
    for (size_t i = 0; i < count; ++i) {
        const PadSample t = samples[i];
        const PadRole action = pad_touch(s, t.finger, t.phase, t.hit, t.x, t.y, time, interval, send, context);
        if (action != kPadNone) return action;
    }
    return kPadNone;
}
