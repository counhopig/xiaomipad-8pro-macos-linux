<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Architecture

[中文](ARCHITECTURE.md)

```text
Linux host
│  Inputs: macOS, SDKs and KDK obtained from Apple, plus this repository
│
├─▶ tools/build    builds the bundle (personal use only, not redistributable)
└─▶ tools/install  preview · conditional System/Preboot and boot_a update
                       │
                       ▼
Xiaomi Pad 8 Pro starts
│  Stock bootloaders (XBL → ABL, unlocked, unmodified); the stock Gunyah hypervisor stays at EL2
│
└─▶ boot_a Stage 0
     ├─▶ Stock Android kernel (layouts with Android, via request or charger/recovery mode)
     └─▶ Board UEFI → UniXNU boot menu on macos_esp (UniXNU.efi)
          ├─▶ Ubuntu: loads kernel from linux_rootfs via Ext4Dxe with live FDT transplant
          └─▶ macOS: DarwinBoot reads BOOT.BIN from the ESP
               └─▶ XNU kernel: Apple's open-source kernel plus this project's patches, at EL1
                    └─▶ Native drivers for display, GPU, storage, touch, keyboard, Wi-Fi, audio, sensors and power
                         └─▶ macOS desktop

Partitions: Android (16 GiB) │ Linux (optional) │ macOS: ESP · NVRAM · system disk
```

## Repository layout and where changes go

The stock boot chain (XBL / TZ / Gunyah → unlocked ABL) stays unmodified; Gunyah stays at EL2, so this system runs a 4 KiB-page XNU kernel built from published source at EL1. The kernel uses 4 KiB pages for faults and exposes 16 KiB pages to 64-bit processes through their maps, the commpage and VM statistics. Each layer and type of change belongs in one place:

| Layer / change | Location | Boundary and notes |
| --- | --- | --- |
| Board UEFI and boot menu | `firmware/` | Board UEFI patches and the `UniXNU.efi` boot manager; stock XBL/TZ/Gunyah/ABL are untouched |
| Bootloader and device tree | `boot/` | Stage 0, DarwinBoot and Apple device-tree generation from board parameters |
| Board parameters | `boards/<board>/board.toml` | Single source of truth for fixed addresses, GPIOs, buses, voltages and timings; never constants in shared code |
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
| Plane 1: Board Contract & Boot Handoff | `boards/<board>/board.toml`, `boot/`, `firmware/` | `board.toml` is the single source of truth for addresses, GPIOs, buses, voltages, and timings; Stage 0, the PMIC SDAM2 cross-reset mailbox, board UEFI / `UniXNU.efi`, and `DarwinBoot` synthesize the Apple Device Tree and hand off to EL1 while leaving stock XBL/TZ/Gunyah/ABL untouched |
| Plane 2: Kernel Core & Darwin 26 ABI Boundary | `kernel/patches/<xnu version>/` | EL1 4 KiB-page XNU patch series (bijective with `series`); full Darwin 26 / macOS 27.3 syscall, descriptor, and IOKit KPI/vtable parity; callers are authenticated strictly by UID or entitlement, never by process name or blanket sandbox grants |
| Plane 3: SoC Interconnect, Power, Thermal & Scheduler Closed-Loop Plane | `drivers/common/`, `drivers/soc/{thermal,power,adsp}/`, `kernel/` | Unified RPMh active/sleep TCS cache, PDC wakeup routing, LLCC and stage-1 SMMU isolation; runqueue/QoS-driven CPU/GMU DVFS, closed-loop junction/skin thermal control bridged to macOS thermal notifications, dual battery gauges and USB input power sampling, and `s2idle` rail collapse |
| Plane 4, graphics, display and media | `drivers/soc/{gpu,display,dp,video,camera}/`, `userland/metal/` | TurnipMetal submits work through `gpu_abi.h`. The kernel manages residency, per-connection handles, queues and timelines. Display and video wait on the producer of each surface via `GpuFrame.h`. |
| Plane 5: Stock Userland Integration & Zero-Modification Policy | `image/`, `userland/` | The Apple System volume in the system disk on `macos` stays unmodified and read-only (only its volume group field is written); all project frameworks, daemons, firmware files, and signed utilities ship exclusively in the read-only Project overlay image and trust cache inside `BOOT.BIN`, integrating with stock macOS services through standard OS contracts |

### De-patchification rule

