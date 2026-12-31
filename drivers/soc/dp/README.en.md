<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->

On Xiaomi Pad 8 Pro, the USB host thread receives port 0 notifications from PianoPower and owns the DIO4485 AUX switch and combo PHY. C/E use four DP lanes, D/F use two alongside USB 3. Both retain USB 2. The WCD9390 model is for tests only.

Sm8750Dp starts a single SST stream on HPD with a display client and a DPU hold. It trains up to HBR3, offers supported DSC timings after uncompressed modes and drops the link on sleep. Audio needs a separate client. Set `sm8750-dp=0` to disable the display path. Check `sm8750-dp`, `sm8750-dp-aux-errors` and `sm8750-dp-sound` on the service. Host models cover 4K120 and 5K60 with DSC. Cable, sink and tablet behavior still need device validation.

See [external display recovery](../../../README.en.md#hardware-support-status).
