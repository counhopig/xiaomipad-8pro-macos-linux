<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Xiaomi Pad 8 Pro (`piano`) Native macOS 27.3 — How to Start

[中文](HOW-TO-START.md)

Build macOS 27.3 for Xiaomi Pad 8 Pro (`piano`) on **x86_64 Linux + Docker**, preview a disk layout, and use diagnostics and the boot menu on an installed tablet.

> **New installs and reinstalls are preview-only.** The preview boots a temporary RAM environment over USB. It does not write partitions or create a full recovery backup. Restoring the stock layout erases data. Keep personal files and matching stock Android backups elsewhere.

---

## 1. Default Account & Built-in Utilities

Default desktop builds ship with:

| Item | Default | Notes |
|---|---|---|
| Default admin user | **`admin`** | Member of `admin` group; auto-login enabled |
| Default password | **`admin`** | Change immediately in System Settings → Users & Groups |
| Default hostname | `Xiaomi Pad 8 Pro (XXXX)` | Auto-generated from the last 4 hex digits of Wi-Fi MAC on first boot |
| Touch orientation | `piano-touch-flip=2` | Built into `piano` `BOOT.BIN` for BOE panels (`gpio100=1`) |
| Menu bar utility | **`PianoStatus.app`** | Live CPU/memory/network/dual-battery/thermal HUD + one-click OS switching |
| Hardware diagnostics | **`HardwareDiag.app`** / `hardware-diag` | The app shows light, accelerometer orientation and Hall readings, with interactive touch, keys, display, audio, Wi-Fi and BLE tests. The CLI provides snapshots, a Metal test and a storage benchmark. |

> To customize the account name, password, or overlay files at build time, pass `--recipe /path/to/recipe.toml`.

---

## 2. Host & Device Preparation

### 2.1 Linux Host (x86_64)
- **Hardware**: 8+ CPU cores, 16+ GB RAM, 80+ GB free disk space, `/dev/kvm` enabled.
- **Packages**: `git`, `docker` (user in `docker` group), `python3`, `fastboot`, `adb`, `liblzfse`, `qemu-system-x86`, `mtools`.
- Install `tools/installer/70-piano-macos-installer.rules` in `/etc/udev/rules.d/`, reload udev and reconnect USB. Use a local group you belong to if `plugdev` is missing.

### 2.2 External Inputs (No Proprietary Binaries in This Repo)
Stage external inputs outside the repository (for example `~/piano-macos/inputs/`):
1. **Apple toolchains & macOS IPSW** (see [docs/BUILD.en.md](BUILD.en.md)):
   - `KDK 26.5.2 (25F84)`, `iPhoneOS26.5.sdk`, `MacOSX26.1.sdk`
   - macOS 27.3 (`26C5035r`) IPSW + SystemOS / AppOS Cryptex images & TrustCaches
