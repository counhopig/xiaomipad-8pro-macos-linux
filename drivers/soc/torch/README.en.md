<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->

The Xiaomi Pad 8 Pro uses different LED wiring and current ratings from this four-channel implementation. The `piano` kernel collection omits `Sm8750Torch` and the system ships without a torch control command. `HardwareDiag` checks service availability. A missing service says nothing about the condition of the LEDs.
