// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for piano-osk automatic Accessibility Keyboard policy and HID keyboard classification.
#include "../OskPolicy.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

static void testDeviceClassification() {
    // Non-keyboard HID devices and boundary usages are ignored.
    assert(!piano_osk_is_external_keyboard(false, "USB", false, 1u, 2u));
    assert(!piano_osk_is_external_keyboard(false, "USB", false, 0u, 0u));
    assert(!piano_osk_is_external_keyboard(false, "USB", false, 0u, 6u));
    assert(!piano_osk_is_external_keyboard(false, "USB", false, 1u, 0u));
    assert(!piano_osk_is_external_keyboard(false, "USB", false, 1u, 7u)); // Keypad
    assert(!piano_osk_is_external_keyboard(false, "USB", false, 2u, 6u));
    assert(!piano_osk_is_external_keyboard(false, "USB", false, 6u, 1u));

    // PianoKeyboard reports its I2C cover and trackpad as Built-In. Attachment is observed separately.
    assert(!piano_osk_is_external_keyboard(true, "I2C", false, 1u, 6u));
    assert(!piano_osk_is_external_keyboard(true, "I2C", false, 1u, 2u));
    assert(!piano_osk_is_external_keyboard(true, "USB", false, 1u, 6u));
    assert(!piano_osk_is_external_keyboard(true, "SPI", false, 1u, 6u));
    assert(!piano_osk_is_external_keyboard(true, "Bluetooth", false, 1u, 6u));
    assert(!piano_osk_is_external_keyboard(false, "Virtual", false, 1u, 6u));

    // Only a software provider chain plus missing transport identifies the DriverKit case.
    assert(!piano_osk_is_external_keyboard(false, "", true, 1u, 6u));
    assert(!piano_osk_is_external_keyboard(false, nullptr, true, 1u, 6u));
    assert(piano_osk_is_external_keyboard(false, "", false, 1u, 6u));
    assert(!piano_osk_is_external_keyboard(true, "", false, 1u, 6u));
    assert(piano_osk_is_external_keyboard(false, "USB", true, 1u, 6u));
    assert(piano_osk_is_external_keyboard(false, "Bluetooth", true, 1u, 6u));

    // Composite devices can offer shortcuts without being physical keyboards.
    assert(!piano_osk_is_external_keyboard(false, "Bluetooth Low Energy", false, 13u, 2u)); // Pen
    assert(!piano_osk_is_external_keyboard(false, "Bluetooth Low Energy", false, 1u, 2u));  // Mouse
    assert(!piano_osk_is_external_keyboard(false, "Bluetooth Low Energy", false, 1u, 1u));  // Pointer
    assert(!piano_osk_is_external_keyboard(false, "Bluetooth", false, 1u, 5u));             // Gamepad
    assert(!piano_osk_is_external_keyboard(false, "Bluetooth Low Energy", false, 12u, 1u)); // Consumer control
    assert(!piano_osk_is_external_keyboard(false, "USB", false, 13u, 2u));                  // Digitizer

    // A physical keyboard with primary usage (1, 6) counts regardless of vendor.
    assert(piano_osk_is_external_keyboard(false, "USB", false, 1u, 6u));
    assert(piano_osk_is_external_keyboard(false, "Bluetooth Low Energy", false, 1u, 6u));
    assert(piano_osk_is_external_keyboard(false, "BluetoothLowEnergy", false, 1u, 6u));
    assert(piano_osk_is_external_keyboard(false, "Bluetooth", false, 1u, 6u));
    assert(piano_osk_is_external_keyboard(false, "Serial", false, 1u, 6u));
    assert(piano_osk_is_external_keyboard(false, "I2C", false, 1u, 6u));
    assert(piano_osk_is_external_keyboard(false, nullptr, false, 1u, 6u));
}

static void testLetters() {
    const auto types = [](std::initializer_list<uint8_t> d) { return piano_osk_types_letters(d.begin(), d.size()); };
    // Stylus with five slots for F21 alone.
    assert(!types({0x05, 1, 0x09, 6, 0xa1, 1, 0x85, 2, 0x95, 5, 0x75, 8, 0x15, 0, 0x25, 0x70, 0x05, 7, 0x19, 0x70, 0x29, 0x70, 0x81, 0, 0xc0}));
    // The boot keyboard of HID 1.11, appendix E.6: modifiers, LEDs, then six slots for the keys 0 to 101.
    assert(types({0x05, 1, 0x09, 6, 0xa1, 1, 0x05, 7, 0x19, 0xe0, 0x29, 0xe7, 0x15, 0, 0x25, 1, 0x75, 1, 0x95, 8, 0x81, 2,
                  0x95, 5, 0x05, 8, 0x19, 1, 0x29, 5, 0x91, 2, 0x95, 6, 0x75, 8, 0x25, 0x65, 0x05, 7, 0x19, 0, 0x29, 0x65, 0x81, 0, 0xc0}));
    assert(types({0x05, 7, 0x19, 4, 0x2a, 0xff, 0, 0x81, 2}));     // a bit for each key, two-byte maximum
    assert(types({0x05, 7, 0x09, 4, 0x81, 2}));
    assert(!types({0x05, 7, 0x19, 0, 0x29, 0x65, 0x91, 0}));       // an output is not a key
    assert(!types({0x05, 9, 0x19, 1, 0x29, 5, 0x81, 2}));          // mouse buttons 1 to 5
    assert(!types({0x05, 7, 0x19, 0, 0x2a, 0xff}));                // cut short
    assert(!types({}));
    // Logitech's M585 mouse (#831): keys 0 to 164 and no light. With lights it is a keyboard that has a touchpad.
    std::vector<uint8_t> m585 = {
        5, 1, 9, 6, 0xa1, 1, 0x85, 1, 5, 7, 0x19, 0xe0, 0x29, 0xe7, 0x15, 0, 0x25, 1, 0x75, 1,
        0x95, 8, 0x81, 2, 0x95, 6, 0x75, 8, 0x15, 0, 0x26, 0xa4, 0, 5, 7, 0x19, 0, 0x2a, 0xa4, 0,
        0x81, 0, 0xc0, 5, 1, 9, 2, 0xa1, 1, 0x85, 2, 9, 1, 0xa1, 0, 0x95, 0x10, 0x75, 1, 0x15,
        0, 0x25, 1, 5, 9, 0x19, 1, 0x29, 0x10, 0x81, 2, 5, 1, 0x16, 1, 0xf8, 0x26, 0xff, 7, 0x75,
        0x0c, 0x95, 2, 9, 0x30, 9, 0x31, 0x81, 6, 0x15, 0x81, 0x25, 0x7f, 0x75, 8, 0x95, 1, 9, 0x38, 0x81,
        6, 0x95, 1, 5, 0x0c, 0x0a, 0x38, 2, 0x81, 6, 0xc0, 0xc0, 6, 0x43, 0xff, 0x0a, 2, 2, 0xa1, 1,
        0x85, 0x11, 0x75, 8, 0x95, 0x13, 0x15, 0, 0x26, 0xff, 0, 9, 2, 0x81, 0, 9, 2, 0x91, 0, 0xc0};
    assert(!piano_osk_types_letters(m585.data(), m585.size()));
    for (const uint8_t b : {0x05, 8, 0x19, 1, 0x29, 5, 0x91, 2}) m585.push_back(b);
    assert(piano_osk_types_letters(m585.data(), m585.size()));
}

