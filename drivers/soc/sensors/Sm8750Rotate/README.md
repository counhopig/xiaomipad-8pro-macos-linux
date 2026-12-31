# Sm8750Rotate

`sm8750-rotate=1` observes, level 2 rotates the display and level 3 also requests touch rotation. Desktop seeds `sm8750-sensors=4 sm8750-rotate=3 piano-touch-flip=2 piano-touch-rotate=1`. Without a touch-rotation argument the receiver defaults to 0. Keep BOE Y correction separate from rotating coordinates. Check rotation lock, cover attachment and lid state before diagnosing inactivity.

The kernel uses `AutoStream` in `Sm8750Sensors` to manage the sensor streams. It reports
ambient light in lux when the display is on, the lid is open and an ALS client is active. A lux reading alone cannot establish automatic brightness. On the BOE OS4 desktop the owner verified actual brightness changes, four-way gravity rotation and the pause with the cover attached. Check touch alignment separately. See the [owner pack](../Sm8750Sensors/README.md).

| File | What | Used by |
|---|---|---|
| `drivers/board/piano/touch/TouchRotation.h` | the touch coordinates under a display rotation (CGDisplayRotation's degrees), latched at touch-down | PianoTouch (`piano-touch-rotate=1`) |
| `AutoRotate.c/.h` | the rotation agent's policy over Sm8750Sensors' `ps_rotation_step`: the cover lock and detach hold, reading back, backoff, rotations by hand, touch | sm8750-rotated |
| `AutoStream.c/.h` | one sensor stream's on/off lifecycle: one request outstanding, no nested close, first events kept, re-arm, timeouts, the hub's error events (Ubuntu's v1.1.1 fix as a rule) | Sm8750Sensors' kext (S4) |
| `daemon/sm8750-rotated.m` | Login-window and session agent. Requests depend on level and receiver settings. | sm8750-rotated |
| `daemon/org.piano.sm8750-rotated.plist`, `daemon/install-sm8750-rotated.sh` | its global LaunchAgent job and the on-tablet install (root) | |
| `tests/` | Sanitized touch, rotation and stream checks, the agent compile and freestanding kernel checks | Host |

Run `python3 drivers/soc/sensors/Sm8750Rotate/tests/run-host-tests.py` from the repository root.
Use `--only c` for host assertions or `--only kernel` for the freestanding Clang checks.
The daemon syntax check needs Xcode. The signed daemon is built by `tools/build-support/rotate.py`.
The host tests include the board driver’s GPL-2.0-or-later touch header. The rotation agent
uses the `piano-touch-rotation` property directly. See `UPSTREAM` and `LICENSE` for provenance and licensing.

For sensor pack recovery, see [Sm8750Sensors](../Sm8750Sensors/README.md).
