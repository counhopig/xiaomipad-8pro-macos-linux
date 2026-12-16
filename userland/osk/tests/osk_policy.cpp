// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for erhai-osk automatic Accessibility Keyboard policy and HID keyboard classification.
#include "../OskPolicy.h"
#include <cassert>
#include <cstdio>
#include <cstring>

static void testDeviceClassification() {
    // Non-keyboard HID devices and boundary usages are ignored.
    assert(!erhai_osk_is_external_keyboard(false, "USB", 1u, 2u));
    assert(!erhai_osk_is_external_keyboard(false, "USB", 0u, 0u));
    assert(!erhai_osk_is_external_keyboard(false, "USB", 0u, 6u));
    assert(!erhai_osk_is_external_keyboard(false, "USB", 1u, 0u));
    assert(!erhai_osk_is_external_keyboard(false, "USB", 1u, 7u)); // Keypad
    assert(!erhai_osk_is_external_keyboard(false, "USB", 2u, 6u));
    assert(!erhai_osk_is_external_keyboard(false, "USB", 6u, 1u));

    // PianoKeyboard reports its I2C cover and trackpad as Built-In. Attachment is observed separately.
    assert(!erhai_osk_is_external_keyboard(true, "I2C", 1u, 6u));
    assert(!erhai_osk_is_external_keyboard(true, "I2C", 1u, 2u));
    assert(!erhai_osk_is_external_keyboard(true, "USB", 1u, 6u));
    assert(!erhai_osk_is_external_keyboard(true, "SPI", 1u, 6u));
    assert(!erhai_osk_is_external_keyboard(true, "Bluetooth", 1u, 6u));
    assert(!erhai_osk_is_external_keyboard(false, "Virtual", 1u, 6u));

    // Composite devices can offer shortcuts without being physical keyboards.
    assert(!erhai_osk_is_external_keyboard(false, "Bluetooth Low Energy", 13u, 2u)); // Pen
    assert(!erhai_osk_is_external_keyboard(false, "Bluetooth Low Energy", 1u, 2u));  // Mouse
    assert(!erhai_osk_is_external_keyboard(false, "Bluetooth Low Energy", 1u, 1u));  // Pointer
    assert(!erhai_osk_is_external_keyboard(false, "Bluetooth", 1u, 5u));             // Gamepad
    assert(!erhai_osk_is_external_keyboard(false, "Bluetooth Low Energy", 12u, 1u)); // Consumer control
    assert(!erhai_osk_is_external_keyboard(false, "USB", 13u, 2u));                  // Digitizer

    // A physical keyboard with primary usage (1, 6) counts regardless of vendor.
    assert(erhai_osk_is_external_keyboard(false, "USB", 1u, 6u));
    assert(erhai_osk_is_external_keyboard(false, "Bluetooth Low Energy", 1u, 6u));
    assert(erhai_osk_is_external_keyboard(false, "BluetoothLowEnergy", 1u, 6u));
    assert(erhai_osk_is_external_keyboard(false, "Bluetooth", 1u, 6u));
    assert(erhai_osk_is_external_keyboard(false, "Serial", 1u, 6u));
    assert(erhai_osk_is_external_keyboard(false, "I2C", 1u, 6u));
    assert(erhai_osk_is_external_keyboard(false, nullptr, 1u, 6u));
}

