<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
<div align="center">

# Native macOS 27.3 on Xiaomi Pad 8 Pro (`piano`)

**Build native macOS for Xiaomi Pad 8 Pro (SM8750 / `piano`) with x86_64 Linux and Docker**

![board](https://img.shields.io/badge/board-Xiaomi%20Pad%208%20Pro%20%28piano%29-blue)
![status](https://img.shields.io/badge/macOS%2027.3-Desktop%20Verified-brightgreen)
![build](https://img.shields.io/badge/build-Pure%20Linux%20%2B%20Docker-informational)
[![license](https://img.shields.io/badge/license-BSD--2--Clause--Patent-blue)](LICENSES/)

[How to Start](docs/HOW-TO-START.en.md) · [Hardware Status](#hardware-support-status) · [Default Account & Tools](#default-account--built-in-tools) · [Upstream Credits](#upstream-projects--credits) · [License](#license--disclaimer) · [中文](README.md)

</div>

---

## Overview

Build XNU, link the 34 native modules in the [board manifest](boards/piano/kc-modules.txt) and assemble the macOS 27.3 system volume and Android dual-boot components for **Xiaomi Pad 8 Pro** on **x86_64 Linux + Docker**.

The tested BOE tablet with 16 GB of RAM and 512 GB of UFS storage cold-booted into **macOS 27.3**. Touch orientation, the 3200×2136 display, Wi-Fi, Bluetooth and speaker playback worked on this unit.

> **Installation limit**　`tools/install install` only previews the layout over USB. Xiaomi ABL disconnected while transferring the roughly 21 GiB system disk. The RAM streaming tool used on the test tablet is separate from this installer. See [installation and recovery](docs/INSTALL.en.md) for existing systems.

> **Build inputs and backups**　The repository includes source, configuration and the GPL module `socinfo.ko`. See [NOTICE](NOTICE) for provenance. Supply Apple files and proprietary Xiaomi firmware locally. Keep build outputs private. Save the stock GPT and matching `boot_a`, `init_boot_a` and `vendor_boot_a` images.

---

> **Dual boot** requires a working Android installation on slot A. UniXNU requests Android on the active slot. After an OTA, a working slot B does not establish that slot A still matches the shared system data. See [Tablet prerequisites](docs/HOW-TO-START.en.md#23-tablet-prerequisites).

## Upstream Projects & Credits

This port stands directly on top of two foundational open-source projects:

1. **[`yzddmr6/onepluspad-2pro-macos`](https://github.com/yzddmr6/onepluspad-2pro-macos)** (based on `v0.11.0`)
   - Pure Linux + Docker XNU toolchain, fileset KernelCollection linker, ADT builder, system volume/signing/trustcache pipeline, installer framework, and shared SM8750 SoC driver architecture.
2. **[`lenzhang/UniXNU-xiaomipad8pro`](https://github.com/lenzhang/UniXNU-xiaomipad8pro)** (referencing `v0.2.2`)
   - Xiaomi Pad 8 Pro (`piano`) hardware bring-up facts, DTS/ADT, kernel patches, and reference board drivers (NT36532E touch, Nanosic WN8030 keyboard cover, dual KTZ8866 backlight, quad FS19xx amplifiers, SC8541 / BQ27Z561 / SC96231, BOE/CSOT panel sequences, etc.).

Additional references come from [`yzddmr6/linux-sm8750`](https://github.com/yzddmr6/linux-sm8750), UniXNU, Droid-VM, Mesa (Turnip), and SunUEFI. Full provenance is recorded in [NOTICE](NOTICE).

---

## Hardware Support Status

Verified device: Xiaomi Pad 8 Pro (`piano`, 16 GB RAM / 512 GB UFS, BOE panel `gpio100=1`).

✅ Verified on the BOE tablet above　🟡 Further device testing needed　⚪ Pending integration

| Status | Subsystem | Hardware & Implementation Notes |
| :---: | --- | --- |
| ✅ | Persistent macOS boot & dual-boot switch | Persistent cold boot with HyperOS 4.0.6.0 boot components (`v4 boot_a`, UniXNU, and `BOOT.BIN`), one-click `PianoStatus.app` restarts into Android 4.0.6.0 (slot A) and Fastboot, and automatic return to macOS on reboot are verified on the BOE tablet. |
| ✅ | Display | BOE at 3200×2136 @ 120 Hz (`119.95 Hz` measured on DPU). In a [single-layer RAM test](docs/HOW-TO-START.en.md#pointer-and-display-tests), the extra pointer disappeared and the display controller averaged 119.91 new frames/s during continuous light animation (Safari caps web pages at 60 fps by default; see [FAQ](docs/FAQ.en.md#why-do-browser-tests-report-60-hz)). CSOT initialization and timing have only been tested in a host simulation. |
| ✅ | Hardware video codec (Iris VPU 3.5) | `Sm8750Video` (`sm8750-video=6 sm8750-video-vt=1` with `vpu35_4v.mbn`) verified on hardware: PAS 9 auth, 10/10 collapse/resume cycles, and zero-copy VideoToolbox 1080p H.264/HEVC hardware encode & decode (138–253 fps, 0 SMMU faults). |
| ✅ | Touchscreen (NT36532E) | `drivers/board/piano/touch`: SPI2 16 MHz + GPIO100 dual-panel detection, BOE firmware `v0x13` + HW-CRC pass; `piano-touch-flip=2` built in for BOE Y-axis orientation |
| ✅ | Wi-Fi & Bluetooth (WCN7860) | `Sm8750Wifi` (PCIe0 + 8 rails + OS4.0.6.0 firmware) and `Sm8750Bluetooth` (UART14 + `PM8550VE_F` GPIO3 `BT_EN` + `gngbtfw20`/`gngbtnv20.b2e`) |
| ✅ | Speakers & microphone | Four FourSemi FS19xx amps (local `fs19xx.fsm`) and the VA DMIC microphone work on hardware. Per-channel localization still awaits verification. |
| 🟡 | Keyboard cover and trackpad (WN8030) | [Tests on the official cover](docs/HOW-TO-START.en.md#official-keyboard-cover-gestures) confirmed pointing, tapping, pinch zoom, two-finger scrolling to the bottom edge and back without pointer drift, three-finger gestures, and lid-close sleep / lid-open wake. Four-finger gestures and hot-plug still need device tests. |
| ✅ | UFS and USB device mode | Internal storage is detected and boots macOS. The host enumerated the USB serial and CDC-NCM interfaces. |
| ✅ | Power, fast charging, smart bypass & thermal | Full-protocol charging (`piano-power-policy=1 piano-power-cp=1`) and hardware smart power-path bypass (OS4 `0x2003`) are enabled by default and verified on hardware: 6.85 W on 5 V PC USB, 9.14 W on DCP, 14.30 W on 9 V Fixed PD, 21.07 W on 9 V PPS Buck, and ~27–30 W via SC8541 2:1 charge pump + parallel Buck on a 45 W 3 A PPS charger (9.28 V × 3.0 A, dual-pack net current +3,598 mA) with fast negotiation/ramping, JEITA 15–45 °C thermal bypass, verified 9 V PD & 5 V power-path bypass (charge cap off by default, auto-bypass at 100%, user-selectable `100% / 80% / 85% / Bypass` in `PianoStatus.app`), hot-unplug recovery and mandatory `0x2003=1` sleep/shutdown handover. HyperOS 4 MiPPS 67 W authentication is built in (private keys stay outside git). `PianoStatus.app` and `HardwareDiag.app` report combined input power, protocol badges, bypass state, pump die temperature and dual-pack telemetry. |
| 🟡 | Sensors and USB host | Live readings depend on the sensor pack. An empty USB list is expected with no peripherals attached. |
| ⚪ | Internal cameras and flash | In one RAM boot, all 36 [camera](drivers/soc/camera/INTEGRATION.en.md) clock and pin reads and 33 [flash](drivers/soc/torch/README.en.md) controller reads succeeded. These checks are off by default. The test did not access the image sensors, write to the PMIC or turn on the light. The internal cameras have no video source yet. |
| ⚪ | Hexagon NPU | No verified inference path on macOS. The CDSP reservation overlaps the current sensor and audio allocations. |

---

## Default Account & Built-in Tools

Default desktop builds include:

| Item | Default | Notes |
|---|---|---|
| Default admin user | **`admin`** | Administrator with auto-login enabled |
| Default password | **`admin`** | Change in System Settings → Users & Groups after first boot |
| Default hostname | `Xiaomi Pad 8 Pro (XXXX)` | Auto-generated from the last 4 hex digits of the Wi-Fi MAC |
| Menu bar utility | **`PianoStatus.app`** | Displays `Xiaomi Pad 8 Pro` CPU/memory/network/1-decimal fast-charge wattage & protocol badges (`MiPPS 2:1`/`PPS 2:1`/`PPS 9V`/`PD 9V`/`QC 9V`)/SC8541 die temp/dual-pack/thermal telemetry, persistent smart bypass & charge-limit controls (`100% \| 80% \| 85% \| Bypass`), and one-click restart to Android / Fastboot |
| Hardware and sensor tests | **`HardwareDiag.app`** / `hardware-diag` | The app shows light, accelerometer orientation and Hall readings, with interactive touch, keys, display, audio, Wi-Fi and BLE tests. The CLI provides snapshots, a Metal test and a storage benchmark. |

---

Change the default password after first login. ESP updates preserve existing accounts.

## Quick Start

This example uses the tested 512 GB tablet with 124552192 sectors of 4096 bytes each and reserves 16 GiB for Android. Use the target tablet’s GPT and memory map. Save open work before the preview boots a temporary RAM environment.

See [How to Start](docs/HOW-TO-START.en.md) for prerequisites, firmware inputs, menu options and diagnostics.

```sh
export SERIAL=YOUR_FASTBOOT_SERIAL  # Replace with the serial from fastboot devices
export LD_LIBRARY_PATH=$HOME/.local/lib

# 1. Build the full android-macos persistent install bundle (~22 GiB)
python3 tools/build bundle \
  --inputs /path/to/inputs --output /path/to/out-piano \
  --layout android-macos --disk-sectors 124552192 --android-gib 16 \
  --memory-map /path/to/inputs/piano-memory.json

# 2. Preview the partition layout over USB. No system disk write.
python3 tools/install --serial "${SERIAL:?Set SERIAL first}" \
  --bundle /path/to/out-piano/bundle-android-macos \
  --layout android-macos --android-gib 16 \
  --work /path/to/install-piano

# 3. Run regression tests
python3 -m unittest tests.boot.test_memory_map tests.boot.test_boot_hook \
  tests.boot.test_boot_compose tests.build.test_build_cache tests.image.test_persist_name
```

See also [docs/ARCHITECTURE.en.md](docs/ARCHITECTURE.en.md), [docs/BUILD.en.md](docs/BUILD.en.md), and [docs/FAQ.en.md](docs/FAQ.en.md).

---

## License & Disclaimer

Original code is `BSD-2-Clause-Patent`, XNU patches are `APSL-2.0`, Linux-derived code is `GPL-2.0-only`, Mesa/Turnip patches are `MIT`, and project images are `CC-BY-4.0`. Each file's SPDX tag is authoritative; see [LICENSES/](LICENSES/) and [NOTICE](NOTICE).

<details>
<summary>Disclaimer (click to expand)</summary>

- This project is an experimental port provided "as is", without warranty of any kind.
- Unlocking the bootloader, booting third-party kernels, or modifying partitions carries risks of data loss or an unbootable device; always keep verified backups.
- This project is unaffiliated with Apple, Qualcomm, Xiaomi, or OnePlus, and distributes neither Apple binaries nor Xiaomi firmware images.

</details>