static void testStartupAndCoverTransitions() {
    // Boot with cover attached and seeded OSK enabled -> hides OSK immediately.
    PianoOskPolicy p;
    piano_osk_init(&p);
    p.automatic = true;
    PianoOskDecision d = piano_osk_evaluate(&p, true, 0, true, true, false, true);
    assert(d.action == PIANO_OSK_HIDE && d.hasKeyboard);
    assert(std::strcmp(d.reason, "startup-keyboard-present") == 0);

    // Duplicate attached notification does not override manual user toggle (user opened OSK manually).
    d = piano_osk_evaluate(&p, true, 0, true, true, false, true);
    assert(d.action == PIANO_OSK_NONE && std::strcmp(d.reason, "unchanged") == 0);

    // Cover detaches while OSK is currently off -> shows OSK.
    d = piano_osk_evaluate(&p, false, 0, false, false, false, true);
    assert(d.action == PIANO_OSK_SHOW && !d.hasKeyboard);
    assert(std::strcmp(d.reason, "keyboard-removed") == 0);

    // Closed by the user with no physical keyboard -> shown again (the only way to type, also at the login window).
    d = piano_osk_evaluate(&p, false, 0, false, false, false, true);
    assert(d.action == PIANO_OSK_SHOW && !d.hasKeyboard);
    assert(std::strcmp(d.reason, "closed-without-keyboard") == 0);

    // The OSK reported on again after that -> nothing to do.
    d = piano_osk_evaluate(&p, false, 0, true, true, false, true);
    assert(d.action == PIANO_OSK_NONE && std::strcmp(d.reason, "unchanged") == 0);

    // Cover re-attaches while OSK is on -> hides OSK.
    d = piano_osk_evaluate(&p, true, 0, true, true, false, true);
    assert(d.action == PIANO_OSK_HIDE && d.hasKeyboard);
    assert(std::strcmp(d.reason, "keyboard-present") == 0);

    // Boot with no cover and OSK off -> shows OSK on startup.
    piano_osk_init(&p);
    p.automatic = true;
    d = piano_osk_evaluate(&p, false, 0, false, false, false, true);
    assert(d.action == PIANO_OSK_SHOW && !d.hasKeyboard);
    assert(std::strcmp(d.reason, "startup-no-keyboard") == 0);

    // Boot with no cover and OSK already on -> leaves it alone.
    piano_osk_init(&p);
    p.automatic = true;
    d = piano_osk_evaluate(&p, false, 0, true, true, false, true);
    assert(d.action == PIANO_OSK_NONE && !d.hasKeyboard);
    assert(std::strcmp(d.reason, "startup-already-shown") == 0);
}

static void testExternalKeyboardInteraction() {
    PianoOskPolicy p;
    piano_osk_init(&p);
    p.automatic = true;

    // Start detached with no external keyboard -> OSK shown.
    PianoOskDecision d = piano_osk_evaluate(&p, false, 0, false, false, false, true);
    assert(d.action == PIANO_OSK_SHOW);

    // Plug in USB keyboard -> hides OSK.
    d = piano_osk_evaluate(&p, false, 1, true, true, false, true);
    assert(d.action == PIANO_OSK_HIDE && d.hasKeyboard);

    // Attach cover while USB keyboard is still plugged -> still has keyboard, no-op.
    d = piano_osk_evaluate(&p, true, 1, false, false, false, true);
    assert(d.action == PIANO_OSK_NONE && d.hasKeyboard);

    // Detach cover while USB keyboard remains plugged -> stays hidden!
    d = piano_osk_evaluate(&p, false, 1, false, false, false, true);
    assert(d.action == PIANO_OSK_NONE && d.hasKeyboard);

    // With a keyboard, closing the OSK and opening it by hand are both left alone.
    d = piano_osk_evaluate(&p, false, 1, true, true, false, true);
    assert(d.action == PIANO_OSK_NONE && d.hasKeyboard);
    d = piano_osk_evaluate(&p, false, 1, false, false, false, true);
    assert(d.action == PIANO_OSK_NONE && d.hasKeyboard);

    // Unplug USB keyboard with cover detached -> shows OSK.
    d = piano_osk_evaluate(&p, false, 0, false, false, false, true);
    assert(d.action == PIANO_OSK_SHOW && !d.hasKeyboard);
}

