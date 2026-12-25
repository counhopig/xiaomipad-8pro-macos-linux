<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
[中文](INTEGRATION.md)

# Xiaomi Pad 8 Pro camera driver and CoreMediaIO extension

Desktop builds on `piano` enable `sm8750-camera=5` by default in [`tools/build`](../../../tools/build) (if `sm8750-camera` is omitted, the driver skips probe). `Sm8750Camera` (built from [Sm8750CameraPiano.cpp](piano/PianoCamera/Sm8750CameraPiano.cpp)) accepts both `sm8750-camera*` and `piano-camera*` prefixes:

- `sm8750-camera=1`: read-only hardware survey (GCC, CAMCC, MCLKCC, CCI0, QUP2 SE1, 10 TLMM pins, 8 PMIC LDOs via SPMI observer, SMMU stream `0x1c00`); zero hardware writes.
- `sm8750-camera=2`: power each selected sensor (`sm8750-camera-sensor=1|2|3`), read its chip ID (rear S5KJN1 `0x0000→0x38e1`, front OV32D40 `0x300a→0x5632`), and power down in reverse order.
- `sm8750-camera=3`: bounded capture test (RAW10 or the default `piano-camera-pix=1` Spectra TFE 980 hardware ISP 1080p NV12; set `piano-camera-pix=0` to disable; GT9764 autofocus, AE/AWB) followed by full power-down.
- Level `4` is skipped (formerly reserved for the user-space ISP stage; passing `4` runs level `5`).
- `sm8750-camera=5`: live `Sm8750CameraUserClient` (ABI v2 3-slot 16 MiB ring, 1080p30 NV12 hardware ISP, GT9764 CAF), paired with `userland/camera-extension` (`org.piano.camera.extension` LaunchDaemon) to expose front and rear cameras to AVFoundation / CoreMediaIO apps.

> Progressive `1 → 2 → 3 → 5` verification and on-demand 4 KiB L3 SMMU page tables are complete on the BOE tablet; see [Hardware Support Status](../../../README.en.md#hardware-support-status).

## Scope

`board-header.py` takes pin assignments from the `[camera]` table in [board.toml](../../../boards/piano/board.toml). Both buses use address `0x10`. The device tree describes the following parts. Confirming which sensors are fitted still requires reading their chip IDs.

| Position | Device tree model | SDA / SCL | MCLK GPIO | Reset | AVDD enable | Clock | Expected ID register / value |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Rear | S5KJN1 | 115 / 116 | 90 | 6 | 175 | 24 MHz | `0x0000` / `0x38e1` |
| Front | OV32D40 | 4 / 5 | 93 | 7 | 176 | 19.2 MHz | `0x300a` / `0x5632` |

The [device tree](https://github.com/yzddmr6/linux-sm8750/blob/e87020348141086978e542fcd9661fbf4359e82a/arch/arm64/boot/dts/qcom/sm8750-xiaomi-piano-camera.dtsi) assigns three LDOs to the rear sensor and two to the front, with three more for shared PHYs. Both fixed AVDD supplies have GPIO enables. The table lists expected clocks and chip IDs. The survey neither programs these clocks nor reads an ID.

The KC uses the [PianoCamera survey](piano/PianoCamera/CameraSurvey.h) with all optional register windows closed. After a complete read, the optional `GpioOutputHigh` dictionary reports `rear-reset`, `rear-avdd-en`, `front-reset` and `front-avdd-en` separately. Each flag means GPIO mode with output enabled and latched high. Both resets are active-low. These settings alone cannot establish ownership, actual voltage or camera activity. No dictionary is published on a failed read.

In read-only survey mode (`sm8750-camera=1`), the service reads 16 GCC clock registers and the configuration and I/O words for each of the 10 TLMM pins; it leaves power, clocks and resets untouched, sends no sensor traffic, sets up no DMA and exposes no capture client. The default desktop `sm8750-camera=5` enables the live streaming path.

## Host camera pipeline

`make -C drivers/soc/camera test-pipeline` runs the [pinned Xiaomi model](piano/ORIGIN.toml) alone. The full `test` target includes it. The build checks the [register data](piano/data/camera/README.md) against its manifest and generates a separate header for the two sensors and their four-lane D-PHY. The SmartSens simulator uses a different include path.

The test powers virtual S5KJN1 and OV32D40 sensors, reads their IDs and exercises frame transfer, autofocus, exposure, cancellation and release with simulated I/O. It covers 24 MHz on the rear in addition to the reference model’s default of 19.2 MHz. Its front bus uses software I²C on pins 4 and 5. Real-hardware behavior (QUP2 SE1, shared rail votes, clock restoration and DMA isolation) runs in the kernel collection under `sm8750-camera=5`; host unit tests do not substitute for device verification.

`make -C drivers/soc/camera test-identify` runs one simulated ID transaction per instance. The caller reserves both buses and the camera vote slot. The test uses the repository’s shared multimedia vote helper on simulated resources. A successful probe requires the expected ID and confirmation of cleanup. It checks the sensor supplies, pin settings and GCC enables after exit. The rear PLL can retain its standby configuration.

The S5KJN1 uses MCLK1 at 24 MHz and one ID read. The OV32D40 uses MCLK4 at 19.2 MHz and up to five reads. The rear CCI model uses a 19.2 MHz source and a 400 kHz bus. The Linux board describes 37.5 MHz and 1 MHz. The front model uses software I²C in place of QUP2 SE1 at 1 MHz. Actual bus ownership, the privacy LED, sleep and capture permissions remain unverified. No new service or boot option is available.

`make -C drivers/soc/camera test-preview` connects the simulated front and rear RAW10 and NV12 stream callbacks to a host-only preview session (`Sm8750CameraLive.h`), reusing the upstream three-slot ring, handover arbiter and ABI v2 metadata layout. The test uses synthetic frames in memory only and checks exact payload copy isolation, slot pressure, cancellation before, during and after copy, simultaneous stop and handover refusal, plus guard overrun and SMMU fault latching on the simulated stream. Live IPC, entitlement checks and capture delivery on hardware are served by `Sm8750CameraUserClient` and `org.piano.camera.extension` under `sm8750-camera=5`.

## Build and check

Use an existing build directory with [prepared inputs](../../../docs/BUILD.en.md). From the repository root, build the driver and run its host tests.

```sh
tools/build camera --inputs /path/to/inputs --output /path/to/build
make -C drivers/soc/camera test
```

After boot, look for `Sm8750Camera:` in the kernel log or run `ioreg -r -c Sm8750Camera -l`. In read-only survey mode (`sm8750-camera=1`), `sm8750-camera-survey=complete` with `sm8750-camera-loads=36` confirms that the register reads finished (mapping errors report `failed`); survey mode provides no video source. In the default desktop `sm8750-camera=5` mode, `Sm8750CameraUserClient` and `org.piano.camera.extension` serve front and rear AVFoundation / CoreMediaIO streams.

See [NOTICE](../../../NOTICE) and the [component notes](NOTICE.md) for provenance and licenses.
