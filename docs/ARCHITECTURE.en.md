<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Architecture

[中文](ARCHITECTURE.md)

```text
Linux host
│  Inputs: macOS, SDKs and KDK obtained from Apple, plus this repository
│
├─▶ tools/build    builds the bundle (personal use only, not redistributable)
└─▶ tools/install  previews layouts over USB, updates boot files or restores the stock layout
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

The stock boot chain (XBL / TZ / Gunyah → unlocked ABL) stays unmodified; Gunyah stays at EL2, so this system runs a 4 KiB-page XNU kernel built from published source at EL1. Each layer and type of change belongs in one place:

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
| Plane 4: Unified Graphics, Display & Media Pipeline | `drivers/soc/{gpu,display,dp,video,camera}/`, `userland/{metal-v2,turnip,metal}/` | Built around four explicit primitives: `FenceTimeline` (monotonic 64-bit fence retirement, read-only shared memstore, and IRQ wakeups with no untimed driver `assert_wait`), `SwapChain` (hardware VSync, multi-pipe DPU scanout, and HiDPI scaling), `GpuVm` (coherent stage-1 SMMU virtual memory and deterministic capacity reclamation), and `ZeroCopySurface` (direct `IOSurface` sharing across Adreno 830 / Native Metal V2 & Turnip V1, DPU, and Iris VPU 3.5 VideoToolbox) |
| Plane 5: Stock Userland Integration & Zero-Modification Policy | `image/`, `userland/` | The Apple System volume in the system disk on `macos` stays unmodified and read-only (only its volume group field is written); all project frameworks, daemons, firmware files, and signed utilities ship exclusively in the read-only Project overlay image and trust cache inside `BOOT.BIN`, integrating with stock macOS services through standard OS contracts |

### De-patchification rule

All drivers under `drivers/` are direct in-tree C/C++ sources rather than `.patch` stacks against external driver repositories, and the kernel-collection linker scripts live in-tree under `tools/build-support/kc/`. The remaining imported upstream subtrees (9 trees total: `drivers/board/piano/ir/upstream/`, `drivers/common/crypto/`, `drivers/soc/camera/piano/`, `drivers/soc/dp/piano/`, `drivers/soc/power/PianoCharging/`, `image/apfs-tools/`, `userland/metal-v2/`, `userland/metal/NativeMetal/`, and `userland/metal/macOS-DroidVM/`) record their origin commit in a root `ORIGIN.toml`, are edited directly in-tree, and track upstream updates via `tools/upstream-diff`. Large third-party repositories (`metal2vulkan` and `Mesa`) remain out of tree and are patched through `userland/metal/patches/` (ordered by `series`) and `userland/turnip/patches/` (applied in sorted filename order). All new state machines, protocols, hardware control logic, and policies must be written as standalone C/C++ headers or translation units under `drivers/` and covered by `-Wall -Wextra -Werror` `ASan+UBSan` host unit tests registered in `tests/host-tests.toml`.

## Boot modes

| Mode | Entry | Use |
| --- | --- | --- |
| Temporary boot | `fastboot boot` from a computer | Development and testing; no boot partition is written |
| Single boot (`macos`) | Stage 0 + UEFI entry from `tools/boot-hook.py --no-android` in `boot_a` | Starts macOS by default; hold a Volume key at power-on to open the UniXNU menu |
| Multi-boot (`android-macos`, `linux-macos`, `android-linux-macos`) | Stage 0 entry from `tools/boot-hook.py` in `boot_a`, `UniXNU.efi` on the ESP | Unified boot menu switches across installed systems by default, `boot-switch next` or keys |

An unlocked bootloader, dedicated macOS partitions and local payloads are required. The [build guide](BUILD.en.md) covers dependencies and system volumes. The [installation guide](INSTALL.en.md) explains preview-only fresh installs and the conditions for updating an existing tablet.

### Temporary boot

With the tablet in fastboot, run on the computer:

```sh
fastboot -s DEVICE_SERIAL boot /path/to/macos-boot.img
```

The default development configuration resets after five minutes, returning to the installed system. `--persistent-data` reads and writes the whole system disk in its store on the `macos` partition. With `--esp`, firmware reads `EFI/DARWIN/BOOT.BIN` from `macos_esp`.

### Stage 0 and unified boot manager

For Android layouts, `tools/boot-hook.py` retains the stock v4 kernel and rollback index. When an update needs a new `boot_a`, the installer runs `uefi-esp.img` in RAM and checks the SDAM2 guard before writing v4 and verifying full readback. Cold boot and Android startup need separate validation. Daily switching uses one-shot requests.

At power-on ABL enters Stage 0 (`boot/stage0/`): charger and recovery modes jump straight to the stock kernel when Android is present; otherwise Stage 0 checks the one-shot request kept across resets in PMIC SDAM2 (`0x50..0x57`) and the SPMI volume keys and enters embedded UEFI and `EFI/UniXNU/UniXNU.efi` on `macos_esp`. `UniXNU.efi` reads `EFI/UniXNU/unixnu.toml`: macOS boots from `EFI/DARWIN/BOOT.BIN`, Linux loads `/boot/piano/` from `linux_rootfs` via `Ext4Dxe.efi` with live FDT calibration/memory transplant, and Android boots via Stage 0 on the next warm reset. Both macOS and Ubuntu support `boot-switch next` for a one-shot target; Ubuntu also provides `boot-switch list` and `boot-switch default` (`macos_esp` is read-only under macOS, which provides only `next` and `clear-attempts`).

### Boot guard and fallback

The continuing system is built with `--reset-after 0` and watched by both the kernel boot guard and Stage 0 attempt counter: if WindowServer has not executed 180 seconds after power-on, the kernel resets; once the desktop is up, `org.piano.boot-healthy` runs `boot-switch clear-attempts`. `stage0_sdam_guard_read()` uses a tri-state return (`-1` on invalid arguments/offset or I/O failure without modifying the output byte, avoiding false overwrites of persisted SDAM2 counters). After repeated unconfirmed boots, `UniXNU.efi` checks `BOOT.PREV.BIN` compatibility through the shared `boot/darwin/DarwinPrevCompat.h` helper, automatically prefers `BOOT.PREV.BIN` and `UniXNU.prev.efi`, and pauses on the menu. Builds without `--reset-after 0` reset after 300 seconds by default.

## Storage

Internal storage uses three dedicated partitions:

| Partition | Type | Contents |
| --- | --- | --- |
| `macos_esp` | EFI System, FAT32, 1 GiB | `EFI/DARWIN/BOOT.BIN`, `VERSION`, plus other firmware and this tablet's calibration files |
| `macos_nvram` | Project-defined fixed GUID, 8 MiB | Reserved NVRAM backing partition; zeroed at installation, no runtime reader or writer yet |
| `macos` | Apple APFS type | The store of the system disk, at least 64 GiB (`macos_gib` in `boards/piano/board.toml`). The disk has Apple's layout: in its GPT an ISC container (xART, Hardware) and a main container (System, Data, Preboot, VM; System and Data in one volume group). The installer writes it in two images: first the store with its header block cleared (the bitmap and the pages that hold data), last the header block alone, so an installation stopped midway leaves no valid store; `BOOT.BIN` carries only an empty seed of its size |

`BOOT.BIN` holds the kernel collection, the Apple device tree, the system disk's empty seed, the project image and the trust cache. The project image carries the project's own components and is shown read-only over the project's own directories at boot, so they are replaced together when an upgrade replaces `BOOT.BIN`; see [building](BUILD.en.md#complete-desktop-build). UEFI identifies the read-only window by GPT type and the `macos_esp` name and reads `BOOT.BIN` from it.

See [Contributing: Sources, data and storage](../CONTRIBUTING.en.md#sources-data-and-storage) for storage write rules, and [Installation](INSTALL.en.md#preparation) for the four partition layouts and untouched stock partitions. Build outputs contain locally acquired Apple and stock components and are not distributed with the source.

## How each subsystem is implemented

| Subsystem | Reference | Implementation | Code |
| --- | --- | --- | --- |
| CPU, memory and thermal | macOS: XNU, `IOPlatformExpert`; Linux: `scmi-cpufreq`, `tsens-v2`, `qcom-spmi-adc5-gen3` | All eight CPU cores enabled; UEFI/DarwinLoader compute the memory map dynamically from ABL's live FDT on every boot (~14.8 GiB usable on the 16 GB model); Sm8750Thermal uses symmetric cpufreq rate limiting, preserves `UTIL_EST` across preemptions, aggregates split-BCM DDR votes via `Sm8750BandwidthVotes` (8 ms rise debounce, 64 ms drop hysteresis, `WAKE_UNSAFE` deferral), and keeps thermal protection | `kernel/`, `boot/darwin/`, `drivers/soc/thermal/` |
| System root volume | macOS: `IOBlockStorageDevice`; Linux: `ufs-qcom` | macOS is read from internal UFS storage; `HostLifecycle.h` safely rolls back partial `hostBringUp()` failures while validating GPT entry geometry and quarantining live DMA stages | `drivers/soc/ufs/`, `drivers/common/ramblock/` |
| Display and graphics | Native Metal V2, Turnip V1 | Adreno 830 native zero-translation rendering (with Turnip V1 fallback; `sm8750-gpu-boost=1` enabled by default with slumber pre-wake and `sm8750-gpu-boost=0` opt-out; Wave-3/4 add LRU PSO/AIR memory caches, per-pass GPU timestamp profiling via `/tmp/nm_prof_trigger_<pid>`, and `NMV2_A830_LEGACY_GMEM_SYNC` / `NMV2_A830_DISABLE_SCISSOR_CROP` rollback switches; 91-check cross-TU `gpu-abi-contract` verifies ABI v2 against `nmv2_transport.h`) and 3200×2136 DPU output. See [HiDPI](hidpi.en.md). | `drivers/soc/gpu/`, `drivers/soc/display/`, `userland/metal-v2/` |
| Applications | macOS: XNU, AppKit | Command-line programs and AppKit graphical apps, including ad-hoc signed applications; `KeyStoreStandIn` supports 26C62 selector 142/150/`device.uuid` queries and selector 43 software NIST P-256/P-384 and Kyber/ML-KEM reference keys | `kernel/`, `image/`, `drivers/common/platform/` |
| Touchscreen | macOS: `IOHIDDevice`; Linux: `nt36532` | Controller initialization, firmware communication, default pure native direct multi-touch (`piano-touch-mt=0`, 1–10 fingers on `PianoTouchScreen`, `piano-touch-mt=1` opt-in), default `19.2 MHz` GENI SPI (`piano-touch-khz=19200`, `9600` rollback), preallocated HID report buffer reuse (`fScreenReportBuf`), GPU pre-wake before `handleReport()`, and the automatic `piano-osk` on-screen keyboard. A single electrode below four times the blob threshold cannot start or confirm a touch. The reference waits for tracked contacts to end and for clear glass after a loss. A weak isolated tap can be missed, and a stuck electrode can keep input muted after a loss. | `drivers/board/piano/touch/`, `userland/osk/` |
| Active pen | NT36532 | Pen scanning is off by default. Optional telemetry records pen frames. The driver does not publish a macOS HID pen. | `drivers/board/piano/touch/` |
| Keyboard cover | Nanosic WN8030 | The cover connects over I2C6. A pointer device handles single-finger movement and clicks. The virtual `PianoKeyboardMT` child uses the system USB TopCase 613 profile to submit multi-finger input through `AppleMultitouchTrackpadHIDEventDriver`. For a cover that holds GPIO97 high, the optional `piano-keyboard-irq-quiet=2000` trial shortens read intervals after two seconds without another edge on the same healthy link. Extra polling can cost power. The default is off. | `drivers/board/piano/keyboard/`, `tools/build-support/collection.py` |
| Wi‑Fi | macOS: CoreWLAN; Linux: `ath12k` | Sm8750Wifi, WCN7860 firmware, supplicant, desktop toggle and CoreWLAN join program; rings are driven by root-port iMSI-RX (GIC SPI 141) and AWDL RX selection (`reo_rx`) opens only after a peer is heard; 5 GHz WPA2/WPA3, association through the system interface, DHCP, DNS and HTTPS access | `drivers/soc/wifi/`, `userland/wifi-services/` |
| Bluetooth | macOS: `IOBluetooth`; Linux: `hci_qca` | WCN7860 firmware loaded from the stock `bluetooth_a` partition, connected through an in-kernel POSIX H4 UART compatibility shim to stock `BlueTool` and `bluetoothd` (Classic and BLE discovery, pairing and A2DP audio transport) | `drivers/soc/bluetooth/`, `userland/bt-probe/` |
| Audio | CoreAudio, ADSP | Four FS19xx amplifiers (`SpeakerRoute.h` rotates channels with screen orientation) and VA DMIC capture path (restoring 150 Hz HPF after 300 ms settling) | `drivers/board/piano/audio/`, `drivers/soc/audio/` |
| Battery and charging | Two BQ27Z561 gauges, Xiaomi MCA, SC8541 | Gauge readings give net battery power. Once UCSI confirms a sink, the driver reads USB voltage and current as a pair. `piano` enables active policy `piano-power-policy=1` by default (9 V PPS / Fixed PD Buck and OS4 `0x2003` smart power-path bypass); the System Settings charge limit is served by an AppleSMC endpoint in `PianoPower` (`CHLS` only, `AppleSMCClient` types 0/1 with `0xb8` empty enumeration) and reports `NotChargingReason` bit 24 while holding at the limit; `McaBoardConfig` completes stock OS4 board initialization independently, and the SC8541 2:1 charge pump is opt-in via `piano-power-cp=1`. MiPPS authentication loads an optional local untracked `mipps_keys_local.h` (`piano-power-mipps=0` disables it), settles `cmd 4/5` writes for 500 ms, and retains `pdVerified_` across post-auth ADSP `ActiveRDO` updates; `StartDetachGuard` filters unauthenticated private 3.6 V and 5–20 V >5 A APDOs and backs off to 9 V/3 A after two early drops. 2:1 pump + parallel Buck control adds stiff-adapter `SET_START` headroom convergence with 2 A soft-start (`SET_START`/`ENABLING`/`OPENING`), pump-first ramping with VBUS-margin retreat, a high-current PPS lease confirmation window (keeping 1200 mV fail-closed on 5 V fallback), `CHLS` 80% and manual-bypass `health_hold`, `isDetachSignature` accepting any non-empty subset of `{IBUS_UCP_FALL, VBUS_ERRORLO}` while offline at `VBUS < 2 V` with zero real fault bits, generation-stable `PBM_OWNER` refreshes with a 15 s grouped unmapped TTL, and a 2-strike capped `retryHold()`. System sleep runs `McaSleepHandover` (stop pump, restore `WD_TIMER`, return to fixed 5 V, and hand off to autonomous safe 5 V Buck up to 3 A PD/PPS or 500 mA SDP while honoring `CHLS`/bypass/thermal vetoes, resuming seamlessly on wake). Read-only diagnostics include `McaUcsiTrace`, `McaMippsTrace`, and `McaSleepHandover`. Observation mode only computes proposals, unmapped source lists stay read-only, the model can lower or veto steps, and the controller verifies every write and rolls back on loss of eligibility. | `drivers/soc/power/` |
| Backlight | Linux: `ktz8866` | System brightness control, synchronized dual backlights (two KTZ8866) and display off/on | `drivers/board/piano/backlight/` |
| Ambient light and display rotation | `IOHIDEventService`, `sm8750-rotated` | The sensor reports lux for CoreBrightness. Automatic brightness adjustment still needs testing. `Sm8750Sensors` waits on stream deadlines while the display is on (no 4 Hz polling). Accelerometer readings drive four-way display rotation. Rotating touch coordinates requires `piano-touch-rotate=1`, which is off by default. | `drivers/soc/sensors/`, `drivers/board/piano/touch/`, `drivers/soc/adsp/` |
| Sleep and wake | macOS: `IOPMrootDomain`; Linux: `pm8941-pwrkey` | `s2idle` deep sleep (core power domain off) with power-key wake (`PianoButtons` sleeps on PMIC SPMI IRQs), hall-lid screen-off (`piano` GPIO 80 / PDC 122 / INTID 665 via `Sm8750TlmmIrq` v2 shared `wakeSlot`) and automatic Wi‑Fi rejoin; wakes scheduled by the system do not fire yet | `kernel/`, `drivers/board/piano/input/`, `drivers/soc/power/` |
| USB-C | macOS: `IOUSBHostFamily`; Linux: `ucsi_glink`, `dwc3` | Type-C UCSI role notifications and xHCI host controller loan/return switching (preserving `Sm8750UsbSpiMux` SPI 133 muxing, draining xHCI isochronous completions, and keeping 5 Apple USB kexts with `AppleAudioClock::Utility::getUSBAudioAlignment()` stub); `Sm8750Dwc3` wires `console_pstore_follow` and deadline waits, and `wall-idle` consumes `0x2000c` `McaReadings.type` (instant `SDP/CDP` COM7 attach, `DCTL.RUN_STOP=0` on wall chargers, 1000 ms `kRoleNonPdSink` debounce, wall-charger wake holding `wall-idle` with SPI 133 unmasked, `sm8750-dwc3-wall-idle=0` rollback, and read-only `sm8750-dwc3-wall-idle*` properties); CDC-NCM networking and kernel logs are on by default, while the USB root shell, input injection and `piano-bt-probe` require `--development`, see [Security](../SECURITY.en.md) | `drivers/soc/usb/`, `drivers/soc/power/`, `userland/usb-shell/` |
| Video | Iris | `piano` enables `Sm8750Video` by default (`sm8750-video=6 sm8750-video-vt=1`, loading `vpu35_4v.mbn`), supporting 16-session macroblock budgeting, multi-session encode, HEIC grid tile decode, and sandboxed decode via `VTDecoderXPCService`; zero-copy VideoToolbox 1080p H.264/HEVC encode/decode and sleep/wake are verified on hardware. | `drivers/soc/video/`, `userland/video-service/` |
| External displays | Linux: `drm/msm/dp`, `phy-qcom-qmp-combo` | `Sm8750Dp` publishes the last valid notification from port 0 in `LastPortEvent`. The lane count describes the pin assignment. Link training and external scanout remain unimplemented. | `drivers/soc/dp/` |
| Infrared | SPI15 MOSI on GPIO29 | Off by default. A single `piano-ir=1` publishes `PianoIR/BootIRSurvey` once. It records the GPIO output, pad and latch low condition, raw GCC branches and the CLK_SEL 0 configuration. No transmission or active frequency measurement. | [IR survey](../drivers/board/piano/ir/PianoIR.cpp) |
| Cameras and flash | GCC, TLMM and PM8550 | `piano` enables `sm8750-camera=5` (CoreMediaIO ABI v2 live stream, front/rear 1080p30 + Spectra TFE 980 + GT9764 AF) and `sm8750-torch=2` (PM8550 torch and hardware-timed 400 mA / <=300 ms flash pulse) by default; both drivers still decline to probe when their boot-arg is absent. | [Camera](../drivers/soc/camera/INTEGRATION.en.md), [light](../drivers/soc/torch/README.en.md) |
| NPU | Hexagon | No inference driver yet. The 25 MiB CDSP region allocates 8 MiB to sensor FastRPC and reserves 16 MiB for audio. Resolve the overlap before starting CDSP. | [DSP memory layout](../drivers/common/include/Sm8750DspMemory.h) |

## Where the names come from

The Xiaomi Pad 8 Pro board name is `piano`. New board modules use `Piano`, and shared drivers use `Sm8750`. Some kernel classes, services, boot arguments and mount points retain upstream `sheng` / `erhai` identifiers (such as `sheng-smp=1` and `sm8750-wifi-sheng=0x7b`). Changes must account for kernel patches, userland and existing installations.
