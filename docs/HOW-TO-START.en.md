<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1 -->
# Xiaomi Pad 8 Pro (`piano`) Native macOS 27.3 — How to Start

[中文](HOW-TO-START.md)

**Save and verify personal files and independent stock recovery copies (GPT and matching slot A boot triplet) off the tablet first.** Tablet fresh installation erases Android user data. Reinstallation erases macOS data. If the system and boot hook match and you do not force `System` replacement, a [project update](INSTALL.en.md#upgrade) on the same macOS build primarily updates boot files on the EFI System Partition (ESP). It **preserves Android user data and the macOS APFS `Data` volume** and keeps the LUN0 partition layout intact. Host fresh and reinstall operations stop at preview. The BOE `p81 35-02-0b` tablet ran the RAM display, THP, RTC, Wi-Fi scan and firmware collection and booted macOS after a separate keyless Option A update. A destructive fresh install, reinstall, Android restore and online download from a 1970 clock remain untested on hardware.

[License](../LICENSE) `PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1` covers marked and otherwise unlicensed standalone originals by counhopig. Combined distributions must meet all applicable conditions, including noncommercial use and No Capture. Project policy excludes Anthropic and Claude tools. Upstream file SPDX and sidecars take precedence.

## Start on the tablet

1. Use `piano` only. Follow [preflight checks](INSTALL.en.md#preparation) for unlock, model, serial `SERIAL`, healthy independently bootable stock Android A and OTA merge status. Both gauges must read ≥30% and available RAM must be ≥3 GiB. Earlier tests on a 16 GB / 512 GB BOE unit do not qualify other capacities, panels or calibration.
2. Obtain a matched published `installer.img` and `installer-manifest.json` from [piano Releases](https://github.com/counhopig/xiaomipad-8pro-macos-linux/releases). Check each SHA-256 against trusted release metadata, then check the manifest board, version and image. Stop if anything is missing. Use a data cable and a computer with Fastboot. Enter bootloader Fastboot and boot temporarily from the download directory. Never flash this image to `boot_a`.

```sh
fastboot -s "$SERIAL" boot installer.img
```

3. Wait for the Chinese/English touch UI and check version and capacity. Choose `android-macos` or `android-linux-macos`, which only reserves space for Linux. Adjust sizes and select the system region independently of UI language, then a default or custom administrator. Connect to open or personal PSK/SAE Wi-Fi with access to GitHub Releases and Apple restore resources. The installer reads stock inputs without modifying them and assembles the system locally after confirmation.
4. Review what will be erased and kept. The owner **holds for 2 seconds** to start writes. Keep power connected until completion. If touch, networking or verification fails, inspect over USB. A host ACM session takes priority. Check macOS cold boot and Android A separately.
5. On installed systems offering “Install and update”, refresh the installer first if needed, then restart and re-enter the menu. Local updates require the same macOS build, matching scan, APFS checkpoint, hook and owner inputs. Use the host for legacy layouts, cross-build Data preservation or boot trials.

**Host route.** For preview, inspection or update, follow Phases 0–3 of the [runbook](INSTALL-RUNBOOK.en.md). Choose matching prebuilt components or source. Assistants must never confirm tablet writes for the owner.

---

## 1. Default Account & Built-in Utilities

Both custom and default tablet accounts enable automatic login. Change the default password immediately and disable automatic login separately. Fresh host Data uses these defaults unless configured otherwise.

| Item | Default | Notes |
|---|---|---|
| Default admin user | **`admin`** | Member of `admin` group; auto-login enabled |
| Default password | **`admin`** | Change immediately in System Settings → Users & Groups |
| ComputerName | `Xiaomi Pad 8 Pro (XXXX)` | LocalHostName is `Xiaomi-Pad-8-Pro-XXXX`. The suffix uses the last four Wi-Fi MAC digits or falls back to UUID-derived digits. |
| Orientation | `sm8750-sensors=4 sm8750-rotate=3 piano-touch-flip=2 piano-touch-rotate=1` | BOE Y correction and rotating touch coordinates with the display are separate. Check rotation lock, cover and Hall state too. |
| Menu bar utility | **`PianoStatus.app`** | Live CPU/memory/network/fast-charge/dual-battery/thermal HUD, charge-limit & bypass controls, read-only [TurnipMetal status](METAL.en.md), rotation lock, and restart to Android/Fastboot |
| Hardware diagnostics | **`HardwareDiag.app`** / `hardware-diag` | The app shows light, accelerometer orientation and Hall readings, with interactive touch, keys, display, audio, Wi-Fi and BLE tests. The CLI provides snapshots, a Metal test and a storage benchmark. |

Apple Account sign-in works. Find My Mac, FileVault and iCloud Advanced Data Protection remain unsupported. Software keybags and SecureToken cannot supply SEP-backed LocalPolicy or Device Owner Credentials. There is no persistent hardware NVRAM controller. The reserved `macos_nvram` partition provides none, and `piano-persist.sh` replays only selected variables from Data. App Store downloads and iCloud sync remain unverified.

The PianoStatus Liquid Glass Control Center has three tabs. Overview offers a configurable boot switcher, Power shows power and both batteries, and Hardware shows the GPU. All three share the Next Boot banner. Reopen it after cancelling a restart to recheck the target.

The panel uses an adaptive translucent scrim with whole-view scrolling in short windows. Opacity is 0.72 in dark mode and 0.80 in light mode.

Menu bar readings have compact symmetric margins. “Uncapped · Max 1100 MHz” shows a GPU ceiling. The panel hides empty `--` detail rows and rows without a network interface. A named interface can remain visible at zero traffic. Unknown power is distinct from zero.

For QA start a fresh process with `-OpenTabAtLaunch overview`, substituting `power` or `hardware` for the other tabs. Check both languages in light and dark appearances. `-OpenTab` is an alias. Without a tab, `-OpenExpandedAtLaunch YES` selects Hardware. `-OpenMenuAtLaunch YES` opens the panel and `-OpenCustomizeAtLaunch YES` opens customization. `-OpenAboutAtLaunch YES` takes precedence over all of them.

> Host `desktop` or source `bundle` accepts `--recipe /path/to/recipe.toml` for account or file customization.

---

## 2. Host & Device Preparation

### 2.1 Linux Host (x86_64)
Use x86_64 Linux with read/write KVM, Docker, Python 3.12+, file, adb and fastboot. Eight CPUs are recommended. Reserve 75 GiB fresh or 25 GiB with the disk image plus 8 GiB for uncached Docker.

### 2.2 External Inputs (No Proprietary Binaries in This Repo)
Stage private host inputs outside the checkout. With `--prebuilt` add zstd/libzstd, keep Docker and KVM and use a fresh empty output. This route skips SDK/KDK checks.

1. **Apple toolchain and system** (see [build guide](BUILD.en.md))
   - Source compilation requires `KDK 26.5.2 (25F84)`, `iPhoneOS26.5.sdk` and `MacOSX26.1.sdk`.
   - macOS 27.3 (`26C62`) IPSW + SystemOS / AppOS Cryptex images & TrustCaches
2. **Xiaomi Pad 8 Pro (`piano`) stock firmware** (place under `inputs/piano-firmware/`, see [build inputs](BUILD.en.md#inputs)):
   - Touch: `novatek_nt36532_piano_fw_boe.bin`, `novatek_nt36532_piano_fw_csot.bin`
   - Keyboard cover: `MCU_Upgrade.bin`
   - Audio amplifiers: `fs19xx.fsm`
   - Iris video firmware in `Sm8750Video/vpu35_4v.mbn`
   - GPU firmware in `Adreno830/{gen80000_aqe.fw,gen80000_gmu.bin,gen80000_sqe.fw,gen80000_zap.mbn}`
   - Wireless: `WCN7860/{amss20.bin,aux_ucode20.elf,bdwlan.elf,phy_ucode20.elf,qdss_trace_config_v2.cfg,regdb.bin}`
   - Bluetooth uses `Bluetooth/{gngbtfw20.mbn,gngbtnv20.b2e}`. Both `bundle --prebuilt` and `bundle --firmware-root` require all 17 private files. A standalone `wifi --firmware-root` build reads only the six WCN7860 firmware files. Source desktops can use a driver-specific subset. Keep these files out of public distributions.
   - Known profiles include `OS3.0.303.0.WPYCNXM` and `OS4.0.6.0.XPYCN`. Later OTAs require structural checks. Collect `bd_p81.elf` for CN or `bd_p81gl.elf` for Global according to hardware region. Both map to `WCN7860/bdwlan.elf`. Global coverage is synthetic and host-only. Keep any existing `COMPLETE` with the files of that generation.
3. **Maintenance kernel (dynamic memory maps)**:
   - UEFI and DarwinLoader compute the memory map dynamically from ABL's live FDT on every boot; `piano-memory.json` and `--memory-map` are no longer needed.
   - The build fetches the maintenance image automatically. Offline, place `piano-ubuntu-v1.6.7-boot.zip` or the extracted `piano-ubuntu-v1.6.7-maintenance-boot.img` under `inputs/`.
   - Offline installer builds also need matching Linux source, module package and pinned runtime, UI, THP and APFS inputs. See [dependencies](BUILD.en.md#inputs).

### 2.3 Tablet Prerequisites
- Unlocked bootloader (`unlocked: yes`).
- **For a fresh install, the active slot must be A (`current-slot: a`)**:
  - Stop if B is active. Check the model, stock build and update state, then verify that Android A can boot independently. Changing slots does not synchronize system data after an OTA. Avoid blindly running `fastboot --set-active=a`.
  - After Android starts, verify the ADB serial with `adb devices`, update `SERIAL` if needed and run `adb -s "$SERIAL" shell getprop ro.boot.slot_suffix` and `adb -s "$SERIAL" shell getprop sys.boot_completed`. Expect `_a` and `1`. The Fastboot success flag alone cannot establish that Android booted.

---

The host prefers read-only capture of `persist.tar`, SoC attributes and `rom.tar`. Only a missing ROM archive calls for local aliases in `firmware/vendor/piano/sensors/` (`sns_reg.conf`, `config/` and `odm-config/`). The OS3.0.303.0.WPYCNXM pins cover 66 ODM and vendor records, including plural `/odm/etc/sensors/config/json.lst` and `sns_reg_config`. Local installation needs a bound cache or validated live archive. [Independent host repair](INSTALL.en.md#upgrade) works with an unchanged boot payload. On OS4 the owner confirmed live lux, automatic brightness and four-way gravity rotation that pauses with the keyboard cover attached.

## 3. Pure Linux Build

Use the variables and device checks in the [runbook](INSTALL-RUNBOOK.en.md). Inspect uncertain capacity with the RAM installer before packaging. Use verified sector counts and Android GiB below. Bundle supplies persistence, ESP and continuous operation to desktop internally. Source is the default. For matching public components append `--prebuilt "$DIST" --firmware-root "$OWNER_FW"` before `&&` in the bundle command for the verified six-file directory or HTTPS directory and complete private firmware. Keep capacity inspection in another output directory.

```sh
python3 tools/build bundle --inputs "$INPUTS" --output "$OUT" --layout android-macos --disk-sectors "${DISK_SECTORS:?}" --android-gib "${ANDROID_GIB:?}" &&
python3 tools/build-support/release_manifest.py verify "$OUT/bundle-android-macos"
```

## 4. Select the operation

Host fresh and reinstall operations are preview-only. Never execute plan fragments. Authorize [Upgrade](INSTALL.en.md#upgrade) separately for installed systems. Recheck the serial after USB enumeration and check usbipd on Windows for WSL.

## 5. Daily use

- **Switch systems** by choosing Android during the UniXNU countdown for one boot. PianoStatus can request Android A or Fastboot after confirmation. If a restart is cancelled or fails, reopen the panel. If Next Boot still shows a target, select Cancel and verify clearance. Rollback after an immediate error can itself fail.
- **Check for updates.** PianoStatus reads `CHANGELOG.md` and `CHANGELOG.en.md` directly from main for versions and notes only. Opening the PianoStatus panel normally triggers at most one automatic check every 86,400 seconds. If the last check’s timestamp is in the future, the panel can retry sooner. Manual checks are available. The tablet installer separately checks release assets. Apple Software Update is unsupported. Five signed `arm64e` suites for v2.1.0 passed on macOS 27.3, including English and Chinese UI tests at 1× and 2×. Both changelogs returned HTTP 200.
- **Interactive tests** in `/Applications/HardwareDiag.app` cover touch, buttons, display, left and right audio, microphone loopback, Wi-Fi and BLE scans. Pen Hall readings come from the boot probe. Bluetooth service registration alone does not establish pairing or connectivity.
- **Reports** from `hardware-diag` contain a snapshot. Use `--json` for JSON and `--bench` for additional Metal copy and 64 MiB temporary file tests. Desktop snapshots exclude audio recordings, key logs and nearby device lists. Review before sharing. Inspect `metal_test` and `storage_bench` in `hardware-diag --json --bench` even on exit 0.
- **Wi-Fi power saving** defaults to `sm8750-wifi-ps=1`. Check the runtime setting with `sysctl machdep.sm8750_wifi_ps`.
- Review system replacement and boot changes independently. Preserve LUN0 layout and Data and check the LUN4 slot-A success flag separately.

---

### Charging readings

Connect the charger, open the power and thermal panel in `HardwareDiag.app` and let it refresh a few times. Compare **USB input** (USB 输入) with **net battery power** (电池净功率). For example, 8 W in and +3 W into the battery leave about 5 W for the system and conversion losses. A negative net value means the battery is still discharging. The **contract** (协商档位) describes the agreed voltage and current. Actual input varies with load.

PianoStatus shows driver readback at launch and never reapplies settings at login. If a saved setting differs and controls are writable with no request pending, choose “Restore saved setting · 80%” (value varies). Only an accepted request confirmed by readback is saved. Selecting a limit clears manual bypass and vice versa. Custom limits can leave all presets unselected.

Overview and Power mirror 80%, 85%, 100% and Bypass. Driver confirmation of a standard preset hides the redundant caption. Unavailable, custom or unselected, pending, error and timeout states retain left-aligned detail.

The menu prefers measured input. The driver combines Buck and pump only under qualified conditions. Keep pump ADC separate to avoid double counting. “Batt +3.0 W” means 3 W net into the battery. Enable “Power (in or net)” and “Battery Draw” to see estimated load when available.

- HardwareDiag’s 未测 and 电源待确认 correspond to “Input —” and “Power source unknown” in PianoStatus. Unknown values are not zero.
- In `hardware-diag --json`, the `power` item's `metrics` include `inputMw`, `batteryNetMw` and `estimatedLoadMw` in milliwatts. Missing values are omitted. A known net battery reading can be zero.

If input stays low, keep the same charger and cable connected, wait about 30 seconds and compare the following readings. Each appears only when both the USB input and that field are available.

- **Firmware input current limit (ICL)** is in mA. OS4 combines requests from multiple clients. A reading of 100 mA can appear while the driver is still withdrawing a higher request. Where available, check the control state for progress. USB input shows the measured current in amps. Keep the **automatic input current limit (AICL) status** as the raw hexadecimal value shown.
- In PD mode, **USB power mode** may be accompanied by a **PD request object (RDO)**. Check the contract row for the voltage and current the driver could verify. A request can appear without a verified contract.
- The optional JSON keys, in order, are `inputLimitRequestMa`, `aiclStatusRaw`, `usbPowerOperationMode` and `activeRdo`. The first key keeps its original name for compatibility.

#### Full-protocol fast charging and charge pump policy

Desktop enables `piano-power-policy=1`. `observe` only proposes and 0 disables policy. Public keyless builds retain 5 V, 9 V PPS, eligible 12 V fixed PD up to 1.5 A without pump contention, 9 V fixed PD, QC, limits and bypass. The pump defaults off. With `piano-power-cp=1` and source and thermal admission, standard PPS 2:1 has a 5000 mA source budget ceiling. Only Xiaomi’s 5 A → 6 A MiPPS extension needs private `mipps_keys_local.h`, a compatible source and successful authentication for up to 6000 mA. See [build](BUILD.en.md) and [charging guards](FAQ.en.md).

Measured on 2026-12-27 on 16 GB / 512 GB `piano` with matching TurnipMetal v0.17.0 desktop and boot images at `500a4b3a`.

Both adapters entered MiPPS 2:1 on a private build with explicit `piano-power-cp=1`. Public prebuilt components are keyless. Distinguish negotiated current, measured input and net battery current.

`Sessions = 2` · `Faults = 0` · `StartDetachFails = 0`

- The 4.1 A adapter negotiated 9.84 V / 4.10 A. Cells reached 3096 + 3050 mA and up to 4398 mV without false CV rejection.
- The 6 A adapter finished the single-pass digest in 65 ms (`mipps-done v=1`) and negotiated 9.90 V / 6.00 A (`BusOcpMa = 6500`). Input reached 34.2 W (9.303 V × 3.680 A) at 80% charge with 5.952 A peak battery current. Hot unplug returned cleanly to 500 mA SDP.

### Camera and light checks

`sm8750-camera=5` · `sm8750-torch=2` · `hardware-diag --json`

Internal camera capture remains unverified on hardware for this release. Record flash status separately from preview results.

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

The CPU command runs one thread and then eight threads for five seconds each. STREAM reports effective memory bandwidth. After checking its output, the FP32 probe reports GPU execution time in `gpu_ms` and host submission plus wait time in `commit_wait_ms`. These short tests do not establish sustained performance or use the NPU. Build the [standalone tests](../userland/bench/README.en.md) separately. The default desktop and public userland archive omit those three programs.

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

The BOE panel uses two mixers and defaults to `native-gop-display-hw-cursor=0`. WindowServer draws the software cursor into the desktop image, keeping direct flips enabled. A scaled cursor can move independently during a GPU wait only when the four-mixer hardware cursor path is enabled. Move the pointer quickly over text, stop, and check for a second pointer. Then drag a window in circles. On the test tablet the extra pointer disappeared and motion looked smoother. A moving cursor cannot confirm a desktop flip. Compare public prebuilt linear QSEED and ordinary scaling in identical modes and record DPU and GPU faults separately.

The five HiDPI modes use these 2× canvases in order 150% `4266x2848` · 175% `3658x2442` · 200% `3200x2136` · 225% `2844x1898` · 250% `2560x1708`. At 200% a full frame at the origin is native and needs no resampling. For 250%, pass logical dimensions to `piano-bench modes 1280x854`. The BOE `35-02-0b` sweep recorded zero underruns, decode errors, SMMU faults and latch timeouts across all five. Check scaler readiness (`sm8750-dpu-scale-ready=Yes`), presentation (`result=shown`) and copy count (`frames-copied=0`) separately. Compare public linear and ordinary LUT builds at equal mode and refresh rate.

MDSS power loss clears coefficient RAM. Cold wake reloads QSEED4 LUTs before `CTL_FLUSH` only for enabled scalers on VIGs selected by active CTL pipe/fetch masks. Physical CSOT `42-02-0a` and visual checks after scaled cold wake remain pending.

For a quick comparison, run `piano-bench frames 10` and move a window continuously for ten seconds. The command samples the driver's `frames-shown` counter. An idle desktop can produce very few new frames even when the panel scans at 120 Hz.

The December 17 RAM test used [9664665](https://github.com/counhopig/xiaomipad-8pro-macos-linux/commit/9664665) with `native-gop-display-hw-cursor=0`, `sm8750-dpu-cadence=5` and the optional [Xiaomi frame-time tool](https://github.com/lenzhang/UniXNU-xiaomipad8pro/tree/db63836ae7da5cd70731462f93905010d8fcd364/tooling/native/piano-frametime). That tool and periodic logging are omitted from the daily image. The test requested `--main-display --fps 120 --seconds 60 --load 0`.

| Display controller metric | Observation |
| --- | --- |
| 11 consecutive windows without a gap of 100 ms or more | 6,600 new surface flips in 55.04 s, averaging 119.91/s |
| Intervals up to 9.5 ms | 6,595 of 6,600 (99.92%) |
| Longest interval in those windows | 16.67 ms |

The adjacent windows contained six and one gaps of at least 100 ms respectively. The app and driver use different measurement windows. These numbers describe light animation on one device. They cannot establish an app-wide 60-second average or predict performance in a demanding game. The separate [row coverage fix](https://github.com/counhopig/xiaomipad-8pro-macos-linux/commit/30d2878) came after this trial.

### If the tablet starts Android unexpectedly

Check `fastboot -s "$SERIAL" getvar current-slot`, `fastboot -s "$SERIAL" getvar slot-successful:a`, `fastboot -s "$SERIAL" getvar slot-unbootable:a` and `fastboot -s "$SERIAL" getvar slot-retry-count:a`. The macOS boot guard and Android slot success flags are independent. If A is exhausted and B is working, leave B active. With an intact macOS installation, boot the matching local bundle's `uefi-esp.img` via `fastboot -s "$SERIAL" boot /path/to/bundle-android-macos/uefi-esp.img` to load UniXNU once. This does not change the default boot slot.

After a verified dual-boot installation, check for `slot-successful:a: yes` before repeated restarts. If A is active and bootable but unconfirmed, and the stock Android A system is intact, let Android A finish booting once and check again in Fastboot. If the flag stays unset or retries keep dropping, stop rebooting. Preserve both GPT copies and verify the installed images before attempting recovery. Re-selecting A alone does not confirm success.

## 6. Restoring Stock Android

Keep the complete `$WORK/backup`, build version and personal files. Return to unlocked bootloader Fastboot on A and confirm the serial. Preview [recovery](INSTALL.en.md#recovery) before separate erase authorization. Local restoration requires the saved ESP backup, checks the auxiliary boot partitions, writes stock `boot_a`, restores the GPT and erases `metadata` and `userdata`. Host restoration writes the triplet.
