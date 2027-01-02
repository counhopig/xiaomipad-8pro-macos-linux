<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Architecture

[中文](ARCHITECTURE.md)

```text
Public build → prebuilt components and RAM installer
               ├─▶ arm64 tablet RAM → verified owner and online inputs → owner-confirmed writes
               └─▶ verified Linux assembly ─┐
Source + SDK/KDK → Linux build ─────────────┴─▶ private bundle → tools/install
                                                 ├─▶ fresh/reinstall preview only
                                                 └─▶ authorized update or restore

Xiaomi Pad 8 Pro starts
│  Stock bootloaders (XBL → ABL, unlocked, unmodified); the stock Gunyah hypervisor stays at EL2
│
└─▶ boot_a Stage 0
     ├─▶ Stock Android kernel (layouts with Android, via request or charger/recovery mode)
     └─▶ Board UEFI → UniXNU boot menu on macos_esp (UniXNU.efi)
          ├─▶ Install and update (if provisioned) → verified Linux installer on ESP
          ├─▶ Ubuntu (if separately installed) → kernel on linux_rootfs via Ext4Dxe with live FDT transplant
          └─▶ macOS: DarwinBoot reads BOOT.BIN from the ESP
               └─▶ XNU kernel: Apple's open-source kernel plus this project's patches, at EL1
                    └─▶ Native drivers for display, GPU, storage, touch, keyboard, Wi-Fi, audio, sensors and power
                         └─▶ macOS desktop

Local fresh layout · Android data ≥16 GiB │ optional Linux reserve ≥68 GiB │ ESP · NVRAM · macOS ≥64 GiB
```

## Repository layout and where changes go

The stock boot chain (XBL / TZ / Gunyah → unlocked ABL) stays unmodified; Gunyah stays at EL2, so this system runs a 4 KiB-page XNU kernel built from published source at EL1. The kernel uses 4 KiB pages for faults and exposes 16 KiB pages to 64-bit processes through their maps, the commpage and VM statistics. Each layer and type of change belongs in one place:

| Layer / change | Location | Boundary and notes |
| --- | --- | --- |
| Board UEFI and boot menu | `firmware/` | Board UEFI patches and the `UniXNU.efi` boot manager; stock XBL/TZ/Gunyah/ABL are untouched |
| Bootloader and device tree | `boot/` | Stage 0, DarwinBoot and Apple device-tree generation from board parameters |
| Board parameters | `boards/<board>/board.toml` | Keep board-specific GPIOs, buses, voltages and timings out of shared code |
| XNU kernel (EL1, 4 KiB pages) | `kernel/patches/<xnu version>/` | One topic-named patch per change; order comes solely from `series` |
| SoC drivers and shared infrastructure | `drivers/soc/`, `drivers/common/` | `drivers/soc/` depends only on SM8750; cross-driver shared helpers live in `drivers/common/` |
| Board-specific device drivers | `drivers/board/<board>/` | Drivers for parts present on one board only |
| macOS userland and project image | `userland/`, `image/` | Userland tools, graphics stack patches and the read-only project overlay image |
| External inputs and host tooling | `pins/`, `tools/` | New external inputs go in `pins/` with URL, version and SHA-256; build, install and check scripts live in `tools/` |

Hardware addresses, timings and power sequences follow this tablet's mainline Linux drivers and device tree as readable specifications, without carrying over vendor or Android software limits.

## Five-plane modular architecture

The kernel, drivers, and userland integration are organized into five modular planes with one-way dependencies and explicit contracts:

