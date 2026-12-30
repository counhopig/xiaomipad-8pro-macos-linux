// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "TouchPad.h"
#include "OskPolicy.h"

static inline bool pad_allowed(bool sameUser, bool console, bool loggedIn, bool unlocked, bool blocked, enum PianoOskMode mode) {
    return sameUser && console && loggedIn && unlocked && !blocked && (mode == PIANO_OSK_PINNED || mode == PIANO_OSK_AUTO);
}

typedef enum {
    kInputSwitch, kInputReturn, kInputHide, kInputCancel, kInputOccluded, kInputAttached, kInputMode,
    kInputLock, kInputUnlock, kInputResign, kInputActivate, kInputSleep, kInputWake
} InputBoundary;

// All input boundaries retire both sets of contacts. Detach before the last
// report and cancel even if the system refuses the button release.
static inline TouchReports pad_disconnect(InputBoundary boundary, PianoOskRise *rise, unsigned *blocked,
                                          IOHIDUserDeviceRef *current, TouchPad *pad, TouchState *keys,
                                          bool (*send)(void *, PadReport)) {
    // yzddmr6/onepluspad-2pro-macos commit 6e1536cb20, OskPolicy.h (erhai_osk_session).
    // Sleep, console ownership and lock can overlap. A wake only clears sleep.
    enum { locked = 1u << 0, inactive = 1u << 1, asleep = 1u << 2 };
    switch (boundary) {
        case kInputLock: *blocked |= locked; break;
        case kInputUnlock: *blocked &= ~locked; break;
        case kInputResign: *blocked |= inactive; break;
        case kInputActivate: *blocked &= ~inactive; break;
        case kInputSleep: *blocked |= asleep; break;
        case kInputWake: *blocked &= ~asleep; break;
        case kInputReturn: rise->up = true; break;
        case kInputHide: rise->up = false; break;
        default: break;
    }
    IOHIDUserDeviceRef device = *current;
    *current = NULL;
    if (device) {
        const PadReport neutral = {0, 0, 0, 0};
        if (pad->buttons) send(device, neutral);
        IOHIDUserDeviceCancel(device);
    }
    memset(pad, 0, sizeof(*pad));
    return touch_release(keys);
}
