<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
<div align="center">

# Native macOS on the Xiaomi Pad 8 Pro (`piano`) — Pure Linux Build Port

**Building and porting native XNU / macOS for the Xiaomi Pad 8 Pro (SM8750 / `piano`) on pure Linux + Docker**

![board](https://img.shields.io/badge/board-piano%20%28Xiaomi%20Pad%208%20Pro%29-blue) ![status](https://img.shields.io/badge/status-macOS%2027.3%20Desktop%20Verified-brightgreen) ![macOS](https://img.shields.io/badge/macOS-27.3-lightgrey) [![license](https://img.shields.io/badge/license-BSD--2--Clause--Patent-blue)](LICENSES/)

[Upstream Credits](#upstream-projects--credits) · [Status](#current-status--hardware-bring-up) · [Build](#pure-linux-diagnostic-build) · [Upstream Compatibility](#relationship-with-upstream) · [License & Disclaimer](#license) · [中文](README.md)

</div>

> **Experimental port (persistent macOS 27.3 desktop verified on hardware)**: This repository extends the pure Linux + Docker build and install pipeline to the Xiaomi Pad 8 Pro (`piano`). **Cold disk boot into a usable native macOS 27.3 desktop (29-module persistent KernelCollection, v4 `boot_a` dual-boot hook) is verified on real hardware** (16 GB RAM / 512 GB UFS, BOE panel), with working touchscreen, display, Wi-Fi, Bluetooth, and quad speakers. Always back up stock GPT and `boot_a` / `init_boot_a` / `vendor_boot_a` before installing, and never write firmware partitions or `_b` slots.

## Upstream Projects & Credits

This port is built directly on top of two foundational open-source projects:

1. **[`yzddmr6/onepluspad-2pro-macos`](https://github.com/yzddmr6/onepluspad-2pro-macos)** (forked from `v0.11.0`)
   - Provides the pure Linux + Docker XNU compiler toolchain, fileset KernelCollection linker, ADT builder, system volume/installer pipeline, and shared SM8750 SoC driver architecture.
   - Please visit the upstream repository for full OnePlus Pad 2 Pro (`erhai`) installation documentation and ways to support the upstream author.
2. **[`lenzhang/UniXNU-xiaomipad8pro`](https://github.com/lenzhang/UniXNU-xiaomipad8pro)** (referencing `v0.2.2`)
   - Provides the Xiaomi Pad 8 Pro (`piano`) hardware bring-up facts, DTS/ADT, kernel patches, and reference kext implementations (NT36532E touch, Nanosic WN8030 keyboard cover, dual KTZ8866 backlight, quad FS19xx amplifiers, SC8541 / BQ27Z561 / SC96231 power/charger, BOE/CSOT panel sequences, etc.).

Additional hardware facts and tooling draw from [`yzddmr6/linux-sm8750`](https://github.com/yzddmr6/linux-sm8750), UniXNU, Droid-VM, Mesa (Turnip), and SunUEFI. Full provenance and licensing details are recorded in [NOTICE](NOTICE).

## Current Status & Hardware Bring-up

All verified items below were confirmed on a Xiaomi Pad 8 Pro (`piano`, 16 GB RAM / 512 GB UFS, BOE panel `gpio100=1`) built entirely on x86_64 Linux + Docker:

✅ verified on hardware (persistent cold disk boot / desktop)　🟡 ported & linked into 29-module persistent KC (further peripheral validation ongoing)

| Status | Subsystem | Hardware / Build Evidence |
| :---: | --- | --- |
| ✅ | Persistent cold boot chain | ABL → v4 `boot_a` (Stage 0 + stock Rollback Index) → `piano-esp.fd` → `UniXNU.efi` → `BOOT.BIN` → XNU 25.5.0 → macOS 27.3 desktop; full 16 GiB RAM accepted, cold disk boot directly into desktop |
| ✅ | Display & backlight (BOE + dual KTZ8866) | `NativeGopDisplay` + `Sm8750Dpu` (3200×2136 BOE/CSOT dual-panel) + `ErhaiBacklight` (paired KTZ8866 + 613-point SDR calibration) + `Sm8750Gpu` (Adreno 830 / Turnip) verified on live desktop |
| ✅ | Touchscreen (NT36532E) | `drivers/board/piano/touch`: SPI2 16 MHz + GPIO100 dual-panel detection, BOE firmware `v0x13` + HW-CRC pass; default `piano-touch-flip=2` corrects BOE Y-axis inversion; accurate desktop touch verified |
| ✅ | Wi-Fi & Bluetooth (WCN7860) | `Sm8750Wifi` (PCIe0 + 8 rails + OS4.0.6.0 firmware) and `Sm8750Bluetooth` (UART14 + `PM8550VE_F` GPIO3 `BT_EN` + `gngbtfw20`/`gngbtnv20.b2e`) both verified working on live desktop |
| ✅ | Audio (ADSP + 4× FS19xx) | `ErhaiAdsp` (`modem_a` + SMP2P/GLINK/QMP/RPMh + PAS 36) and `drivers/board/piano/audio` (4× FS19xx, `-9 dB` cap + `fs19xx.fsm`) verified with working speakers on desktop |
| ✅ | Keyboard & trackpad (WN8030) | `drivers/board/piano/keyboard`: I2C6 + RPMh `ldob11/14` power-up, MCU firmware upload & boot, keyboard + `AppleMultitouchHIDEventDriverV2` trackpad published |
| ✅ | Buttons / Power / Thermal / USB | `ErhaiButtons`, `ErhaiPower` (dual BQ27Z561), `ErhaiPump` (SC8541 RO), `ErhaiPenCharger` (SC96231 RO + 6 Hall GPIOs), `Sm8750Thermal`, `NativeUfs` (UFS 4.0 + `NativeRamBlock`), `Sm8750Dwc3` (`1209:0001` + CDC-NCM + 3× ACM) |
| ✅ | Desktop volumes & persistent install | `BOARD=piano` builds full `android-macos` bundle (default admin `admin` / `admin`, `Xiaomi Pad 8 Pro` branding in menu bar & camera extension); `park_boot=false` keeps v4 `boot_a` safe; stream large `disk.sparse` over USB-NCM maintenance Linux to avoid Xiaomi ABL `fastboot flash` USB drops |
| 🟡 | Sensors / USB Host / Camera | `Sm8750Sensors` (bank 3 + `PianoKeyboard`), `Sm8750UsbHost` (DIO4485 RO + GPIO61), and `ErhaiCameraExtension` compiled and linked into KC; further peripheral validation ongoing |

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