static void testSwitchControl() {
    // Switch Control must never be clobbered on startup, attach, or detach.
    PianoOskPolicy p;
    piano_osk_init(&p);
    p.automatic = true;
    PianoOskDecision d = piano_osk_evaluate(&p, false, 0, false, false, true, true);
    assert(d.action == PIANO_OSK_NONE && std::strcmp(d.reason, "switch-control-active") == 0);
    d = piano_osk_evaluate(&p, true, 0, true, true, true, true);
    assert(d.action == PIANO_OSK_NONE && std::strcmp(d.reason, "switch-control-active") == 0);

    // Once Switch Control is turned off, subsequent keyboard transitions resume normal OSK handling.
    d = piano_osk_evaluate(&p, false, 0, false, false, false, true);
    assert(d.action == PIANO_OSK_SHOW && std::strcmp(d.reason, "keyboard-removed") == 0);

    // If UASwitchControlIsEnabled is unavailable while Assistive Control runs with the OSK
    // preference off (the Switch Control signature), never stop or clobber Assistive Control.
    piano_osk_init(&p);
    p.automatic = true;
    d = piano_osk_evaluate(&p, true, 0, false, true, false, false);
    assert(d.action == PIANO_OSK_NONE && std::strcmp(d.reason, "switch-control-unknown") == 0);
    d = piano_osk_evaluate(&p, false, 0, false, true, false, false);
    assert(d.action == PIANO_OSK_NONE && std::strcmp(d.reason, "switch-control-unknown") == 0);
    d = piano_osk_evaluate(&p, true, 0, false, true, false, false);
    assert(d.action == PIANO_OSK_NONE && std::strcmp(d.reason, "switch-control-unknown") == 0);
    // A stale preference can be restarted, but unknown Switch Control always prevents stopping.
    piano_osk_init(&p);
    p.automatic = true;
    d = piano_osk_evaluate(&p, false, 0, true, false, false, false);
    assert(d.action == PIANO_OSK_SHOW && std::strcmp(d.reason, "startup-no-keyboard") == 0);
    d = piano_osk_evaluate(&p, true, 0, true, true, false, false);
    assert(d.action == PIANO_OSK_NONE && std::strcmp(d.reason, "switch-control-unknown") == 0);
}

static void testProcessState() {
    // Indexed by preference bit 1 and process bit 0.
    const PianoOskAction absent[] = {PIANO_OSK_SHOW, PIANO_OSK_SHOW, PIANO_OSK_SHOW, PIANO_OSK_NONE};
    const PianoOskAction arrived[] = {PIANO_OSK_NONE, PIANO_OSK_HIDE, PIANO_OSK_HIDE, PIANO_OSK_HIDE};
    for (unsigned state = 0; state < 4; ++state) {
        for (bool attached : {false, true}) {
            for (bool control : {false, true}) {
                for (int previous : {-1, 0, 1}) { // Startup, detached, attached.
                    PianoOskPolicy p{};
                    p.automatic = true;
                    p.coverAttached = previous == 1;
                    p.initialized = previous >= 0;
                    p.lastHasKeyboard = previous == 1;
                    const auto d = piano_osk_evaluate(&p, attached, 0, state & 2, state & 1, control, true);
                    PianoOskAction expected = PIANO_OSK_NONE;
                    if (!control && !attached) expected = absent[state];
                    if (!control && attached && previous != 1) expected = arrived[state];
                    assert(d.action == expected && p.initialized && p.lastHasKeyboard == attached);
                }
            }
        }
    }
}

static void testMenuAndLock() {
    PianoOskPolicy p{};
    auto step = [&](bool cover, bool visible, PianoOskAction request = PIANO_OSK_NONE, unsigned external = 0) {
        p.request = request;
        auto d = piano_osk_evaluate(&p, cover, external, visible, visible, false, true);
        assert(p.request == PIANO_OSK_NONE);
        return d.action;
    };
    assert(step(false, false) == PIANO_OSK_NONE);
    assert(step(false, false, PIANO_OSK_SHOW) == PIANO_OSK_SHOW);
    assert(step(false, true) == PIANO_OSK_NONE);
    assert(step(true, true) == PIANO_OSK_HIDE);
    assert(step(false, false) == PIANO_OSK_NONE);
    assert(step(false, false, PIANO_OSK_SHOW, 1) == PIANO_OSK_SHOW);
    assert(step(true, true, PIANO_OSK_NONE, 1) == PIANO_OSK_HIDE);
    assert(step(false, false) == PIANO_OSK_NONE);

    p = {};
    assert(step(false, true) == PIANO_OSK_HIDE); // Seeded on upgrade.
    p.protectedSession = true;
    assert(step(false, false, PIANO_OSK_HIDE) == PIANO_OSK_SHOW);
    assert(step(false, true, PIANO_OSK_HIDE) == PIANO_OSK_NONE);
    p.protectedSession = false;
    assert(step(false, true) == PIANO_OSK_HIDE);
    assert(step(false, false, PIANO_OSK_SHOW) == PIANO_OSK_SHOW);
    p.protectedSession = true;
    assert(step(false, true) == PIANO_OSK_NONE);
    p.protectedSession = false;
    assert(step(false, true) == PIANO_OSK_NONE); // Already visible before lock.

    p = {};
    p.protectedSession = true;
    assert(step(false, false) == PIANO_OSK_SHOW); // LoginWindow.
    assert(step(false, false) == PIANO_OSK_SHOW);
    p = {};
    p.automatic = true;
    assert(step(false, false) == PIANO_OSK_SHOW);
    assert(step(false, true, PIANO_OSK_HIDE) == PIANO_OSK_HIDE);
    assert(step(false, false) == PIANO_OSK_NONE);
    p.protectedSession = true;
    assert(step(false, false) == PIANO_OSK_SHOW);
    p.protectedSession = false;
    assert(step(false, true) == PIANO_OSK_HIDE);
    assert(step(false, false) == PIANO_OSK_NONE);
    assert(step(true, false) == PIANO_OSK_NONE);
    assert(step(false, false) == PIANO_OSK_SHOW);
    assert(step(false, false) == PIANO_OSK_SHOW);
}

