<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1 -->
# Xiaomi Pad 8 Pro (`piano`) Native macOS 27.3 — How to Start

[中文](HOW-TO-START.md)

Build macOS 27.3 for Xiaomi Pad 8 Pro (`piano`) on **x86_64 Linux + Docker**, preview a disk layout, and use diagnostics and the boot menu on an installed tablet.

[License](../LICENSE) `PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1` covers marked and otherwise unlicensed standalone originals by counhopig. Combined distributions must meet all applicable conditions, including noncommercial use and No Capture. Project policy excludes Anthropic and Claude tools. Upstream file SPDX and sidecars take precedence.

```text
Fastboot → Android A (ADB) → Fastboot → backup check → GPT → build → verify
  fresh / reinstall → preview → STOP
  existing → update preview → approval → update → trial if re-hook → cold boot
```

Check unlock, slot A, personal backups and the full stock backup before [runbook](INSTALL-RUNBOOK.en.md) Phases 0–3. Fresh installs and reinstalls stop at preview.

---

## 1. Default Account & Built-in Utilities

New Data without a private recipe uses automatic login. Change the password at first login and review automatic login separately.

| Item | Default | Notes |
|---|---|---|
| Default admin user | **`admin`** | Member of `admin` group; auto-login enabled |
| Default password | **`admin`** | Change immediately in System Settings → Users & Groups |
| ComputerName | `Xiaomi Pad 8 Pro (XXXX)` | LocalHostName is `Xiaomi-Pad-8-Pro-XXXX`. The suffix uses the last four Wi-Fi MAC digits or falls back to UUID-derived digits. |
| Touch orientation | `piano-touch-flip=2` | Built into `piano` `BOOT.BIN` for BOE panels (`gpio100=1`) |
| Menu bar utility | **`PianoStatus.app`** | Live CPU/memory/network/fast-charge/dual-battery/thermal HUD, charge-limit & bypass controls, read-only [TurnipMetal status](METAL.en.md), rotation lock, and restart to Android/Fastboot |
| Hardware diagnostics | **`HardwareDiag.app`** / `hardware-diag` | The app shows light, accelerometer orientation and Hall readings, with interactive touch, keys, display, audio, Wi-Fi and BLE tests. The CLI provides snapshots, a Metal test and a storage benchmark. |

> To customize the account name, password, or overlay files at build time, pass `--recipe /path/to/recipe.toml`.

---

## 2. Host & Device Preparation

### 2.1 Linux Host (x86_64)
Use x86_64 Linux with read/write KVM, Docker, Python 3.12+, file, adb and fastboot. Eight CPUs are recommended. Reserve 75 GiB fresh or 25 GiB with the disk image plus 8 GiB for uncached Docker.

### 2.2 External Inputs (No Proprietary Binaries in This Repo)
Stage external inputs outside the repository (for example `~/piano-macos/inputs/`):
1. **Apple toolchains & macOS IPSW** (see [docs/BUILD.en.md](BUILD.en.md)):
   - `KDK 26.5.2 (25F84)`, `iPhoneOS26.5.sdk`, `MacOSX26.1.sdk`
   - macOS 27.3 (`26C62`) IPSW + SystemOS / AppOS Cryptex images & TrustCaches
