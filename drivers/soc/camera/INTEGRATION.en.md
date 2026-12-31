<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
[中文](INTEGRATION.md)

# Xiaomi Pad 8 Pro camera driver and CoreMediaIO extension

Desktop builds on `piano` enable `sm8750-camera=5` by default in [`tools/build`](../../../tools/build). Probe is skipped only at effective level 0. The `piano-camera` alias can enable probing, and `sm8750-camera-plan` (alias `piano-camera-plan`) can raise the level or select survey on a parse error. `Sm8750Camera` (built from [Sm8750CameraPiano.cpp](piano/PianoCamera/Sm8750CameraPiano.cpp)) accepts both `sm8750-camera*` and `piano-camera*` prefixes:

- `sm8750-camera=1` surveys hardware with six optional switches on by default, subject to clock and mapping gates. The SPMI observer stores a read command without changing a PMIC register. The SMMU survey spans 0x1c00–0x1c1f.
- `sm8750-camera=2`: power each selected sensor (`sm8750-camera-sensor=1|2|3`), read its chip ID (rear S5KJN1 `0x0000→0x38e1`, front OV32D40 `0x300a→0x5632`), and power down in reverse order.
- `sm8750-camera=3` tests RAW10 capture on one sensor with a frame limit, a timeout and optional auto-exposure (AE). The driver powers down the sensor after the test.
- Level `4` is skipped (formerly reserved for the user-space ISP stage; passing `4` runs level `5`).
- Levels above 3 map to `sm8750-camera=5`. Live capture defaults to the Spectra TFE 980 hardware ISP pixel path (`piano-camera-pix=1`). It outputs 1080p NV12 and supports GT9764 autofocus (AF) on the rear camera and automatic white balance (AWB). Set `piano-camera-pix=0` to disable this path. The live `Sm8750CameraUserClient` checks entitlement and uses three 16 MiB ABI v2 slots (48 MiB total). `org.piano.camera.extension` supplies live capture.

> `1 → 2 → 3 → 5` is the staged test sequence. The driver allocates 4 KiB L3 SMMU page tables on demand. Neither simulated frames nor a working flash establish camera output. See [Hardware Support Status](../../../README.en.md#hardware-support-status).

Live capture reuses a verified MCLK PLL0 standby configuration and checks output readiness. RAW fallback requires an actual PIX start attempt. At shutdown the driver rechecks disabled rails before latching a failure, since `ldoi1` can still report `STATUS1=0x87` immediately after `EN_CTL=0x00`.

On BOE RC2 (`ea008a79`), the same `PianoCameraExtension` process completed eight rear Photo Booth sessions at 1080p 30 fps NV12 (`pix=1`). All seven warm starts reused PLL0. All eight stops reported `ldoi1 status 03 en 00` and `clean=1`, with no unsafe latch, kernel drops or SMMU faults. Two sessions each reported one user-space drop. The front camera delivered 153 frames at the same format with `clean=1` on v2.4.5. Interactive switching was not retested on RC2.

## Scope

`board-header.py` takes pin assignments from the `[camera]` table in [board.toml](../../../boards/piano/board.toml). Both buses use address `0x10`. The device tree describes the following parts. Confirming which sensors are fitted still requires reading their chip IDs.

| Position | Device tree model | SDA / SCL | MCLK GPIO | Reset | AVDD enable | Clock | Expected ID register / value |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Rear | S5KJN1 | 115 / 116 | 90 | 6 | 175 | 24 MHz | `0x0000` / `0x38e1` |
| Front | OV32D40 | 4 / 5 | 93 | 7 | 176 | 19.2 MHz | `0x300a` / `0x5632` |

The [device tree](https://github.com/yzddmr6/linux-sm8750/blob/e87020348141086978e542fcd9661fbf4359e82a/arch/arm64/boot/dts/qcom/sm8750-xiaomi-piano-camera.dtsi) assigns three LDOs to the rear sensor and two to the front, with three more for shared PHYs. Both fixed AVDD supplies have GPIO enables. The table lists expected clocks and chip IDs. The survey neither programs these clocks nor reads an ID.

Only the restricted host fixture asserts 36 loads. The device uses [CameraSurvey.h](piano/PianoCamera/CameraSurvey.h) and publishes `GpioOutputHigh` only after successful mapping and dictionary construction. It cannot prove pin ownership or voltage.

Level 1 starts no sensor capture, DMA or capture client. Desktop defaults to level 5.

## Host camera pipeline

`make -C drivers/soc/camera test-pipeline` runs the [pinned Xiaomi model](piano/ORIGIN.toml) alone. The full `test` target includes it. The build checks the [register data](piano/data/camera/README.md) against its manifest and generates a separate header for the two sensors and their four-lane D-PHY. The SmartSens simulator uses a different include path. Paths such as `docs/drivers/camera.md` in imported comments refer to the upstream tree only.

The host model simulates identification, streaming, autofocus, exposure, cancellation and cleanup. Hardware uses software I²C on GPIO4/5 for the front camera and CCI0 master 1 by default for the rear. QUP2 SE1 is a survey witness.

`make -C drivers/soc/camera test-identify` runs one simulated ID transaction per instance. The caller reserves both buses and the camera vote slot. The test uses the repository’s shared multimedia vote helper on simulated resources. A successful probe requires the expected ID and confirmation of cleanup. It checks the sensor supplies, pin settings and GCC enables after exit. The rear PLL can retain its standby configuration.

Separate DT clocks from simulation. Rear levels ≥3 default to 24 MHz. The model also tests 19.2 MHz. Rear CCI uses 19.2 MHz / 400 kHz in simulation versus 37.5 MHz / 1 MHz in Linux DT.

`make -C drivers/soc/camera test-preview` connects the simulated front and rear RAW10 and NV12 stream callbacks to a host-only preview session (`Sm8750CameraLive.h`), reusing the upstream three-slot ring, handover arbiter and ABI v2 metadata layout. The test uses synthetic frames in memory only and checks exact payload copy isolation, slot pressure, cancellation before, during and after copy, simultaneous stop and handover refusal, plus guard overrun and SMMU fault latching on the simulated stream. Live IPC, entitlement checks and capture delivery on hardware are served by `Sm8750CameraUserClient` and `org.piano.camera.extension` under `sm8750-camera=5`.

## Build and check

Use an existing build directory with [prepared inputs](../../../docs/BUILD.en.md). From the repository root, build the driver and run its host tests.

```sh
tools/build camera --inputs /path/to/inputs --output /path/to/build
make -C drivers/soc/camera test
```

Check `ioreg -r -c Sm8750Camera -l` for `sm8750-camera-survey=complete`, which indicates no mapping failure. Treat `sm8750-camera-loads` as a measurement and check PMIC failure logs separately.

See [NOTICE](../../../NOTICE) and the [component notes](NOTICE.md) for provenance and licenses.