static void testNeverStopSwitchControl() {
    for (bool automatic : {false, true})
        for (bool known : {false, true})
            for (bool active : {false, true})
                for (bool locked : {false, true})
                    for (auto request : {PIANO_OSK_NONE, PIANO_OSK_SHOW, PIANO_OSK_HIDE})
                        for (unsigned bits = 0; bits < 8; ++bits) {
                            if (known && !active) continue;
                            PianoOskPolicy p{};
                            p.automatic = automatic;
                            p.protectedSession = locked;
                            p.request = request;
                            auto d = piano_osk_evaluate(&p, bits & 4, 0, bits & 2, bits & 1, active, known);
                            assert(d.action != PIANO_OSK_HIDE);
                            if (active) assert(d.action == PIANO_OSK_NONE);
                        }
}

static void testLockedRestart() {
    for (bool manualShow : {false, true}) {
        PianoOskPolicy p{};
        p.protectedSession = true;
        auto action = [&](bool visible) {
            return piano_osk_evaluate(&p, false, 0, visible, visible, false, true).action;
        };
        assert(action(manualShow) == (manualShow ? PIANO_OSK_NONE : PIANO_OSK_SHOW));
        const bool lockOnly = p.restoreHidden;
        assert(lockOnly != manualShow);
        piano_osk_init(&p);
        piano_osk_resume(&p, true, false, lockOnly);
        assert(action(true) == PIANO_OSK_NONE);
        p.protectedSession = false;
        assert(action(true) == (manualShow ? PIANO_OSK_NONE : PIANO_OSK_HIDE));
        assert(!p.restoreHidden);
        assert(action(true) == PIANO_OSK_NONE);
    }
}

static void testDeferredCoverHide() {
    for (bool automatic : {false, true})
        for (bool known : {false, true})
            for (bool removed : {false, true}) {
                PianoOskPolicy p{};
                p.automatic = automatic;
                piano_osk_evaluate(&p, false, 0, false, false, false, true);
                for (int i = 0; i < 2; ++i)
                    assert(piano_osk_evaluate(&p, true, 0, true, true, known, known).action == PIANO_OSK_NONE);
                auto safe = [&] { return piano_osk_evaluate(&p, !removed, 0, true, true, false, true).action; };
                assert(safe() == (removed ? PIANO_OSK_NONE : PIANO_OSK_HIDE));
                assert(safe() == PIANO_OSK_NONE);
            }
}

static void testRise() {
    PianoOskRise k = {};
    // By the icon alone beside a real keyboard: neither the focus nor a finger does anything.
    piano_osk_focused(&k, true);
    piano_osk_pressed(&k, false);
    piano_osk_looked(&k, false, true, true);
    assert(!k.up);
    k.up = true;
    piano_osk_focused(&k, false);
    assert(k.up);
    // The cover comes off with the focus out of a text, and in one.
    piano_osk_set_mode(&k, PIANO_OSK_AUTO);
    assert(!k.up);
    piano_osk_set_mode(&k, PIANO_OSK_MANUAL);
    piano_osk_focused(&k, true);
    piano_osk_set_mode(&k, PIANO_OSK_AUTO);
    assert(!k.up);  // A touch in manual mode cannot arm a later focus.
    piano_osk_pressed(&k, false);
    piano_osk_focused(&k, true);
    assert(k.up);
    // From field to field, by a mouse as well once it is up (#945), but a mouse alone does not raise it.
    piano_osk_pressed(&k, true);
    piano_osk_focused(&k, true);
    assert(k.up);
    piano_osk_focused(&k, false);
    assert(!k.up);
    piano_osk_focused(&k, true);
    assert(!k.up);
    piano_osk_pressed(&k, false);
    piano_osk_focused(&k, true);
    assert(k.up);
    // Hidden, then in the same text (#958): a scroll, a selection, a tap elsewhere in it, a tap in an empty field.
    k.up = false;
    piano_osk_pressed(&k, false);
    piano_osk_looked(&k, false, false, false);
    piano_osk_looked(&k, true, true, false);
    assert(!k.up);
    piano_osk_looked(&k, false, true, false);
    assert(k.up);
    k.up = false;
    piano_osk_pressed(&k, false);
    piano_osk_looked(&k, false, false, true);
    assert(k.up);
    // A look that comes after the focus has gone.
    piano_osk_focused(&k, false);
    piano_osk_looked(&k, false, true, true);
    assert(!k.up);
    // Locked: up whatever the focus, until hidden; then a finger brings it back, a mouse does not.
    piano_osk_set_mode(&k, PIANO_OSK_ALWAYS);
    piano_osk_focused(&k, false);
    assert(k.up);
    k.up = false;
    piano_osk_set_mode(&k, PIANO_OSK_ALWAYS);
    piano_osk_pressed(&k, true);
    assert(!k.up);
    piano_osk_pressed(&k, false);
    assert(k.up);
    piano_osk_set_mode(&k, PIANO_OSK_AUTO);
    assert(!k.up);
}

