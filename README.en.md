<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
<div align="center">

# Native macOS 27.3 on Xiaomi Pad 8 Pro (`piano`)

**Native macOS 27.3 on Xiaomi Pad 8 Pro (SM8750 / `piano`) · Tablet installation and Linux builds**

[![version](https://img.shields.io/github/v/release/counhopig/xiaomipad-8pro-macos-linux)](https://github.com/counhopig/xiaomipad-8pro-macos-linux/releases)
![board](https://img.shields.io/badge/board-Xiaomi%20Pad%208%20Pro%20%28piano%29-blue)
![status](https://img.shields.io/badge/macOS%2027.3-TurnipMetal-blue)
![build](https://img.shields.io/badge/host-x86__64%20Linux%20%2B%20Docker-informational)
[![QQ Group](https://img.shields.io/badge/QQ%20Group-1138820925-12B7F5)](#community)
[![license](https://img.shields.io/badge/license-PolyForm_NC_AND_MITNC_1.1-blue)](LICENSE)

[中文](README.md) · [Quickstart](docs/HOW-TO-START.en.md) · [Install and recover](docs/INSTALL.en.md) · [Runbook](docs/INSTALL-RUNBOOK.en.md) · [Linux VM and Docker](docs/GUNYAH.en.md) · [Release notes](CHANGELOG.en.md)

</div>

---

## Quick Start

**Four safety rules.** Stop on errors. Run only `tools/install preflight` and share the default redacted report with a chat assistant or in an issue. Omit images, bundles and `--show-serial`.

1. Never flash `boot_a` or `boot_b` or force a slot switch.
2. Never erase `userdata`, `super` or `metadata`.
3. Never run `fastboot flashing lock`.
4. Never delete unfamiliar GPT partitions.

> **Back up first.** Clean installation on the tablet erases Android user data. Reinstallation erases macOS data. If the system and boot hook match and you do not force `System` replacement, a [project update](docs/INSTALL.en.md#upgrade) on the same macOS build primarily updates boot files on the EFI System Partition (ESP). It **preserves Android user data and the macOS APFS `Data` volume** and keeps the LUN0 partition layout intact. Save personal files separately from verified, independently restorable copies of the stock GPT and matching `boot_a`, `init_boot_a` and `vendor_boot_a` off the tablet. A RAM environment can write persistent storage.
>
> **What we tested for v2.0.0**. The BOE tablet booted the RAM installer with working touch and separately booted macOS from keyless public components assembled with its own firmware. Destructive installation, reinstallation and Android restore remain untested on hardware. Use only verified assets from one published stable release.

1. Use `piano` only. Check unlock, a working Android A, completed OTA merge and ≥30% on both gauges. Follow [tablet checks](docs/INSTALL.en.md#preparation) to verify the Fastboot serial `SERIAL`, model and slot. The test unit has 16 GB / 512 GB and a 3200×2136 BOE panel. CSOT and other capacities need separate verification.
2. Get `installer.img` and `installer-manifest.json` from the same [piano release](https://github.com/counhopig/xiaomipad-8pro-macos-linux/releases). Verify both SHA-256 values against release metadata and check the board, version and image against the manifest. Use a computer with Fastboot and a data cable. Enter bootloader Fastboot and boot temporarily from the download directory. **Never flash this image to `boot_a`.**

```sh
fastboot -s "$SERIAL" boot installer.img
```

3. Wait for the tablet UI. Check the device and version. Select dual boot or reserve additional empty Linux partitions, adjust sizes, choose a region and administrator account and join Wi-Fi. Review “Will be erased” and “Kept”. Only the owner should **hold for 2 seconds** at final confirmation to start writes. Keep power connected. If touch, networking or validation fails, stop and follow [host recovery](docs/INSTALL.en.md).
4. The installer downloads matching public components and the required Apple restore members, then assembles macOS 27.3 (26C62, Mac17,11 collection) with [34 native modules](boards/piano/kc-modules.txt) locally. Owner firmware comes from read-only collection on `super`, `modem_a` and `bluetooth_a`. Calibration uses `persist` and device information. Check macOS cold boot, Android A and slot health separately.

```text
Owner → verify matching installer.img → confirm on tablet → install on UFS
Host → verify prebuilt components or build from source → private bundle → fresh/reinstall preview → stop
Existing system → eligible same-build update on tablet → use host for cross-build or re-hook
```

The [build guide](docs/BUILD.en.md) distinguishes the six-file public directory, separate installer image and manifest, and private products. Public assets omit Apple material, proprietary firmware and keys. Private bundles must match live disk geometry. For existing systems read [Upgrade](docs/INSTALL.en.md#upgrade), review System/Preboot, boot and ESP decisions independently and authorize host execution separately. PianoStatus reads `CHANGELOG.md` and `CHANGELOG.en.md` directly from main for notifications only. The tablet installer resolves release assets separately. Apple Software Update remains unsupported.

**Add or refresh the EFI entry from a computer.** For an installed macOS layout with healthy slot A and no interrupted install or update, enter bootloader Fastboot. Use a release with host-only startup and EFI confirmation before touch setup. The host checks both local files against the same tag’s GitHub metadata online before booting a temporary USB-only copy. EFI receives the original verified image components. No bundle is needed.

```sh
python3 tools/install update-installer --serial "$SERIAL" \
  --installer-image installer.img --installer-manifest installer-manifest.json
```

The default preview returns to Fastboot. Review the generation and available space, then repeat with `--execute` to publish only on `macos_esp`. The command leaves GPT, `boot_a`, `super` and `disk.img` unchanged. Reboot and choose “安装与更新” (Install and update) in UniXNU. EFI confirmation runs before touch setup. Missing calibration can still block touch if Android snapshots are unfinished. Keep rollback files and resolve the OTA in Android.

## Hardware verification for v2.0.0

On 2026-12-28 the owner tested a Xiaomi Pad 8 Pro (`piano`, BOE `p81 35-02-0b`, HyperOS `OS4.0.6.0.XPYCN`). Both runs preserved Android and macOS user data.

| Path | Result |
|---|---|
| `fastboot boot installer.img` | No flash writes to `boot_a`. `msmdrmfb` took over at 3200×2136 after 200 ms and the panel rails stayed on past 133 s. THP delivered its first frame in 124 ms. The PMIC RTC set UTC 6.37 s after boot. WCN7860 linked at PCIe Gen 3 ×2 and found more than 20 access points across 2.4 and 5 GHz. |
| Owner firmware | Read-only collection and verification covered all 17 files. The ESP update published `EFI/DARWIN/firmware/current/COMPLETE` and retained `previous/`. See [input checks](docs/BUILD.en.md#inputs) for OS3, OS4 and structural validation of later OTAs. |
| Keyless Option A | The six public files contained no vendor firmware. After adding local OS4 firmware on the host and verifying a private 28-file manifest, macOS 27.3 (`26C62`) booted on the first attempt. Adreno 830 ZAP passed PAS 13 and VPU35 passed PAS 9. Touch, keyboard, amplifiers and charging policy came up. |
| PianoStatus | Five signed `arm64e` suites passed, including English and Chinese menu bar tests at 1× and 2×. The owner confirmed spacing on the live desktop. Both GitHub changelogs returned HTTP 200. |

Hardware testing still excludes Wi-Fi downloads of GitHub release assets on untouched stock tablets with a 1970 clock, actual power loss during a FAT rename, CSOT panels and Global ROMs.

## Subsequent verification

**v2.1.0 (2026-12-28)**. BOE `35-02-0b` switched through five QSEED4 HiDPI modes. Captures show all three PianoStatus tabs over wallpaper and System Settings.

**Installer regression (PR #31, fixes #27, merged as `c66b6b1f94eb`)**. 599 host/KVM tests passed. Read-only RAM checks on CN 16+512 BOE (HyperOS `4.0.6.0.XPYCNXM`) resolved `01ca31b651fd` offline without `git`, read real `super` (`SUPER_HDR_FLAGS=0x1`) and extracted BOE touch and Wi-Fi firmware. With an outer `umask 077`, the real ARM64 kernel, `apfs.ko` and `apfs_vm.Local` created all 13 overlay and parent directories as `0755` on tmpfs while private directories stayed `0700`. These records leave v2.1.1 destructive fresh installation, reinstall and restore unverified.

## Earlier tablet measurements

These `piano` observations span different builds. Unreported dates, revisions and build variants remain unspecified. They do not qualify v2.0.0 as a whole.

| Test scope | Observations |
|---|---|
| [TurnipMetal 1.0.0](docs/METAL.en.md) · tablet | `metal-conformance` 358/358, `metal-rays` 411.6 M rays/s, `piano-metal-probe` 2664.8 GFLOPS. |
| Video and sensors · tablet | VideoToolbox 8K HEVC and six live HID thermal and battery readings. This establishes neither 8K60 nor ambient-light control. |
| Storage and wireless · tablet | UFS read/write 2131/1495 MB/s and a 2402 Mbps Wi-Fi link. Link rate differs from application throughput. |
| MiPPS · private builds | Observed 36–39 W. A separate `500a4b3a` run reached 34.2 W input at 80% charge and 5.952 A peak battery current. The 6 A profile took 65 ms to authenticate. Sustained 6 A input was not established. |
| 2026-12-27 · `500a4b3a` · 16 GB / 512 GB · paired v0.17.0 desktop and boot | 11520 MiB GPU, 1536 MiB WindowServer reserve, DCVS 1100 MHz, ACD on, Slumber wake 5.57 ms. `system` passed, `surface-sync`, `tg-barrier` and `pass-hazard` had 0/8, 0/22 and 0/4 failures, FP32 2654–2690 GFLOPS. One early GPU page fault caused no hang or reset. |

## Assisted installation

Confirm scope before using permitted assistants such as DeepSeek, Codex or Gemini. Project licensing policy excludes Anthropic and Claude. Give the assistant these instructions.

> Start at Phase 0 of the [runbook](docs/INSTALL-RUNBOOK.en.md). Report evidence and confirm the target and authorization for each device operation. Never handle private keys or bypass backups. Stop after host fresh or reinstall preview. Never confirm tablet writes on the owner’s behalf. Obtain separate update and restore approval. Preserve original records privately and share only minimal redacted excerpts.

## Upstream Projects & Credits

This port stands directly on top of three foundational open-source projects:

1. **[`yzddmr6/onepluspad-2pro-macos`](https://github.com/yzddmr6/onepluspad-2pro-macos)** (port based on `v0.11.0`, TurnipMetal 1.0.0 from `b3a3e7f5`)
   - Pure Linux + Docker XNU toolchain, fileset KernelCollection linker, ADT builder, system volume/signing/trustcache pipeline, installer framework, and shared SM8750 SoC driver architecture, TurnipMetal and the Adreno 830 driver.
2. **[`lenzhang/UniXNU-xiaomipad8pro`](https://github.com/lenzhang/UniXNU-xiaomipad8pro)** (referencing `v0.2.2`)
   - Xiaomi Pad 8 Pro (`piano`) hardware bring-up facts, DTS/ADT, kernel patches, and reference board drivers (NT36532E touch, Nanosic WN8030 keyboard cover, dual KTZ8866 backlight, quad FS19xx amplifiers, SC8541 / BQ27Z561 / SC96231, BOE/CSOT panel sequences, etc.).
3. **[Mesa](https://gitlab.freedesktop.org/mesa/mesa)** (Turnip, NIR, ir3, MIT)
   - The backend and the out-of-process shader compiler share one [Mesa commit](pins/mesa.lock.toml) and the [patch series](userland/metal/mesa/).

Additional references come from [`yzddmr6/linux-sm8750`](https://github.com/yzddmr6/linux-sm8750), [`slwyts/Project-SunUEFI`](https://github.com/slwyts/Project-SunUEFI) (SC8541 downshift BUSOCP guard, WN8030 cover sleep, and VA mic HPF restore), UniXNU, Droid-VM, and Mesa (Turnip). Full provenance is recorded in [NOTICE](NOTICE).

### Key Contributions in This Repository

Building on the three upstream foundations above, this repository contributes the following Xiaomi Pad 8 Pro (`piano`) integration and original enhancements:

- [PianoPower](drivers/soc/power/README.md) seeds `piano-power-policy=1` on desktop. Public keyless builds retain 5 V, eligible 9/12 V fixed PD, QC, 9 V PPS, limits and bypass. The SC8541 pump defaults off. With `piano-power-cp=1` and source and thermal admission, standard PPS 2:1 has a 5000 mA source budget ceiling. Only Xiaomi’s 5 A → 6 A MiPPS extension requires local `mipps_keys_local.h`, a compatible adapter and successful authentication for up to 6000 mA. `piano-power-mipps=0` disables authentication.
- Iris VPU 3.5 enables VideoToolbox by default. The 8-bit encode path supports 8K-class geometry and client-controlled low-latency rate control. Up to 16 sessions share block and throughput budgets. All kexts including platform and camera use `-Werror -Wframe-larger-than=2048` to limit individual frames. Total stack safety still needs review.
- **PianoStatus and PianoBootMailbox**
  - The PianoStatus Liquid Glass Control Center has three tabs. Overview offers a configurable boot switcher, Power shows power and both batteries, and Hardware shows the GPU. All three share the Next Boot banner.
  - Overview and Power mirror 80%, 85%, 100% and Bypass. Driver confirmation of a standard preset hides the redundant caption. Unavailable, custom or unselected, pending, error and timeout states retain left-aligned detail.
  - Menu bar readings have compact symmetric margins. “Uncapped · Max 1100 MHz” shows a GPU ceiling. The panel hides empty `--` detail rows and rows without a network interface. A named interface can remain visible at zero traffic. Unknown power is distinct from zero.
  - Measured input takes priority. The driver can combine Buck and pump power when qualified. Signed “Batt” means net battery power. Contract power is a rating. Never add pump ADC again.
  - Driver readback governs at launch. Login does not reapply preferences. When settings differ, choose “Restore saved setting · 80%” (value varies). The Hardware tab reports the registered plug-in read-only. Rotation lock is independent.
  - Confirm a one-shot Android A or Fastboot request. On PMIC `PPID 0x071`, Android uses the SDAM2 mailbox at `0x50` and Fastboot uses the restart reason at `0x48`. After a cancelled or failed restart, reopen the panel. If Next Boot still shows a target, select Cancel and verify clearance.
  - `piano-osk` distinguishes programmable mice from typing keyboards and suppresses unintended popups with a keyboard cover attached.
- **[TurnipMetal on piano](docs/METAL.en.md)**. The desktop includes one signed driver bundle and its compiler plug-in. The driver shares `gpu_abi.h` with the kernel, and the display and video encoder wait for GPU writes to the surfaces they read. GPU ABI is 2. Selector 7 submits work.
  - Input pre-wake is enabled by default. Touch asks for 734 MHz for up to 300 ms after the last event, subject to thermal and power limits.
  - Keep the kernel collection, driver, compiler and trust cache together. See [tablet acceptance and rollback](docs/METAL.en.md#tablet-acceptance-and-rollback).
- **Scheduling and thermals**. XNU uses the ARM64 EL0 `mach_absolute_time` fast trap, SM8750 6+2 Oryon topology, 12 MiB L2 ADT and WindowServer compositor clutch scheduling. `Sm8750Thermal` confines background work to the six-core cluster by default (`allClusters=0`). Display bandwidth follows active panel timing.
- **Services and storage**. `KeyStoreStandIn` supports handle `-6`. `image/disabled-jobs` and `project-links.sh` disable seven background jobs. Removing `k27-deny-exec` retains Spotlight, Applications, SMB and SSO. `NativeUfs` enables per-bank SMMU ASIDs, 150 ms Auto-Hibern8 (`AHIT=0xc96`) and hardware-coherent DMA.
- **Wireless and peripherals**. Wi-Fi uses AWDL A-MSDU, default STA power save and event-driven loops. Bluetooth GENI UART raises the RX watermark (`rx.depth / 2`) and gates `bt_kick()` on backpressure. Earlier measurements showed UART interrupts per BLE packet dropping from 1.60 to 1.000, 67% fewer `bluetoothd` context switches and 96% fewer idle wakeups. Desktop enables `Sm8750Camera` (`sm8750-camera=5`) and `Sm8750Torch` (`sm8750-torch=2`) by default and includes BOE touch Y correction and WN8030 multitouch fixes.

---

## Hardware Support Status

Verified device: Xiaomi Pad 8 Pro (`piano`, 16 GB RAM / 512 GB UFS, BOE panel `gpio100=1`).

✅ Measured on the BOE unit within the scope shown　🟡 Partially tested　⚪ Pending integration

| Status | Subsystem | Hardware & Implementation Notes |
| :---: | --- | --- |
| ✅ | Persistent and dual boot | Cold boot with HyperOS 4.0.6.0 v4 `boot_a`, UniXNU and `BOOT.BIN`, earlier PianoStatus switches to Android A / Fastboot and return to macOS on reboot were verified. The new boot-state suite passed on Darwin. Check Next Boot after cancelling a restart. |
| ✅ | Display and graphics | The keyless OS4 desktop ran at 3200×2136, 120 Hz with dual KTZ8866 backlights, zero underruns and zero faults. Earlier [TurnipMetal](docs/METAL.en.md) at `500a4b3a` completed 2515/2515 UBWC flips at 3200×2136, 120 Hz with zero underruns. Compare scaling in identical modes for public prebuilt linear QSEED and ordinary builds using OnePlus `DpuScaleLut.h`. `PianoBacklight` clamps zero nits to the lowest visible level on `piano`. TurnipMetal 1.1.0 registers 361 routine cases and four fault cases, pending device validation. Its memoryless pool keeps idle buffers for 15 s and drains under memory pressure. |
| 🟡 | Experimental USB-C DisplayPort | `sm8750-dp` defaults on for community testing. With no monitor attached, three consecutive boots and wake after `pmset displaysleepnow` passed. External monitors and full system sleep/wake (`pmset sleepnow`) remain unverified on hardware. If a USB-C adapter or dock disrupts boot, **unplug it first** and boot normally. Then use dual-boot Ubuntu or the RAM installer to edit `EFI/UniXNU/unixnu.toml` on `macos_esp`, or roll back to `v2.1.1`. In the `[[entry]]` with `id = "macos"`, **append ` sm8750-dp=0` inside the existing `args` quotes**. A duplicate `args` key can prevent the loader from parsing TOML. Only add `args = "sm8750-dp=0"` if the key is absent. The opt-out without rebuilding `BOOT.BIN` has been verified only in loader and driver code and has yet to be retested on hardware. |
| ✅ | Hardware video codec (Iris VPU 3.5) | `Sm8750Video` (`sm8750-video=6 sm8750-video-vt=1` with `vpu35_4v.mbn`) verified on hardware: PAS 9 auth, 10/10 collapse/resume cycles, and zero-copy VideoToolbox 1080p H.264 (311/212 fps) and 4K HEVC (213/172 fps) hardware encode & decode (retest `CVMetalTextureCache` and Core Image interoperability with TurnipMetal), with oversized stack frames eliminated across `Bringup::v3()`, `releaseResidentSession()`, and VT message handlers to prevent cold-boot `vn_rdwr` kernel stack overflows, plus `Sm8750VideoService.bundle` (read-only union mount at `/System/Library/Video/Plug-Ins` for sandboxed `VTDecoderXPCService`, `avc1`/`hvc1`/`av01` hardware decode verified on hardware), 16-session macroblock budgeting, multi-encoder sessions, HEIC tile decoding, quiet SMMU logs, and an `IOMalloc` arena ledger. |
| ✅ | Touchscreen (NT36532E) | `drivers/board/piano/touch`: default SPI2 **19.2 MHz** (`piano-touch-khz=19200`; under default `piano-touch-bus=0`, GENI failure falls back to bit-banged GPIO SPI on the same pins, while `--development --boot-arg piano-touch-khz=9600` manually lowers the GENI SPI clock) + GPIO100 dual-panel detection, BOE firmware `v0x13` + HW-CRC pass; pure native direct multi-touch by default (`piano-touch-mt=0`, 1–10 fingers on `PianoTouchScreen`, skipping unused `PianoTouchHID`, `piano-touch-mt=1` opt-in), preallocated HID report buffer reuse (`fScreenReportBuf`), and GPU slumber pre-wake before `handleReport()`; binds `displayUUID` via `NativeGopDisplay` publish notification with zero polling, and builds in `piano-touch-flip=2` for BOE Y-axis orientation. Public drivers can read verified owner firmware from the ESP. After display wake, the driver relearns stale matrix references to prevent phantom taps from residual pressed frames (#34). |
| ⚪ | Stylus | PR1 provides report and solver foundations only. The default remains `piano-touch-stylus=0`. BOE plane transposition on hardware and live HID Pen integration await PR2a/PR2b. |
| ✅ | WCN7860 | The OS4 desktop reported a 2402 Mbps link at −25 dBm on `en0`. `sm8750-wifi-ps=1` · `machdep.sm8750_wifi_ps`. Power save applies after association when eligible and is suppressed during AWDL. Bluetooth registered its H4 radio. Pairing and audio streaming remain untested on hardware. AirDrop preparation includes checking the `en0` parent, preparing the AirLink TX pool and defaulting to `PINPairingAirDrop = 0`. End-to-end transfers on `piano` remain unverified. |
| ✅ | Speakers & microphone | Four FourSemi FS19xx amps (local `fs19xx.fsm`) and the VA DMIC microphone work on hardware. Per-channel localization still awaits verification. |
| ✅ | [WN8030](drivers/board/piano/keyboard/README.md) | Three-slot pad. `piano-keyboard-backlight=50` (0–100) · `piano-keyboard-backlight-idle=30` (0–3600 s). Zero seconds disables idle shutoff. |
| ✅ | UFS / USB | Persistent APFS with DWC3. Role polling is capped at 250 ms when SPI 133 is unavailable or when wall-idle is enabled and the port is idle, unconfigured or link-asleep. Empty ports and eligible chargers normally debounce for 500 ms. Unconfigured PD can enter wall-idle directly. Non-PD exit takes 1000 ms. Confirmed data hosts exit immediately. Port numbers vary. |
| ✅ | Power and charging | `CHLS` charge limits, smart bypass and dual-pack telemetry work on the test tablet. Subject to safety checks, either of two conditions can trigger recoverable thermal bypass. Any battery temperature reading in `0 < T < 15 °C` or `45 ≤ T < 52 °C` is sufficient. Even at normal temperatures, reduced float voltage (raw `0x2007` value ≤ 4520, FV ≤ 4060 mV) also triggers bypass if either cell exceeds `FV - 30 mV`. `floorSync` confirms the idle 100 mA input limit. The `grouped-list` trace reports OS4 offers without authorizing higher current. |
| ✅ | Ambient light and rotation | `sm8750-sensors=4 sm8750-rotate=3 piano-touch-flip=2 piano-touch-rotate=1`. After loading the 318-entry, 338,483-byte sensor pack from the ESP, the owner confirmed automatic brightness in changing light, four-way gravity rotation and the pause with the keyboard cover attached. Check touch alignment separately in each orientation. |
| ✅ | HID | `Sm8750ThermalHidService` reports two CPU cluster and GPU temperatures (°C) and withdraws missing samples. `PowerHidService` reports pack temperature (°C), net current (A, positive into the pack) and voltage (V). Failed samples or charger resets withdraw all three until valid. |
| ✅ | Cover events and USB host | `Sm8750Sensors` watches `Sm8750DisplayFollow` and the `piano-keyboard-attached` and `piano-keyboard-hall` properties of `PianoKeyboard`. USB host shares SPI 133. Normal sessions have no fixed timeout and return the controller after confirmed detach or role loss. A mouse enumerated in 0.6 s with 1,400 interrupts and zero polls. USB 3.2 storage throughput remains untested. |
| 🟡 | Internal cameras and flash | Desktop enables `sm8750-camera=5` and `sm8750-torch=2`. The [camera driver](drivers/soc/camera/INTEGRATION.en.md) allocates 4 KiB L3 SMMU tables on demand. Internal camera capture remains unverified on hardware for this release. Earlier BOE [flash](drivers/soc/torch/README.en.md) tests passed `on/off/flash` including a hardware-timed 400 mA pulse. |
| ⚪ | Hexagon NPU | No verified inference path on macOS. The CDSP reservation overlaps the current sensor and audio allocations. |

On BOE and CSOT paths, startup geometry determines QSEED4 eligibility. Both full-panel `VIG0+VIG1 → LM0+LM1` (2×1600) and 4×800 qualify. The independent `DMA4+DMA5` hardware cursor requires four mixers. Two-mixer BOE defaults to `native-gop-display-hw-cursor=0` with a WindowServer-composited cursor and direct flips.

Basic Apple Account sign-in works (App Store downloads and iCloud sync remain unverified). The following SEP-dependent features remain unsupported: the **Find My Mac toggle**, Activation Lock (`mobileactivationd` is disabled), FileVault and iCloud Advanced Data Protection (ADP). `KeyStoreStandIn::fvVerify` uses real PBKDF2 to verify local passwords. Without an Apple hardware SEP, `piano` cannot provide SEP-backed `LocalPolicy`, `UIK`/`UCRT` or Device Owner Credentials. In `acm_fastsim` software mode, the native macOS ACM kext accepts credential context injection only through the private kernel-only `performCommandV3` interface. The project deliberately neither reverse-engineers ACM's private kernel credential interface nor injects credential contexts. There is no persistent hardware NVRAM controller. The reserved `macos_nvram` partition provides none, and `piano-persist.sh` replays only selected variables from Data.

The 0.11.0 AirDrop transfers were upstream results. AWDL code, a Wi-Fi link and Bluetooth H4 registration cannot establish transfer success. End-to-end AirDrop, Bluetooth pairing and audio on `piano` remain unverified. CSOT and Global hardware each need separate qualification.

---

## Default Account & Built-in Tools

These defaults apply to new Data without a custom recipe.

| Item | Default | Notes |
|---|---|---|
| Default admin user | **`admin`** | Administrator with auto-login enabled |
| Default password | **`admin`** | Change in System Settings → Users & Groups after first boot |
| ComputerName | `Xiaomi Pad 8 Pro (XXXX)` | LocalHostName is `Xiaomi-Pad-8-Pro-XXXX`. The suffix uses the last four Wi-Fi MAC digits or falls back to UUID-derived digits. |
| Menu bar | **`PianoStatus.app`** | CPU, memory, network, input or net battery power, protocol and temperature. Driver settings prevail. Restore explicitly if needed. Login never reapplies them. Check Next Boot after cancelling a restart. |
| Hardware and sensor tests | **`HardwareDiag.app`** / `hardware-diag` | Test touch, keys, display, audio, Wi-Fi and BLE in the app. Run `hardware-diag --json --bench` and inspect both `metal_test` and `storage_bench`. |

---

Change the default password immediately and disable automatic login separately. Custom tablet accounts also enable it. ESP updates preserve existing accounts. [Standalone graphics tests](userland/bench/README.en.md) need a separate build. The desktop includes `/opt/piano/libexec/piano-metal-probe`.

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

Review licensing, notices and source provision for each public candidate. Keep owner firmware, calibration, keyed products, Apple assets, linked kernel collections, trust caches, `BOOT.BIN`, APFS volumes, full bundles, identities and backups private.

<details>
<summary>Disclaimer (click to expand)</summary>

- This project is an experimental port provided "as is", without warranty of any kind.
- Unlocking the bootloader, booting third-party kernels, or modifying partitions carries risks of data loss or an unbootable device; always keep verified backups.
- This project is unaffiliated with Apple, Qualcomm, Xiaomi, or OnePlus, and distributes neither Apple binaries nor Xiaomi firmware images.

</details>