Drivers live under `drivers/`, with kernel collection linking in `tools/build-support/kc/`. Imported subtrees record their revision and source paths in `ORIGIN.toml`. Use `tools/upstream-diff drivers/soc/gpu`, `tools/upstream-diff userland/metal` and `tools/upstream-diff tests/metal` to compare changes. Both graphics products use the external Mesa source pinned in `pins/mesa.lock.toml` and the ordered `userland/metal/mesa/series`. Register host checks for new hardware policy in `tests/host-tests.toml` with warnings enabled, ASan and UBSan.

## Boot modes

| Mode | Entry | Use |
| --- | --- | --- |
| Temporary boot | `fastboot boot` from a computer | Development and testing; no boot partition is written |
| macos / linux-macos | `--no-android` v2 | Build and plan only. No persistent standalone write. Existing updates require matching boot components. |
| android-macos / android-linux-macos | Android v4 + UniXNU.efi | Fresh installs and reinstalls are preview-only. |

An unlocked bootloader, dedicated macOS partitions and local payloads are required. The [build guide](BUILD.en.md) covers dependencies and system volumes. The [installation guide](INSTALL.en.md) explains preview-only fresh installs and the conditions for updating an existing tablet.

### Temporary boot

With the tablet in fastboot, run on the computer:

```sh
fastboot -s DEVICE_SERIAL boot /path/to/macos-boot.img
```

The default development configuration resets after five minutes, returning to the installed system. `--persistent-data` reads and writes the whole system disk in its store on the `macos` partition. With `--esp`, firmware reads `EFI/DARWIN/BOOT.BIN` from `macos_esp`.

### Stage 0 and unified boot manager

Update checks System UUID and root code for System/Preboot replacement. Stage 0 and UEFI separately determine the need for trial, ACK and boot_a re-hook. Check the LUN4 slot-A mark separately.

At power-on ABL enters Stage 0 (`boot/stage0/`): charger and recovery modes jump straight to the stock kernel when Android is present; otherwise Stage 0 checks the one-shot request kept across resets in PMIC SDAM2 (`0x50..0x57`) and the SPMI volume keys and enters embedded UEFI and `EFI/UniXNU/UniXNU.efi` on `macos_esp`. `UniXNU.efi` reads `EFI/UniXNU/unixnu.toml`: macOS boots from `EFI/DARWIN/BOOT.BIN`, Linux loads `/boot/piano/` from `linux_rootfs` via `Ext4Dxe.efi` with live FDT calibration/memory transplant, and Android boots via Stage 0 on the next warm reset. Both macOS and Ubuntu support `boot-switch next` for a one-shot target; Ubuntu also provides `boot-switch list` and `boot-switch default` (`macos_esp` is read-only under macOS, which provides only `next` and `clear-attempts`).

### Boot guard and fallback

Launcher attempts and `UniXNU.prev.efi` are independent of macOS fallback. After two failures only a root-compatible `BOOT.PREV.ID` permits attempts 3–4 with `BOOT.PREV.BIN` before pausing. Otherwise pause immediately. Terminal recovery may power off without VBUS or return to Fastboot. The kernel guard observes WindowServer execution, independent of desktop usability and timed RAM trial.

## Storage

Internal storage uses three dedicated partitions:

| Partition | Type | Contents |
| --- | --- | --- |
| `macos_esp` | EFI System, FAT32, 1 GiB | `EFI/DARWIN/BOOT.BIN`, `VERSION`, plus other firmware and this tablet's calibration files |
| `macos_nvram` | Project-defined fixed GUID, 8 MiB | Reserved NVRAM backing partition; zeroed at installation, no runtime reader or writer yet |
| `macos` | Apple APFS | ≥64 GiB · System, Data, Preboot, VM · `disk.sparse` + `disk-header.sparse` (format only) |

`BOOT.BIN` holds the kernel collection, the Apple device tree, the system disk's empty seed, the project image and the trust cache. The project image carries the project's own components and is shown read-only over the project's own directories at boot, so they are replaced together when an upgrade replaces `BOOT.BIN`; see [building](BUILD.en.md#complete-desktop-build). UEFI identifies the read-only window by GPT type and the `macos_esp` name and reads `BOOT.BIN` from it.