static void testNative() {
    PianoOskPolicy p{};
    auto mode = [&](bool cover, PianoOskAction request = PIANO_OSK_NONE, bool hidden = false) {
        p.request = request;
        auto result = piano_osk_mode(&p, cover, 0, false, hidden);
        piano_osk_evaluate(&p, cover, 0, p.pinned, p.pinned, false, true);
        return result;
    };
    assert(mode(false) == PIANO_OSK_MANUAL);
    p.automatic = true;
    assert(mode(false) == PIANO_OSK_AUTO);
    assert(mode(false, PIANO_OSK_HIDE) == PIANO_OSK_MANUAL);
    assert(mode(false) == PIANO_OSK_MANUAL);
    assert(mode(true) == PIANO_OSK_MANUAL);
    assert(mode(true, PIANO_OSK_SHOW) == PIANO_OSK_PINNED);
    assert(mode(true) == PIANO_OSK_PINNED);
    assert(mode(true, PIANO_OSK_NONE, true) == PIANO_OSK_MANUAL);
    assert(mode(false) == PIANO_OSK_AUTO);
    p.automatic = false;
    assert(mode(false, PIANO_OSK_SHOW) == PIANO_OSK_PINNED);
    p.protectedSession = true;
    assert(mode(false) == PIANO_OSK_ALWAYS && !p.restoreHidden);
    p.protectedSession = false;
    assert(mode(false) == PIANO_OSK_PINNED);
    assert(mode(true) == PIANO_OSK_MANUAL);
    p.protectedSession = true;
    assert(mode(false) == PIANO_OSK_ALWAYS && p.restoreHidden);
    piano_osk_init(&p);
    piano_osk_resume(&p, true, false, true);
    assert(mode(false) == PIANO_OSK_ALWAYS);
    p.protectedSession = false;
    assert(mode(false) == PIANO_OSK_MANUAL && !p.restoreHidden);
    for (auto target : {PIANO_OSK_AUTO, PIANO_OSK_PINNED, PIANO_OSK_ALWAYS}) {
        auto fallback = [&](bool ready, bool waiting, bool enabled, bool running, bool active, bool known) {
            return piano_osk_fallback(target, PIANO_OSK_SHOW, ready, waiting, enabled, running, active, known);
        };
        assert(fallback(false, true, false, false, false, true) == PIANO_OSK_NONE);
        assert(fallback(false, false, true, false, false, true) == PIANO_OSK_SHOW);
        assert(fallback(false, false, true, true, false, true) == PIANO_OSK_NONE);
        assert(fallback(true, false, true, true, false, true) == PIANO_OSK_HIDE);
        assert(fallback(true, false, true, true, false, false) == PIANO_OSK_NONE);
        assert(fallback(false, false, false, true, false, false) == PIANO_OSK_NONE);
        assert(fallback(true, false, true, true, true, true) == PIANO_OSK_NONE);
    }
    PianoOskRise rise{};
    piano_osk_pressed(&rise, true);
    piano_osk_focused(&rise, true);
    piano_osk_set_mode(&rise, PIANO_OSK_AUTO);
    assert(!rise.up);
    piano_osk_set_mode(&rise, PIANO_OSK_PINNED);
    assert(rise.up);
}

static void testLateDismissal() {
    PianoOskPolicy p{};
    auto step = [&](bool hidden, bool waiting, bool enabled, bool active, bool known) {
        auto mode = piano_osk_mode(&p, false, 0, active, hidden);
        auto d = piano_osk_evaluate(&p, false, 0, enabled, enabled, active, known);
        return piano_osk_fallback(mode, d.action, false, waiting, enabled, enabled, active, known);
    };
    for (bool locked : {false, true}) {
        piano_osk_init(&p);
        p.request = PIANO_OSK_SHOW;
        assert(step(false, true, false, false, true) == PIANO_OSK_NONE);
        assert(step(false, false, false, false, true) == PIANO_OSK_SHOW);
        p.protectedSession = locked;
        assert(step(true, false, true, false, true) == (locked ? PIANO_OSK_NONE : PIANO_OSK_HIDE));
        assert(!p.pinned && p.dismissed);
        if (locked) {
            p.protectedSession = false;
            assert(step(false, false, true, true, true) == PIANO_OSK_NONE);
            assert(step(false, false, true, false, false) == PIANO_OSK_NONE);
            assert(step(false, false, true, false, true) == PIANO_OSK_HIDE);
        }
        assert(!p.restoreHidden);
        assert(step(false, false, false, false, true) == PIANO_OSK_NONE);
    }
}

static void testVisibility() {
    const uint64_t mode = 32 | PIANO_OSK_ALWAYS;
    uint64_t seen = piano_osk_reply(mode, true, true, true);
    assert(seen == mode);
    // The lock window arrives after the first slide. Zero withdraws the
    // acknowledgement, whereas hidden would suppress the timeout fallback.
    seen = piano_osk_reply(mode, true, true, false);
    assert(!seen);
    assert(piano_osk_fallback(PIANO_OSK_ALWAYS, PIANO_OSK_NONE, seen == mode,
                              false, false, false, false, true) == PIANO_OSK_SHOW);
    assert(!piano_osk_reply(mode, true, false, false));
    assert(piano_osk_reply(mode, false, false, false) == (mode | PIANO_OSK_HIDDEN));
}

static void testReplacement() {
    PianoOskSession s{1, 35, 35, true};
    assert(!piano_osk_bind(&s, 1) && s.seen == 35);
    assert(piano_osk_bind(&s, 2));
    assert(s.device == 2 && !s.mode && !s.seen && !s.waiting);
    s.mode = s.seen = 43;
    assert(!piano_osk_unbind(&s, 1));
    assert(s.device == 2 && s.seen == 43);
    assert(piano_osk_unbind(&s, 2) && !s.device && !s.mode && !s.seen);
}

static void testLateFocus() {
    PianoOskRise k{};
    piano_osk_set_mode(&k, PIANO_OSK_AUTO);
    piano_osk_pressed(&k, false);
    k.looks = 2;
    piano_osk_finish_look(&k);
    assert(k.tap);
    piano_osk_finish_look(&k);
    piano_osk_focused(&k, true);
    assert(!k.up);
    piano_osk_pressed(&k, false);
    piano_osk_focused(&k, true);
    assert(k.up);
    piano_osk_focused(&k, false);
    piano_osk_focused(&k, true);
    assert(!k.up);
}

static void testMenuSession() {
    assert(piano_osk_login_window(0));
    assert(!piano_osk_login_window(501));
    assert(!piano_osk_login_window(1));

    PianoOskPolicy p = {};
    piano_osk_resume(&p, true, false, false);
    assert(piano_osk_request(&p, false, PIANO_OSK_CHANGE) == PIANO_OSK_RECONCILE);
    p.request = PIANO_OSK_SHOW;
    assert(piano_osk_evaluate(&p, true, 0, false, false, false, true).action == PIANO_OSK_SHOW);
    assert(!p.protectedSession);

    // A live lock must also win when the lock notification was missed.
    assert(piano_osk_request(&p, true, PIANO_OSK_QUERY) == PIANO_OSK_IGNORE);
    assert(p.protectedSession);
    assert(piano_osk_request(&p, true, PIANO_OSK_CHANGE) == PIANO_OSK_IGNORE);
    assert(p.protectedSession);
}