| Plane | Scope | Core contract and invariants |
| --- | --- | --- |
| Plane 1: Board Contract & Boot Handoff | `boards/<board>/board.toml`, `boot/`, `firmware/` | On piano, `board.toml` and `piano.dts` define fixed carve-outs. ABL supplies the live FDT for dynamic memory discovery. The build validates board SDAM allocations and cross-checks the CVP layout against the DTS and `pins/firmware.lock.toml`. Stage 0, the PMIC SDAM2 cross-reset mailbox, board UEFI / `UniXNU.efi`, and `DarwinBoot` synthesize the Apple Device Tree and hand off to EL1 while leaving stock XBL/TZ/Gunyah/ABL untouched |
| Plane 2, kernel and ABI | `kernel/patches/<xnu version>/` | EL1 XNU uses 4 KiB pages. The patches in `series` adapt system calls, descriptor semantics and IOKit KPIs and vtables for macOS 27.3. Authenticate callers by UID or entitlement. Do not allow access by process name or grant blanket sandbox exemptions. |
| Plane 3: SoC Interconnect, Power, Thermal & Scheduler Closed-Loop Plane | `drivers/common/`, `drivers/soc/{thermal,power,adsp}/`, `kernel/` | Unified RPMh active/sleep TCS cache, PDC wakeup routing, LLCC and stage-1 SMMU isolation; runqueue/QoS-driven CPU/GMU DVFS, closed-loop junction/skin thermal control bridged to macOS thermal notifications, dual battery gauges and USB input power sampling, and `s2idle` rail collapse |
| Plane 4, graphics, display and media | `drivers/soc/{gpu,display,dp,video,camera}/`, `userland/metal/` | TurnipMetal 1.1.0 (GPU ABI 2, submit selector 7) submits work through `gpu_abi.h`. The kernel manages residency, per-connection handles, queues and timelines. Display and video wait on the producer of each surface via `GpuFrame.h`. |
| Plane 5, userland integration | `image/`, `userland/` | By default Apple System stays read-only with only the volume group field changed. `BOOT.BIN` includes the read-only Project overlay and trust cache. Private GPU, video and Wi-Fi files can enter Project. Other drivers also read ESP or stock partitions. |

Platform, camera and other kexts enforce `-Werror -Wframe-larger-than=2048` on individual stack frames. Review total call depth separately. This rule does not cover every user program.

### De-patchification rule

Drivers live under `drivers/`, with kernel collection linking in `tools/build-support/kc/`. Imported subtrees record their revision and source paths in `ORIGIN.toml`. Use `tools/upstream-diff drivers/soc/gpu`, `tools/upstream-diff userland/metal` and `tools/upstream-diff tests/metal` to compare changes. Both graphics products use the external Mesa source pinned in `pins/mesa.lock.toml` and the ordered `userland/metal/mesa/series`. Register host checks for new hardware policy in `tests/host-tests.toml` with warnings enabled, ASan and UBSan.

## Boot modes

| Mode | Entry | Use |
| --- | --- | --- |
| Temporary boot | `fastboot boot` | Loading the image leaves boot partitions untouched. A persistent desktop or RAM installer can subsequently write UFS. |
| macos / linux-macos | `--no-android` v2 | Build and plan only. No persistent standalone write. Existing updates require matching boot components. |
| android-macos / android-linux-macos | Android v4 + UniXNU.efi | Host fresh/reinstall is preview-only. Local first install can hook and read back stock v4 boot. Linux space is reserved empty. |

