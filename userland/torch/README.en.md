<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
[中文](README.md) · [Driver notes](../../drivers/soc/torch/README.en.md)

# Xiaomi Pad 8 Pro rear light utility

Run `piano-torch status` in Terminal on the tablet to read the driver report. Running `piano-torch` alone also reads the report. The service is absent on a default boot. Level 1 only allows inspection.

Manual control requires level 2 and administrator privileges. `sudo piano-torch on 10 1` requests 10 mA total for one second. `sudo piano-torch off` requests immediate switch-off. Both arguments are required for `on`. Use 10 to 100 mA in increments of 10 and a duration of 1 to 300 seconds.

A successful change request has entered the queue. Read the status again and check visually that the light comes on and goes out on time. The tablet has only passed a read-only controller check so far.