static void testMenuQuery() {
    PianoOskPolicy p{};
    PianoOskRise panel{};
    bool lockOnly = false;
    unsigned reconciles = 0;
    auto reconcile = [&](bool ready, bool waiting) {
        ++reconciles;
        const bool restore = p.restoreHidden;
        piano_osk_set_mode(&panel, piano_osk_mode(&p, false, 0, false, false));
        auto d = piano_osk_evaluate(&p, false, 0, false, false, false, true);
        if (restore != p.restoreHidden) lockOnly = p.restoreHidden;
        assert(piano_osk_fallback(panel.mode, d.action, ready, waiting, false, false, false, true) == PIANO_OSK_NONE);
    };
    unsigned publishes = 0;
    auto receive = [&](PianoOskCommand command) {
        auto result = piano_osk_request(&p, false, command);
        if (result == PIANO_OSK_IGNORE) return;
        if (result == PIANO_OSK_RECONCILE) reconcile(false, false);
        if (!p.protectedSession) ++publishes;
    };

    // Manual Aqua, no keyboard. Hide the lock panel and let the timeout settle.
    p.protectedSession = true;
    reconcile(false, true);
    assert(panel.up);
    panel.up = false;
    const uint64_t generation = 32 | panel.mode;
    const auto seen = piano_osk_reply(generation, panel.up, false, false);
    reconcile(seen == (generation | PIANO_OSK_HIDDEN), false);
    assert(p.restoreHidden && lockOnly && panel.mode == PIANO_OSK_ALWAYS);

    reconciles = 0;
    // An unknown request must not consume the missed unlock before the query.
    unsigned char before[sizeof(p)];
    std::memcpy(before, &p, sizeof(p));
    receive(PIANO_OSK_UNKNOWN);
    assert(!std::memcmp(before, &p, sizeof(p)) && reconciles == 0 && publishes == 0);
    receive(PIANO_OSK_QUERY);
    assert(reconciles == 1 && publishes == 1 && !p.protectedSession && !p.restoreHidden && !lockOnly);
    assert(panel.mode == PIANO_OSK_MANUAL);
    piano_osk_pressed(&panel, false);
    assert(!panel.up);

    reconciles = publishes = 0;
    std::memcpy(before, &p, sizeof(p));
    receive(PIANO_OSK_QUERY);
    assert(reconciles == 0 && publishes == 1 && !std::memcmp(before, &p, sizeof(p)));
}

static void testDocking(PianoOskMode mode) {
    const PianoOskRect screen = {0, 0, 1200, 800};
    const auto top = [mode](bool text, PianoOskRect caret, PianoOskRect frame) {
        return piano_osk_at_top(true, mode, false, piano_osk_covers_caret(text, caret, frame, 260));
    };
    assert(!top(false, {120, 40, 2, 20}, screen));
    assert(!top(true, {0, 0, 0, 18}, screen));
    assert(!top(true, {0, 0, 2, 18}, screen));
    assert(top(true, {120, 40, 2, 20}, screen));
    assert(top(true, {120, 40, 0, 20}, screen));
    assert(!top(true, {120, 40, 2, 0}, screen));
    assert(!top(true, {120, 40, -1, 20}, screen));
    assert(!top(true, {120, 600, 2, 20}, screen));
    assert(!top(true, {120, 260, 2, 20}, screen));
    assert(top(true, {120, 259.5, 2, 20}, screen));
    assert(!top(true, {1200, 40, 0, 20}, screen));
    assert(!top(true, {-0.5, 40, 0, 20}, screen));
    assert(top(true, {1199, 40, 2, 18}, screen));
    assert(top(true, {140, -1, 0, 18}, screen));
    assert(top(true, {120, -1, 2, 20}, screen));
    assert(top(true, {120, 40, 2, 800}, screen));
    assert(top(true, {-1, 40, 2, 18}, screen));
    assert(top(true, {0, 40, 0, 18}, screen));
    assert(!top(true, {-2, 40, 2, 18}, screen));
    assert(!top(true, {1200, 40, 2, 18}, screen));
    assert(!top(true, {140, -18, 0, 18}, screen));
    const PianoOskRect offset = {-1000, -100, 1200, 800};
    assert(!top(true, {-1000, -100, 0, 18}, offset));
    assert(!top(true, {0, 0, 0, 18}, offset));
    assert(top(true, {-900, -60, 0, 18}, offset));
    assert(!top(true, {-900, 200, 0, 18}, offset));
}

// The old client can consume the touch before its deactivation reaches IMK.
// Model the main queue with the hide deadline and both outstanding touch probes.
static void testFieldTransfer() {
    for (unsigned delay : {0u, 100u, 260u, 310u}) {
        for (bool consumed : {false, true}) {
            PianoOskRise k{};
            piano_osk_set_mode(&k, PIANO_OSK_AUTO);
            piano_osk_pressed(&k, false);
            piano_osk_focused(&k, true);
            assert(k.up && !k.pending);
            k.looks = 2;
            piano_osk_pressed(&k, false);
            if (consumed) piano_osk_focused(&k, true);
            assert(k.tap != consumed);

            const auto hide = piano_osk_depart(&k);
            assert(k.up && k.pending && !k.text);
            if (delay >= 250) piano_osk_finish_look(&k);
            if (delay >= kOskTransferMs) assert(piano_osk_expire(&k, hide));
            assert(k.up == (delay < 300));
            const auto entering = piano_osk_depart(&k);
            assert(entering != hide && !piano_osk_expire(&k, hide));
            piano_osk_focused(&k, true);
            assert(k.up && k.text && !k.pending && !k.tap);
            while (k.looks) piano_osk_finish_look(&k);
            const auto next = piano_osk_depart(&k);
            assert(!piano_osk_expire(&k, hide) && k.up);
            assert(piano_osk_expire(&k, next) && !k.up);
            piano_osk_focused(&k, true);
            assert(!k.up); // No fresh touch after the deadline.
        }
    }
    PianoOskRise k{};
    piano_osk_set_mode(&k, PIANO_OSK_AUTO);
    piano_osk_pressed(&k, false);
    piano_osk_focused(&k, true);
    const auto hide = piano_osk_depart(&k);
    piano_osk_depart(&k);
    piano_osk_focused(&k, false);
    assert(!k.up && !k.pending && !piano_osk_expire(&k, hide));

    for (auto mode : {PIANO_OSK_AUTO, PIANO_OSK_ALWAYS, PIANO_OSK_PINNED, PIANO_OSK_MANUAL}) {
        piano_osk_set_mode(&k, PIANO_OSK_AUTO);
        piano_osk_pressed(&k, false);
        piano_osk_focused(&k, true);
        const auto stale = piano_osk_depart(&k);
        piano_osk_boundary(&k);
        piano_osk_set_mode(&k, mode);
        assert(!piano_osk_expire(&k, stale) && !k.pending && !k.tap);
        assert(k.up == (mode == PIANO_OSK_ALWAYS || mode == PIANO_OSK_PINNED));
    }
}

