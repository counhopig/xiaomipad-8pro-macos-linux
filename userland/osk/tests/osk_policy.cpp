// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for piano-osk automatic Accessibility Keyboard policy and HID keyboard classification.
#include "../OskPolicy.h"
#include <cassert>
#include <cstdio>
#include <cstring>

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

static void testStartupAndCoverTransitions() {
    // Boot with cover attached and seeded OSK enabled -> hides OSK immediately.
    PianoOskPolicy p;
    piano_osk_init(&p);
    PianoOskDecision d = piano_osk_evaluate(&p, true, 0, true, false);
    assert(d.action == PIANO_OSK_HIDE && d.hasKeyboard);
    assert(std::strcmp(d.reason, "startup-keyboard-present") == 0);

    // Duplicate attached notification does not override manual user toggle (user opened OSK manually).
    d = piano_osk_evaluate(&p, true, 0, true, false);
    assert(d.action == PIANO_OSK_NONE && std::strcmp(d.reason, "unchanged") == 0);

    // Cover detaches while OSK is currently off -> shows OSK.
    d = piano_osk_evaluate(&p, false, 0, false, false);
    assert(d.action == PIANO_OSK_SHOW && !d.hasKeyboard);
    assert(std::strcmp(d.reason, "keyboard-removed") == 0);

    // Closed by the user with no physical keyboard -> shown again (the only way to type, also at the login window).
    d = piano_osk_evaluate(&p, false, 0, false, false);
    assert(d.action == PIANO_OSK_SHOW && !d.hasKeyboard);
    assert(std::strcmp(d.reason, "closed-without-keyboard") == 0);

    // The OSK reported on again after that -> nothing to do.
    d = piano_osk_evaluate(&p, false, 0, true, false);
    assert(d.action == PIANO_OSK_NONE && std::strcmp(d.reason, "unchanged") == 0);

    // Cover re-attaches while OSK is on -> hides OSK.
    d = piano_osk_evaluate(&p, true, 0, true, false);
    assert(d.action == PIANO_OSK_HIDE && d.hasKeyboard);
    assert(std::strcmp(d.reason, "keyboard-present") == 0);

    // Boot with no cover and OSK off -> shows OSK on startup.
    piano_osk_init(&p);
    d = piano_osk_evaluate(&p, false, 0, false, false);
    assert(d.action == PIANO_OSK_SHOW && !d.hasKeyboard);
    assert(std::strcmp(d.reason, "startup-no-keyboard") == 0);

    // Boot with no cover and OSK already on -> leaves it alone.
    piano_osk_init(&p);
    d = piano_osk_evaluate(&p, false, 0, true, false);
    assert(d.action == PIANO_OSK_NONE && !d.hasKeyboard);
    assert(std::strcmp(d.reason, "startup-already-shown") == 0);
}

static void testExternalKeyboardInteraction() {
    PianoOskPolicy p;
    piano_osk_init(&p);

    // Start detached with no external keyboard -> OSK shown.
    PianoOskDecision d = piano_osk_evaluate(&p, false, 0, false, false);
    assert(d.action == PIANO_OSK_SHOW);

    // Plug in USB keyboard -> hides OSK.
    d = piano_osk_evaluate(&p, false, 1, true, false);
    assert(d.action == PIANO_OSK_HIDE && d.hasKeyboard);

    // Attach cover while USB keyboard is still plugged -> still has keyboard, no-op.
    d = piano_osk_evaluate(&p, true, 1, false, false);
    assert(d.action == PIANO_OSK_NONE && d.hasKeyboard);

    // Detach cover while USB keyboard remains plugged -> stays hidden!
    d = piano_osk_evaluate(&p, false, 1, false, false);
    assert(d.action == PIANO_OSK_NONE && d.hasKeyboard);

    // With a keyboard, closing the OSK and opening it by hand are both left alone.
    d = piano_osk_evaluate(&p, false, 1, true, false);
    assert(d.action == PIANO_OSK_NONE && d.hasKeyboard);
    d = piano_osk_evaluate(&p, false, 1, false, false);
    assert(d.action == PIANO_OSK_NONE && d.hasKeyboard);

    // Unplug USB keyboard with cover detached -> shows OSK.
    d = piano_osk_evaluate(&p, false, 0, false, false);
    assert(d.action == PIANO_OSK_SHOW && !d.hasKeyboard);
}

static void testSwitchControl() {
    // Switch Control must never be clobbered on startup, attach, or detach.
    PianoOskPolicy p;
    piano_osk_init(&p);
    PianoOskDecision d = piano_osk_evaluate(&p, false, 0, false, true);
    assert(d.action == PIANO_OSK_NONE && std::strcmp(d.reason, "switch-control-active") == 0);
    d = piano_osk_evaluate(&p, true, 0, true, true);
    assert(d.action == PIANO_OSK_NONE && std::strcmp(d.reason, "switch-control-active") == 0);

    // Once Switch Control is turned off, subsequent keyboard transitions resume normal OSK handling.
    d = piano_osk_evaluate(&p, false, 0, false, false);
    assert(d.action == PIANO_OSK_SHOW && std::strcmp(d.reason, "keyboard-removed") == 0);
}

int main() {
    testDeviceClassification();
    testStartupAndCoverTransitions();
    testExternalKeyboardInteraction();
    testSwitchControl();
    std::puts("osk policy PASS");
    return 0;
}
