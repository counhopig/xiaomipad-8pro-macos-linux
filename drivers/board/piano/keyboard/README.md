<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1 -->
# PianoKeyboard and PianoKeyboardMT

[PianoKeyboard.cpp](PianoKeyboard.cpp) drives the official WN8030 cover.
[Wn8030Piano.h](Wn8030Piano.h) decodes the report ID before consuming a
mouse (0x02), keyboard (0x05), consumer (0x06) or touchpad (0x19) report.
Each 27-byte pad report has three contact slots. Bit 0 is tip, bit 1 is
in-range and bit 2 is confidence. Preserve lifts and cancel taps on palm
rejection. PianoKeyboardMT publishes the multitouch HID interface for
gestures. A scan can span multiple reports, allowing the driver to track
up to five contacts. Hardware gesture tests covered up to three fingers.

After a touch report, [CoverPower.h](CoverPower.h) suppresses mouse fallback for the rest of that physical connection (#195). Only physical detachment clears `touchSeen_`, allowing a replacement cover that sends only 0x02 to use fallback. See the [reconnect](tests/keyboard_cover_churn_stress_host.cpp) and [gesture](tests/cover_hid_gestures_model_host.cpp) host tests.

The public driver loads `MCU_Upgrade.bin` from `EFI/DARWIN/firmware/current/`
using the original pin or the length and SHA-256 in `COMPLETE`. On the
keyless OS4 desktop, `PianoKeyboard` reached stage 6 and `PianoKeyboardMT`
bound to `AppleMultitouchTrackpadHIDEventDriver`.

## Tap to click

With `piano-keyboard-tap=1` (default), the plain pointer synthesizes
left, right and middle clicks for one, two and three fingers. After the
host negotiates multitouch, macOS handles gestures with two or more
fingers. The driver holds a single-finger tap for 80 ms after lift so
a new multitouch claim can cancel it (#295). Emitting pointer motion
cancels the pending tap to avoid clicking at a new location or during
a staggered two-finger landing. A primary report with a physical press
or at least two contact records cancels it even before a split scan
completes. Physical presses follow normal scan processing without the
tap delay. A second completed tap commits the first if still pending.
With `piano-keyboard-mt=0` or before negotiation,
plain taps and wheel scrolling work without this delay.

Use `piano-keyboard-tap=0` to disable driver-generated taps independently
of the macOS Clicking setting. Physical clicks still work.

## Lid and wake

[CoverPower.h](CoverPower.h) gates input on the Hall state. Closing or
detaching releases held inputs once. Blanking and system sleep suspend
cover activity. A permitted GPIO95 wake can start the controller early.
If the display stays dark the cover blanks again. Resume alone does not
force the display on. [System wake permission](../../../common/policy/Sm8750Policy/README.md) is separate from display wake.

## Authentication lifecycle

Early device captures showed keyboard and touchpad input stopping together
after roughly 420 s with repeated authentication challenges unanswered.
[CoverAuth.h](CoverAuth.h) adds a serving-thread session state machine.
In `PianoKeyboard.cpp`, `coverAuthFromDeviceTree()` returns `1` when
`/chosen` or `/chosen/piano-cover-auth` is absent (and no file in the
repository sets `/chosen/piano-cover-auth` to `0`), so `piano-keyboard-auth`
defaults enabled unless overridden by `piano-keyboard-auth=0` or the
`/chosen/piano-cover-auth` device-tree property:

- Attributes every async request by `(instance, connectionGen, requestId, stage)`, advancing `connectionGen` only on validated physical detach-to-attach transitions.
- Invalidates local state and a bounded 4-slot wait-free mailbox before notifying backend cancel.
- Resamples the clock immediately before wire delivery against `CoverAuth::kTimeoutMs` (`5000` ms, matching Linux `hid-nanosic-wn8030.c:1075`) and accepts only `status == 0` with a non-zero 16-byte token.
- Preserves the #298 tap deferral and deadline handling unchanged. No live provider backend is bundled; verification currently covers synthetic host tests (`cover_auth_host`).

## Backlight

- `piano-keyboard-backlight` selects command 0x23 brightness from 0 to
  100, default 50. Values above 100 suppress the command.
- `piano-keyboard-backlight-idle` sets 0–3600 seconds, default 30.
  Zero disables the idle timeout. The input polling interval uses milliseconds.
- While attached and running, idle expiry turns the light off. Key or
  touch activity restores the selected level. The controller records
  confirmed writes, replays settings on power-up and retries a failed
  write once on the next event. Refreshing elapsed time after draining
  input prevents an early shutoff.

See [architecture](../../../../docs/ARCHITECTURE.en.md) and the host
fixtures in `tests/keyboard_host.cpp`.