2. **Xiaomi Pad 8 Pro (`piano`) stock firmware** (place under `inputs/piano-firmware/`, see [build inputs](BUILD.en.md#inputs)):
   - Touch: `novatek_nt36532_piano_fw_boe.bin`, `novatek_nt36532_piano_fw_csot.bin`
   - Keyboard cover: `MCU_Upgrade.bin`
   - Audio amplifiers: `fs19xx.fsm`
   - Iris video firmware in `Sm8750Video/vpu35_4v.mbn`
   - GPU firmware in `Adreno830/{gen80000_aqe.fw,gen80000_gmu.bin,gen80000_sqe.fw,gen80000_zap.mbn}`
   - Wireless: `WCN7860/{amss20.bin,aux_ucode20.elf,bdwlan.elf,phy_ucode20.elf,qdss_trace_config_v2.cfg,regdb.bin}`
3. **Maintenance kernel (dynamic memory maps)**:
   - UEFI and DarwinLoader compute the memory map dynamically from ABL's live FDT on every boot; `piano-memory.json` and `--memory-map` are no longer needed.
   - The build fetches the maintenance image automatically. Offline, place `piano-ubuntu-v1.6.7-boot.zip` or the extracted `piano-ubuntu-v1.6.7-maintenance-boot.img` under `inputs/`.

### 2.3 Tablet Prerequisites
- Unlocked bootloader (`unlocked: yes`).
- **For a fresh install, the active slot must be A (`current-slot: a`)**:
  - Stop if B is active. Check the model, stock build and update state, then verify that Android A can boot independently. Changing slots does not synchronize system data after an OTA. Avoid blindly running `fastboot --set-active=a`.
  - After Android starts, run `adb shell getprop ro.boot.slot_suffix` and `adb shell getprop sys.boot_completed`. Expect `_a` and `1`. The Fastboot success flag alone cannot establish that Android booted.

---

Sensor configuration is optional. Supply Xiaomi files under `firmware/vendor/piano/sensors/` (`sns_reg.conf`, `config/`, `odm-config/`) locally. Without them the installer skips pack generation. Auto brightness and rotation may be unavailable.

## 3. Pure Linux Build

Use the variables and device checks in the [runbook](INSTALL-RUNBOOK.en.md). Inspect uncertain capacity with the RAM installer before packaging. Use verified sector counts and Android GiB below. Bundle supplies persistence, ESP and continuous operation to desktop internally.

```sh
python3 tools/build bundle --inputs "$INPUTS" --output "$OUT" --layout android-macos --disk-sectors "${DISK_SECTORS:?}" --android-gib "${ANDROID_GIB:?}" &&
python3 tools/build-support/release_manifest.py verify "$OUT/bundle-android-macos"
```

## 4. Select the operation

Preview fresh or reinstall layouts only. Never execute plan fragments. Existing users confirm [Upgrade](INSTALL.en.md#upgrade) separately. Verify the serial after USB re-enumeration and check usbipd on Windows for WSL.

## 5. Daily use

- **Switch systems** by choosing `Android` during UniXNU’s five-second countdown. The choice lasts for one boot. macOS remains the default. PianoStatus can also request the next system. Switching to Android (slot A) and `Fastboot` via `PianoStatus.app` and `PianoBootMailbox` (PMIC `PPID 0x071:0x48`) is verified on hardware.
- **Interactive tests** in `/Applications/HardwareDiag.app` cover touch, buttons, display, left and right audio, microphone loopback, Wi-Fi and BLE scans. Pen Hall readings come from the boot probe. Bluetooth service registration alone does not establish pairing or connectivity.
- **Reports** from `hardware-diag` contain a snapshot. Use `--json` for JSON and `--bench` for additional Metal copy and 64 MiB temporary file tests. Desktop snapshots exclude audio recordings, key logs and nearby device lists. Review before sharing. Inspect `metal_test` and `storage_bench` in `hardware-diag --json --bench` even on exit 0.
- **Wi-Fi power saving** defaults to `sm8750-wifi-ps=1`. Check the runtime setting with `sysctl machdep.sm8750_wifi_ps`.
- Review system replacement and boot changes independently. Preserve LUN0 layout and Data and check the LUN4 slot-A success flag separately.

---

### Charging readings

Connect the charger, open the power and thermal panel in `HardwareDiag.app` and let it refresh a few times. Compare **USB input** (USB 输入) with **net battery power** (电池净功率). For example, 8 W in and +3 W into the battery leave about 5 W for the system and conversion losses. A negative net value means the battery is still discharging. The **contract** (协商档位) describes the agreed voltage and current. Actual input varies with load.

On external power, current PianoStatus builds show measured USB input when available. A label such as `Batt +3.0 W` identifies net power into the battery. On battery alone, the menu hides power by default. With **Input or Net Battery Power** enabled, turn on **Battery Draw** to see estimated load when available. Older builds could show net battery power or an adapter rating as input.

- 未测 means input is unavailable. Treat it as unknown. 电源待确认 means the external power state is still unknown.
- In `hardware-diag --json`, the `power` item's `metrics` include `inputMw`, `batteryNetMw` and `estimatedLoadMw` in milliwatts. Missing values are omitted. A known net battery reading can be zero.

If input stays low, keep the same charger and cable connected, wait about 30 seconds and compare the following readings. Each appears only when both the USB input and that field are available.

- **Firmware input current limit (ICL)** is in mA. OS4 combines requests from multiple clients. A reading of 100 mA can appear while the driver is still withdrawing a higher request. Where available, check the control state for progress. USB input shows the measured current in amps. Keep the **automatic input current limit (AICL) status** as the raw hexadecimal value shown.
- In PD mode, **USB power mode** may be accompanied by a **PD request object (RDO)**. Check the contract row for the voltage and current the driver could verify. A request can appear without a verified contract.
- The optional JSON keys, in order, are `inputLimitRequestMa`, `aiclStatusRaw`, `usbPowerOperationMode` and `activeRdo`. The first key keeps its original name for compatibility.

#### Full-protocol fast charging and charge pump policy

Desktop enables `piano-power-policy=1`. `observe` proposes only and 0 disables policy. Eligible sources include 9 V PPS, 12 V fixed PD up to 1.5 A without pump contention, 9 V fixed PD and QC. Enable the pump explicitly with `piano-power-cp=1`. Authentication also needs private external inputs and admission. Keep public builds keyless. See [build](BUILD.en.md) and [charging guards](FAQ.en.md).

Measured on 2026-12-27 on 16 GB / 512 GB `piano` with matching TurnipMetal v0.17.0 desktop and boot images at `500a4b3a`.

Both adapters entered MiPPS 2:1 on a private ten-key build with explicit `piano-power-cp=1`. The default is keyless with the pump off.

`Sessions = 2` · `Faults = 0` · `StartDetachFails = 0`

- The 4.1 A adapter negotiated 9.84 V / 4.10 A. Cells reached 3096 + 3050 mA and up to 4398 mV without false CV rejection.
- The 6 A adapter finished the single-pass digest in 65 ms (`mipps-done v=1 id=0000a819 ki=2`) and negotiated 9.90 V / 6.00 A (`BusOcpMa = 6500`). Input reached 34.2 W (9.303 V × 3.680 A) at 80% charge with 5.952 A peak battery current. Hot unplug returned cleanly to 500 mA SDP.
### Camera and light checks

`sm8750-camera=5` · `sm8750-torch=2` · `hardware-diag --json`

- `piano-torch status`
- `piano-torch on MA SECONDS` (10–100 mA / 10 mA, 1–300 s)
- `piano-torch flash MA MS` (25–400 mA / 25 mA, 10–300 ms / 10 ms, 1 s cooldown)
- `piano-torch off`

### Short performance tests

On a recent build with these tools, run each command separately in Terminal. Keep thermal protection enabled and let the device cool if it gets hot.

```sh
/usr/local/bin/piano-bench cpu 5 8
/usr/local/bin/piano-bench stream 64 10 8
/opt/piano/libexec/piano-metal-probe fp32
```

The CPU command runs one thread and then eight threads for five seconds each. STREAM reports effective memory bandwidth. After checking its output, the FP32 probe reports GPU execution time in `gpu_ms` and host submission plus wait time in `commit_wait_ms`. These short tests do not establish sustained performance or use the NPU.

### Official keyboard cover gestures

`piano-keyboard-backlight=50` (0–100) · `piano-keyboard-backlight-idle=30` (0–3600 s). Zero disables the timeout. Key or pad input restores the selected level. The pad supports three slots.

1. Disconnect other mice and trackpads for the test. Attach the cover and move the pointer in **键盘盖、触控板与按键** in `HardwareDiag.app`. Check `Trackpad driver` for the system driver and `Last touch` for host access at the last touch report. The host can read the surface geometry or explicitly enable the stream.
2. Open **触控与手势**, select **清空画布** to clear the canvas and move the pointer inside it. Lift all fingers. Slide two fingers together vertically from the middle toward the bottom edge and back. Lift them before trying pinch and spread. Repeat the vertical stroke on a long web page. Watch for scrolling to stop and the pointer to start moving near the edge.
3. Check ordinary scrolling (**普通滚动**), precise scrolling (**精细滚动**) and magnification (**缩放**) separately. These count nonzero events received by the app. One gesture can generate several events. Wheel scrolling also moves content. macOS can intercept gestures such as switching desktops. Try a continuous pinch zoom on a picture in Preview as a separate check.
4. Lift your fingers and select **导出报告到桌面**. Canvas counts start at the last reset. `MT attempts / errors` shows multitouch frame attempts and failures since boot. The totals update at the end of each gesture and survive cover removal. They cannot establish that an app received a gesture.

Check the [gesture settings](https://support.apple.com/guide/mac-help/mchlp1226/mac) in **System Settings → Trackpad → More Gestures**. If set to three fingers, swipe up for Mission Control and down for App Exposé. Use two desktops or one full-screen window to test swiping left and right. To check that macOS controls the action, temporarily turn off the Mission Control gesture, swipe up again, then restore the original setting and repeat.

In `hardware-diag --json`, the item with `key` set to `keyboard` has `metrics` for `mtEndpointSeen`, `trackpadDriverSeen`, `mtRequested`, `mtHostAtLastTouch`, `mtFrameAttempts` and `mtFrameErrors`. Unsampled numeric fields are omitted. Canvas counts appear only in the GUI and its desktop report.

The optional `piano-keyboard-mt=0` boot argument keeps the pointer, two-finger wheel scrolling and the default three-finger `Control` plus arrow shortcuts. Native pinch is unavailable in this mode. A desktop switch alone may come from the shortcut.

The owner selected three-finger gestures and reported no misses on a repeat test. The driver counted 614 frames with three contacts and zero errors across 1,077 multitouch submissions. One gesture spans many frames. Four-finger gestures were not exercised.

### Pointer and display tests

The BOE panel uses two mixers. The current separate cursor path requires four. The desktop now keeps the pointer in the image that WindowServer sends to the display controller. Direct flips stay on. Move the pointer quickly over text, stop, and check for a second pointer. Then drag a window in circles. On the test tablet the extra pointer disappeared and motion looked smoother.

For a quick comparison, run `piano-bench frames 10` and move a window continuously for ten seconds. The command samples the driver's `frames-shown` counter. An idle desktop can produce very few new frames even when the panel scans at 120 Hz.

The December 17 RAM test used [9664665](https://github.com/counhopig/xiaomipad-8pro-macos-linux/commit/9664665) with `native-gop-display-hw-cursor=0`, `sm8750-dpu-cadence=5` and the optional [Xiaomi frame-time tool](https://github.com/lenzhang/UniXNU-xiaomipad8pro/tree/db63836ae7da5cd70731462f93905010d8fcd364/tooling/native/piano-frametime). That tool and periodic logging are omitted from the daily image. The test requested `--main-display --fps 120 --seconds 60 --load 0`.

| Display controller metric | Observation |
| --- | --- |
| 11 consecutive windows without a gap of 100 ms or more | 6,600 new surface flips in 55.04 s, averaging 119.91/s |
| Intervals up to 9.5 ms | 6,595 of 6,600 (99.92%) |
| Longest interval in those windows | 16.67 ms |

The adjacent windows contained six and one gaps of at least 100 ms respectively. The app and driver use different measurement windows. These numbers describe light animation on one device. They cannot establish an app-wide 60-second average or predict performance in a demanding game. The separate [row coverage fix](https://github.com/counhopig/xiaomipad-8pro-macos-linux/commit/30d2878) came after this trial.

### If the tablet starts Android unexpectedly

Check `fastboot getvar current-slot`, `fastboot getvar slot-successful:a`, `fastboot getvar slot-unbootable:a` and `fastboot getvar slot-retry-count:a`. The macOS boot guard and Android slot success flags are independent. If A is exhausted and B is working, leave B active. With an intact macOS installation, boot the matching local bundle's `uefi-esp.img` via `fastboot boot /path/to/bundle-android-macos/uefi-esp.img` to load UniXNU once. This does not change the default boot slot.

After a verified dual-boot installation, check for `slot-successful:a: yes` before repeated restarts. If A is active and bootable but unconfirmed, and the stock Android A system is intact, let Android A finish booting once and check again in Fastboot. If the flag stays unset or retries keep dropping, stop rebooting. Preserve both GPT copies and verify the installed images before attempting recovery. Re-selecting A alone does not confirm success.

## 6. Restoring Stock Android

Keep the complete `$WORK/backup`, build version and personal files. Return to unlocked bootloader Fastboot on A and confirm the serial. Preview [recovery](INSTALL.en.md#recovery) before separate erase authorization.
