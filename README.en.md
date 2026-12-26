<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
<div align="center">

# Native macOS 27.3 on Xiaomi Pad 8 Pro (`piano`)

**Build native macOS for Xiaomi Pad 8 Pro (SM8750 / `piano`) with x86_64 Linux and Docker**

![version](https://img.shields.io/badge/version-1.3.3-brightgreen)
![board](https://img.shields.io/badge/board-Xiaomi%20Pad%208%20Pro%20%28piano%29-blue)
![status](https://img.shields.io/badge/macOS%2027.3-Native%20Metal%20V2-brightgreen)
![build](https://img.shields.io/badge/build-Pure%20Linux%20%2B%20Docker-informational)
[![QQ Group](https://img.shields.io/badge/QQ%20Group-1138820925-12B7F5)](#community)
[![license](https://img.shields.io/badge/license-BSD--2--Clause--Patent-blue)](LICENSES/)

[Beginner Quickstart](docs/QUICKSTART.en.md) · [AI-Assisted Install](#ai-assisted-installation-agent-runbook) · [How to Start](docs/HOW-TO-START.en.md) · [Hardware Status](#hardware-support-status) · [Default Account & Tools](#default-account--built-in-tools) · [Upstream Credits](#upstream-projects--credits) · [Community](#community) · [License](#license--disclaimer) · [中文](README.md)

</div>

---

## Overview

Build XNU, link the 34 native modules in the [board manifest](boards/piano/kc-modules.txt) and assemble the macOS 27.3 system volume and Android dual-boot components for **Xiaomi Pad 8 Pro** on **x86_64 Linux + Docker**.

The tested BOE tablet with 16 GB of RAM and 512 GB of UFS storage cold-booted into **macOS 27.3**. Touch orientation, the 3200×2136 display, Wi-Fi, Bluetooth and speaker playback worked on this unit.

> **Installation & upgrades**　Fresh `tools/install install` remains preview-only (Xiaomi ABL disconnected during roughly 21 GiB fastboot sparse flashes). Upgrades on existing systems (`tools/install update`) now include an integrated RAM-Linux raw USB block streamer (`blkstream`) that replaces System and Preboot volumes in place across macOS builds (e.g. `26C5035r -> 26C62`) while keeping the Data volume intact. See [installation and recovery](docs/INSTALL.en.md).

> **Build inputs and backups**　The repository includes source, configuration and the GPL module `socinfo.ko`. See [NOTICE](NOTICE) for provenance. Supply Apple files and proprietary Xiaomi firmware locally. Keep build outputs private. Save the stock GPT and matching `boot_a`, `init_boot_a` and `vendor_boot_a` images.

---

> **Dual boot** requires a working Android installation on slot A. UniXNU requests Android on the active slot. After an OTA, a working slot B does not establish that slot A still matches the shared system data. See [Tablet prerequisites](docs/HOW-TO-START.en.md#23-tablet-prerequisites).

## AI-Assisted Installation (Agent Runbook)

If you use DeepSeek, Codex, Claude Code, Cursor, Antigravity, or another AI coding agent to guide a beginner installation or upgrade, paste the formal Fail-Closed prompt below. It locks the agent to the stable `main` path (Native Metal V2, `--persistent-data --esp --reset-after 0`) following the [Agent Install Runbook](docs/INSTALL-RUNBOOK.en.md) (alongside [AGENTS.md](AGENTS.md), [How to Start](docs/HOW-TO-START.en.md), [BUILD](docs/BUILD.en.md), and [INSTALL](docs/INSTALL.en.md)):

```text
Read docs/INSTALL-RUNBOOK.en.md, docs/QUICKSTART.en.md, and AGENTS.md first, then act as a Fail-Closed install engineer guiding me through the stable main release path for Xiaomi Pad 8 Pro (piano) native macOS 27.3 (Native Metal V2, --persistent-data --esp --reset-after 0):

1. Start by running `python3 tools/piano-doctor.py --inputs <INPUTS> --output <OUT> --work-dir <WORK> --json` to verify the host, WSL2 usbipd state, free disk space, input metadata, backup SHA-256 digests, and read-only device state (product=piano, unlocked=yes, slot=a, 256/512 GB SKU).
2. Hard stops: never modify repository source or patch scripts; never bypass backup, SHA-256, GPT, live FDT, or RAM trial-boot health checks; never read or print mipps_keys_local.h or any secret/key file; never pass --disk-gib 512 on a 256 GB tablet or omit --reset-after 0 on daily builds.
3. Respect the v1.3.3 installer boundary: tools/install install and reinstalls are preview-only — stop after preview and never replay individual erase/flash commands; run tools/install update --execute only on an existing macOS installation after my explicit confirmation (gated by blkstream and RAM UEFI trial boot).
4. On any non-zero exit or invariant mismatch, halt immediately, run `python3 tools/piano-doctor.py --collect-logs piano-doctor-logs.zip --work-dir <WORK>`, report every error code verbatim, and attempt no speculative workarounds.

Begin with Phase 0 (piano-doctor preflight), report the findings, and wait for confirmation before proceeding.
```

## Upstream Projects & Credits

This port stands directly on top of three foundational open-source projects:

1. **[`yzddmr6/onepluspad-2pro-macos`](https://github.com/yzddmr6/onepluspad-2pro-macos)** (based on `v0.11.0`, with ongoing upstream fixes synced through `v0.15.0`)
   - Pure Linux + Docker XNU toolchain, fileset KernelCollection linker, ADT builder, system volume/signing/trustcache pipeline, installer framework, and shared SM8750 SoC driver architecture.
2. **[`lenzhang/UniXNU-xiaomipad8pro`](https://github.com/lenzhang/UniXNU-xiaomipad8pro)** (referencing `v0.2.2`)
   - Xiaomi Pad 8 Pro (`piano`) hardware bring-up facts, DTS/ADT, kernel patches, and reference board drivers (NT36532E touch, Nanosic WN8030 keyboard cover, dual KTZ8866 backlight, quad FS19xx amplifiers, SC8541 / BQ27Z561 / SC96231, BOE/CSOT panel sequences, etc.).
3. **[`mccding/Snapdragon8Elite-Hackintosh`](https://github.com/mccding/Snapdragon8Elite-Hackintosh)** (`NativeAdrenoMetalV2`, pinned at `17ff3d2`, `BSD-2-Clause-Patent`)
   - Adreno 830 Native Zero-Translation Metal V2 userspace stack (`AIR -> NIR -> IR3 -> PM4`), integrated with this repository's kernel NTNL tunnel, dual-backend switching, and `PianoStatus` as the default graphics backend on `main`.

Additional references come from [`yzddmr6/linux-sm8750`](https://github.com/yzddmr6/linux-sm8750), [`slwyts/Project-SunUEFI`](https://github.com/slwyts/Project-SunUEFI) (SC8541 downshift BUSOCP guard, WN8030 cover sleep, and VA mic HPF restore), UniXNU, Droid-VM, and Mesa (Turnip). Full provenance is recorded in [NOTICE](NOTICE).

### Key Contributions in This Repository

Building on the three upstream foundations above, this repository contributes the following Xiaomi Pad 8 Pro (`piano`) integration and original enhancements:

- **End-to-end pure Linux + Docker `piano` port & full codebase unification**: Integrates all 34 native modules, XNU patches, `/opt/piano` userland layout, `UniXNU.efi` boot configuration, and automatic Data-volume symlink migration (`project-links.sh`) with verified ESP hot-update and trustcache gating.
- **v1.3.0 scheduling, interrupt-driven power, peripheral, and installer reliability (referencing `yzddmr6/onepluspad-2pro-macos` `v0.15.0` and `slwyts/Project-SunUEFI`)**:
  - **CPU/GPU/DDR & display**: Restores symmetric CPU cpufreq rate limiting and preserves `UTIL_EST` across preemptions; adds demand-driven split-BCM DDR voting (8 ms CPU rise debounce, 64 ms drop hysteresis, `piano` 3200×2136 scanout bandwidth); aligns `wakeBoostKhz` to 734 MHz with slow video pacing damping; skips culprit sibling GPU jobs, bans non-render-server clients after 3 hangs in 60 s, allows 10 s busy compute (raising `recovery.busyMs` for valid `10001..60000` ms `sm8750-gpu-hang-ms` overrides and logging init failures); enables DPU SMMU `SCTLR.HUPCF` fault resilience, `gop-shot` frame hold, and Mesa `85fda3b` `ir3_legalize.c` loop-exit fix.
  - **Interrupt-driven power & sleep**: Moves Wi-Fi rings onto the root-port MSI receiver (GIC SPI 141) and opens AWDL RX selection only after hearing a peer; sleeps `PianoButtons` on PMIC SPMI IRQs; wires `Sm8750Dwc3` `console_pstore_follow` and deadline waits while preserving `Sm8750UsbSpiMux`; uses deadline waits in `Sm8750Sensors`; fixes `piano` Hall PDC wakeup (GPIO 80 / PDC 122 / INTID 665) and `Sm8750TlmmIrq` v2 `wakeSlot`; fixes WN8030 keyboard cover sleep/wake and lid touchpad restore referencing `slwyts/Project-SunUEFI`.
  - **Peripherals, media, KeyStore & power**: Drains USB isochronous completions and keeps 5 Apple USB kexts (with `AppleAudioClock::Utility::getUSBAudioAlignment()` stub); guards SC8541 downshift BUSOCP and restores VA macro 150 Hz HPF referencing `slwyts/Project-SunUEFI`; rotates four-corner speaker channels with screen orientation; publishes aligned video `IOSurfaceAllocSize` and clean level-6 logs; adds camera `waitForWake()` and CMIO default/busy policy; handles KeyStore 26C62 queries and selector 43 software EC/Kyber reference keys; grants non-root console-user access to `piano-torch`.
  - **XNU & installer**: Preserves transient shared-cache page faults (`#548`) and adds `piano_panic_trace`; adds `/dev/sde` `boot_a` slot-A successful marking (`boot_slot.py` with `/run` staging, SHA-256 checks, and `/run/installer-hold`), stock GPT restore when backup already holds macOS, torn `boot_a` resume recovery, full reserved macOS account name rejection, `--disk-sectors` hint, and `xnu-tree` `refs/notes/xnu-tree` patch-name preservation.
- **HyperOS 4 full-protocol fast-charging engine (`PianoPower`)**: Adapts to Xiaomi OS4 ADSP property mappings (`0x21018` PPS, `0x21019` Fixed PD, `0x21012` unmapped PDO tuples, etc.), bringing up 5 V Buck, DCP, 9 V Fixed PD, 9 V PPS Buck (with 3.5 s renewal), 9 V QC, opt-in SC8541 2:1 direct charge pump (`piano-power-cp=1`) + parallel Buck, and an OS4 MiPPS authentication engine (optional local untracked `mipps_keys_local.h`, disabled with `piano-power-mipps=0`, 500 ms `cmd 4/5` settle, retaining `pdVerified_` across `ActiveRDO` updates); adds `StartDetachGuard`, `SET_START` headroom convergence + 2 A soft-start, pump-first ramping with parallel-Buck retreat, high-current PPS confirmation window, `CHLS` 80% / manual-bypass `health_hold`, hot-unplug `isDetachSignature`, generation-stable `PBM_OWNER` refreshes (15 s grouped TTL), 2-strike capped `retryHold()`, autonomous sleep 5 V Buck handover (`McaSleepHandover`), and read-only `McaUcsiTrace` / `McaMippsTrace` / `McaSleepHandover` diagnostics.
- **Hardware smart power-path bypass (OS4 `0x2003`)**: Uses the native ADSP charge-enable switch for 5 V / 9 V hardware power-path bypass with default auto-bypass at 100%, user-selectable 80%/85% charge caps (5% hysteresis), manual bypass (auto top-up from <20% to 25%), JEITA 15–45 °C thermal bypass, and a 4 s `bypassGrace` notification window; sleep hands over via `McaSleepHandover` to autonomous 5 V Buck (retaining bypass when required), while shutdown or detach always restores `0x2003 = 1`.
- **Iris VPU 3.5 hardware video codec enabled by default**: Integrates and enables `Sm8750Video` (`sm8750-video=6 sm8750-video-vt=1` with `vpu35_4v.mbn`), verified on hardware for zero-copy 1080p H.264/HEVC VideoToolbox encode/decode and sleep/wake cycles, plus `HardwareDiag.app` detection for `AppleVideoToolboxParavirtualizationDriver`.
- **`PianoStatus.app` & `PianoBootMailbox` usability upgrades**:
  - Combines Buck + SC8541 input wattage, 1-decimal power readouts, fast-charge protocol badges, pump die temperature, and dual-pack telemetry;
  - Adds persistent **`100% | 80% | 85% | Bypass`** power-mode controls, bypass status UI in the battery card, a Lock Rotation (`org.piano.sm8750-rotated`) toggle, and a one-click Metal V1/V2 backend toggle (menu bar and expanded Hardware card via `AGXAccelerator::setProperties("piano-metal-v2")`);
  - Adds `have-fastboot` and `request-next = "fastboot"` (via PMIC `PPID 0x071:0x48`) to `PianoBootMailbox`, enabling one-click menu-bar restarts into Android (slot A) and Fastboot;
  - Updates `piano-osk` to detect the physical keyboard cover (suppressing unintended popups when attached while allowing manual reopen without a hardware keyboard).
- **Native Zero-Translation Metal V2 backend (enabled by default, `AIR -> NIR -> IR3 -> PM4`)**:
  - Enabled by default in full-desktop mode (`sm8750-metal-v2=1 piano-metal-v2-ws=1`) on `main` alongside Turnip V1, keeping three instant fallbacks: `--boot-arg sm8750-metal-v2=0 --boot-arg piano-metal-v2-ws=0`, `PianoStatus.app` one-click switching / `sysctl machdep.sm8750_gpu_metal_v2=0|1` (plus per-PID `machdep.sm8750_gpu_metal_v2_pid`), and `/Library/GPUBundles/NativeAdrenoMetalV2.disable_ws`;
  - Full-desktop live gates passed on hardware: `WindowServer` + 19+ apps run with 0 `libvulkan_freedreno.dylib` loaded, Wired RAM drops **48.1%** (`2,846 -> 1,476 MiB`), GPU `owned-unmapped` drops **72.8%**, 6.88-minute deep sleep (`99.9%` `cxsd`/`ddr`/`apss` residency) + wake/unlock completes with 0 crashes / 0 GPU faults / 0 DPU underruns, and 1080p H.264 (311/212 fps) + 4K HEVC (213/172 fps) VideoToolbox hardware encode/decode + zero-copy `CVMetalTextureCache`/`CoreImage` Metal V2 rendering passes `30/30` frames with 0 SMMU faults;
  - Live **Geekbench 7.1.2** on Xiaomi Pad 8 Pro (Snapdragon 8 Elite / Adreno 830): **GPU Metal** jumps from V1 Turnip `6,168` (`Path Tracer` validation failed) → **V2 Native `10,331` (`+67.5%`, all workloads passed)**; **CPU** (`4.32 GHz` Interactive) reaches **Single-Core `2,157` / Multi-Core `6,988`** (`67.8 °C` peak, zero throttling).
- **Kernel scheduling, storage/thermal/idle & full-stack graphics/wireless optimizations**: Ports XNU ARM64 EL0 `mach_absolute_time` fast-trap, SM8750 6+2 Oryon topology / 12 MiB L2 ADT, WindowServer compositor clutch scheduling, and `KeyStoreStandIn` handle `-6`; disables only the 7 harmful background jobs via `image/disabled-jobs` and `project-links.sh` while removing `k27-deny-exec` (keeping Spotlight, Applications, SMB, and SSO working); locks background work to the 6-core cluster (`allClusters=0`) to stop 105 °C spikes and lowers `idle_ddr_level` from `8` to `5` (`6,671 MB/s`, 2× headroom for `3200×2136@120 Hz`, 0 DPU underruns, screen-on idle down to `~3.9 W` and screen-off `~1.5–1.7 W`); enables per-bank SMMU ASID, 150 ms Auto-Hibern8 (`AHIT=0xc96`), and hardware-coherent DMA in `NativeUfs`; expands GPU VA to 512 GiB (63.5 GiB WindowServer / 7 GiB app) with slumber IRQ masking and low-wakeup mailbox; ports Metal P0 (memoryless color unbinding, idle pool reclaim, `DontCareStore`, OOM retry, on-disk shader cache, async pipeline compilation) and 59 Turnip patches (0001..0060, excluding 0052); enables Wi-Fi AWDL A-MSDU, default STA power save, and event-driven loops, and raises the Bluetooth GENI UART RX watermark (`rx.depth / 2`) with backpressure-gated `bt_kick()` (`1.60 -> 1.000` UART IRQs per BLE packet, `bluetoothd` context switches `-67%`, idle wakeups `-96%`); enables `Sm8750Camera` (`sm8750-camera=5`) and `Sm8750Torch` (`sm8750-torch=2`) by default alongside BOE touch calibration (`piano-touch-flip=2`) and WN8030 multitouch fixes.

---

## Hardware Support Status

Verified device: Xiaomi Pad 8 Pro (`piano`, 16 GB RAM / 512 GB UFS, BOE panel `gpio100=1`).

✅ Verified on the BOE tablet above　🟡 Further device testing needed　⚪ Pending integration

| Status | Subsystem | Hardware & Implementation Notes |
| :---: | --- | --- |
| ✅ | Persistent macOS boot & dual-boot switch | Persistent cold boot with HyperOS 4.0.6.0 boot components (`v4 boot_a`, UniXNU, and `BOOT.BIN`), one-click `PianoStatus.app` restarts into Android 4.0.6.0 (slot A) and Fastboot, and automatic return to macOS on reboot are verified on the BOE tablet. |
| ✅ | Display & graphics (GPU / Metal / Turnip) | BOE at 3200×2136 @ 120 Hz (`119.88–120.88 Hz` measured on DPU, 0 underruns) with continuous-phase QSEED4 split-pipe scaling (seam-free non-native HiDPI), 10×33 stock QSEED3LITE LUTs for the 4×800 pipeline, and Night Shift PCC wake replay across all active DSPPs. In a [single-layer RAM test](docs/HOW-TO-START.en.md#pointer-and-display-tests), the extra pointer disappeared and the display controller averaged 119.91 new frames/s during continuous light animation (Safari caps web pages at 60 fps by default; see [FAQ](docs/FAQ.en.md#why-do-browser-tests-report-60-hz)). `Sm8750Gpu` expands VA to 512 GiB (verified on hardware: 63.5 GiB WindowServer, 7.0 GiB app, 0 recoveries/faults) with slumber IRQ masking and 1000 ms idle mailbox polling, enables `sm8750-gpu-boost=1` by default with slumber pre-wake (`sm8750-gpu-boost=0` opt-out, runtime `machdep.sm8750_gpu_boost`), and verifies ABI v2 against `nmv2_transport.h` via the 91-check cross-TU `gpu-abi-contract` test; the V1 path runs **28-patch `metal2vulkan`** (no `setenv` races, Metal Performance HUD `FramePacing` lifecycle reporting, global zero-copy 4:2:0 YCbCr in-place reading with `kIOSurfaceYCbCrMatrix`/`iosurfacePlane` propagation, P0 memoryless color unbinding, idle pool reclaim with ~484–534 MiB WindowServer footprint, `DontCareStore`, OOM retry, on-disk shader cache, async pipeline compilation + P1 Blender EEVEE/Telegram fixes) alongside 59 Turnip patches (0001..0060, excluding 0052); full-desktop **Native Zero-Translation Metal V2** is enabled by default (`AIR -> NIR -> IR3 -> PM4`, `sm8750-metal-v2=1 piano-metal-v2-ws=1`, keeping boot-arg override, `sysctl machdep.sm8750_gpu_metal_v2` (`0`/`1`), per-PID `machdep.sm8750_gpu_metal_v2_pid`, `PianoStatus.app` one-click toggle via `AGXAccelerator::setProperties("piano-metal-v2")`, and `.disable_ws` fallback): `WindowServer` + 19+ apps run with 0 `libvulkan_freedreno.dylib` loaded, Wired RAM `-48.1%` (`2,846 -> 1,476 MiB`), GPU `owned-unmapped` `-72.8%`, 6.88-minute deep sleep (`99.9%` `cxsd`/`ddr`/`apss`) and 4K HEVC/1080p H.264 zero-copy interop pass with 0 crashes / 0 GPU faults / 0 DPU underruns; live **Geekbench 7.1.2 GPU Metal** climbs from V1 Turnip `6,168` (`Path Tracer` validation failed) to **V2 Native `10,331` (`+67.5%`, all workloads passed)**, and **CPU** reaches **`2,157 / 6,988`** (`67.8 °C`, zero throttling). `PianoBacklight` uses a dedicated worker thread with deduplication so brightness ramps do not starve `NativeUfs`. CSOT initialization and timing have only been tested in a host simulation. |
| ✅ | Hardware video codec (Iris VPU 3.5) | `Sm8750Video` (`sm8750-video=6 sm8750-video-vt=1` with `vpu35_4v.mbn`) verified on hardware: PAS 9 auth, 10/10 collapse/resume cycles, and zero-copy VideoToolbox 1080p H.264 (311/212 fps) and 4K HEVC (213/172 fps) hardware encode & decode + `CVMetalTextureCache`/`CoreImage` Metal V2 rendering (`30/30` zero-copy frames, 0 SMMU faults), with oversized stack frames eliminated across `Bringup::v3()`, `releaseResidentSession()`, and VT message handlers to prevent cold-boot `vn_rdwr` kernel stack overflows, plus `Sm8750VideoService.bundle` (read-only union mount at `/System/Library/Video/Plug-Ins` for sandboxed `VTDecoderXPCService`, `avc1`/`hvc1`/`av01` hardware decode verified on hardware), 16-session macroblock budgeting, multi-encoder sessions, HEIC tile decoding, quiet SMMU logs, and an `IOMalloc` arena ledger. |
| ✅ | Touchscreen (NT36532E) | `drivers/board/piano/touch`: default SPI2 **19.2 MHz** (`piano-touch-khz=19200`; under default `piano-touch-bus=0`, GENI failure falls back to bit-banged GPIO SPI on the same pins, while `--boot-arg piano-touch-khz=9600` manually lowers the GENI SPI clock) + GPIO100 dual-panel detection, BOE firmware `v0x13` + HW-CRC pass; pure native direct multi-touch by default (`piano-touch-mt=0`, 1–10 fingers on `PianoTouchScreen`, skipping unused `PianoTouchHID`, `piano-touch-mt=1` opt-in), preallocated HID report buffer reuse (`fScreenReportBuf`), and GPU slumber pre-wake before `handleReport()`; binds `displayUUID` via `NativeGopDisplay` publish notification with zero polling, and builds in `piano-touch-flip=2` for BOE Y-axis orientation |
| ✅ | Wi-Fi & Bluetooth (WCN7860) | `Sm8750Wifi` (PCIe0 + 8 rails + OS4.0.6.0 firmware, with AWDL A-MSDU, 5 GHz/DFS RSSI peer ranking with weak-link scan refresh, default STA power save `sm8750_wifi_ps=1`, event-driven loops, WMI key-install completion guards, and IOUC credential scrubbing) and `Sm8750Bluetooth` (UART14 + `PM8550VE_F` GPIO3 `BT_EN` + `gngbtfw20`/`gngbtnv20.b2e`, keeping Bluetooth scan enhancements active; GENI UART RX watermark raised to `rx.depth / 2` with backpressure-gated `bt_kick()`, cutting UART IRQs per BLE packet `1.60 -> 1.000`, `bluetoothd` context switches `-67%`, and idle wakeups `-96%`); macOS Screen Sharing is locked to Standard mode (`preventHighPerformanceConnections=1`). |
| ✅ | Speakers & microphone | Four FourSemi FS19xx amps (local `fs19xx.fsm`) and the VA DMIC microphone work on hardware. Per-channel localization still awaits verification. |
| ✅ | Keyboard cover and trackpad (WN8030) | [Tests on the official cover](docs/HOW-TO-START.en.md#official-keyboard-cover-gestures) confirmed pointing, tapping, pinch zoom, two-finger scrolling to the bottom edge and back without pointer drift, three-finger gestures, hot-plugging, and lid-close sleep / lid-open wake. The trackpad hardware reports a fixed 3-finger slot layout and does not support four-finger gestures. |
| ✅ | UFS, SMMU & USB device mode | `NativeUfs` verified on hardware with per-bank SMMU ASID (`bank=82 asid=82`), 150 ms Auto-Hibern8 (`AHIT=0xc96`), hardware-coherent DMA, and 5-stage `NativeRamBlock` with 0 SMMU/UFS faults; 128 MiB `F_NOCACHE` measured `1,609.5 MiB/s` write / `1,275.5 MiB/s` read. Host enumerated USB serial and CDC-NCM. |
| ✅ | Power, fast charging, smart bypass & thermal | Daily builds enable `piano-power-policy=1` (9 V PPS / Fixed PD Buck and OS4 `0x2003` hardware smart power-path bypass) by default and keep the SC8541 2:1 charge pump (`piano-power-cp=1`) opt-in. macOS Low Power Mode is wired end-to-end (verified on hardware: `lowpowermode=1` caps Perf at 2.4 GHz, Prime at 2.2464 GHz, and GPU at 342 MHz, restoring cleanly on `0`); `AppleSMC` / `AppleSMCClient` (`CHLS` charge-limit endpoint + type-0 `0xb8` preventing `PerfPowerServices` CPU spin) and `ChargerData[NotChargingReason] = 0x01000000` are verified on hardware (80% cap triggers bypass + bit 24, `PerfPowerServices` 0.0% idle). Wave-5 is verified end-to-end on hardware: **CUKTECH 10 mini at `47.70 W` (`+37.46 W` / `+9.45 A` net into battery)** and **Xiaomi 45 W C2C at `34.08 W` (`+27.50 W` / `+6.18 A` net into battery)** with seamless hot-swapping, 0 faults, and 0 false latches; lid/system sleep hands over cleanly to autonomous safe 5 V Buck charging via `McaSleepHandover`; `Sm8750Dwc3` `wall-idle` (using `0x2000c` `McaReadings.type`, rollback `sm8750-dwc3-wall-idle=0`) keeps D+ idle on wall chargers, holds `wall-idle` with SPI 133 unmasked on wake, and attaches PC COM7 immediately. Thermal `allClusters=0` 6-core background lock, 6+2 Oryon topology / 12 MiB L2, and `idle_ddr_level = 8 -> 5` (`6,671 MB/s`, 2× margin for `3200×2136@120 Hz`, 0 DPU underruns) are verified on hardware (~41–43 °C settled idle CPU/GPU, screen-on idle down to `~3.9 W`, screen-off `~1.5–1.7 W`, no 105 °C spikes); all 7 launchd `disabled-jobs` overrides are confirmed absent on second boot with Spotlight preserved. |
| ✅ | Sensors and USB host | `Sm8750Sensors` uses notification-driven watches via `Sm8750DisplayFollow` and `PianoKeyboard` (`attached` + Hall `hall`). USB Host enables the **`ARMPlatformStandIn` shared GICv3 SPI 133 zero-polling mux** (`sm8750-usb-irq=1`), **USB 3.2 5 Gbps QMP PIPE with live UEFI calibration snapshot-and-restore** (`sm8750-usbhost-utmi=0`, glitch-free UTMI fallback on `CSFTRST` timeout), `IOPlatformExpert::PMRegisterDevice` parent-child PM hierarchy, `NubPowerPolicy` power budgets, and `xhci-abi.py route-ir0` by default; verified live end-to-end on hardware (`155/166` live UEFI calibration snapshot at boot, 1.4 ms `reverse -> normal` orientation flip, 0.6 s enumeration of external mouse `046d:c52b`, `1,400/1,400` hardware SPI 133 IRQs with 0 polls in Host mode, and clean unplug return restoring UTMI-as-PIPE + reclaiming SPI 133 for Device CDC/NCM; external USB 3.2 storage throughput test pending). An empty USB list is expected with no peripherals attached. |
| ✅ | Internal cameras and flash | `tools/build` enables `sm8750-torch=2` and `sm8750-camera=5` by default on `piano`. [Flash](drivers/soc/torch/README.en.md) `on/off/flash` (including hardware-timed 400 mA photo pulse) passed on hardware. [Cameras](drivers/soc/camera/INTEGRATION.en.md) passed progressive `L1 → L2 → L3 → L5` verification and now use **on-demand 4 KiB L3 SMMU page tables** (dropping the 16 MiB boot-time contiguous wired reserve): zero boot reservation, on-demand scattered 4 KiB L3 RAW10 capture verified for rear S5KJN1 (`0x38e1`, `4080×3072` / 4096 × 4 KiB pages + 10 L3 table pages) and front OV32D40 (`0x5632`, `3264×1836` / 2048 × 4 KiB pages + 6 L3 table pages) with AE convergence, live 1080p @ 30 fps Spectra TFE 980 hardware ISP, GT9764 autofocus, immediate buffer release, and all 4 camera GPIOs low (`No`). |
| ⚪ | Hexagon NPU | No verified inference path on macOS. The CDSP reservation overlaps the current sensor and audio allocations. |

---

## Default Account & Built-in Tools

Default desktop builds include:

| Item | Default | Notes |
|---|---|---|
| Default admin user | **`admin`** | Administrator with auto-login enabled |
| Default password | **`admin`** | Change in System Settings → Users & Groups after first boot |
| Default hostname | `Xiaomi Pad 8 Pro (XXXX)` | Auto-generated from the last 4 hex digits of the Wi-Fi MAC |
| Menu bar utility | **`PianoStatus.app`** | Displays `Xiaomi Pad 8 Pro` CPU/memory/network/1-decimal fast-charge wattage & protocol badges (`MiPPS 2:1`/`PPS 2:1`/`PPS 9V`/`PD 9V`/`QC 9V`)/SC8541 die temp/dual-pack/thermal telemetry, persistent smart bypass & charge-limit controls (`100% \| 80% \| 85% \| Bypass`), one-click Metal V1/V2 backend toggle (via `AGXAccelerator::setProperties("piano-metal-v2")`), and one-click restart to Android / Fastboot |
| Hardware and sensor tests | **`HardwareDiag.app`** / `hardware-diag` | The app shows light, accelerometer orientation and Hall readings, with interactive touch, keys, display, audio, Wi-Fi and BLE tests. The CLI provides snapshots, a Metal test and a storage benchmark. |

---

Change the default password after first login. ESP updates preserve existing accounts.

## Quick Start

This example uses the tested 512 GB tablet with 124552192 sectors of 4096 bytes each and reserves 16 GiB for Android. Use the target tablet’s GPT sector count (UEFI and DarwinLoader compute the memory map dynamically from ABL’s live device tree on every boot, so one bundle serves 8/12/16 GB SKUs). Save open work before the preview boots a temporary RAM environment.

See [How to Start](docs/HOW-TO-START.en.md) for prerequisites, firmware inputs, menu options and diagnostics.

```sh
export SERIAL=YOUR_FASTBOOT_SERIAL  # Replace with the serial from fastboot devices
export LD_LIBRARY_PATH=$HOME/.local/lib

# 1. Build the full android-macos persistent install bundle (~22 GiB)
python3 tools/build bundle \
  --inputs /path/to/inputs --output /path/to/out-piano \
  --layout android-macos --disk-sectors 124552192 --android-gib 16

# 2. Preview the partition layout over USB. No system disk write.
python3 tools/install --serial "${SERIAL:?Set SERIAL first}" \
  --bundle /path/to/out-piano/bundle-android-macos \
  --layout android-macos --android-gib 16 \
  --work /path/to/install-piano

# 3. Run regression tests
python3 -m unittest tests.boot.test_memory_map tests.boot.test_dynamic_memory \
  tests.boot.test_boot_hook tests.boot.test_boot_compose \
  tests.build.test_build_cache tests.image.test_persist_name
```

See also [docs/ARCHITECTURE.en.md](docs/ARCHITECTURE.en.md), [docs/BUILD.en.md](docs/BUILD.en.md), and [docs/FAQ.en.md](docs/FAQ.en.md).

---

## Community

Join the Xiaomi Pad 8 Pro native macOS community group to share build tips, hardware test reports, and daily-use feedback:

- **QQ Group**: **`1138820925`**

<div align="center">
  <img src="docs/images/qq-group.jpg" width="260" alt="Xiaomi Pad 8 Pro macOS QQ Group 1138820925" />
</div>

---

## License & Disclaimer

Original code is `BSD-2-Clause-Patent`, XNU patches are `APSL-2.0`, Linux-derived code is `GPL-2.0-only`, Mesa/Turnip patches are `MIT`, and project images are `CC-BY-4.0`. Each file's SPDX tag is authoritative; see [LICENSES/](LICENSES/) and [NOTICE](NOTICE).

<details>
<summary>Disclaimer (click to expand)</summary>

- This project is an experimental port provided "as is", without warranty of any kind.
- Unlocking the bootloader, booting third-party kernels, or modifying partitions carries risks of data loss or an unbootable device; always keep verified backups.
- This project is unaffiliated with Apple, Qualcomm, Xiaomi, or OnePlus, and distributes neither Apple binaries nor Xiaomi firmware images.

</details>
