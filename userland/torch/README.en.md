<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
[中文](README.md) · [Driver notes](../../drivers/soc/torch/README.en.md)

# Xiaomi Pad 8 Pro rear light utility

Run `piano-torch status` in Terminal on the tablet to read the driver report. Running `piano-torch` alone also reads the report. Desktop builds on `piano` enable `sm8750-torch=2` by default; when the boot argument is omitted the service is absent, and level 1 only allows inspection.

Manual control requires level 2 and either root or the active GUI console user (no `sudo` required):

- `piano-torch on <MA> <SECONDS>`: continuous torch, `10..100` mA total (step `10`), `1..300` s (e.g., `piano-torch on 10 1`).
- `piano-torch flash <MA> <MS>`: hardware-timed flash pulse, `25..400` mA total (step `25`), `10..300` ms (step `10`), with a mandatory 1 s cooldown.
- `piano-torch off`: request immediate switch-off.

A successful return means the request was queued. Read `piano-torch status` again to inspect the controller state. `on`, `off`, and `flash` (including the 400 mA hardware-timed pulse) are verified on the BOE tablet; see [Hardware Support Status](../../README.en.md#hardware-support-status).
