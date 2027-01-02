<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
<div align="center">

# Native macOS 27.3 on Xiaomi Pad 8 Pro (`piano`)

**Dual-boot with Android (optional Linux reserve), embedded offline installer, and Alpine Linux & Docker inside macOS.**

[![version](https://img.shields.io/github/v/release/counhopig/xiaomipad-8pro-macos-linux)](https://github.com/counhopig/xiaomipad-8pro-macos-linux/releases)
![board](https://img.shields.io/badge/board-piano-465568)
![status](https://img.shields.io/badge/macOS%2027.3-TurnipMetal%201.1.0-blue)
![Gunyah Linux VM](https://img.shields.io/badge/Gunyah-Linux%20VM-147D74)
[![QQ Group](https://img.shields.io/badge/QQ%20Group-1138820925-12B7F5)](#community)
[![Buy Me a Coffee](https://img.shields.io/badge/Buy%20Me%20a%20Coffee-FFDD00?logo=buy-me-a-coffee&logoColor=black)](#support-the-project)
[![license](https://img.shields.io/badge/license-PolyForm_NC_AND_MITNC_1.1-blue)](LICENSE)

[中文](README.md) · [Quickstart](docs/HOW-TO-START.en.md) · [Install and recover](docs/INSTALL.en.md) · [Runbook](docs/INSTALL-RUNBOOK.en.md) · [Linux VM and Docker](docs/GUNYAH.en.md) · [Build guide](docs/BUILD.en.md) · [Release notes](CHANGELOG.en.md)

<img src="docs/images/piano-macos-hardware.jpg" width="720" alt="Xiaomi Pad 8 Pro running macOS 27.3 with the Xiaomi magnetic keyboard lit up">

*Owner photo · Backlit Xiaomi magnetic keyboard and live PianoStatus readings in the menu bar.*

</div>

## Quick Start

> [!WARNING]
> **Four safety rules.** Stop on errors. Run only `tools/install preflight` and share the default redacted report with a permitted assistant or in an issue. Omit images, bundles and `--show-serial`.
>
> 1. Never flash `boot_a` or `boot_b` or force a slot switch.
> 2. Never erase `userdata`, `super` or `metadata`.
> 3. Never run `fastboot flashing lock`.
> 4. Never delete unfamiliar GPT partitions.

> **Back up first.** A fresh install erases Android user data, reinstalling erases macOS data, and even a RAM boot can write to disk. Keep personal files separately from verified, independently restorable copies of the stock GPT and matching `boot_a`, `init_boot_a` and `vendor_boot_a` off the tablet. Destructive installation, reinstallation and Android restore remain untested on hardware.

1. **Check the tablet and backup.** Follow [Getting started](docs/HOW-TO-START.en.md), [preparation](docs/INSTALL.en.md#preparation) and the [runbook](docs/INSTALL-RUNBOOK.en.md) to verify `piano`, Fastboot serial and slot. Confirm unlock, bootable Android A, completed OTA merge, ≥30% on both gauges and ≥3 GiB free RAM.
2. **Download or upgrade.** For a new install, download `installer.img` and `installer-manifest.json` from [one stable release](https://github.com/counhopig/xiaomipad-8pro-macos-linux/releases) and verify both SHA-256 values. For an existing install, review [upgrade routes](docs/INSTALL.en.md#upgrade) (System/Preboot, boot hook and ESP) before separate approval.
3. **Confirm writes on the tablet.** After temporary boot, only the owner should hold for two seconds to start writes. After host download, a [clean tablet install](docs/INSTALL.en.md#install-on-the-tablet) with six verified embedded files skips GitHub and the menu installer even online, trying `www.apple.com.cn` first for clock sync; Apple restore assets and decryption material still need network access. Verify macOS cold boot, Android A and slot health separately.

**Software Update policy** · By default, piano disables automatic macOS updates, protects its managed plist with `UF_IMMUTABLE` (`uchg`) against `ManagedClient` refresh, and conditionally disables `softwareupdated` / `SoftwareUpdateNotificationManager` while clearing FollowUp badge state (`26C62` still force-enrolls `autoCheckForUpdates`). See the [FAQ](docs/FAQ.en.md#how-do-i-check-for-and-install-updates) for opt-out (`sudo touch /private/var/db/piano-allow-macos-updates` and reboot) and full details.

<details>
<summary>Assisted installation prompt and defaults</summary>

Confirm scope before using permitted assistants such as DeepSeek, Codex or Gemini. Project licensing policy excludes Anthropic and Claude.

> Start at Phase 0 of the [runbook](docs/INSTALL-RUNBOOK.en.md). Report evidence and confirm the target and authorization for each device operation. Never handle private keys or bypass backups. Stop after host fresh or reinstall preview. Never confirm tablet writes on the owner’s behalf. Obtain separate update and restore approval. Preserve original records privately and share only minimal redacted excerpts.

New Data defaults to administrator **`admin` / `admin`** (auto-login on; change the password immediately and disable auto-login separately). Agents and reviewers must use isolated keyless inputs; private owner builds may automatically read and hash local key material. `boot` and `desktop` reset after 300 s by default (pass `--reset-after 0` for continuous use; `bundle` sets this internally and rejects the external option). See the [build guide](docs/BUILD.en.md).

</details>

## Hardware Support Status

**Reference unit and baseline** · Xiaomi Pad 8 Pro (`piano`, 16 GB / 512 GB, BOE `gpio100=1`, HyperOS `OS4.0.6.0.XPYCN` / macOS 27.3 `26C62`). CSOT, other capacities, Global hardware and Global ROMs each need separate testing. The latest released baseline is `v2.5.0`; the table below distinguishes live-tested, host-tested and pending status including subsequent `dev` changes.

| Subsystem | Status | Tested scope and limits |
|---|---|---|
| Persistent dual-/tri-boot & recovery | Tested | Cold boot on HyperOS 4.0.6.0 and one-shot Android A or Fastboot with return worked. On 3-OS layouts, installer pruning exempts only valid `linux_rootfs` paths; malformed paths fail closed and keep `confirmed-installer.json`. |
| Display and [TurnipMetal](docs/METAL.en.md) | Tested | TurnipMetal 1.1.0 (GPU ABI 2) ran the keyless OS4 desktop at 3200×2136, 120 Hz with zero underruns or faults, 5 HiDPI modes and QSEED4; its 361+4 conformance cases await a full tablet sweep. |
| [USB-C DisplayPort](drivers/soc/dp/README.en.md) | Experimental | Hotplug defaults on. Three boots and display wake passed without a monitor; external displays and full sleep/wake remain untested (see recovery below). |
| [Iris VPU 3.5](drivers/soc/video/README.md) | Tested | VideoToolbox passed H.264/HEVC encode/decode and AV1 decode. Retest texture cache and Core Image interop with TurnipMetal. |
| [NT36532E touch and pen](drivers/board/piano/touch/README.md) | Partial | BOE supports 1–10 direct touches. Pen defaults off (optional mouse events, HID Pen unverified); SC96231 is probe-only, power arbitration is host-modeled, no charging switch. |
| [WCN7860 Wi-Fi](drivers/soc/wifi/Sm8750Wifi/README.md) and [Bluetooth](drivers/soc/bluetooth/README.md) | Partial | Reserves 16 control TX cookies and 4 TCL slots for EAPOL/EAP with read-only `machdep.sm8750_wifi_txstats` and default-off `sm8750-wifi-peerflush=1`. Bluetooth H4 registered; pairing, audio and end-to-end AirDrop remain untested. |
| Speakers and microphones | Tested | Four FS19xx amps and dual VA digital mics work. Per-channel localization remains unverified. |
| [WN8030 magnetic keyboard](drivers/board/piano/keyboard/README.md) | Tested | Three-slot trackpad, 80 ms tap deferral and 50% default backlight (30 s idle off). `piano-keyboard-auth` defaults enabled (`1`) when `/chosen/piano-cover-auth` is absent (override with `piano-keyboard-auth=0` or DT property); session lifecycle is host-tested only with no live backend bundled. |
| [UFS](drivers/soc/ufs/README.md) and USB host | Tested | Persistent APFS and USB mouse (0.6 s enum) work; USB 3.2 storage throughput awaits testing. Default-off `native-ufs-rpmb-ro=0` read-only LU `0xC4` RPMB boundary is host-tested only with no write policy relaxed. |
| [Power and dual-cell charging](drivers/soc/power/README.md) | Partial | Limits, smart bypass and dual-pack readings work. Public builds default to pump off; unlisted firmware promotes dynamically to `probe-os4` after two clean `os4-candidate` rounds (revoked on contradiction). Xiaomi 67 W / 6 A MiPPS needs private keys and hardware retest. |
| ALS, rotation and HID | Tested | Automatic brightness and four-way rotation work (pauses with cover attached; check touch alignment per angle). HID withdraws invalid temp, current and voltage readings. |
| [Internal cameras](drivers/soc/camera/INTEGRATION.en.md) and [flash](drivers/soc/torch/README.en.md) | Partial | Rear S5KJN1 (8/8 Photo Booth rounds) and front OV32D40 (153 frames) stopped with `clean=1`; BOE passed on/off and 400 mA timed flash. |
| [Touch ID / Goodix biometrics](docs/FAQ.en.md#why-is-touch-id-missing-from-system-settings-on-piano) | Opt-in / Exp | Route B covers local GUI `sudo` only. Route C (`piano-fp=1 piano-fp-native=1`) publishes `/arm-io/mesa`, read-only handshake and `0x52`/`0x50`/`0x54`/`0x2e`/`0x41`/`0x38`/`0x3a` zero-enrolled queries, 7-span low32 memory with XNU radix lookup, framed `cmd 1113→1111` synthesis with `GF_GROUP=0`, and KeyStore selector 42 window refresh; no ACM/login bridge, and end-to-end Settings enrollment/unlock remain unverified. |
| [Gunyah virtualization](docs/GUNYAH.en.md) | Standalone | Alpine and Docker ran on hardware with `gh-linux` and `gh-nat`, `--share-ro` verified in Stage 16, optional `--seed-ro` and `--data-disk`. Excluded from the default bundle. |
| Hexagon NPU | Unavailable | No verified macOS inference path. CDSP reservation overlaps sensor and audio allocations. |

> [!IMPORTANT]
> **If boot fails with a USB-C adapter or dock, unplug it first.** Boot normally, then edit `EFI/UniXNU/unixnu.toml` on `macos_esp` from dual-boot Ubuntu or the RAM installer (or roll back to `v2.1.1`). In the `[[entry]]` with `id = "macos"`, **append ` sm8750-dp=0` inside the existing `args` quotes**; add `args = "sm8750-dp=0"` only if absent. Duplicate keys can break parsing. This opt-out without rebuilding `BOOT.BIN` has only been checked in code.

### Default Account & Built-in Tools

Defaults apply to new Data without a custom recipe; see [Getting started](docs/HOW-TO-START.en.md). ESP updates keep existing accounts. [Standalone graphics tests](userland/bench/README.en.md) need a separate build.

| Item | Default | Notes |
|---|---|---|
| Administrator | **`admin` / `admin`** | Auto-login on. Change the password immediately in System Settings → Users & Groups. |
| ComputerName | `Xiaomi Pad 8 Pro (XXXX)` | LocalHostName is `Xiaomi-Pad-8-Pro-XXXX` (last four Wi-Fi MAC digits, or UUID-derived). |
| Menu bar | **`PianoStatus.app`** | Power, hardware, Next Boot and the on-screen keyboard. |
| On-screen keyboard | **`PianoTouchKeyboard`** | Docked, landscape split or desktop floating; trackpad mode returns to docked. |
| Hardware diagnostics | **`HardwareDiag.app`** / `hardware-diag` | Tests touch, keys, display, audio, Wi-Fi and BLE; `--json --bench` adds `metal_test` and `storage_bench`. |

## Core Highlights

- **TurnipMetal 1.1.0 & Iris VPU 3.5** · Adreno 830 drives the 3200×2136 desktop at 120 Hz; Iris VPU 3.5 accelerates VideoToolbox H.264/HEVC encode/decode and AV1 decode.
- **Offline-first embedded installer** · `installer.img` embeds and SHA-256-verifies all six keyless public artifacts, skips GitHub and the menu installer on fresh installs even online, prefers `www.apple.com.cn` for clock sync, and prunes 3-OS layouts safely.
- **Gunyah Linux VM & Docker** · Run Alpine unprivileged via entitled `gh-linux` and `gh-nat` with read-only `--seed-ro`, `--share-ro` and optional persistent `--data-disk`.
- **Power, Wi-Fi & keyboard engineering** · Dynamic `probe-os4` detection removes the need for a per-firmware ADSP allowlist, 2.4 GHz control TX reserves and `txstats` prevent handshake starvation, and WN8030 adds a default-off offline auth session lifecycle.
- **Daily-driver tablet stack** · Ten-finger touch, backlit magnetic keyboard, quad speakers and dual mics, auto-brightness, four-way rotation, cameras and flash, plus `PianoStatus` / `PianoTouchKeyboard` / `HardwareDiag`.
- **Cross-platform tooling** · Standard assembly runs on x86_64 Linux + KVM; experimental native `aarch64` Linux offline assembly uses `tools/prepare-arm64-kit` to prepare the 14-file `inputs/kit/`.

## Dual- & Tri-Boot Install & Upgrade

| Operation | Android user data | macOS Data | What changes |
|---|---|---|---|
| Compatible same-build update | **Kept** | **Kept** | Primarily updates ESP when both volumes, root code and hook match and replacement is not forced. |
| Cross-build macOS upgrade (host only) | **Kept** | **Kept** | Replaces APFS `System` / `Preboot` and updates ESP; keeps `Data`, `VM` and LUN0 layout. |
| Reinstall macOS only | **Kept** (Linux too, if present) | **Erased** | Rewrites the `macos` partition with a fresh macOS install. |
| Local fresh install | **Erased** | — | Starts only on stock layout, repartitions and erases `userdata` and `metadata`. |
| Restore stock Android | **Erased** | **Erased** | Restores stock GPT, erases `userdata` / `metadata` and removes macOS and Linux partitions. |

- **Dual vs tri-boot** · Both `android-macos` and `android-linux-macos` require ≥16 GiB Android data, ≥64 GiB macOS, 1 GiB ESP and 8 MiB NVRAM (tri-boot adds ≥68 GiB Linux including a 60 GiB root). Installer pruning exempts only valid `linux_rootfs` rooted paths and fails closed on malformed ones. See [upgrade and recovery](docs/INSTALL.en.md#upgrade).
- **Updates & boundaries** · PianoStatus only announces versions; host `update-installer` can add a missing menu entry. See the [update policy FAQ](docs/FAQ.en.md#how-do-i-check-for-and-install-updates) for default protection. [Experimental Wi-Fi OTA](docs/WIFI-OTA-DESIGN.en.md) is read-only SSH diagnostics (`write_provider=unsupported`, `can_stage=false`, `trial=NULL`).
- **Host & ARM64 assembly** · Standard prebuilt and source assembly live in the [build guide](docs/BUILD.en.md); native `aarch64` Linux uses `tools/prepare-arm64-kit` for `inputs/kit/` ([pinned inputs](pins/README.en.md)).

## Safety & Non-SEP Boundaries

Full threat model and entitlement rules live in [Security](SECURITY.en.md).

- **No Apple hardware SEP** · Find My Mac, Activation Lock, FileVault and iCloud ADP are unsupported, with no persistent hardware NVRAM (`macos_nvram` is reserved only). Software `acm_fastsim=1` and `KeyStoreStandIn` (including always-enabled selector 42 pure password verification with 16-slot real-UID backoff isolation) carry no hardware security guarantees.
- **Biometrics (Route B & C)** · Both default off and public builds carry zero Goodix firmware, TA or models; Goodix results lack Apple SEP attestation. Route B covers local `sudo` only; Route C has no ACM/login bridge, and end-to-end Settings enrollment/unlock remain unverified.
- **RPMB & keyboard auth boundaries** · `UfsRpmbSession.h` (`native-ufs-rpmb-ro=0`) is a read-only LU `0xC4` session boundary and slot escrow only (zero `*Rpmb*` exports, no relaxed write policy); `PianoKeyboard` defaults `piano-keyboard-auth` to `1` when `/chosen/piano-cover-auth` is absent (disable with `piano-keyboard-auth=0` or DT property; no live backend bundled).
- **Privacy & zero-secret rules** · Never share raw diagnostics, serials, backups, firmware, Apple payloads, keyed artifacts or `mipps_keys_local.h`; report redacted Goodix status only.
- **Wireless & cloud services** · Basic Apple Account sign-in works; App Store downloads, iCloud sync, Bluetooth pairing/audio and end-to-end AirDrop remain untested. If administrator prompts fail after an upgrade preserving Data, check software SecureToken in the [FAQ](docs/FAQ.en.md#how-do-i-approve-a-third-party-arm64-app-with-gatekeeper).

<details>
<summary>Engineering details and verification history</summary>

- **TurnipMetal & display** · [Upgrade or roll back](docs/METAL.en.md) the kernel collection, driver, compiler and trust cache together. Two-mixer BOE defaults to `native-gop-display-hw-cursor=0` with WindowServer cursor composition; public prebuilts use linear QSEED.
- **Power & scheduling** · Desktop seeds `piano-power-policy=1` and public keyless builds keep 5/9/12 V PD, QC, 9 V PPS, limits and bypass; pump defaults off, standard PPS 2:1 caps at 5000 mA, and 6 A MiPPS requires local `mipps_keys_local.h` and auth. XNU schedules 6+2 Oryon clusters, throttles turbo at ≥94°C and blocks idle sleep during charging supervision.
- **Earlier tablet measurements (across separate builds, not a whole-release sign-off)**

| Test scope | Observations |
|---|---|
| TurnipMetal 1.0.0 · tablet | `metal-conformance` 358/358, `metal-rays` 411.6 M rays/s, `piano-metal-probe` 2664.8 GFLOPS. |
| Video and sensors · tablet | VideoToolbox 8K HEVC and 6 live HID thermal/battery readings (not 8K60). |
| Storage and wireless · tablet | UFS read/write 2131/1495 MB/s and 2402 Mbps Wi-Fi link (not app throughput). |
| MiPPS · private builds | Observed 36–39 W; a separate `500a4b3a` run hit 34.2 W input at 80%, 5.952 A peak battery current, 65 ms auth. |
| `500a4b3a` · v0.17.0 desktop | 11520 MiB GPU, 1536 MiB WindowServer reserve, DCVS 1100 MHz, Slumber 5.57 ms, FP32 2654–2690 GFLOPS. |

- **v2.0.0–v2.5.0 milestones** · v2.0.0 booted keyless Option A with 17 OS4 owner files preserving data; v2.1.0–v2.1.1 verified 5 QSEED4 HiDPI modes and 599 installer tests; v2.2.0–v2.3.0 booted without a monitor with underrun-free compressed flips; v2.4.0–v2.4.6 verified Gunyah read-only share, 12/12 `hardware-diag` checks and camera sessions; v2.5.0 added the 6-file embedded installer, 3-OS peak accounting and `uchg`-protected update policy. See [release history](CHANGELOG.en.md).

</details>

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

## Upstream Projects & Credits

We thank the following three projects and the [upstream sponsors](SPONSORS.md) (upstream `yzddmr6` donors, separate from this derivative repository).

1. **[`yzddmr6/onepluspad-2pro-macos`](https://github.com/yzddmr6/onepluspad-2pro-macos)** (port based on `v0.11.0`, TurnipMetal 1.0.0 from `b3a3e7f5`; plus 1.1.0 `7e6ee045` / `39d81f48`)
   - Pure Linux + Docker XNU toolchain, fileset KernelCollection linker, ADT builder, system volume/signing/trustcache pipeline, installer framework, and shared SM8750 SoC driver architecture, TurnipMetal and the Adreno 830 driver.
2. **[`lenzhang/UniXNU-xiaomipad8pro`](https://github.com/lenzhang/UniXNU-xiaomipad8pro)** (referencing `v0.2.2`)
   - Xiaomi Pad 8 Pro (`piano`) hardware bring-up facts, DTS/ADT, kernel patches, and reference board drivers (NT36532E touch, Nanosic WN8030 keyboard cover, dual KTZ8866 backlight, quad FS19xx amplifiers, SC8541 / BQ27Z561 / SC96231, BOE/CSOT panel sequences, etc.).
3. **[Mesa](https://gitlab.freedesktop.org/mesa/mesa)** (Turnip, NIR, ir3, MIT)
   - The backend and the out-of-process shader compiler share one [Mesa commit](pins/mesa.lock.toml) and the [patch series](userland/metal/mesa/).

Additional references come from [`yzddmr6/linux-sm8750`](https://github.com/yzddmr6/linux-sm8750), [`slwyts/Project-SunUEFI`](https://github.com/slwyts/Project-SunUEFI) (SC8541 downshift BUSOCP guard, WN8030 cover sleep, and VA mic HPF restore), UniXNU, Droid-VM, and Mesa (Turnip). Full provenance is recorded in [NOTICE](NOTICE).

Before contributing, read the [contribution guide](CONTRIBUTING.en.md) and [agent workflow](AGENTS.md).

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
