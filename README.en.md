<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
<div align="center">

# Native macOS on the Xiaomi Pad 8 Pro (`piano`) — Pure Linux Build Port

**Building and porting native XNU / macOS for the Xiaomi Pad 8 Pro (SM8750 / `piano`) on pure Linux + Docker**

![board](https://img.shields.io/badge/board-piano%20%28Xiaomi%20Pad%208%20Pro%29-blue) ![status](https://img.shields.io/badge/status-WIP%20%2F%20RAM%20bring--up-orange) ![macOS](https://img.shields.io/badge/macOS-27.3-lightgrey) [![license](https://img.shields.io/badge/license-BSD--2--Clause--Patent-blue)](LICENSES/)

[Upstream Credits](#upstream-projects--credits) · [Status](#current-status--hardware-bring-up) · [Build](#pure-linux-diagnostic-build) · [Upstream Compatibility](#relationship-with-upstream) · [License & Disclaimer](#license) · [中文](README.md)

</div>

> **Work in progress (experimental port)**: This repository extends the pure Linux + Docker build and bring-up pipeline to the Xiaomi Pad 8 Pro (`piano`). **Zero-write RAM diagnostic booting of the 27-module native KernelCollection is verified on real hardware**, while full desktop system volumes and a persistent `piano` installer are not yet ready. **Do not run the OnePlus Pad 2 Pro persistent installer on a Xiaomi Pad 8 Pro.**

## Upstream Projects & Credits

This port is built directly on top of two foundational open-source projects:

1. **[`yzddmr6/onepluspad-2pro-macos`](https://github.com/yzddmr6/onepluspad-2pro-macos)** (forked from `v0.11.0`)
   - Provides the pure Linux + Docker XNU compiler toolchain, fileset KernelCollection linker, ADT builder, system volume/installer pipeline, and shared SM8750 SoC driver architecture.
   - Please visit the upstream repository for full OnePlus Pad 2 Pro (`erhai`) installation documentation and ways to support the upstream author.
2. **[`lenzhang/UniXNU-xiaomipad8pro`](https://github.com/lenzhang/UniXNU-xiaomipad8pro)** (referencing `v0.2.2`)
   - Provides the Xiaomi Pad 8 Pro (`piano`) hardware bring-up facts, DTS/ADT, kernel patches, and reference kext implementations (NT36532E touch, Nanosic WN8030 keyboard cover, dual KTZ8866 backlight, quad FS19xx amplifiers, SC8541 / BQ27Z561 / SC96231 power/charger, BOE/CSOT panel sequences, etc.).

Additional hardware facts and tooling draw from [`yzddmr6/linux-sm8750`](https://github.com/yzddmr6/linux-sm8750), UniXNU, Droid-VM, Mesa (Turnip), and SunUEFI. Full provenance and licensing details are recorded in [NOTICE](NOTICE).

## Current Status & Hardware Bring-up

All verified items below were confirmed via **zero-write `fastboot boot`** (no device partitions modified; evidence collected via `0x9cba0000` ramoops and host Linux USB enumeration) on a Xiaomi Pad 8 Pro (`piano`, 16 GB RAM / 512 GB UFS, BOE panel `gpio100=1`):

✅ verified on hardware (zero-write RAM boot)　🟡 ported & linked into 27-module KC (userspace/desktop integration pending)　❌ not yet ready

| Status | Subsystem | Hardware / Build Evidence |
| :---: | --- | --- |
| ✅ | Boot chain | ABL → BootShim → `piano.fd` (`pianoPkg` UEFI) → DarwinBoot → XNU 25.5.0; full 16 GiB RAM accepted, zero panics, clean `erhai-reset-to=bootloader` reset |
| ✅ | Framebuffer & mailbox | `NativeGopDisplay` (3200×2136, 239×163 mm), `ErhaiBootMailbox` (SDAM `0x4b`) |
| ✅ | Backlight (dual KTZ8866) | `drivers/board/piano/backlight`: paired KTZ8866 (`0x21/0x21`) verified on hardware with 613-point SDR calibration |
| ✅ | Touchscreen (NT36532E) | `drivers/board/piano/touch`: SPI2 16 MHz + GPIO100 dual-panel (BOE/CSOT) detection, BOE firmware `v0x13` upload + HW-CRC pass, clean frame reads (`bad 0`), multi-touch & native touchscreen published |
| ✅ | Keyboard & trackpad (WN8030) | `drivers/board/piano/keyboard`: I2C6 + RPMh `ldob11/14` power-up, MCU firmware upload & boot, keyboard + `AppleMultitouchHIDEventDriverV2` trackpad published |
| ✅ | Physical buttons | `ErhaiButtons`: PM8550 PON + GPIO6 probe passed; `IOHIDEventDriver` published |
| ✅ | Power / pump / pen charger | `ErhaiPower` (dual BQ27Z561 live battery telemetry), `ErhaiPump` (SC8541 read-only probe `0x6a`), `ErhaiPenCharger` (SC96231 read-only probe `0x38` + 6 Hall GPIOs) |
| ✅ | Storage (UFS 4.0) | `NativeUfs`: UFS 4.0 HC bring-up, SMMU bank 82, LUN0/LUN4 GPT parsing, read-only `modem_a` access |
| ✅ | USB Gadget (DWC3) | `Sm8750Dwc3`: live High-Speed `1209:0001` enumeration on Linux host with CDC-NCM (`02:50:49:41:4e:03`), 3× CDC-ACM serial consoles, and USB HID pointer; zero queue drops |
| ✅ | Thermal | `Sm8750Thermal`: SCMI 16-state + XO / TSENS0–3 live sensors |
| ✅ | ADSP remoteproc | `ErhaiAdsp`: reads `modem_a` via `NativeUfs`, SMP2P/GLINK/AOSS QMP/RPMh proxy votes, and ADSP DTB PAS 36 `auth_and_reset` (`status 0`) verified |
| ✅ | Bluetooth hardware bring-up | `Sm8750Bluetooth`: WCN7860 UART14 + `PM8550VE_F` GPIO3 `BT_EN` + shared PMIC rails + `gngbtfw20.mbn`/`gngbtnv20.b2e` codec check verified; 3.2 Mbps H4 service published |
| 🟡 | Display (DPU) & GPU | `Sm8750Dpu` includes BOE (`gpio100=1`) + CSOT dual-panel support and passed level-1 read-only hardware survey; `Sm8750Gpu` (SoC 639) adapted & linked, desktop validation pending |
| 🟡 | Audio (4× FS19xx + DMIC) | `drivers/board/piano/audio` ported & linked (with `-9 dB` cap and VA DMIC), pending full ADSP boot test |
| 🟡 | Wi-Fi / Sensors / USB Host | `Sm8750Wifi` (WCN7860), `Sm8750Sensors` (bank 3 + `PianoKeyboard` integration), `Sm8750UsbHost` (DIO4485 read-only + GPIO61) adapted, host-tested, and linked into KC; userspace testing pending |
| ❌ | Desktop volumes & installer | `volumes` / `desktop` RAM desktop boot and safe persistent installer for `piano` are next |

## Pure Linux Diagnostic Build

> This repository publishes **source code and configuration only**. It contains **no Apple binaries** (Xcode SDKs, KDK, IPSW) and **no proprietary Xiaomi firmware blobs**. Users supply pinned external inputs locally; build outputs are for personal device use only and **must not be distributed**.

1. **Host prerequisites**: x86_64 Linux, Docker (8+ CPUs recommended), `liblzfse`, `fastboot`, locally obtained Apple KDK 26.5.2 / `iPhoneOS26.5.sdk` / `MacOSX26.1.sdk` (see [docs/BUILD.en.md](docs/BUILD.en.md)), and `piano` external firmware inputs.
2. **Build the 27-module `piano` KernelCollection and zero-write diagnostic `boot.img`**:

   ```sh
   export LD_LIBRARY_PATH=$HOME/.local/lib
   tools/build collection --board piano --inputs /path/to/inputs --output /path/to/out-piano
   tools/build boot --board piano --inputs /path/to/inputs --output /path/to/out-piano \
     --development --reset-after 60 \
     --boot-arg erhai-reset-to=bootloader \
     --boot-arg erhai-backlight=2 \
     --boot-arg erhai-buttons=2 \
     --boot-arg native-ufs-root=1 \
     --boot-arg sm8750-dpu=1 \
     --boot-arg sm8750-dpu-ahb-force=1 \
     --boot-arg sm8750-usb=2 \
     --boot-arg sm8750-usb-net=1 \
     --boot-arg sm8750-usb-net-txflow=1 \
     --boot-arg sm8750-bt=5 \
     --boot-arg sm8750-sensors=4
   ```

3. **Zero-write RAM boot test** (loads into RAM only, touches no partitions, automatically resets back to fastboot):

   ```sh
   fastboot boot /path/to/out-piano/boot.img
   ```

4. **Regression tests** (verifies default `erhai` behavior alongside `piano`):

   ```sh
   python3 -m unittest tests.boot.test_memory_map tests.boot.test_boot_hook \
     tests.boot.test_boot_compose tests.build.test_build_cache
   ```

## Relationship with Upstream

- Default `--board erhai` (OnePlus Pad 2 Pro) behavior and regression tests remain untouched.
- Xiaomi Pad 8 Pro (`piano`) support is isolated via `boards/piano/`, `firmware/piano/`, `drivers/board/piano/`, and board-parameterized `drivers/soc/*`.
- Architecture and original build documentation remain in [docs/ARCHITECTURE.en.md](docs/ARCHITECTURE.en.md), [docs/BUILD.en.md](docs/BUILD.en.md), and [docs/FAQ.en.md](docs/FAQ.en.md).

## License

Original code is `BSD-2-Clause-Patent`, XNU patches are `APSL-2.0`, code taken from Linux is `GPL-2.0-only`, Mesa/Turnip patches are `MIT`, and project images are `CC-BY-4.0`. The SPDX identifier in each file is authoritative; full license texts live in [LICENSES/](LICENSES/), and third-party provenance is documented in [NOTICE](NOTICE).

This repository publishes source only; build outputs combine locally obtained Apple files and mixed-license linked code and **must not be distributed**.

## Disclaimer

<details>
<summary>By downloading, building, testing or using this project you confirm that you have read and agree to these terms (click to expand)</summary>

- This project is an experimental work-in-progress port provided "as is", without warranty of any kind, express or implied, including but not limited to merchantability, fitness for a particular purpose, and non-infringement.
- Unlocking the bootloader, booting third-party kernels, or modifying partitions carries risks including data loss, an unbootable device, or voided warranty. Evaluate the risks yourself and back up your device first.
- In no event shall the authors or contributors be liable for any direct or indirect damages arising from use of this project.
- This project is not affiliated with or endorsed by Apple, Qualcomm, Xiaomi, or OnePlus. macOS is a trademark of Apple Inc. This repository neither contains nor distributes Apple binaries or proprietary Xiaomi stock firmware; you obtain external inputs locally and are responsible for complying with their respective licenses.

</details>