The [build guide](BUILD.en.md#option-a-public-components) lists the release files and distinguishes public components, private host bundles and tablet assembly. Public assets exclude Apple material, proprietary firmware and keys. UEFI omits `SecParti.cfg` and `--secpart` is retired. Follow [installation and recovery](INSTALL.en.md) to verify owner backups, unlock and stock A. Local operation needs live THP touch. Host ACM takes priority under a shared exclusive writer lock. After a 2-second owner hold, fresh installation erases Android user data and reinstall erases macOS data. THP worked on BOE. A destructive fresh install, reinstall and Android restore remain unverified on hardware.

### RAM installer

Use the [installer module checklist](../pins/README.en.md) to recount paths and verify dependencies and symbol imports on the final `installer.img`. After configuring USB ACM, `init` probes the RTC and display in the background and logs privately to `/run/installer-setup.log`.

The [installer revision](BUILD.en.md#version-identity) resolves offline. After host acquisition, a [fresh install](INSTALL.en.md#install-on-the-tablet) with six verified embedded files skips GitHub and menu provisioning even online. Apple restore files and decryption material still require networking. Invalid bundles stop installation. Absent bundles require release downloads. Resume, updates and menu provisioning may contact GitHub.

`/init` keeps `umask 077` for private `/run` and `/lib/firmware`. Each APFS `volume_job` uses `umask 022`. Overlays include explicit `root:root 0755` parent directories. Data extraction uses `tar --no-overwrite-dir` to preserve existing template directory modes and ownership. On failure keep logs and progress and avoid recursive `chmod`.

Only when `/run/owner/fingerprint` is absent does new tablet Data assembly invoke `stock_device.py collect-fingerprint DEST` internally (no `tools/install` flag). This offline worker reads active-slot ROM and `persist` read-only into a private absent or empty destination in RAM (`0700`, files `0600`) and reports status, slot and byte counts. Missing or invalid snapshots warn and are skipped without replacing malformed supplied inputs. A separate `Data-fingerprint` job uses `umask 077` and verifies the [four files](INSTALL.en.md#install-on-the-tablet). Both `/private/var/piano` and its `fingerprint` directory finish as root `0711` with root `0600` files. Write errors can stop assembly. No recipe, Project, ESP, public distribution or update backfill receives them.

- **Display and touch**. Keeping clocks, power domains and regulators on while loading ADC, PDR and GLINK dependencies lets MSM bind the DP bridge and take over the internal panel. `init` waits up to 50 × 100 ms. If `/dev/fb0` disappears during handover, `installer-ui` retries only `ENOENT`, `ENODEV` and `ENXIO`, up to 50 times at 100 ms intervals. Once the panel is active, `thp-touch` supplies contacts to the UI.
- **Wi-Fi**. After owner firmware validation, `installer-net` loads `phy-qcom-qmp-pcie`, PCIe power control and the remaining dependencies before `ath12k` and `ath12k_wifi7`. The BOE tablet completed a scan.
- **Clock**. Reboot mode and `rtc-pm8xxx.ko` share `nvmem_qcom-spmi-sdam.ko`. After waiting up to 2 seconds for `/sys/class/rtc/rtc0/since_epoch`, the installer reads it without writing the RTC. Only values from `CLOCK_FLOOR` up to but excluding 2100-01-01 UTC set the RAM system clock. The floor is the later of the commit time and 2026-01-01 UTC.
- **Network time**. After DHCP and DNS, the installer sends HEAD to `https://www.apple.com.cn/`. If that fails, images with embedded components try `https://www.apple.com/` and other images try `https://github.com/`. Confirmation uses the same host that supplied the provisional time. Every clock request uses `NoRedirectHandler` to reject redirects and requires a timezone-aware `Date` at or above the floor, `Age` of 0–3600 seconds and a corrected time before 2100. With the clock at or above the floor and no confirmation outstanding, default TLS applies. Drift over a day fails. Only drift over 60 seconds and within a day is corrected.
- **1970 or unconfirmed clock**. Only below the floor or with `/run/installer/clock-unconfirmed` present does phase one use `X509_V_FLAG_NO_CHECK_TIME` to defer certificate date checks while verifying the CA chain and hostname. The installer writes the marker before setting provisional time. Phase two uses a fresh default TLS context and requires agreement within 60 seconds before clearing the marker and allowing network readiness. On failure the marker remains. Rollback accounts for elapsed monotonic time and is attempted only if the target remains below the floor. The BOE unit synced from its RTC. Online downloads starting in 1970 have only host and virtual test coverage.

### Temporary boot

With the tablet in fastboot, run on the computer:

```sh
fastboot -s DEVICE_SERIAL boot /path/to/macos-boot.img
```

The default development configuration resets after five minutes, returning to the installed system. `--persistent-data` reads and writes the whole system disk in its store on the `macos` partition. With `--esp`, firmware reads `EFI/DARWIN/BOOT.BIN` from `macos_esp`.

### Stage 0 and unified boot manager

Tablet updates require the same macOS build, matching owner data and hook, and a scan consistent with live APFS System/Preboot UUIDs and the transaction checkpoint. Missing scans, damaged or changed boot components and cross-build Data preservation require the host. System UUID and root code determine whether the host installs System/Preboot beside existing volumes in disjoint space. Changed Stage 0 or UEFI requires a separate trial and ACK before writing `boot_a` and verifying full readback. Check ESP firmware generation, sensor repair and LUN4 slot mark independently.

One-shot requests (`0x50`), stage (`0x4b`), trial ACK (`0x45`) and Fastboot (`0x48`) are separate. After cancelling a restart, reopen PianoStatus, check Next Boot and select Cancel if needed. PianoStatus reads both changelogs directly from main for versions and notes only. The installer checks release assets separately. Default boot disables automatic macOS updates and suppresses the badge via a `uchg`-protected managed plist and conditional job suppression (`26C62` still force-enrolls `autoCheckForUpdates`); see the [FAQ](FAQ.en.md#how-do-i-check-for-and-install-updates) for opt-out (`sudo touch /private/var/db/piano-allow-macos-updates` and reboot).

The [Wi-Fi OTA design](WIFI-OTA-DESIGN.en.md) covers read-only diagnostics only. It grants no staging or trial boot authority.

At power-on ABL enters Stage 0 (`boot/stage0/`): charger and recovery modes jump straight to the stock kernel when Android is present; otherwise Stage 0 checks the one-shot request kept across resets in PMIC SDAM2 (`0x50..0x57`) and the SPMI volume keys and enters embedded UEFI and `EFI/UniXNU/UniXNU.efi` on `macos_esp`. `UniXNU.efi` reads `EFI/UniXNU/unixnu.toml`: macOS boots from `EFI/DARWIN/BOOT.BIN`, Linux loads `/boot/piano/` from `linux_rootfs` via `Ext4Dxe.efi` with live FDT calibration/memory transplant, and Android boots via Stage 0 on the next warm reset. Both macOS and Ubuntu support `boot-switch next` for a one-shot target; Ubuntu also provides `boot-switch list` and `boot-switch default` (`macos_esp` is read-only under macOS, which provides only `next` and `clear-attempts`).

When UniXNU recovers identity from Android v4 bootconfig, `lfdt_records()` follows Linux value boundaries. Unquoted values may contain embedded equals signs, spaces and quotes. Comma-separated arrays stay on one line and stop at `;`, `{` or `}`. The six serial, unlock and slot keys still require scalars.

### Boot guard and fallback

“Install and update” is a Linux-type menu entry and consumes no installed-OS attempts. When macOS pauses, an available installer can be selected without a countdown. Refresh verifies `EFI/installer/<version>-<manifest-sha256>/{Image,initramfs.img,piano.dtb,cmdline,.installer-manifest.json}` before switching the menu. A matching EFI boot confirms the generation and retires verified, unreferenced siblings under the writer and menu locks. On 3-OS layouts, menu-path lookup exempts only valid ASCII-printable rooted path operands with `scope=("entry",)`, `type=="linux"`, and `volume==LINUX_ROOTFS_NAME` from ESP lookup; malformed paths fail closed. Unresolved ESP paths defer cleanup and retain `confirmed-installer.json`. Without either record, only older releases qualify and the active manifest must match independent GitHub release metadata. Direct Fastboot boot cannot confirm. OS update is separate. A host bundle alone does not guarantee the entry exists.

For tablet updates, even on resume, a separate check requires the peak allocation across successive writes plus 32 MiB. It counts temporary files alongside destinations until rename, conditional boot rotation, retained firmware and transaction rewrites. Keep recovery copies. This margin applies once to the peak, independently of fixed floors and host workspace sizing.

Launcher attempts and `UniXNU.prev.efi` are independent of macOS fallback. After two failures only a root-compatible `BOOT.PREV.ID` permits attempts 3–4 with `BOOT.PREV.BIN` before pausing. Otherwise pause immediately. Terminal recovery may power off without VBUS or return to Fastboot. The kernel guard observes WindowServer execution, independent of desktop usability and timed RAM trial.

## Storage

Internal storage uses three dedicated partitions:

| Partition | Type | Contents |
| --- | --- | --- |
| `macos_esp` | EFI System, FAT32, 1 GiB | `EFI/DARWIN/BOOT.BIN`, `VERSION`, plus other firmware and this tablet's calibration files |
| `macos_nvram` | Project-defined fixed GUID, 8 MiB | Reserved NVRAM backing partition; zeroed at installation, no runtime reader or writer yet |
| `macos` | Apple APFS | ≥64 GiB · System, Data, Preboot, VM · `disk.sparse` + `disk-header.sparse` (format only) |

`BOOT.BIN` holds the kernel collection, the Apple device tree, the system disk's empty seed, the project image and the trust cache. The project image carries the project's own components and is shown read-only over the project's own directories at boot, so they are replaced together when an upgrade replaces `BOOT.BIN`; see [building](BUILD.en.md#complete-desktop-build). UEFI identifies the read-only window by GPT type and the `macos_esp` name and reads `BOOT.BIN` from it.

The 1 GiB iSC has three volumes (xART, Hardware and iSCPreboot) and four slots. The `apfsprogs-volume-limit.patch` at `1988ee6a` lets the checker accept this layout while enforcing the size-based minimum and 100-slot maximum.

| ESP directory | State and use |
|---|---|
| `EFI/DARWIN/` | `BOOT.BIN`, `VERSION`, `IDENTITY.BIN`, `UPDATE.TXN` |
| `EFI/DARWIN/firmware/` | Read-only collection of 17 files from `super`, `modem_a` and `bluetooth_a`. `current/COMPLETE` records observed lengths and SHA-256 digests. Keep a valid `previous/`. Touch, WN8030, FS19xx and Wi-Fi can match original pins or the current inventory. Legacy ESP paths still require pins. |
| `EFI/UniXNU/` | `UniXNU.efi`, `unixnu.toml` and `piano-sensors.pack`. The pack combines `persist`, SoC attributes and ROM data. OS3.0.303.0.WPYCNXM supplies 66 ODM/vendor reference records. The complete pack loaded on OS4.0.6.0.XPYCN held 318 entries. |
| `EFI/DARWIN/scan/` | `root-inventory.json`, `apple.trustcache`, `disk.json`, `recipe.toml` |
| `EFI/DARWIN/setup/` | `state.json` records local installation, `update/target.json` binds a staged update, `pending-installer.json` marks an installer awaiting confirmation and `confirmed-installer.json` tracks cleanup retries. |
| `EFI/piano-installer/backup/` | Tablet recovery files. Host legacy `install-state.json` and upgrade `update-backup/` are separate. Keep independent backups. |

Stop until Virtual A/B merge completion is confirmed. Never edit `super` by hand. Check the [LP metadata rules](../pins/README.en.md) before proceeding.

See [four layouts](BUILD.en.md#standalone-installer-and-bundle) and [installation](INSTALL.en.md).

## How each subsystem is implemented

| Subsystem | Reference | Implementation | Code |
| --- | --- | --- | --- |
| CPU, memory and thermal | macOS: XNU, `IOPlatformExpert`; Linux: `scmi-cpufreq`, `tsens-v2`, `qcom-spmi-adc5-gen3` | All eight CPU cores enabled; UEFI/DarwinLoader compute the memory map dynamically from ABL's live FDT on every boot (~14.8 GiB usable on the 16 GB model); Sm8750Thermal uses symmetric cpufreq rate limiting, preserves `UTIL_EST` across preemptions, aggregates split-BCM DDR votes via `Sm8750BandwidthVotes` (8 ms rise debounce, 64 ms drop hysteresis, `WAKE_UNSAFE` deferral), and keeps thermal protection | `kernel/`, `boot/darwin/`, `drivers/soc/thermal/` |
| System root volume | macOS: `IOBlockStorageDevice`; Linux: `ufs-qcom` | macOS is read from internal UFS storage; `HostLifecycle.h` safely rolls back partial `hostBringUp()` failures while validating GPT entry geometry and quarantining live DMA stages; `UfsRpmbSession.h` adds a default-off (`native-ufs-rpmb-ro=0`) read-only RPMB (W-LUN `0xC4`) session boundary and slot escrow (slot 31 excluded, hidden private symbols, host tests only) | `drivers/soc/ufs/`, `drivers/common/ramblock/` |
| Display and graphics | [TurnipMetal](METAL.en.md) | Adreno 830 with four hardware rings (WindowServer on ring 0, applications on rings 1–3), 1536 MiB reserved for the desktop, out-of-process `MTLCompiler`, the frame-driven `A830Governor`, touch pre-wake and per-surface scanout synchronization. WindowServer composites the software cursor on the two-mixer BOE panel by default (`native-gop-display-hw-cursor=0`). A scaled cursor can move independently during GPU waits only when the four-mixer hardware cursor path is enabled. Verify desktop flips separately. Public prebuilt uses linear QSEED. See [benchmarks](../userland/bench/README.en.md). | `drivers/soc/gpu/`, `drivers/soc/display/`, `userland/metal/` |
| Applications | macOS: XNU, AppKit | arm64 command-line programs and AppKit graphical apps, including ad-hoc signed applications; `KeyStoreStandIn` supports 26C62 selector 142/150/`device.uuid` queries, selector 42 pure password verification (16-slot real-UID backoff isolation, opt-in native `fEnrollDeadline` refresh on verified match), and selector 43 software NIST P-256/P-384 and Kyber/ML-KEM reference keys | `kernel/`, `image/`, `drivers/common/platform/` |
| Touchscreen | macOS: `IOHIDDevice`; Linux: `nt36532` | Controller initialization, firmware communication, default pure native direct multi-touch (`piano-touch-mt=0`, 1–10 fingers on `PianoTouchScreen`, `piano-touch-mt=1` opt-in), default `19.2 MHz` GENI SPI (`piano-touch-khz=19200`, `9600` rollback), preallocated HID report buffer reuse (`fScreenReportBuf`), GPU pre-wake before `handleReport()`. A single electrode below four times the blob threshold cannot start or confirm a touch. The reference waits for tracked contacts to end and for clear glass after a loss. A weak isolated tap can be missed, and a stuck electrode can keep input muted after a loss. | `drivers/board/piano/touch/` |
| On-screen keyboard | macOS | `piano-osk` controls one `PianoTouchKeyboard` per session. PianoStatus offers manual Show and Hide by default. With Auto-show enabled and no physical keyboard, a finger or pen tap in text raises it. Mouse clicks do not. Login and lock screens show it directly without hardware. After five seconds without a ready keyboard, the agent falls back to the Accessibility Keyboard. Hold Hide in landscape to toggle split layout. Double-tapping a modifier sends two presses. | `userland/osk/`, `userland/menubar/` |
| Active pen | NT36532 | Pen scanning is off by default. Optional telemetry records pen frames. The driver does not publish a macOS HID pen. SC96231 hardware is probe-only. Power arbitration and shutdown on fault are host models. Boot Hall readings and pen input do not establish wireless charging. There is no charging switch. | `drivers/board/piano/touch/`, `drivers/board/piano/pen-charger/` |
| WN8030 | [PianoKeyboard](../drivers/board/piano/keyboard/README.md) | Three-slot pad, confirmed-write replay and timer refresh after input drain. `piano-keyboard-backlight=50` (0–100), `piano-keyboard-backlight-idle=30` (0–3600 s, 0 disables the timeout); `CoverAuth.h` offline auth lifecycle (4-slot mailbox, 5000 ms timeout, host tests only, no live backend) defaults enabled (`1`) when `/chosen/piano-cover-auth` is absent and can be disabled with `piano-keyboard-auth=0` or the DT property | `drivers/board/piano/keyboard/` |
| Wi‑Fi | macOS CoreWLAN and Linux `ath12k` | A privileged loader submits six private files from `/Library/Firmware/WCN7860/` in chunks. Sm8750Wifi checks the complete set before starting its worker. User space supplies the supplicant, desktop toggle and CoreWLAN join program. Root-port iMSI-RX (GIC SPI 141) drives the rings. AWDL RX selection (`reo_rx`) opens only after a peer is heard. Reserves 16 control TX cookies and 4 TCL slots (`gCtrlTxQueue` drained first, 500 ms `dpTeardownDrain()`), exposing read-only `machdep.sm8750_wifi_txstats` and default-off `sm8750-wifi-peerflush=0`. Coverage includes 5 GHz WPA2/WPA3, association through the system interface, DHCP, DNS and HTTPS. | `drivers/soc/wifi/`, `userland/wifi-services/` |
| Bluetooth | macOS: `IOBluetooth`, Linux: `hci_qca` | WCN7860 loads firmware from stock `bluetooth_a` (the FAT reader can fall back to B, release collection uses A only). NVM is limited to 16,384 bytes. The kernel exposes POSIX H4 UART to `BlueTool` and `bluetoothd`. H4 registered on the OS4 tablet. Pairing and audio streaming remain untested on hardware. | `drivers/soc/bluetooth/`, `userland/bt-probe/` |
| Audio | CoreAudio, ADSP | Four FS19xx amplifiers (`SpeakerRoute.h` rotates channels with screen orientation) and VA DMIC capture path (restoring 150 Hz HPF after 300 ms settling) | `drivers/board/piano/audio/`, `drivers/soc/audio/` |
| PianoPower | BQ27Z561 × 2 + SC8541 | Public keyless builds retain 5/9/12 V PD, QC, 9 V PPS, limits, bypass and `piano-power-policy=1`. Unlisted ADSP firmware can promote to `probe-os4` after two clean, consistent `os4-candidate` rounds (revoked and locked out on contradiction). Pump defaults off. Admitted standard PPS 2:1 with `piano-power-cp=1` has a 5000 mA budget. Only authenticated private MiPPS can extend it to 6000 mA. See [FAQ](FAQ.en.md) for CV, thermal bypass, floorSync and grouped-list. | `drivers/soc/power/` |
| Backlight | Linux: `ktz8866` | System brightness control, synchronized dual backlights (two KTZ8866) and display off/on | `drivers/board/piano/backlight/` |
| Ambient light and rotation | `IOHIDEventService`, `sm8750-rotated` | Desktop `sm8750-sensors=4 sm8750-rotate=3 piano-touch-flip=2 piano-touch-rotate=1`. Panel correction and touch rotation are separate. Display-on waits use stream deadlines. Rotation considers accelerometer, cover, Hall state and rotation lock. The owner confirmed live `Sm8750AlsService` readings, automatic brightness and four-way gravity rotation that pauses with the keyboard cover attached. | `drivers/soc/sensors/`, `drivers/board/piano/touch/`, `drivers/soc/adsp/` |
| Six HID readings | `Sm8750ThermalHidService`, `PowerHidService` | The first reports two CPU cluster and GPU temperatures (°C), withdrawing missing samples. The second reports pack temperature (°C), net current (A, positive into pack) and voltage (V) separately from USB input. Gauge failure or charger reset withdraws all three until valid samples return. | `drivers/common/hid/`, `drivers/soc/thermal/`, `drivers/soc/power/` |
| Sleep and wake | macOS: `IOPMrootDomain`; Linux: `pm8941-pwrkey` | `s2idle` deep sleep (core power domain off) with power-key wake (`PianoButtons` sleeps on PMIC SPMI IRQs), hall-lid screen-off (`piano` GPIO 80 / PDC 122 / INTID 665 via `Sm8750TlmmIrq` v2 shared `wakeSlot`) and automatic Wi‑Fi rejoin; wakes scheduled by the system do not fire yet. [Experimental fingerprint wake](FAQ.en.md#why-is-touch-id-missing-from-system-settings-on-piano) routes the GPIO85 rising edge through PDC 124 to SPI 667 and tracks a fingerprint wake counter. | `kernel/`, `drivers/board/piano/input/`, `drivers/soc/power/` |
| USB-C | PianoPower UCSI + DWC3 | Role polling is capped at 250 ms when SPI 133 is unavailable or when wall-idle is enabled and the port is idle, unconfigured or link-asleep. Empty ports and eligible chargers normally debounce for 500 ms. Unconfigured PD can enter wall-idle directly. Non-PD exit takes 1000 ms. See [DWC3](../drivers/soc/usb/Sm8750Dwc3/README.md). | `drivers/soc/usb/` |
| Video | Iris VPU 3.5 | `sm8750-video=6 sm8750-video-vt=1`, `vpu35_4v.mbn`. Earlier observations include zero-copy VideoToolbox 1080p H.264 and 4K HEVC, sleep/wake and 8K HEVC. Sandboxed `VTDecoderXPCService` decode. HEIC tiles decode only. 8-bit encode allows ≤8192 per side within an 8192×4352 block budget. P010 tests cap at 4096×2176. Clients can request low-latency rate control. The encoder selects a level for the load. Up to 16 sessions share per-frame and 8K60-equivalent throughput budgets. These are admission limits. Teardown wakes and waits for workers, propagates close errors and releases surfaces. | `drivers/soc/video/`, `userland/video-service/` |
| External displays | Linux: `drm/msm/dp`, `phy-qcom-qmp-combo` | `Sm8750Dp` defaults to hotplug on `piano`. Power-up requires an attached client. The driver implements link training and scanout, but physical monitor compatibility still needs testing. | `drivers/soc/dp/` |
| Infrared | SPI15 MOSI on GPIO29 | Off by default. A single `piano-ir=1` publishes `PianoIR/BootIRSurvey` once. It records the GPIO output, pad and latch low condition, raw GCC branches and the CLK_SEL 0 configuration. No transmission or active frequency measurement. | [IR survey](../drivers/board/piano/ir/PianoIR.cpp) |
| Cameras and flash | GCC, TLMM and PM8550 | `piano` enables `sm8750-camera=5` (CoreMediaIO ABI v2 live stream, front/rear 1080p30 + Spectra TFE 980 + GT9764 AF) and `sm8750-torch=2` (PM8550 torch and hardware-timed 400 mA / <=300 ms flash pulse) by default; each driver skips probing without its boot argument. | [Camera](../drivers/soc/camera/INTEGRATION.en.md), [light](../drivers/soc/torch/README.en.md) |
| NPU | Hexagon | No inference driver yet. The 25 MiB CDSP region allocates 8 MiB to sensor FastRPC and reserves 16 MiB for audio. Resolve the overlap before starting CDSP. | [DSP memory layout](../drivers/common/include/Sm8750DspMemory.h) |

See [Power and scanout](METAL.en.md#power-and-scanout) for QSEED4 geometry, cursor requirements and cold-wake checks.

Apple Account sign-in works. Find My Mac, FileVault and iCloud Advanced Data Protection remain unsupported. Software keybags and SecureToken cannot supply SEP-backed LocalPolicy or Device Owner Credentials. There is no persistent hardware NVRAM controller. The reserved `macos_nvram` partition provides none, and `piano-persist.sh` replays only selected variables from Data. App Store downloads and iCloud sync remain unverified.

[Route C](../SECURITY.en.md) gates `/arm-io/mesa` (including `gIONameKey` `"mesa"`, `0x52`, and honest zero-enrolled read-only handlers `0x50`/`0x54`/`0x2e`/`0x41`/`0x38`/`0x3a`), seven adopted low32 spans (1306.461 MiB) with XNU radix page lookup (up to 32 skipped gap descriptors), and explicit single-use AKS receipts via selector 10 behind `piano-fp=1 piano-fp-native=1`. `KeyStoreStandIn` selector 42 refreshes `fEnrollDeadline` when eligible; synthesized `cmd 1014` uses `GF_GROUP = 0` and `cmd 1113` frames a fixed `1111` request. Data replay can include `sm8750-keystore-fp-bindings` authenticated with `InstallationSecret`. First unlock after reboot requires a password. There is no ACM/login bridge or automatic GUI unlock; end-to-end Settings enrollment and unlock remain unverified on hardware.

Sleep policy accepts up to 2048 bytes in 2049 bytes of storage including a spare terminator. User cancellation before suspend balances an outstanding `WillSleep` once, including on AC power or repeated key presses. Cancellation does not demonstrate sleep.

The 0.11.0 AirDrop transfers were upstream results. AWDL code, a Wi-Fi link and Bluetooth H4 registration cannot establish transfer success. End-to-end AirDrop, Bluetooth pairing and audio on `piano` remain unverified. CSOT and Global hardware each need separate qualification.

## Where the names come from

`piano` identifies Xiaomi Pad 8 Pro. Preserve shipped ABI and follow [naming rules](../CONTRIBUTING.en.md#naming) for new paths.

## Gunyah guests

DarwinLoader forwards the live resource manager queue capabilities and interrupts to `/chosen/gunyah-resource-manager` (16 + 24 bytes). The EL1 driver checks the EL2 API and requests the host VMID before publishing its service. It masks queue and vCPU interrupts during sleep and restores active lines on wake.

`piano-virt` supplies an arm64 Linux Image, guest FDT and virtio console, storage and network devices. Each vCPU runs on a host thread. The example guest is built separately with `bash userland/virt/guest/build.sh OUT` in an arm64 Docker environment. Hardware operation on piano remains unverified.

The packaged `piano-virt` uses vmnet and supports a read-only [`--probe`](BUILD.en.md#inputs). The [Alpine guide](GUNYAH.en.md) uses standalone `gh-linux` and `gh-nat` instead.
