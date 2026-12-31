<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# PianoTouchKeyboard

Copyright (c) 2026 yzddMr6 and contributors. All rights reserved.
See [BSD-2-Clause-Patent](../../LICENSES/BSD-2-Clause-Patent.txt).

Source: [yzddmr6/onepluspad-2pro-macos, userland/osk](https://github.com/yzddmr6/onepluspad-2pro-macos/tree/ca2a842a7e95b34d5a38b721ca2fb94912dadadf/userland/osk).
The v1.1.0 release (7e6ee045c7da64aacc8f24fb7ec8e6a7ea2e34e0)
includes the desktop keyboard (2d9a5e20), double taps (292fbecc), lock
screen support (fe3b8042a2) and split layout (ca2a842a7e). We use that
last revision to omit the later board-specific screenshot chord.

TouchKeyboard.m, TouchKeys.h, tests/touch_keys.cpp, the touch keyboard
LaunchAgent, build.py, rise policy and tests, and the daemon's UID matching
and five-second notification protocol derive from that revision.
Piano adaptations retain PianoKeyboard attachment, PianoStatus as the
sole menu, explicit desktop visibility, opt-in auto-show and lock ownership.

The relative pointer, direct touch routing, session checks and device
teardown in TouchPad.h, PadDevice.h, OskSession.h, tests/osk_session.h
and TouchKeyboard.m adapt
[yzddmr6/onepluspad-2pro-macos PR #1134](https://github.com/yzddmr6/onepluspad-2pro-macos/pull/1134)
at [6e1536cb20](https://github.com/yzddmr6/onepluspad-2pro-macos/commit/6e1536cb206a504f4af836e8317c5274244ce32d)
under BSD-2-Clause-Patent.

## Local changes

Piano adds tap-to-click, a fourth report byte
for two-finger vertical scrolling and a local key left of Globe. Hold L
and move another finger to drag, or press R for secondary click. The
keyboard button restores the preferred docked, floating or split layout when the context allows. Pointer mode docks the keyboard, split requires landscape, and floating requires an eligible desktop. Drag the bottom grip to move the floating keyboard. Its relative position persists across rotation within the visible area. The pointer
requires an unlocked console session with an explicit false lock flag.