static void testStartupAndCoverTransitions() {
    // Boot with cover attached and seeded OSK enabled -> hides OSK immediately.
    ErhaiOskPolicy p;
    erhai_osk_init(&p);
    ErhaiOskDecision d = erhai_osk_evaluate(&p, true, 0, true, false);
    assert(d.action == ERHAI_OSK_HIDE && d.hasKeyboard);
    assert(std::strcmp(d.reason, "startup-keyboard-present") == 0);

    // Duplicate attached notification does not override manual user toggle (user opened OSK manually).
    d = erhai_osk_evaluate(&p, true, 0, true, false);
    assert(d.action == ERHAI_OSK_NONE && std::strcmp(d.reason, "unchanged") == 0);

    // Cover detaches while OSK is currently off -> shows OSK.
    d = erhai_osk_evaluate(&p, false, 0, false, false);
    assert(d.action == ERHAI_OSK_SHOW && !d.hasKeyboard);
    assert(std::strcmp(d.reason, "keyboard-removed") == 0);

    // Duplicate detached notification while user manually closed OSK -> respects user choice.
    d = erhai_osk_evaluate(&p, false, 0, false, false);
    assert(d.action == ERHAI_OSK_NONE && std::strcmp(d.reason, "unchanged") == 0);

    // Cover re-attaches while OSK is on -> hides OSK.
    d = erhai_osk_evaluate(&p, true, 0, true, false);
    assert(d.action == ERHAI_OSK_HIDE && d.hasKeyboard);
    assert(std::strcmp(d.reason, "keyboard-present") == 0);

    // Boot with no cover and OSK off -> shows OSK on startup.
    erhai_osk_init(&p);
    d = erhai_osk_evaluate(&p, false, 0, false, false);
    assert(d.action == ERHAI_OSK_SHOW && !d.hasKeyboard);
    assert(std::strcmp(d.reason, "startup-no-keyboard") == 0);

    // Boot with no cover and OSK already on -> leaves it alone.
    erhai_osk_init(&p);
    d = erhai_osk_evaluate(&p, false, 0, true, false);
    assert(d.action == ERHAI_OSK_NONE && !d.hasKeyboard);
    assert(std::strcmp(d.reason, "startup-already-shown") == 0);
}

static void testExternalKeyboardInteraction() {
    ErhaiOskPolicy p;
    erhai_osk_init(&p);

    // Start detached with no external keyboard -> OSK shown.
    ErhaiOskDecision d = erhai_osk_evaluate(&p, false, 0, false, false);
    assert(d.action == ERHAI_OSK_SHOW);

    // Plug in USB keyboard -> hides OSK.
    d = erhai_osk_evaluate(&p, false, 1, true, false);
    assert(d.action == ERHAI_OSK_HIDE && d.hasKeyboard);

    // Attach cover while USB keyboard is still plugged -> still has keyboard, no-op.
    d = erhai_osk_evaluate(&p, true, 1, false, false);
    assert(d.action == ERHAI_OSK_NONE && d.hasKeyboard);

    // Detach cover while USB keyboard remains plugged -> stays hidden!
    d = erhai_osk_evaluate(&p, false, 1, false, false);
    assert(d.action == ERHAI_OSK_NONE && d.hasKeyboard);

    // Unplug USB keyboard with cover detached -> shows OSK.
    d = erhai_osk_evaluate(&p, false, 0, false, false);
    assert(d.action == ERHAI_OSK_SHOW && !d.hasKeyboard);
}

static void testSwitchControl() {
    // Switch Control must never be clobbered on startup, attach, or detach.
    ErhaiOskPolicy p;
    erhai_osk_init(&p);
    ErhaiOskDecision d = erhai_osk_evaluate(&p, false, 0, false, true);
    assert(d.action == ERHAI_OSK_NONE && std::strcmp(d.reason, "switch-control-active") == 0);
    d = erhai_osk_evaluate(&p, true, 0, true, true);
    assert(d.action == ERHAI_OSK_NONE && std::strcmp(d.reason, "switch-control-active") == 0);

    // Once Switch Control is turned off, subsequent keyboard transitions resume normal OSK handling.
    d = erhai_osk_evaluate(&p, false, 0, false, false);
    assert(d.action == ERHAI_OSK_SHOW && std::strcmp(d.reason, "keyboard-removed") == 0);
}

int main() {
    testDeviceClassification();
    testStartupAndCoverTransitions();
    testExternalKeyboardInteraction();
    testSwitchControl();
    std::puts("osk policy PASS");
    return 0;
}
