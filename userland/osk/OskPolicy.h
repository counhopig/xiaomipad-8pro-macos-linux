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

// USB HID Usage Tables 1.4: Generic Desktop Page (0x01), Keyboard (0x06); Keyboard Page (0x07), "a" (0x04).
#define PIANO_OSK_HID_PAGE_GENERIC_DESKTOP 0x01u
#define PIANO_OSK_HID_USAGE_GD_MOUSE 0x02u
#define PIANO_OSK_HID_USAGE_GD_KEYBOARD 0x06u
#define PIANO_OSK_HID_PAGE_KEYBOARD 0x07u
#define PIANO_OSK_HID_PAGE_LED 0x08u
#define PIANO_OSK_HID_USAGE_A 0x04u

// Whether a report descriptor (HID 1.11, 6.2.2) is that of a keyboard one types on: it has an input for the letter "a". A pen's
// button is sent as a key of a keyboard that has no other. A mouse whose buttons can send any key (Logitech's M585) has a whole
// keyboard beside its pointer, but not the lock lights of a real one.
static inline bool piano_osk_types_letters(const uint8_t *d, size_t length) {
    uint32_t page = 0, first = 0, usage = 0;
    bool letter = false, letters = false, lights = false, mouse = false;
    for (size_t i = 0; i < length;) {
        const uint8_t item = d[i++];
        const size_t size = (item & 3u) == 3u ? 4u : item & 3u;
        if (size > length - i) return false;
        uint32_t value = 0;
        for (size_t k = 0; k < size; ++k) value |= (uint32_t)d[i + k] << 8 * k;
        i += size;
        switch (item & 0xfcu) {
            case 0x04: page = value; continue;
            case 0x08: usage = value; letter |= value == PIANO_OSK_HID_USAGE_A; continue;
            case 0x18: first = value; continue;
            case 0x28: letter |= first <= PIANO_OSK_HID_USAGE_A && value >= PIANO_OSK_HID_USAGE_A; continue;
            case 0x80: letters |= letter && page == PIANO_OSK_HID_PAGE_KEYBOARD; break;
            case 0x90: lights |= page == PIANO_OSK_HID_PAGE_LED; break;
            case 0xa0: mouse |= page == PIANO_OSK_HID_PAGE_GENERIC_DESKTOP && usage == PIANO_OSK_HID_USAGE_GD_MOUSE; break;
            case 0xb0: case 0xc0: break;
            default: continue;
        }
        letter = false;   // a main item ends the local ones
        first = usage = 0;
    }
    return letters && (lights || !mouse);
}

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
                                                  bool running,
                                                  bool switchControlActive,
                                                  bool switchControlKnown) {
    p->coverAttached = coverAttached;
    p->externalCount = externalCount;
    const bool hasKeyboard = coverAttached || externalCount > 0;
    PianoOskDecision out = {PIANO_OSK_NONE, hasKeyboard, "unchanged"};
    const bool wasInit = p->initialized;
    const bool changed = !wasInit || (hasKeyboard != p->lastHasKeyboard);
    p->initialized = true;
    p->lastHasKeyboard = hasKeyboard;

    // Never interfere when Switch Control is active, or when Switch Control status is unknown
    // while Assistive Control is already running with the virtual keyboard preference off.
    if (switchControlActive || (!switchControlKnown && !oskEnabled && running)) {
        if (changed) out.reason = switchControlActive ? "switch-control-active" : "switch-control-unknown";
        return out;
    }

    if (!hasKeyboard) {
        // The preference may survive an Assistive Control exit.
        if (oskEnabled && running) {
            if (changed) out.reason = wasInit ? "already-shown" : "startup-already-shown";
            return out;
        }
        out.action = PIANO_OSK_SHOW;
        out.reason = !wasInit ? "startup-no-keyboard" : changed ? "keyboard-removed" : "closed-without-keyboard";
        return out;
    }

    if (!changed) return out;
    if (!oskEnabled && !running) {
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