See [four layouts](BUILD.en.md#standalone-installer-and-bundle) and [installation](INSTALL.en.md).

## How each subsystem is implemented

| Subsystem | Reference | Implementation | Code |
| --- | --- | --- | --- |
| CPU, memory and thermal | macOS: XNU, `IOPlatformExpert`; Linux: `scmi-cpufreq`, `tsens-v2`, `qcom-spmi-adc5-gen3` | All eight CPU cores enabled; UEFI/DarwinLoader compute the memory map dynamically from ABL's live FDT on every boot (~14.8 GiB usable on the 16 GB model); Sm8750Thermal uses symmetric cpufreq rate limiting, preserves `UTIL_EST` across preemptions, aggregates split-BCM DDR votes via `Sm8750BandwidthVotes` (8 ms rise debounce, 64 ms drop hysteresis, `WAKE_UNSAFE` deferral), and keeps thermal protection | `kernel/`, `boot/darwin/`, `drivers/soc/thermal/` |
| System root volume | macOS: `IOBlockStorageDevice`; Linux: `ufs-qcom` | macOS is read from internal UFS storage; `HostLifecycle.h` safely rolls back partial `hostBringUp()` failures while validating GPT entry geometry and quarantining live DMA stages | `drivers/soc/ufs/`, `drivers/common/ramblock/` |
| Display and graphics | [TurnipMetal](METAL.en.md) | Adreno 830 with four hardware rings (WindowServer on ring 0, applications on rings 1–3), 1536 MiB reserved for the desktop, out-of-process `MTLCompiler`, the frame-driven `A830Governor`, touch pre-wake and per-surface scanout synchronization. | `drivers/soc/gpu/`, `drivers/soc/display/`, `userland/metal/` |
| Applications | macOS: XNU, AppKit | Command-line programs and AppKit graphical apps, including ad-hoc signed applications; `KeyStoreStandIn` supports 26C62 selector 142/150/`device.uuid` queries and selector 43 software NIST P-256/P-384 and Kyber/ML-KEM reference keys | `kernel/`, `image/`, `drivers/common/platform/` |
| Touchscreen | macOS: `IOHIDDevice`; Linux: `nt36532` | Controller initialization, firmware communication, default pure native direct multi-touch (`piano-touch-mt=0`, 1–10 fingers on `PianoTouchScreen`, `piano-touch-mt=1` opt-in), default `19.2 MHz` GENI SPI (`piano-touch-khz=19200`, `9600` rollback), preallocated HID report buffer reuse (`fScreenReportBuf`), GPU pre-wake before `handleReport()`, and the automatic `piano-osk` on-screen keyboard. A single electrode below four times the blob threshold cannot start or confirm a touch. The reference waits for tracked contacts to end and for clear glass after a loss. A weak isolated tap can be missed, and a stuck electrode can keep input muted after a loss. | `drivers/board/piano/touch/`, `userland/osk/` |
| Active pen | NT36532 | Pen scanning is off by default. Optional telemetry records pen frames. The driver does not publish a macOS HID pen. | `drivers/board/piano/touch/` |
| WN8030 | [PianoKeyboard](../drivers/board/piano/keyboard/README.md) | Three-slot pad, confirmed-write replay and timer refresh after input drain. `piano-keyboard-backlight=50` (0–100), `piano-keyboard-backlight-idle=30` (0–3600 s, 0 disables the timeout) | `drivers/board/piano/keyboard/` |
| Wi‑Fi | macOS: CoreWLAN; Linux: `ath12k` | Sm8750Wifi, WCN7860 firmware, supplicant, desktop toggle and CoreWLAN join program; rings are driven by root-port iMSI-RX (GIC SPI 141) and AWDL RX selection (`reo_rx`) opens only after a peer is heard; 5 GHz WPA2/WPA3, association through the system interface, DHCP, DNS and HTTPS access | `drivers/soc/wifi/`, `userland/wifi-services/` |
| Bluetooth | macOS: `IOBluetooth`; Linux: `hci_qca` | WCN7860 firmware loaded from the stock `bluetooth_a` partition, connected through an in-kernel POSIX H4 UART compatibility shim to stock `BlueTool` and `bluetoothd` (Classic and BLE discovery, pairing and A2DP audio transport) | `drivers/soc/bluetooth/`, `userland/bt-probe/` |
| Audio | CoreAudio, ADSP | Four FS19xx amplifiers (`SpeakerRoute.h` rotates channels with screen orientation) and VA DMIC capture path (restoring 150 Hz HPF after 300 ms settling) | `drivers/board/piano/audio/`, `drivers/soc/audio/` |
| PianoPower | BQ27Z561 × 2 + SC8541 | 9 V PPS, 12/9 V PD, QC · `piano-power-cp=1` opt-in · CV, thermal bypass, floorSync, grouped-list · [FAQ](FAQ.en.md) | `drivers/soc/power/` |
| Backlight | Linux: `ktz8866` | System brightness control, synchronized dual backlights (two KTZ8866) and display off/on | `drivers/board/piano/backlight/` |
| Ambient light and display rotation | `IOHIDEventService`, `sm8750-rotated` | The sensor reports lux for CoreBrightness. Automatic brightness adjustment still needs testing. `Sm8750Sensors` waits on stream deadlines while the display is on (no 4 Hz polling). Accelerometer readings drive four-way display rotation. Desktop builds enable touch rotation with `piano-touch-rotate=1` alongside the panel correction `piano-touch-flip=2`. | `drivers/soc/sensors/`, `drivers/board/piano/touch/`, `drivers/soc/adsp/` |
| Hardware monitoring | macOS HID sensor services | Apps can query both CPU cluster temperatures, GPU temperature and battery temperature, net current and voltage. Failed gauge samples and charger restarts withdraw all three battery readings until a valid sample arrives. | `drivers/common/hid/`, `drivers/soc/thermal/`, `drivers/soc/power/` |
| Sleep and wake | macOS: `IOPMrootDomain`; Linux: `pm8941-pwrkey` | `s2idle` deep sleep (core power domain off) with power-key wake (`PianoButtons` sleeps on PMIC SPMI IRQs), hall-lid screen-off (`piano` GPIO 80 / PDC 122 / INTID 665 via `Sm8750TlmmIrq` v2 shared `wakeSlot`) and automatic Wi‑Fi rejoin; wakes scheduled by the system do not fire yet | `kernel/`, `drivers/board/piano/input/`, `drivers/soc/power/` |
| USB-C | PianoPower UCSI + DWC3 | Role polling is capped at 250 ms when SPI 133 is unavailable or when wall-idle is enabled and the port is idle, unconfigured or link-asleep. Empty ports and eligible chargers normally debounce for 500 ms. Unconfigured PD can enter wall-idle directly. Non-PD exit takes 1000 ms. See [DWC3](../drivers/soc/usb/Sm8750Dwc3/README.md). | `drivers/soc/usb/` |
| Video | Iris | `piano` enables `Sm8750Video` by default (`sm8750-video=6 sm8750-video-vt=1`, loading `vpu35_4v.mbn`), supporting 16-session macroblock budgeting, multi-session encode, HEIC grid tile decode, and sandboxed decode via `VTDecoderXPCService`; zero-copy VideoToolbox 1080p H.264/HEVC encode/decode and sleep/wake are verified on hardware. | `drivers/soc/video/`, `userland/video-service/` |
| External displays | Linux: `drm/msm/dp`, `phy-qcom-qmp-combo` | `Sm8750Dp` publishes the last valid notification from port 0 in `LastPortEvent`. The lane count describes the pin assignment. Link training and external scanout remain unimplemented. | `drivers/soc/dp/` |
| Infrared | SPI15 MOSI on GPIO29 | Off by default. A single `piano-ir=1` publishes `PianoIR/BootIRSurvey` once. It records the GPIO output, pad and latch low condition, raw GCC branches and the CLK_SEL 0 configuration. No transmission or active frequency measurement. | [IR survey](../drivers/board/piano/ir/PianoIR.cpp) |
| Cameras and flash | GCC, TLMM and PM8550 | `piano` enables `sm8750-camera=5` (CoreMediaIO ABI v2 live stream, front/rear 1080p30 + Spectra TFE 980 + GT9764 AF) and `sm8750-torch=2` (PM8550 torch and hardware-timed 400 mA / <=300 ms flash pulse) by default; both drivers still decline to probe when their boot-arg is absent. | [Camera](../drivers/soc/camera/INTEGRATION.en.md), [light](../drivers/soc/torch/README.en.md) |
| NPU | Hexagon | No inference driver yet. The 25 MiB CDSP region allocates 8 MiB to sensor FastRPC and reserves 16 MiB for audio. Resolve the overlap before starting CDSP. | [DSP memory layout](../drivers/common/include/Sm8750DspMemory.h) |

## Where the names come from

`piano` identifies Xiaomi Pad 8 Pro. Preserve shipped ABI and follow [naming rules](../CONTRIBUTING.en.md#naming) for new paths.
