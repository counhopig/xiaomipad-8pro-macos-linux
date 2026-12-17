<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->

On Xiaomi Pad 8 Pro, `Sm8750Dp` receives USB-C notifications from `ErhaiPower`. The PianoDp decoder identifies the pin assignment, orientation and hot-plug signal for port 0. There is no replay of earlier notifications. `LastPortEvent` describes the last valid event. It cannot confirm external scanout.

The service leaves the DIO4485 switch, PHY and display controller untouched. The WCD9390 model in this directory is used only for host tests.
