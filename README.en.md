<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
<div align="center">

# Native macOS 27.3 on Xiaomi Pad 8 Pro (`piano`)

**Dual-boot with Android and run Alpine Linux and Docker inside macOS.**

[![version](https://img.shields.io/github/v/release/counhopig/xiaomipad-8pro-macos-linux)](https://github.com/counhopig/xiaomipad-8pro-macos-linux/releases)
![board](https://img.shields.io/badge/board-piano-465568)
![status](https://img.shields.io/badge/macOS%2027.3-TurnipMetal-blue)
![Gunyah Linux VM](https://img.shields.io/badge/Gunyah-Linux%20VM-147D74)
[![QQ Group](https://img.shields.io/badge/QQ%20Group-1138820925-12B7F5)](#community)
[![Buy Me a Coffee](https://img.shields.io/badge/Buy%20Me%20a%20Coffee-FFDD00?logo=buy-me-a-coffee&logoColor=black)](#support-the-project)
[![license](https://img.shields.io/badge/license-PolyForm_NC_AND_MITNC_1.1-blue)](LICENSE)

[中文](README.md) · [Quickstart](docs/HOW-TO-START.en.md) · [Install and recover](docs/INSTALL.en.md) · [Runbook](docs/INSTALL-RUNBOOK.en.md) · [Linux VM and Docker](docs/GUNYAH.en.md) · [Build guide](docs/BUILD.en.md) · [Release notes](CHANGELOG.en.md)

<img src="docs/images/piano-macos-hardware.jpg" width="720" alt="Xiaomi Pad 8 Pro running macOS 27.3 with the Xiaomi magnetic keyboard lit up">

*Owner photo · Backlit Xiaomi magnetic keyboard and live PianoStatus readings in the menu bar.*

</div>

## Core Highlights

- **Graphics and video** · TurnipMetal runs the 3200×2136 desktop at 120 Hz on Adreno 830. Iris VPU 3.5 accelerates VideoToolbox encoding and decoding.
- **Linux and Docker** · Run Alpine on Gunyah without root using an entitled `gh-linux` and `gh-nat`. Alongside VirtIO block and networking, attach a read-only disk (`--seed-ro`) or share a directory over read-only 9P2000.L (`--share-ro`).
- **Tablet hardware** · NT36532E ten-finger touch, WN8030 backlit magnetic keyboard, quad speakers, dual microphones, WCN7860 Wi-Fi, automatic brightness, four-way rotation and dual-cell charge limits with bypass.
- **Cameras** · Both cameras delivered 1080p NV12 at 30 fps on the BOE tablet in separate builds. The rear camera completed eight consecutive Photo Booth sessions on v2.4.6 RC2.
- **Native tools** · Monitor the tablet with PianoStatus, type with a docked, split or floating PianoTouchKeyboard, and test devices with HardwareDiag.
- **Dual boot** · Choose Android A for one boot. Eligible EFI System Partition (ESP) updates preserve Android user data and the macOS `Data` volume.

## Quick Start

> [!WARNING]
> **Four safety rules.** Stop on errors. Run only `tools/install preflight` and share the default redacted report with a chat assistant or in an issue. Omit images, bundles and `--show-serial`.
>
> 1. Never flash `boot_a` or `boot_b` or force a slot switch.
> 2. Never erase `userdata`, `super` or `metadata`.
> 3. Never run `fastboot flashing lock`.
> 4. Never delete unfamiliar GPT partitions.

> **Back up first.** A fresh install erases Android user data. Reinstalling erases macOS data. Even a RAM boot can write to disk. Keep personal files separately from verified, independently restorable copies of the stock GPT and matching `boot_a`, `init_boot_a` and `vendor_boot_a` off the tablet. Destructive installation, reinstallation and Android restore remain untested on hardware.

1. **Check the tablet.** Follow [Getting started](docs/HOW-TO-START.en.md) and the [runbook](docs/INSTALL-RUNBOOK.en.md) to verify `piano`, Fastboot serial and slot. Confirm unlock, a bootable Android A, completed OTA merge, ≥30% on both gauges and ≥3 GiB free RAM.
2. **Choose install or upgrade.** For a new install, download `installer.img` and `installer-manifest.json` from [one stable release](https://github.com/counhopig/xiaomipad-8pro-macos-linux/releases). Verify both published SHA-256 values and check board, version and image against the manifest. For an [upgrade](docs/INSTALL.en.md#upgrade), review System/Preboot, boot and ESP separately before authorizing host execution.
3. **Review writes.** Follow [Install and recover](docs/INSTALL.en.md) for temporary boot and erase scope. Only the owner should hold for two seconds on the tablet’s final confirmation screen. The installer assembles macOS 27.3 (26C62) locally from public components, required Apple restore files and firmware read from the device. Check macOS cold boot, Android A and slot health separately.

After host download, a [clean tablet install](docs/INSTALL.en.md#install-on-the-tablet) with six verified embedded files skips GitHub and the menu installer even online. It still needs network access to Apple restore assets and decryption material. Keep the verified image for `fastboot boot installer.img` or later host `update-installer`. Resume and updates may need GitHub.

**When data is preserved** · With the same macOS build, matching system and boot hook, and no forced `System` replacement, updates primarily refresh ESP boot files and leave LUN0 layout intact. PianoStatus only announces releases. On fresh installs and at boot after ESP-only upgrades, piano disables automatic downloads, macOS upgrades, system data and critical security updates, and Background Security Improvements in `/Library/Preferences/com.apple.SoftwareUpdate.plist`. CFPreferences forces these settings and requests checks off via `/Library/Managed Preferences/com.apple.SoftwareUpdate.plist`. macOS 27.3 (`26C62`) force-enrolls `autoCheckForUpdates`, so `softwareupdate --schedule` may still report checks on. To [opt out](docs/FAQ.en.md#how-do-i-check-for-and-install-updates), run `sudo touch /var/db/piano-allow-macos-updates` and reboot to remove piano’s policy and stop reapplying defaults.

[Experimental Wi-Fi OTA](docs/WIFI-OTA-DESIGN.en.md) offers strictly read-only SSH diagnostics (`write_provider=unsupported`, `can_stage=false`, `trial=NULL`). It cannot stage updates, write the ESP or boot NEXT.

<details>
<summary>Assisted installation prompt and build options</summary>

Confirm scope before using permitted assistants such as DeepSeek, Codex or Gemini. Project licensing policy excludes Anthropic and Claude. Give the assistant these instructions.

> Start at Phase 0 of the [runbook](docs/INSTALL-RUNBOOK.en.md). Report evidence and confirm the target and authorization for each device operation. Never handle private keys or bypass backups. Stop after host fresh or reinstall preview. Never confirm tablet writes on the owner’s behalf. Obtain separate update and restore approval. Preserve original records privately and share only minimal redacted excerpts.

The [build guide](docs/BUILD.en.md) separates six public files, the installer and manifest, and private owner builds. Public assets omit Apple material, proprietary firmware and keys. Private bundles must match live disk geometry. See [tablet clock and download requirements](docs/INSTALL.en.md#install-on-the-tablet).

Agents and reviewers must use isolated keyless inputs. Private owner builds may automatically read and hash local key material. See [build options](docs/BUILD.en.md). `boot` and `desktop` reset after 300 seconds by default. Pass `--reset-after 0` for continuous use. `bundle` sets this internally and rejects the external option.

</details>

## Hardware Support Status

**Reference device for earlier tests (v2.4.9)** · Xiaomi Pad 8 Pro (`piano`, 16 GB / 512 GB, BOE `gpio100=1`). CSOT, other capacities, Global hardware and Global ROMs each need separate testing. These historical results do not cover the v2.5.0 candidate, which awaits device testing.

| Subsystem | Status | Tested scope and limits |
|---|---|---|
| Persistent dual boot | Tested | Cold boot on HyperOS 4.0.6.0 and one-shot Android A or Fastboot with return on reboot worked. After a cancelled or failed restart, reopen PianoStatus and clear any remaining target. |
| Display and [TurnipMetal](docs/METAL.en.md) | Tested | The keyless OS4 desktop ran at 3200×2136 and 120 Hz without underruns or faults. The 361 routine and four fault cases in 1.1.0 await tablet validation. |
| [USB-C DisplayPort](drivers/soc/dp/README.en.md) | Experimental | Enabled by default. Three boots and display wake passed without a monitor, while external displays and full sleep/wake remain untested (see recovery below). |
| [Iris VPU 3.5](drivers/soc/video/README.md) | Tested | VideoToolbox passed H.264 and HEVC encode/decode and AV1 decode. Retest texture cache and Core Image interoperability with TurnipMetal. |
| [NT36532E touch and pen](drivers/board/piano/touch/README.md) | Partial | BOE supports 1–10 direct touches. Pen input defaults off with optional mouse events and unverified HID Pen support. SC96231 hardware is probe-only. Power arbitration and shutdown on fault are host models. Boot Hall readings and pen input do not establish wireless charging. There is no charging switch. |
| [WCN7860 Wi-Fi](drivers/soc/wifi/Sm8750Wifi/README.md) and [Bluetooth](drivers/soc/bluetooth/README.md) | Partial | Wi-Fi connected and Bluetooth H4 registered. Pairing, audio streaming and end-to-end AirDrop remain untested. |
| Speakers and microphones | Tested | Four FS19xx amps and VA digital microphone input work. Per-channel localization remains unverified. |
| [WN8030 magnetic keyboard](drivers/board/piano/keyboard/README.md) | Tested | Three-slot trackpad and adjustable backlight at 50% by default with a 30-second idle timeout. |
| [UFS](drivers/soc/ufs/README.md) and USB host | Tested | Persistent APFS works and a USB mouse enumerated in 0.6 s. USB 3.2 storage throughput remains untested and port numbers vary. |
| [Power and dual-cell charging](drivers/soc/power/README.md) | Partial | Charge limits, smart bypass and dual-pack readings work. The initial 67 W MiPPS probe (#253) and parallel buck unloading before constant-voltage charging (#256) passed host tests only and await hardware retesting. |
| ALS, rotation and HID | Tested | Automatic brightness works and attaching the keyboard pauses four-way rotation (check touch alignment in each orientation). HID withdraws invalid temperature, current and voltage readings. |
| [Internal cameras](drivers/soc/camera/INTEGRATION.en.md) and [flash](drivers/soc/torch/README.en.md) | Partial | Rear S5KJN1 on RC2 (8/8 sessions) and front OV32D40 on v2.4.5 (153 frames) both stopped with `clean=1`. Earlier BOE tests passed on/off and a timed 400 mA flash. |
| [Gunyah virtualization](docs/GUNYAH.en.md) | Standalone | Alpine and Docker ran on hardware with `gh-linux` and `gh-nat`, with `--share-ro` verified in Stage 16. Both tools are excluded from the default bundle. |
| Hexagon NPU | Unavailable | No verified macOS inference path. The CDSP reservation overlaps sensor and audio allocations. |

> [!IMPORTANT]
> **If boot fails with a USB-C adapter or dock, unplug it first.** Boot normally, then use dual-boot Ubuntu or the RAM installer to edit `EFI/UniXNU/unixnu.toml` on `macos_esp`, or roll back to `v2.1.1`. In the `[[entry]]` with `id = "macos"`, **append ` sm8750-dp=0` inside the existing `args` quotes**. Add `args = "sm8750-dp=0"` only if absent. Duplicate keys can break parsing. This opt-out without rebuilding `BOOT.BIN` has only been checked in code.

### Known Boundaries

- **[Goodix fingerprint](docs/FAQ.en.md)** results lack proof of origin. [Native Touch ID](SECURITY.en.md) (Route C) defaults off. Explicit AKS receipt acceptance cannot dismiss the lock screen. Route B defaults off and covers only `sudo` in the owner’s local GUI session with password fallback. It provides neither screen unlock nor SEP protection. **Never upload private files or raw diagnostics.**
- **Apple Account** sign-in works. App Store downloads and iCloud sync remain unverified. Without an Apple hardware SEP, Find My Mac, Activation Lock, FileVault and iCloud Advanced Data Protection (ADP) are unsupported. If administrator prompts fail after an upgrade that preserves Data, check the software SecureToken as described in the [FAQ](docs/FAQ.en.md#how-do-i-approve-a-third-party-arm64-app-with-gatekeeper).
- **NVRAM** has no persistent hardware controller. The reserved `macos_nvram` partition provides none. `piano-persist.sh` replays only selected variables from Data.
- **Wireless** · AirDrop transfers in 0.11.0 were upstream results. AWDL, Wi-Fi association and Bluetooth H4 registration do not establish transfers, pairing or audio on this tablet.

## Default Account & Built-in Tools

These defaults apply to new Data without a custom recipe. See [Getting started](docs/HOW-TO-START.en.md) for accounts and tools.

| Item | Default | Notes |
|---|---|---|
| Administrator | **`admin` / `admin`** | Auto-login is on. Change the password immediately in System Settings → Users & Groups. |
| ComputerName | `Xiaomi Pad 8 Pro (XXXX)` | LocalHostName is `Xiaomi-Pad-8-Pro-XXXX`. The suffix uses the last four Wi-Fi MAC digits or falls back to UUID-derived digits. |
| Menu bar | **`PianoStatus.app`** | Power, hardware, Next Boot and the on-screen keyboard |
| On-screen keyboard | **`PianoTouchKeyboard`** | Docked, landscape-only split or desktop-only floating. Trackpad mode returns to docked. |
| Hardware and sensor tests | **`HardwareDiag.app`** / `hardware-diag` | Test touch, keys, display, audio, Wi-Fi and BLE in the app. Run `hardware-diag --json --bench` and inspect both `metal_test` and `storage_bench`. |

Change the default password immediately and disable automatic login separately. Custom tablet accounts also enable it. ESP updates preserve existing accounts. [Standalone graphics tests](userland/bench/README.en.md) need a separate build. The desktop includes `/opt/piano/libexec/piano-metal-probe`.

## Engineering Highlights & Verification History

<details>
<summary>Graphics, power, scheduling and local authentication</summary>

- **TurnipMetal** · [Upgrade or roll back](docs/METAL.en.md) the kernel collection, driver, compiler and trust cache together. Display and video encoding wait for GPU writes to the surfaces they read. Thermal and power limits constrain touch pre-wake. Compare public linear QSEED and ordinary OnePlus filter tables in identical modes.
- On BOE and CSOT paths, startup geometry determines QSEED4 eligibility. Both full-panel `VIG0+VIG1 → LM0+LM1` (2×1600) and 4×800 qualify. The independent `DMA4+DMA5` hardware cursor requires four mixers. Two-mixer BOE defaults to `native-gop-display-hw-cursor=0` with a WindowServer-composited cursor and direct flips.
- [PianoPower](drivers/soc/power/README.md) seeds `piano-power-policy=1` on desktop. Public keyless builds retain 5 V, eligible 9/12 V fixed PD, QC, 9 V PPS, limits and bypass. The SC8541 pump defaults off. With `piano-power-cp=1` and source and thermal admission, standard PPS 2:1 has a 5000 mA source budget ceiling. Only Xiaomi’s 5 A → 6 A MiPPS extension requires local `mipps_keys_local.h`, a compatible adapter and successful authentication for up to 6000 mA. `piano-power-mipps=0` disables authentication.
- Iris VPU 3.5 enables VideoToolbox by default. The 8-bit encode path supports 8K-class geometry and client-controlled low-latency rate control. Up to 16 sessions share block and throughput budgets. All kexts including platform and camera use `-Werror -Wframe-larger-than=2048` to limit individual frames. Total stack safety still needs review.
- **Scheduling** · XNU uses the 6+2 Oryon topology and defaults background work to the six-core cluster. Turbo is limited on the first sample at or above 94°C. Charging supervision prevents idle sleep. Cancellation before suspend does not count as a sleep cycle.
- **Authentication** · Personal desktop builds with `--fingerprint-helpers` only stage tools. Activation and enrollment are separate. `piano-fp-cli doctor` checks metadata and `validate-assets.pl --report` checks 16 same-device, same-firmware files offline. Neither proves live matching. The optional [four-file tablet snapshot](docs/FAQ.en.md#why-is-touch-id-missing-from-system-settings-on-piano) stays on private Data and cannot satisfy the manual installer.
- **Local credentials** · PBKDF2 verifies local passwords and `mobileactivationd` is disabled. SEP-backed `LocalPolicy`, `UIK`/`UCRT` and Device Owner Credentials are unavailable. In `acm_fastsim` mode, `aks_fv_verify_user_opts` records context credentials via `performCommandV3` only after 100,000-round PBKDF2 and bound-token verification succeed with a valid 16-byte ACM handle.

</details>

<details>
<summary>Earlier tablet measurements · TurnipMetal, video, UFS, Wi-Fi and charging</summary>

These observations span different builds and do not qualify any release as a whole.

| Test scope | Observations |
|---|---|
| [TurnipMetal 1.0.0](docs/METAL.en.md) · tablet | `metal-conformance` 358/358, `metal-rays` 411.6 M rays/s, `piano-metal-probe` 2664.8 GFLOPS. |
| Video and sensors · tablet | VideoToolbox 8K HEVC and six live HID thermal and battery readings. This establishes neither 8K60 nor ambient-light control. |
| Storage and wireless · tablet | UFS read/write 2131/1495 MB/s and a 2402 Mbps Wi-Fi link. Link rate differs from application throughput. |
| MiPPS · private builds | Observed 36–39 W. A separate `500a4b3a` run reached 34.2 W input at 80% charge and 5.952 A peak battery current. The 6 A profile took 65 ms to authenticate. Sustained 6 A input was not established. |
| 2026-12-27 · `500a4b3a` · 16 GB / 512 GB · paired v0.17.0 desktop and boot | 11520 MiB GPU, 1536 MiB WindowServer reserve, DCVS 1100 MHz, ACD on, Slumber wake 5.57 ms. `system` passed, `surface-sync`, `tg-barrier` and `pass-hazard` had 0/8, 0/22 and 0/4 failures, FP32 2654–2690 GFLOPS. One early GPU page fault caused no hang or reset. |

</details>

<details>
<summary>v2.0.0 through v2.4.6 · Device and host validation</summary>

- **v2.0.0** · The BOE tablet booted the RAM installer with touch and separately booted macOS 27.3 (26C62) using six public keyless files and 17 local firmware files. Both preserved data. Wi-Fi downloads on untouched tablets with a 1970 clock and actual power loss during FAT rename remain untested.
- **v2.1.0–v2.1.1** · BOE switched through five QSEED4 HiDPI modes. Installer regression passed 599 host/KVM tests and read-only touch and Wi-Fi firmware extraction on hardware. No destructive test ran.
- **v2.2.0–v2.3.0** · BOE booted and woke the display without a monitor. `aa27c10c` logged 1,493 compressed flips without underruns and `b921c014` completed 538/538. Color accuracy, external displays, two-finger keyboard scrolling and full release rollback remained unverified.
- **v2.4.0–v2.4.5** · Changes covered wireless power management, keyboard layouts and boot-state checks. Gunyah added read-only disks and directories for Alpine and Docker. Stage 16 verified read-only 9P2000.L sharing on hardware at `f51fb109`. The full current dual-mount recipe remains unverified on the tablet.
- **v2.4.6** · On BOE RC2 (`ea008a79`), `hardware-diag --json` passed 12/12 checks. The screen was locked, so interactive camera switching and the Bluetooth permission prompt in HardwareDiag remain unverified on this build. See the [release history](CHANGELOG.en.md).

</details>

## Upstream Projects & Credits

We thank the following three projects and the [upstream sponsors](SPONSORS.md).

1. **[`yzddmr6/onepluspad-2pro-macos`](https://github.com/yzddmr6/onepluspad-2pro-macos)** (port based on `v0.11.0`, TurnipMetal 1.0.0 from `b3a3e7f5`)
   - Pure Linux + Docker XNU toolchain, fileset KernelCollection linker, ADT builder, system volume/signing/trustcache pipeline, installer framework, and shared SM8750 SoC driver architecture, TurnipMetal and the Adreno 830 driver.
2. **[`lenzhang/UniXNU-xiaomipad8pro`](https://github.com/lenzhang/UniXNU-xiaomipad8pro)** (referencing `v0.2.2`)
   - Xiaomi Pad 8 Pro (`piano`) hardware bring-up facts, DTS/ADT, kernel patches, and reference board drivers (NT36532E touch, Nanosic WN8030 keyboard cover, dual KTZ8866 backlight, quad FS19xx amplifiers, SC8541 / BQ27Z561 / SC96231, BOE/CSOT panel sequences, etc.).
3. **[Mesa](https://gitlab.freedesktop.org/mesa/mesa)** (Turnip, NIR, ir3, MIT)
   - The backend and the out-of-process shader compiler share one [Mesa commit](pins/mesa.lock.toml) and the [patch series](userland/metal/mesa/).

Additional references come from [`yzddmr6/linux-sm8750`](https://github.com/yzddmr6/linux-sm8750), [`slwyts/Project-SunUEFI`](https://github.com/slwyts/Project-SunUEFI) (SC8541 downshift BUSOCP guard, WN8030 cover sleep, and VA mic HPF restore), UniXNU, Droid-VM, and Mesa (Turnip). Full provenance is recorded in [NOTICE](NOTICE).

Before contributing, read the [contribution guide](CONTRIBUTING.en.md) and [agent workflow](AGENTS.md).

## Community

Join the Xiaomi Pad 8 Pro native macOS community group to share build tips, hardware test reports, and daily-use feedback:

- **QQ Group**: **`1138820925`**

<div align="center">
  <img src="docs/images/qq-group.jpg" width="260" alt="Xiaomi Pad 8 Pro macOS QQ Group 1138820925" />
</div>

## Support the Project

This project is source-available and free for personal, noncommercial use, maintained and tested on hardware in the author's spare time. If you find it useful, voluntary tips are welcome (tips are strictly optional and include no commercial license or support SLA):

- **[Buy Me a Coffee](https://buy.stripe.com/5kQ14o0yt6eX7zk9z04F200)** (via Stripe checkout; accepts **WeChat Pay, Alipay, cards, and Apple Pay**, HK$25 per cup with adjustable quantity)

### Supporters

Thank you to the following supporters for voluntarily backing this project (for anonymity or name changes, please reach out via a GitHub issue or the community group):

- 明夷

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