static void testInterruptedActivation() {
    PianoOskRise k{};
    piano_osk_set_mode(&k, PIANO_OSK_AUTO);
    piano_osk_pressed(&k, false);
    const auto enter = piano_osk_depart(&k);
    const auto retry = piano_osk_boundary(&k); // screenChanged before the queued verification
    assert(k.focusGeneration != enter && !k.tap && !k.up);
    if (retry == k.focusGeneration) piano_osk_focused(&k, true);
    assert(!k.up);
    piano_osk_pressed(&k, false);
    const bool asks = !k.up && k.text;
    if (asks) piano_osk_looked(&k, false, false, true);
    fprintf(stderr, "retap text=%d asks=%d up=%d\n", k.text, asks, k.up);
    assert(asks && k.up && !k.tap);

    piano_osk_depart(&k);
    const auto interrupted = piano_osk_boundary(&k);
    const auto newer = piano_osk_boundary(&k); // mode and lock changes may overlap
    assert(interrupted != newer && newer == k.focusGeneration);
    piano_osk_depart(&k); // leave retires even the last retry
    assert(newer != k.focusGeneration && !k.text && !k.up);
}

static void testLivePlacement() {
    assert(piano_osk_insertion(116, 0, 180) == 116);
    assert(piano_osk_insertion(116, 64, 180) == 180);
    assert(piano_osk_insertion(0, 0, 0) == 0);
    assert(piano_osk_insertion(SIZE_MAX, 0, 180) == SIZE_MAX);
    assert(piano_osk_insertion(116, SIZE_MAX, 180) == SIZE_MAX);
    assert(piano_osk_insertion(181, 0, 180) == SIZE_MAX);

    // Desktop visibleFrame excludes bottom and side strips. The document
    // scrolls at a fixed insertion index, then the selection moves again.
    const PianoOskRect usable = {60, 70, 1080, 700};
    PianoOskPlacement placement = {};
    const auto place = [&](double x, double y, bool held) {
        return piano_osk_place(&placement, usable, {x, y, 0, 20}, 220, 360, 380, true, PIANO_OSK_AUTO, false, held, {});
    };
    assert(place(600, 100, false)); // center gap
    assert(placement.left.x == 60 && placement.left.y == 70);
    assert(placement.left.width == 360 && placement.left.height == 220);
    assert(placement.right.x == 760 && placement.right.y == 70);
    assert(placement.right.x + placement.right.width == 1140);
    assert(!place(800, 100, true));
    assert(!placement.top && placement.left.y == 70 && placement.right.y == 70);
    assert(place(800, 100, false));
    assert(placement.top && placement.left.y == 550 && placement.right.y == 550);
    assert(!place(600, 500, true));
    assert(!placement.clearing && placement.top);
    assert(piano_osk_place(&placement, {0, 30, 680, 1100}, {400, 90, 0, 20}, 200, 680, 0,
                           true, PIANO_OSK_PINNED, true, false, {}));
    assert(!placement.top && placement.left.y == 30 && placement.left.width == 680);
    bool top = false, clearing = false;
    auto sample = [&](double x, double y, double width = 0) {
        top = piano_osk_collision({x, y, width, 20}, usable, 220, 360, 380, top, &clearing);
        return top;
    };
    assert(!sample(200, 500));
    assert(sample(200, 325)); // within 44 points of the bottom panel
    assert(sample(200, 340)); // inside hysteresis band
    assert(sample(200, 500)); // one clear sample
    assert(sample(200, 200)); // transient clearance
    assert(sample(200, 500));
    assert(!sample(200, 500));
    assert(!sample(59, 140));
    assert(!sample(1140, 140));
    assert(!sample(100, 49));
    assert(!sample(420, 140));
    assert(!sample(600, 140));
    assert(!sample(759, 140, 1));
    assert(!sample(1201, 140));
    assert(!sample(NAN, 140));
    assert(!sample(200, 140, INFINITY));
    assert(sample(759, 140, 2));
    assert(sample(760, 140));
    assert(sample(60, 140));
    assert(piano_osk_collision({600, 280, 0, 20}, usable, 220, 1080, 0, false, &clearing));
}

