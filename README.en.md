<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
<div align="center">

# Native macOS 27.3 on Xiaomi Pad 8 Pro (`piano`)

**Build native macOS for Xiaomi Pad 8 Pro (SM8750 / `piano`) with x86_64 Linux and Docker**

![version](https://img.shields.io/badge/version-1.4.0-brightgreen)
![board](https://img.shields.io/badge/board-Xiaomi%20Pad%208%20Pro%20%28piano%29-blue)
![status](https://img.shields.io/badge/macOS%2027.3-TurnipMetal-blue)
![build](https://img.shields.io/badge/build-Pure%20Linux%20%2B%20Docker-informational)
[![QQ Group](https://img.shields.io/badge/QQ%20Group-1138820925-12B7F5)](#community)
[![license](https://img.shields.io/badge/license-PolyForm_NC_AND_MITNC_1.1-blue)](LICENSE)

[Quickstart](docs/HOW-TO-START.en.md) · [Install and recover](docs/INSTALL.en.md) · [Runbook](docs/INSTALL-RUNBOOK.en.md) · [Release notes](CHANGELOG.en.md)

</div>

---

## Overview

Build XNU, link the 34 native modules in the [board manifest](boards/piano/kc-modules.txt) and assemble the macOS 27.3 system volume and Android dual-boot components for **Xiaomi Pad 8 Pro** on **x86_64 Linux + Docker**.

The tested BOE tablet with 16 GB of RAM and 512 GB of UFS storage cold-booted into **macOS 27.3**. Touch orientation, the 3200×2136 display, Wi-Fi, Bluetooth and speaker playback worked on this unit.

## What changed in 1.4.0

- **[TurnipMetal v0.17.0](docs/METAL.en.md)** pairs `TurnipMetal.bundle` with `libAdrenoCompiler.dylib` for Metal 4 and indirect command buffers (ICB). Adreno 830 reports six cores. WindowServer can preempt work on three application rings from dedicated ring 0. The test unit reported 11520 MiB of GPU memory with 1536 MiB reserved for WindowServer, 1100 MHz DCVS, ACD enabled and a 5.57 ms Slumber wake.
- `500a4b3a` · 2026-12-27 · 16 GB / 512 GB · `/opt/piano/libexec/piano-metal-probe` · `system` PASS · `surface-sync` 0/8 · `tg-barrier` 0/22 · `pass-hazard` 0/4 · FP32 2654–2690 GFLOPS.
- Host tests build and run unit tests for the conformance harness and check shader syntax when `clang++` is available. They do not execute `Metal4.mm` or `IndirectCommands.mm`. On-device Metal 4 and ICB coverage and pressure testing are ongoing. One early-boot GPU page fault caused no hang or reset and did not recur during probes.
- MiPPS 2:1 is opt-in and public builds are keyless. A private build activated both adapters. The 6 A negotiation used a 65 ms digest. Measured input reached 34.2 W at 80% charge with 5.952 A peak battery current.
- **Daily use**. The official keyboard backlight now reaches its idle timeout. PianoPower protects CV taper and thermal bypass, recovers idle ICL and labels grouped offers. DWC3 bounds `wall-idle` polling and protects new USB enumeration.
- `tools/piano-doctor.py` checks GPU and Wi-Fi firmware. Fastboot requires an exact stock length. Inspect other layouts with the RAM installer first.

> Fresh installs and reinstalls stop at preview. For an existing system, review System/Preboot replacement and boot_a changes separately before authorizing execution.

> **Build inputs and backups**　The repository includes source, configuration and the GPL module `socinfo.ko`. See [NOTICE](NOTICE) for provenance. Supply Apple files and proprietary Xiaomi firmware locally. Keep build outputs private. Save the stock GPT and matching `boot_a`, `init_boot_a` and `vendor_boot_a` images.

---

> **Dual boot** requires a working Android installation on slot A. UniXNU requests Android on the active slot. After an OTA, a working slot B does not establish that slot A still matches the shared system data. See [Tablet prerequisites](docs/HOW-TO-START.en.md#23-tablet-prerequisites).

## Assisted installation

Confirm scope before using permitted assistants such as DeepSeek, Codex or Gemini. Project licensing policy excludes Anthropic and Claude. Give the assistant these instructions.

> Start at Phase 0 of the [runbook](docs/INSTALL-RUNBOOK.en.md) and report evidence at each step. Never handle keys or bypass backups. Bundle sets its internal desktop arguments. Stop after fresh preview. Obtain separate update approval. On failure retain the original report and collect redacted logs outside the checkout.

## Upstream Projects & Credits

This port stands directly on top of three foundational open-source projects:

1. **[`yzddmr6/onepluspad-2pro-macos`](https://github.com/yzddmr6/onepluspad-2pro-macos)** (port based on `v0.11.0`, graphics synced to `v0.17.0`)
   - Pure Linux + Docker XNU toolchain, fileset KernelCollection linker, ADT builder, system volume/signing/trustcache pipeline, installer framework, and shared SM8750 SoC driver architecture, TurnipMetal and the Adreno 830 driver.
2. **[`lenzhang/UniXNU-xiaomipad8pro`](https://github.com/lenzhang/UniXNU-xiaomipad8pro)** (referencing `v0.2.2`)
   - Xiaomi Pad 8 Pro (`piano`) hardware bring-up facts, DTS/ADT, kernel patches, and reference board drivers (NT36532E touch, Nanosic WN8030 keyboard cover, dual KTZ8866 backlight, quad FS19xx amplifiers, SC8541 / BQ27Z561 / SC96231, BOE/CSOT panel sequences, etc.).
3. **[Mesa](https://gitlab.freedesktop.org/mesa/mesa)** (Turnip, NIR, ir3, MIT)
   - The backend and the out-of-process shader compiler share one [Mesa commit](pins/mesa.lock.toml) and the [patch series](userland/metal/mesa/).

Additional references come from [`yzddmr6/linux-sm8750`](https://github.com/yzddmr6/linux-sm8750), [`slwyts/Project-SunUEFI`](https://github.com/slwyts/Project-SunUEFI) (SC8541 downshift BUSOCP guard, WN8030 cover sleep, and VA mic HPF restore), UniXNU, Droid-VM, and Mesa (Turnip). Full provenance is recorded in [NOTICE](NOTICE).

### Key Contributions in This Repository

Building on the three upstream foundations above, this repository contributes the following Xiaomi Pad 8 Pro (`piano`) integration and original enhancements:

- [PianoPower](drivers/soc/power/README.md) defaults to `piano-power-policy=1`. Source capabilities determine 9 V PPS, 12/9 V fixed PD or QC. The pump requires `piano-power-cp=1`. `piano-power-mipps=0` disables authentication.
- **Iris VPU 3.5 hardware video codec enabled by default**: Integrates and enables `Sm8750Video` (`sm8750-video=6 sm8750-video-vt=1` with `vpu35_4v.mbn`), verified on hardware for zero-copy 1080p H.264/HEVC VideoToolbox encode/decode and sleep/wake cycles, plus `HardwareDiag.app` detection for `AppleVideoToolboxParavirtualizationDriver`.
- **`PianoStatus.app` & `PianoBootMailbox` usability upgrades**:
  - Combines Buck + SC8541 input wattage, 1-decimal power readouts, fast-charge protocol badges, pump die temperature, and dual-pack telemetry;
  - PianoStatus keeps persistent **`100% | 80% | 85% | Bypass`** controls, the battery bypass indicator and Lock Rotation (`org.piano.sm8750-rotated`). Its hardware panel displays the registered Metal plug-in.
  - Adds `have-fastboot` and `request-next = "fastboot"` (via PMIC `PPID 0x071:0x48`) to `PianoBootMailbox`, enabling one-click menu-bar restarts into Android (slot A) and Fastboot;
  - Updates `piano-osk` to detect the physical keyboard cover (suppressing unintended popups when attached while allowing manual reopen without a hardware keyboard).
- **[TurnipMetal on piano](docs/METAL.en.md)**. The desktop includes one signed driver bundle and its compiler plug-in. The driver shares `gpu_abi.h` with the kernel, and the display and video encoder wait for GPU writes to the surfaces they read.
  - Input pre-wake is enabled by default. Touch asks for 734 MHz for up to 300 ms after the last event, subject to thermal and power limits.
  - Keep the kernel collection, driver, compiler and trust cache together. See [tablet acceptance and rollback](docs/METAL.en.md#tablet-acceptance-and-rollback).
- **Kernel scheduling, storage/thermal/idle & full-stack graphics/wireless optimizations**: Ports XNU ARM64 EL0 `mach_absolute_time` fast-trap, SM8750 6+2 Oryon topology / 12 MiB L2 ADT, WindowServer compositor clutch scheduling, and `KeyStoreStandIn` handle `-6`; disables only the 7 harmful background jobs via `image/disabled-jobs` and `project-links.sh` while removing `k27-deny-exec` (keeping Spotlight, Applications, SMB, and SSO working); locks background work to the 6-core cluster (`allClusters=0`) to stop 105 °C spikes and calculates display bandwidth from the active panel timing; enables per-bank SMMU ASID, 150 ms Auto-Hibern8 (`AHIT=0xc96`), and hardware-coherent DMA in `NativeUfs`; enables Wi-Fi AWDL A-MSDU, default STA power save, and event-driven loops, and raises the Bluetooth GENI UART RX watermark (`rx.depth / 2`) with backpressure-gated `bt_kick()` (`1.60 -> 1.000` UART IRQs per BLE packet, `bluetoothd` context switches `-67%`, idle wakeups `-96%`); enables `Sm8750Camera` (`sm8750-camera=5`) and `Sm8750Torch` (`sm8750-torch=2`) by default alongside BOE touch calibration (`piano-touch-flip=2`) and WN8030 multitouch fixes.

---

## Hardware Support Status

Verified device: Xiaomi Pad 8 Pro (`piano`, 16 GB RAM / 512 GB UFS, BOE panel `gpio100=1`).

✅ Verified on the BOE tablet above　🟡 Further device testing needed　⚪ Pending integration

| Status | Subsystem | Hardware & Implementation Notes |
| :---: | --- | --- |
| ✅ | Persistent macOS boot & dual-boot switch | Persistent cold boot with HyperOS 4.0.6.0 boot components (`v4 boot_a`, UniXNU, and `BOOT.BIN`), one-click `PianoStatus.app` restarts into Android 4.0.6.0 (slot A) and Fastboot, and automatic return to macOS on reboot are verified on the BOE tablet. |
| ✅ | Display and graphics | [TurnipMetal](docs/METAL.en.md) passed the probes listed above on the BOE panel. At 3200×2136 and 120 Hz, all 2,515 UBWC flips completed with zero underruns. Other refresh rates have separate bandwidth votes. |
| ✅ | Hardware video codec (Iris VPU 3.5) | `Sm8750Video` (`sm8750-video=6 sm8750-video-vt=1` with `vpu35_4v.mbn`) verified on hardware: PAS 9 auth, 10/10 collapse/resume cycles, and zero-copy VideoToolbox 1080p H.264 (311/212 fps) and 4K HEVC (213/172 fps) hardware encode & decode (retest `CVMetalTextureCache` and Core Image interoperability with TurnipMetal), with oversized stack frames eliminated across `Bringup::v3()`, `releaseResidentSession()`, and VT message handlers to prevent cold-boot `vn_rdwr` kernel stack overflows, plus `Sm8750VideoService.bundle` (read-only union mount at `/System/Library/Video/Plug-Ins` for sandboxed `VTDecoderXPCService`, `avc1`/`hvc1`/`av01` hardware decode verified on hardware), 16-session macroblock budgeting, multi-encoder sessions, HEIC tile decoding, quiet SMMU logs, and an `IOMalloc` arena ledger. |
| ✅ | Touchscreen (NT36532E) | `drivers/board/piano/touch`: default SPI2 **19.2 MHz** (`piano-touch-khz=19200`; under default `piano-touch-bus=0`, GENI failure falls back to bit-banged GPIO SPI on the same pins, while `--development --boot-arg piano-touch-khz=9600` manually lowers the GENI SPI clock) + GPIO100 dual-panel detection, BOE firmware `v0x13` + HW-CRC pass; pure native direct multi-touch by default (`piano-touch-mt=0`, 1–10 fingers on `PianoTouchScreen`, skipping unused `PianoTouchHID`, `piano-touch-mt=1` opt-in), preallocated HID report buffer reuse (`fScreenReportBuf`), and GPU slumber pre-wake before `handleReport()`; binds `displayUUID` via `NativeGopDisplay` publish notification with zero polling, and builds in `piano-touch-flip=2` for BOE Y-axis orientation |
| ✅ | WCN7860 | `sm8750-wifi-ps=1` · `machdep.sm8750_wifi_ps`. Power save applies after association when eligible and is suppressed during AWDL. Bluetooth uses device firmware. |
| ✅ | Speakers & microphone | Four FourSemi FS19xx amps (local `fs19xx.fsm`) and the VA DMIC microphone work on hardware. Per-channel localization still awaits verification. |
| ✅ | [WN8030](drivers/board/piano/keyboard/README.md) | Three-slot pad. `piano-keyboard-backlight=50` (0–100) · `piano-keyboard-backlight-idle=30` (0–3600 s). Zero seconds disables idle shutoff. |
| ✅ | UFS / USB | Persistent APFS with DWC3. Role polling is capped at 250 ms when SPI 133 is unavailable or when wall-idle is enabled and the port is idle, unconfigured or link-asleep. Empty ports and eligible chargers normally debounce for 500 ms. Unconfigured PD can enter wall-idle directly. Non-PD exit takes 1000 ms. Confirmed data hosts exit immediately. Port numbers vary. |
| ✅ | Power and charging | `CHLS` charge limits, smart bypass and dual-pack telemetry work on the test tablet. Subject to safety checks, either of two conditions can trigger recoverable thermal bypass. Any battery temperature reading in `0 < T < 15 °C` or `45 ≤ T < 52 °C` is sufficient. Even at normal temperatures, reduced float voltage (raw `0x2007` value ≤ 4520, FV ≤ 4060 mV) also triggers bypass if either cell exceeds `FV - 30 mV`. `floorSync` confirms the idle 100 mA input limit. The `grouped-list` trace reports OS4 offers without authorizing higher current. |
| ✅ | Sensors and USB host | `Sm8750Sensors` watches `Sm8750DisplayFollow` and the `piano-keyboard-attached` and `piano-keyboard-hall` properties of `PianoKeyboard`. USB host shares SPI 133. Normal sessions have no fixed timeout and return the controller after confirmed detach or role loss. A mouse enumerated in 0.6 s with 1,400 interrupts and zero polls. USB 3.2 storage throughput remains untested. |
| ✅ | Internal cameras and flash | `tools/build` enables `sm8750-torch=2` and `sm8750-camera=5` by default on `piano`. [Flash](drivers/soc/torch/README.en.md) `on/off/flash` (including hardware-timed 400 mA photo pulse) passed on hardware. [Cameras](drivers/soc/camera/INTEGRATION.en.md) passed progressive `L1 → L2 → L3 → L5` verification and now use **on-demand 4 KiB L3 SMMU page tables** (dropping the 16 MiB boot-time contiguous wired reserve): zero boot reservation, on-demand scattered 4 KiB L3 RAW10 capture verified for rear S5KJN1 (`0x38e1`, `4080×3072` / 4096 × 4 KiB pages + 10 L3 table pages) and front OV32D40 (`0x5632`, `3264×1836` / 2048 × 4 KiB pages + 6 L3 table pages) with AE convergence, live 1080p @ 30 fps Spectra TFE 980 hardware ISP, GT9764 autofocus, immediate buffer release, and all 4 camera GPIOs low (`No`). |
| ⚪ | Hexagon NPU | No verified inference path on macOS. The CDSP reservation overlaps the current sensor and audio allocations. |

---

## Default Account & Built-in Tools

These defaults apply to new Data without a custom recipe.

| Item | Default | Notes |
|---|---|---|
| Default admin user | **`admin`** | Administrator with auto-login enabled |
| Default password | **`admin`** | Change in System Settings → Users & Groups after first boot |
| ComputerName | `Xiaomi Pad 8 Pro (XXXX)` | LocalHostName is `Xiaomi-Pad-8-Pro-XXXX`. The suffix uses the last four Wi-Fi MAC digits or falls back to UUID-derived digits. |
| Menu bar utility | **`PianoStatus.app`** | Displays `Xiaomi Pad 8 Pro` CPU/memory/network/1-decimal fast-charge wattage & protocol badges (`MiPPS 2:1`/`PPS 2:1`/`PPS 9V`/`PD 9V`/`QC 9V`)/SC8541 die temp/dual-pack/thermal telemetry, persistent smart bypass & charge-limit controls (`100% \| 80% \| 85% \| Bypass`), read-only Metal driver identification, and one-click restart to Android / Fastboot |
| Hardware and sensor tests | **`HardwareDiag.app`** / `hardware-diag` | Test touch, keys, display, audio, Wi-Fi and BLE in the app. Run `hardware-diag --json --bench` and inspect both `metal_test` and `storage_bench`. |

---

Change the default password after first login. ESP updates preserve existing accounts.

## Quick Start

Prepare external inputs, verify the device and check backups in [Quickstart](docs/HOW-TO-START.en.md). Existing users should read [Upgrade](docs/INSTALL.en.md#upgrade) first.

## Community

Join the Xiaomi Pad 8 Pro native macOS community group to share build tips, hardware test reports, and daily-use feedback:

- **QQ Group**: **`1138820925`**

<div align="center">
  <img src="docs/images/qq-group.jpg" width="260" alt="Xiaomi Pad 8 Pro macOS QQ Group 1138820925" />
</div>

---

## License & Disclaimer

[License](LICENSE) `PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1` covers marked and otherwise unlicensed standalone originals by counhopig. Combined distributions must meet all applicable conditions, including noncommercial use and No Capture. Project policy excludes Anthropic and Claude tools. Upstream file SPDX and sidecars take precedence.

Upstream components retain their copyrights and terms, including OnePlus Pad 2 Pro (`BSD-2-Clause-Patent`), XNU patches (`APSL-2.0`), Linux-derived code (`GPL-2.0-only` or `GPL-2.0-or-later`), Mesa/Turnip patches (`MIT`) and photographs (`CC-BY-4.0`). For mixed files and vendor data, check the file’s SPDX identifier or sidecar, `ORIGIN.toml`, [LICENSES/](LICENSES/) and [NOTICE](NOTICE).

<details>
<summary>Disclaimer (click to expand)</summary>

- This project is an experimental port provided "as is", without warranty of any kind.
- Unlocking the bootloader, booting third-party kernels, or modifying partitions carries risks of data loss or an unbootable device; always keep verified backups.
- This project is unaffiliated with Apple, Qualcomm, Xiaomi, or OnePlus, and distributes neither Apple binaries nor Xiaomi firmware images.

</details>
