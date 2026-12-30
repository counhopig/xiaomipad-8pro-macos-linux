// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for piano-osk automatic Accessibility Keyboard policy and HID keyboard classification.
#include "../OskPolicy.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

static void testDeviceClassification() {
    // Non-keyboard HID devices and boundary usages are ignored.
    assert(!piano_osk_is_external_keyboard(false, "USB", 1u, 2u));
    assert(!piano_osk_is_external_keyboard(false, "USB", 0u, 0u));
    assert(!piano_osk_is_external_keyboard(false, "USB", 0u, 6u));
    assert(!piano_osk_is_external_keyboard(false, "USB", 1u, 0u));
    assert(!piano_osk_is_external_keyboard(false, "USB", 1u, 7u)); // Keypad
    assert(!piano_osk_is_external_keyboard(false, "USB", 2u, 6u));
    assert(!piano_osk_is_external_keyboard(false, "USB", 6u, 1u));

    // PianoKeyboard reports its I2C cover and trackpad as Built-In. Attachment is observed separately.
    assert(!piano_osk_is_external_keyboard(true, "I2C", 1u, 6u));
    assert(!piano_osk_is_external_keyboard(true, "I2C", 1u, 2u));
    assert(!piano_osk_is_external_keyboard(true, "USB", 1u, 6u));
    assert(!piano_osk_is_external_keyboard(true, "SPI", 1u, 6u));
    assert(!piano_osk_is_external_keyboard(true, "Bluetooth", 1u, 6u));
    assert(!piano_osk_is_external_keyboard(false, "Virtual", 1u, 6u));

    // Composite devices can offer shortcuts without being physical keyboards.
    assert(!piano_osk_is_external_keyboard(false, "Bluetooth Low Energy", 13u, 2u)); // Pen
    assert(!piano_osk_is_external_keyboard(false, "Bluetooth Low Energy", 1u, 2u));  // Mouse
    assert(!piano_osk_is_external_keyboard(false, "Bluetooth Low Energy", 1u, 1u));  // Pointer
    assert(!piano_osk_is_external_keyboard(false, "Bluetooth", 1u, 5u));             // Gamepad
    assert(!piano_osk_is_external_keyboard(false, "Bluetooth Low Energy", 12u, 1u)); // Consumer control
    assert(!piano_osk_is_external_keyboard(false, "USB", 13u, 2u));                  // Digitizer

    // A physical keyboard with primary usage (1, 6) counts regardless of vendor.
    assert(piano_osk_is_external_keyboard(false, "USB", 1u, 6u));
    assert(piano_osk_is_external_keyboard(false, "Bluetooth Low Energy", 1u, 6u));
    assert(piano_osk_is_external_keyboard(false, "BluetoothLowEnergy", 1u, 6u));
    assert(piano_osk_is_external_keyboard(false, "Bluetooth", 1u, 6u));
    assert(piano_osk_is_external_keyboard(false, "Serial", 1u, 6u));
    assert(piano_osk_is_external_keyboard(false, "I2C", 1u, 6u));
    assert(piano_osk_is_external_keyboard(false, nullptr, 1u, 6u));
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

int main() {
    testRise();
    testLockedRestart();
    testDeferredCoverHide();
    testMenuAndLock();
    testNeverStopSwitchControl();
    testProcessState();
    testDeviceClassification();
    testLetters();
    testStartupAndCoverTransitions();
    testExternalKeyboardInteraction();
    testSwitchControl();
    std::puts("osk policy PASS");
    return 0;
}