static void testPaletteFailure() {
    PianoOskRise panel{};
    const uint64_t automatic = 8 | PIANO_OSK_AUTO;
    piano_osk_set_mode(&panel, piano_osk_panel_mode(automatic, false));
    piano_osk_pressed(&panel, false);
    piano_osk_focused(&panel, true);
    assert(!panel.tap && !panel.up);
    assert(!piano_osk_panel_reply(automatic, &panel, false, false));
    assert(piano_osk_fallback(PIANO_OSK_AUTO, PIANO_OSK_NONE, false, false, false, false, false, true)
           == PIANO_OSK_SHOW);

    // Manual Show can still take ownership back from the system fallback.
    const uint64_t show = 16 | PIANO_OSK_PINNED;
    piano_osk_set_mode(&panel, piano_osk_panel_mode(show, false));
    assert(panel.up && piano_osk_panel_reply(show, &panel, true, true) == show);
    assert(piano_osk_fallback(panel.mode, PIANO_OSK_NONE, true, false, true, true, false, true)
           == PIANO_OSK_HIDE);
    assert(piano_osk_panel_mode(PIANO_OSK_ALWAYS, false) == PIANO_OSK_ALWAYS);
    piano_osk_set_mode(&panel, piano_osk_panel_mode(automatic, true));
    assert(piano_osk_panel_reply(automatic, &panel, false, false) == (automatic | PIANO_OSK_HIDDEN));
}

static void testFloating() {
    const PianoOskRect wide = {-100, 44, 1280, 760}, tall = {38, -12, 760, 1280};
    auto layout = piano_osk_restore(false, false, false, 0, 0);
    assert(layout.mode == kOskDocked);
    layout.mode = piano_osk_toggle(layout.mode, kOskFloating);
    assert(layout.mode == kOskFloating);
    PianoOskPlacement p = {};
    auto place = [&](PianoOskRect usable, PianoOskRect line = {}, bool held = false) {
        return piano_osk_place(&p, usable, line, 200, usable.width, 0, true, PIANO_OSK_AUTO, false, held, layout);
    };
    assert(place(wide));
    assert(p.left.x == 300 && p.left.y == 94);
    assert(p.left.width == 480 && p.left.height == 260);
    piano_osk_drag(&layout, wide, p.left, 200, 75);
    assert(place(wide));
    assert(p.left.x == 500 && p.left.y == 169);
    assert(!place(tall, {}, true) && p.left.x == 500 && p.left.y == 169);
    for (double y : {50., 180., 650.}) {
        assert(place(wide, {510, y, 0, 20}));
        assert(!p.top && !p.clearing && !p.right.width && p.left.x == 500 && p.left.y == 169);
    }
    p = {}; // A fresh raise clears only the transient placement.
    layout = piano_osk_restore(layout.mode == kOskSplit, layout.mode == kOskFloating, true, layout.x, layout.y);
    assert(layout.mode == kOskFloating && place(tall));
    assert(p.left.width == 480 && p.left.height == 260);
    assert(p.left.x == 248 && p.left.y == 243);
    assert(place(wide) && p.left.x == 500 && p.left.y == 169);
    assert(place({30, 40, 300, 200}));
    assert(p.left.x == 30 && p.left.y == 40 && p.left.width == 300 && p.left.height == 200);
    piano_osk_drag(&layout, {30, 40, 300, 200}, p.left, -20, 40);
    assert(place(wide) && p.left.x == 500 && p.left.y == 169);
    for (double dx : {-5000., 5000.}) {
        for (double dy : {-5000., 5000.}) {
            piano_osk_drag(&layout, wide, p.left, dx, dy);
            for (auto screen : {tall, wide}) {
                assert(place(screen));
                assert(p.left.x == screen.x + (dx > 0 ? screen.width - p.left.width : 0));
                assert(p.left.y == screen.y + (dy > 0 ? screen.height - p.left.height : 0));
            }
        }
    }
    layout = piano_osk_restore(false, true, true, -3, 9);
    assert(layout.x == 0 && layout.y == 1);
    layout = piano_osk_restore(false, true, true, NAN, INFINITY);
    assert(place(wide) && p.left.x == 300 && p.left.y == 94);
    assert(piano_osk_toggle(layout.mode, kOskFloating) == kOskDocked);
    assert(piano_osk_toggle(layout.mode, kOskSplit) == kOskSplit);
    assert(piano_osk_toggle(kOskSplit, kOskFloating) == kOskFloating);
    assert(piano_osk_toggle(kOskSplit, kOskSplit) == kOskDocked);
    assert(piano_osk_restore(true, false, false, 0, 0).mode == kOskSplit);
    assert(piano_osk_layout(kOskSplit, true, false, true) == kOskSplit);
    assert(piano_osk_layout(kOskSplit, true, false, false) == kOskDocked);
    assert(piano_osk_place(&p, wide, {}, 200, wide.width, 0, false, PIANO_OSK_ALWAYS, false, false, layout));
    assert(p.top && p.left.y == 604 && p.left.width == wide.width);
    assert(piano_osk_place(&p, wide, {}, 200, wide.width, 0, true, PIANO_OSK_ALWAYS, true, false, layout));
    assert(!p.top && p.left.y == 44 && p.left.width == wide.width);
}

int main() {
    testFloating();
    testPaletteFailure();
    testInterruptedActivation();
    testFieldTransfer();
    testDocking(PIANO_OSK_MANUAL);
    testDocking(PIANO_OSK_AUTO);
    testDocking(PIANO_OSK_PINNED);
    testMenuQuery();
    testMenuSession();
    assert(piano_osk_at_top(false, PIANO_OSK_ALWAYS, false, false));
    assert(!piano_osk_at_top(true, PIANO_OSK_ALWAYS, false, false));
    assert(!piano_osk_at_top(true, PIANO_OSK_AUTO, false, false));
    assert(piano_osk_at_top(true, PIANO_OSK_AUTO, false, true));
    assert(piano_osk_at_top(true, PIANO_OSK_ALWAYS, false, true));
    assert(!piano_osk_at_top(true, PIANO_OSK_ALWAYS, true, true));
    assert(!piano_osk_at_top(false, PIANO_OSK_ALWAYS, true, false));

    testLateDismissal();
    testVisibility();
    testReplacement();
    testLateFocus();
    testNative();
    testRise();
    testLockedRestart();
    testDeferredCoverHide();
    testMenuAndLock();
    testNeverStopSwitchControl();
    testProcessState();
    testLivePlacement();
    testDeviceClassification();
    testLetters();
    testStartupAndCoverTransitions();
    testExternalKeyboardInteraction();
    testSwitchControl();
    std::puts("osk policy PASS");
    return 0;
}