2. **Xiaomi Pad 8 Pro (`piano`) stock firmware** (place under `inputs/piano-firmware/`, see [build inputs](BUILD.en.md#inputs)):
   - Touch: `novatek_nt36532_piano_fw_boe.bin`, `novatek_nt36532_piano_fw_csot.bin`
   - Keyboard cover: `MCU_Upgrade.bin`
   - Audio amplifiers: `fs19xx.fsm`
   - Iris video firmware in `Sm8750Video/vpu35_4v.mbn`
   - GPU firmware in `Adreno830/{gen80000_aqe.fw,gen80000_gmu.bin,gen80000_sqe.fw,gen80000_zap.mbn}`
   - Wireless: `WCN7860/{amss20.bin,aux_ucode20.elf,bdwlan.elf,phy_ucode20.elf,qdss_trace_config_v2.cfg,regdb.bin}`
3. **Memory map & maintenance kernel**:
   - `piano-memory.json` (exported from the tablet's live FDT)
   - The build fetches the maintenance image automatically. Offline, place `piano-ubuntu-v1.6.7-boot.zip` or the extracted `piano-ubuntu-v1.6.7-maintenance-boot.img` under `inputs/`.

### 2.3 Tablet Prerequisites
- Unlocked bootloader (`unlocked: yes`).
- **For a fresh install, the active slot must be A (`current-slot: a`)**:
  - Stop if B is active. Check the model, stock build and update state, then verify that Android A can boot independently. Changing slots does not synchronize system data after an OTA. Avoid blindly running `fastboot --set-active=a`.
  - After Android starts, run `adb shell getprop ro.boot.slot_suffix` and `adb shell getprop sys.boot_completed`. Expect `_a` and `1`. The Fastboot success flag alone cannot establish that Android booted.

---

Sensor configuration is optional. Supply Xiaomi files under `firmware/vendor/piano/sensors/` (`sns_reg.conf`, `config/`, `odm-config/`) locally. Without them the installer skips pack generation. Auto brightness and rotation may be unavailable.

## 3. Pure Linux Build

The tested 512 GB model has 124552192 sectors of 4096 bytes each. The example allocates 16 GiB to Android. Use your own GPT sector count and the same layout for build and install. Run the optional development image only in a controlled environment because it enables debug access.

```bash
export SERIAL=YOUR_FASTBOOT_SERIAL  # Replace with the serial from fastboot devices
export LD_LIBRARY_PATH=$HOME/.local/lib   # if liblzfse is installed under ~/.local/lib

# 1) Optional: zero-write RAM diagnostic boot image only (no partition writes)
python3 tools/build collection --inputs ~/piano-macos/inputs --output ~/piano-macos/out-piano
python3 tools/build boot --inputs ~/piano-macos/inputs --output ~/piano-macos/out-piano \
  --development --reset-after 60 --boot-arg piano-reset-to=bootloader

# 2) Full android-macos persistent install bundle (~22 GiB)
python3 tools/build bundle \
  --inputs ~/piano-macos/inputs \
  --output ~/piano-macos/out-piano \
  --layout android-macos \
  --disk-sectors 124552192 \
  --android-gib 16 \
  --memory-map ~/piano-macos/inputs/piano-memory.json
```

Outputs are written to `~/piano-macos/out-piano/bundle-android-macos/`.

---

## 4. Preview an Android and macOS dual-boot layout

### 4.1 Connect the tablet and preview the plan
Boot the tablet into Fastboot (`fastboot devices`, verify `current-slot: a`), then preview the plan:

```bash
python3 tools/install \
  --serial "${SERIAL:?Set SERIAL first}" \
  --bundle ~/piano-macos/out-piano/bundle-android-macos \
  --layout android-macos \
  --android-gib 16 \
  --work ~/piano-macos/install-piano
```

On the tested 512 GB unit the plan leaves LUN0 partitions 1–33 intact. It reserves 16 GiB for `userdata` at 34, followed by `macos_esp` (1 GiB), `macos_nvram` (8 MiB) and `macos` (about 444 GiB). Check your tablet’s actual layout.

### 4.2 Stop after the preview

Xiaomi ABL disconnected during a Fastboot transfer of a roughly 21 GiB `disk.sparse` after the original installer had erased data. The test tablet was installed with a separate RAM streaming tool. Until that method is integrated, both fresh installs and macOS reinstalls stop at preview. Never replay individual erase or flash commands from a plan.

The installer always boots the v2 maintenance image in RAM via Fastboot. The test tablet boots from a v4 `boot_a` that preserves the stock kernel and rollback index. The RAM trial checks the path from UEFI to macOS. Final image readback and cold boot require separate verification.

---

## 5. Daily Use & Fast ESP Hot-Updates

- **Switch systems** by choosing `Android` during UniXNU’s five-second countdown. The choice lasts for one boot. macOS remains the default. PianoStatus can also request the next system. The `Fastboot` menu entry has failed on the test tablet and needs retesting.
- **Interactive tests** in `/Applications/HardwareDiag.app` cover touch, buttons, display, left and right audio, microphone loopback, Wi-Fi and BLE scans. Pen Hall readings come from the boot probe. Bluetooth service registration alone does not establish pairing or connectivity.
- **Reports** from `hardware-diag` contain a snapshot. Use `--json` for JSON and `--bench` for additional Metal copy and 64 MiB temporary file tests. Desktop snapshots exclude audio recordings, key logs and nearby device lists. Review before sharing.
- **Updates** require a bundle for the same layout and memory map. Preview `tools/install update` as described in [Upgrade](INSTALL.en.md#upgrade). Stop if the system volume identities differ and keep your backups.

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

#### Reading the 5 V policy

**Active control is off by default.** HardwareDiag only displays the driver's last decision. Older builds and missing reports can leave this section blank. The SC8541 probe is read-only. Service registration alone cannot confirm fast charging.

- **Observe** (`piano-power-policy=observe`) shows the limiting condition, ceiling and possible next step. If it suggests 500 mA, check USB input for the actual current.
- **Active** (`piano-power-policy=1`) requires matching OS4 firmware, a verified 5 V PD source and protection checks on both batteries. The driver requests input limits in steps from a 100 mA baseline up to 1500 mA. It never requests higher voltage or enables the charge pump.
- Increases stop when either pack reaches 80% or a lower user limit. Both packs must fall at least five percentage points below that limit before reassessment. If conditions change the driver attempts to withdraw its own request. Disconnection or shutdown can prevent recovery. An unanswered increase may prevent sleep for the rest of this boot.

An earlier 5 V trial measured 5.053 V × 394 mA (about 1.99 W) with net battery discharge. Later read-only tests showed 394 mA from both a computer and a separate charger. Both reported zero for the liquid detector enable and status. The separate charger's request object also failed to match the firmware list. The new port has only run in host replays. Its effect on charging is unknown.

The `power` item's `metrics.chargePolicy` can include `mode`, `reason`, `ceilingMa` and an observation-only `nextMa`. Active reports can also include `state`, the expected limit `expectedMa`, a pending `targetMa` and the cause of a block in `inhibitedBy`. Use the USB input row for measured current. `metrics.mcaHandoverUnconfirmed` records a missed handover confirmation during this boot, even after later recovery.

The optional `modelIclMa` and `modelFccMa` give suggested input and battery current limits. `modelCharge` and `modelWhyOff` describe the model's recommendation and its reason code for pausing. The driver can still prohibit an increase. A true `modelUnmapped` marks a list used for observation only. When `lpdEnableRaw` is zero, detection is disabled. A zero `lpdStatusRaw` cannot establish that the port is dry. Missing readings remain unknown.

In observe mode, **5 V input estimate** (`grouped5vMa`) can appear when the firmware groups voltage ranges and fixed offers and the selected position cannot be verified. A 1500 mA estimate can coexist with a 100 mA firmware limit. If detector enable and status are both zero, the report lists each available control word as `lpdControlRaw` or `lpdUartControlRaw`. These values cannot establish that the port is dry.

When the reason is **demand**, compare `busMa` with `demandMinMa` from that same decision. In a simulation with a 500 mA request, a 394 mA sample fell below the 400 mA threshold for the next step. The earlier tablet run stayed at the 100 mA baseline and never reached this step. The USB input reading may come from a later poll.

For a qualifying 5 V sample with no pending control, `fixed9Object` and `fixed9Ma` identify the original position and advertised current of a separate fixed 9 V offer. A PPS range covering 9 V does not qualify. These fields do not indicate a negotiated 9 V contract. Missing fields leave support unknown.

### Camera and light checks

Open both cards in `HardwareDiag.app` or run `hardware-diag --json`. A camera `PASS` means AVFoundation enumerated a built-in video device. External cameras have a separate count. On a read-only survey boot, `controllerSurvey` reports `complete` when the register reads finish or `failed` on a mapping error. `controllerLoads` counts the reads. These observations do not establish whether a sensor can produce frames.

For the light, `surveyReported` means the driver supplied a report. The app never lights the LEDs. It leaves the optical test untested and sets `lightTested` to `false`. Both controller surveys default to off, so a daily boot can have no reports.

### Short performance tests

On a recent build with these tools, run each command separately in Terminal. Keep thermal protection enabled and let the device cool if it gets hot.

```sh
/usr/local/bin/piano-bench cpu 5 8
/usr/local/bin/piano-bench stream 64 10 8
/opt/piano/libexec/piano-metal-probe fp32
```

The CPU command runs one thread and then eight threads for five seconds each. STREAM reports effective memory bandwidth. After checking its output, the FP32 probe reports GPU execution time in `gpu_ms` and host submission plus wait time in `commit_wait_ms`. These short tests do not establish sustained performance or use the NPU.

### Official keyboard cover gestures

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

Keep `backup/gpt.bin` and `backup/android/{boot_a,init_boot_a,vendor_boot_a}.img` in the install work directory. Check that these backups match the current Android build before entering Fastboot to preview the restore.

```bash
python3 tools/install restore-android \
  --serial "${SERIAL:?Set SERIAL first}" \
  --bundle ~/piano-macos/out-piano/bundle-android-macos \
  --backup ~/piano-macos/install-piano/backup
```

The command above previews the restore. Adding `--erase-android` destroys existing data and the macOS layout. Restoring GPT and boot images cannot undo OTA changes to `super`. Verify that the backup matches the stock system first.
