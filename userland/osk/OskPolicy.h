// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

// Policy for automatically showing macOS's Accessibility Keyboard when neither
// the magnetic cover nor an external physical keyboard is attached.
enum PianoOskAction {
    PIANO_OSK_NONE = 0,
    PIANO_OSK_SHOW = 1,
    PIANO_OSK_HIDE = 2,
};

typedef struct {
    bool initialized;
    bool coverAttached;
    unsigned externalCount;
    bool lastHasKeyboard;
} PianoOskPolicy;

typedef struct {
    enum PianoOskAction action;
    bool hasKeyboard;
    const char *reason;
} PianoOskDecision;

static inline void piano_osk_init(PianoOskPolicy *p) {
    memset(p, 0, sizeof(*p));
}

static inline bool piano_osk_streq(const char *a, const char *b) {
    return a && b && strcmp(a, b) == 0;
}

// USB HID Usage Tables 1.4: Generic Desktop Page (0x01), Keyboard (0x06).
#define PIANO_OSK_HID_PAGE_GENERIC_DESKTOP 0x01u
#define PIANO_OSK_HID_USAGE_GD_KEYBOARD 0x06u

// Classify an IOHIDDevice as an external physical keyboard. The tablet's own HID services publish Built-In
// (the pogo cover's keyboard is tracked through PianoKeyboard's piano-keyboard-attached instead), software
// keyboards must not hide the on-screen keyboard, and composite non-keyboard HID devices (such as BLE
// styluses, mice, gamepads, or consumer remotes whose PrimaryUsage is not Generic Desktop / Keyboard) must
// not suppress OSK merely because they expose a secondary keyboard shortcut collection in DeviceUsagePairs.
static inline bool piano_osk_is_external_keyboard(bool builtIn,
                                                  const char *transport,
                                                  uint32_t primaryUsagePage,
                                                  uint32_t primaryUsage) {
    if (builtIn) return false;
    if (primaryUsagePage != PIANO_OSK_HID_PAGE_GENERIC_DESKTOP ||
        primaryUsage != PIANO_OSK_HID_USAGE_GD_KEYBOARD) {
        return false;
    }
    return !piano_osk_streq(transport, "Virtual");
}

// Without a physical keyboard the on-screen keyboard is the only way to type, at the login window too, so it comes
// back whenever it is closed. With one, it hides when the keyboard arrives and is otherwise the user's to open.
static inline PianoOskDecision piano_osk_evaluate(PianoOskPolicy *p,
                                                  bool coverAttached,
                                                  unsigned externalCount,
                                                  bool oskEnabled,
                                                  bool switchControlActive) {
    p->coverAttached = coverAttached;
    p->externalCount = externalCount;
    const bool hasKeyboard = coverAttached || externalCount > 0;
    PianoOskDecision out = {PIANO_OSK_NONE, hasKeyboard, "unchanged"};
    const bool wasInit = p->initialized;
    const bool changed = !wasInit || (hasKeyboard != p->lastHasKeyboard);
    p->initialized = true;
    p->lastHasKeyboard = hasKeyboard;

    // Never interfere when Switch Control is active.
    if (switchControlActive) {
        if (changed) out.reason = "switch-control-active";
        return out;
    }

    if (!hasKeyboard) {
        if (oskEnabled) {
            if (changed) out.reason = wasInit ? "already-shown" : "startup-already-shown";
            return out;
        }
        out.action = PIANO_OSK_SHOW;
        out.reason = !wasInit ? "startup-no-keyboard" : changed ? "keyboard-removed" : "closed-without-keyboard";
        return out;
    }

    if (!changed) return out;
    if (!oskEnabled) {
        out.reason = wasInit ? "already-hidden" : "startup-already-hidden";
        return out;
    }
    out.action = PIANO_OSK_HIDE;
    out.reason = wasInit ? "keyboard-present" : "startup-keyboard-present";
    return out;
}

#ifdef __cplusplus
}
#endif
