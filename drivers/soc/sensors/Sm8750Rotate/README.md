# Sm8750Rotate

The rotation agent reads the orientation from `Sm8750Sensors` and keyboard cover state from
`PianoKeyboard`. It passes the rotation reported by CoreGraphics to `PianoTouch`.
The touch driver accepts these updates only with `piano-touch-rotate=1`. This is off by
default. The keyboard cover can restrict display rotation independently.

The kernel uses `AutoStream` in `Sm8750Sensors` to manage the sensor streams. It reports
ambient light in lux. A lux reading alone does not establish automatic brightness control.

| File | What | Used by |
|---|---|---|
| `drivers/board/piano/touch/TouchRotation.h` | the touch coordinates under a display rotation (CGDisplayRotation's degrees), latched at touch-down | PianoTouch (`piano-touch-rotate=1`) |
| `AutoRotate.c/.h` | the rotation agent's policy over Sm8750Sensors' `ps_rotation_step`: the cover lock and detach hold, reading back, backoff, rotations by hand, touch | sm8750-rotated |
| `AutoStream.c/.h` | one sensor stream's on/off lifecycle: one request outstanding, no nested close, first events kept, re-arm, timeouts, the hub's error events (Ubuntu's v1.1.1 fix as a rule) | Sm8750Sensors' kext (S4) |
| `daemon/sm8750-rotated.m` | the launchd agent (login window and user sessions): Sm8750Sensors' edge and PianoKeyboard's cover in, WindowServer's own rotation out (MonitorPanel's setter by name, read back with the public `CGDisplayRotation`), PianoTouch told; inert without the boot argument `sm8750-rotate` | native macOS |
| `daemon/org.piano.sm8750-rotated.plist`, `daemon/install-sm8750-rotated.sh` | its global LaunchAgent job and the on-tablet install (root) | |
| `tests/` | Sanitized touch, rotation and stream checks, the agent compile and freestanding kernel checks | Host |

Run `python3 drivers/soc/sensors/Sm8750Rotate/tests/run-host-tests.py` from the repository root.
Use `--only c` for host assertions or `--only kernel` for the freestanding Clang checks.
The daemon syntax check needs Xcode. The signed daemon is built by `tools/build-support/rotate.py`.
The host tests include the board driver’s GPL-2.0-or-later touch header. The rotation agent
uses the `piano-touch-rotation` property directly. See `UPSTREAM` and `LICENSE` for provenance and licensing.
