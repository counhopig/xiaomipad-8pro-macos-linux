<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1 -->
# Xiaomi Pad 8 Pro (`piano`) Native macOS 27.3 — How to Start

[中文](HOW-TO-START.md)

**Save personal files from every OS and a verified stock recovery set for this tablet and build off-device.** Stop without both. Fresh install wipes Android data, reinstall wipes macOS and stock restore wipes data from every OS.

[License](../LICENSE) `PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1` covers marked and otherwise unlicensed standalone originals by counhopig. Combined distributions must meet all applicable conditions, including noncommercial use and No Capture. Project policy excludes Anthropic and Claude tools. Upstream file SPDX and sidecars take precedence.

## Start on the tablet

1. On the host run read-only `python3 tools/install preflight` first, then complete [preparation](INSTALL.en.md#preparation). `OK-BACKUP-VERIFIED` checks the `gpt.bin` digest and A triplet sizes and digests. Verify the original `table.txt` SHA-256 and provenance separately. There is no built-in backup command. A later ESP copy cannot substitute.
2. Never manually flash `installer.img`, `UniXNU.efi` or project images to `boot_a` or `boot_b`, write raw `disk.img` or scratch images to UFS, or replay printed sparse operations. Verify the release pair before RAM boot per [tablet installation](INSTALL.en.md#install-on-the-tablet). Only the owner may hold for 2 seconds to approve the selected UI transaction. EFI confirmation can write the ESP separately. After host download, a [clean tablet install](INSTALL.en.md#install-on-the-tablet) with six verified embedded files skips GitHub and the menu installer even online. It still needs network access to Apple restore assets and decryption material. Keep the verified image for `fastboot boot installer.img` or later host `update-installer`. Resume and updates may need GitHub.
3. For installed systems choose an [upgrade route](INSTALL.en.md#upgrade). Host `update-installer` can add a missing entry. Host fresh and reinstall operations stop at preview in the [runbook](INSTALL-RUNBOOK.en.md). To preserve Linux use `android-linux-macos`, original `--android-gib` and `--linux-gib`, the matching bundle and `--keep-android-linux` for reinstall. Stop on mismatched boundaries. Never omit the preservation flag.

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

Toggle the bundled `PianoTouchKeyboard` in PianoStatus. Choose docked or split, or float it on the desktop. Drag the bottom grip to move it. It remembers relative position and stays on screen after rotation. Do not rely on floating mode in protected sessions.

> Host `desktop` or source `bundle` accepts `--recipe /path/to/recipe.toml` for account or file customization.

---

## 2. Host & Device Preparation

### 2.1 Linux Host (x86_64)
These requirements cover standard host assembly, including prebuilt bundles. For [experimental offline assembly on `aarch64` Linux](BUILD.en.md#apfs-volumes), prepare `inputs/kit/` first with `tools/prepare-arm64-kit`. Mac Fastboot support does not establish an Apple Silicon build path. Use x86_64 Linux with read/write KVM, Docker, Python 3.12+, file, adb and fastboot. Eight CPUs are recommended. Reserve 75 GiB fresh or 25 GiB with the disk image plus 8 GiB for uncached Docker.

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

The host prefers read-only capture of `persist.tar`, SoC attributes and `rom.tar`. Only a missing ROM archive calls for a user-created local alias directory at `firmware/vendor/piano/sensors/` (not tracked in the repository; `sns_reg.conf`, `config/` and `odm-config/`). The OS3.0.303.0.WPYCNXM pins cover 66 ODM and vendor records, including plural `/odm/etc/sensors/config/json.lst` and `sns_reg_config`. Local installation needs a bound cache or validated live archive. [Independent host repair](INSTALL.en.md#upgrade) works with an unchanged boot payload. On OS4 the owner confirmed live lux, automatic brightness and four-way gravity rotation that pauses with the keyboard cover attached.

## 3. Daily use

- **Switch systems** by choosing Android during the UniXNU countdown for one boot. PianoStatus can request Android A or Fastboot after confirmation. If a restart is cancelled or fails, reopen the panel. If Next Boot still shows a target, select Cancel and verify clearance. Rollback after an immediate error can itself fail.
- Standalone `boot` and `desktop` reset after 300 seconds by default. Bundle uses `--reset-after 0` internally with a 180-second WindowServer guard.
- PianoStatus can notify you of a newer version and offer a restart if the update entry exists. The installer checks release assets separately.
- **Interactive tests** in `/Applications/HardwareDiag.app` cover touch, buttons, display, left and right audio, microphone loopback, Wi-Fi and BLE scans. HardwareDiag requests Bluetooth access at launch. Pen Hall readings come from the boot probe. Bluetooth service registration alone does not establish pairing or connectivity. SC96231 hardware is probe-only. Power arbitration and shutdown on fault are host models. Boot Hall readings and pen input do not establish wireless charging. There is no charging switch.
- **Reports** from `hardware-diag` contain a snapshot. Use `--json` for JSON and `--bench` for additional Metal copy and 64 MiB temporary file tests. Desktop snapshots exclude audio recordings, key logs and nearby device lists. Review before sharing. Inspect `metal_test` and `storage_bench` in `hardware-diag --json --bench` even on exit 0.
- **Wi-Fi power saving and TX diagnostics** default to `sm8750-wifi-ps=1`; check runtime state with `sysctl machdep.sm8750_wifi_ps`. Inspect control reserves and queue stalls with read-only `sysctl machdep.sm8750_wifi_txstats`; `sm8750-wifi-peerflush=1` (default `0`) enables teardown A/B testing.
- **Keyboard cover offline auth** defaults enabled (`piano-keyboard-auth=1`) when `/chosen/piano-cover-auth` is absent (no repository file sets it to `0`); override with `piano-keyboard-auth=0` or the DT property. The session lifecycle currently has synthetic host tests only without a live provider backend.

### Charging readings
Connect the charger, open the power and thermal panel in `HardwareDiag.app` and let it refresh a few times. Compare **USB input** (USB 输入) with **net battery power** (电池净功率). For example, 8 W in and +3 W into the battery leave about 5 W for the system and conversion losses. A negative net value means the battery is still discharging. The **contract** (协商档位) describes the agreed voltage and current. Actual input varies with load.

The menu prefers measured input. The driver combines Buck and pump only under qualified conditions. Keep pump ADC separate to avoid double counting. “Batt +3.0 W” means 3 W net into the battery. Enable “Power (in or net)” and “Battery Draw” to see estimated load when available.

- HardwareDiag’s 未测 and 电源待确认 correspond to “Input —” and “Power source unknown” in PianoStatus. Unknown values are not zero.
- In `hardware-diag --json`, the `power` item's `metrics` include `inputMw`, `batteryNetMw` and `estimatedLoadMw` in milliwatts. Missing values are omitted. A known net battery reading can be zero.

If input stays low, keep the same charger and cable connected, wait about 30 seconds and compare the following readings. Each appears only when both the USB input and that field are available.

- **Firmware input current limit (ICL)** is in mA. OS4 combines requests from multiple clients. A reading of 100 mA can appear while the driver is still withdrawing a higher request. Where available, check the control state for progress. USB input shows the measured current in amps. Keep the **automatic input current limit (AICL) status** as the raw hexadecimal value shown.
- In PD mode, **USB power mode** may be accompanied by a **PD request object (RDO)**. Check the contract row for the voltage and current the driver could verify. A request can appear without a verified contract.
- The optional JSON keys, in order, are `inputLimitRequestMa`, `aiclStatusRaw`, `usbPowerOperationMode` and `activeRdo`. The first key keeps its original name for compatibility.

Public builds default to pump off. Unlisted ADSP firmware promotes dynamically to `probe-os4` after two clean, consistent `os4-candidate` rounds (revoked and locked out on contradiction). Charging supervision can prevent idle sleep. The revised 67 W policy awaits hardware retest. See [bypass and limits](FAQ.en.md#how-do-smart-power-path-bypass-and-charge-limits-work).

### Camera and light checks

`sm8750-camera=5` · `sm8750-torch=2` · `hardware-diag --json`

Use Photo Booth to check live video from each camera. The JSON snapshot reports readiness without firing the flash. Record flash status separately from preview results.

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

The desktop ships both `piano-bench` and `piano-metal-probe`. The first two commands use the same binary.

### Official keyboard cover gestures

`piano-keyboard-backlight=50` (0–100) · `piano-keyboard-backlight-idle=30` (0–3600 s). Zero disables the timeout. Key or pad input restores the selected level. The pad supports three slots.

1. Disconnect other mice and trackpads for the test. Attach the cover and move the pointer in **键盘盖、触控板与按键** in `HardwareDiag.app`. Check `Trackpad driver` for the system driver and `Last touch` for host access at the last touch report. The host can read the surface geometry or explicitly enable the stream.
2. Open **触控与手势**, select **清空画布** to clear the canvas and move the pointer inside it. Lift all fingers. Slide two fingers together vertically from the middle toward the bottom edge and back. Lift them before trying pinch and spread. Repeat the vertical stroke on a long web page. Watch for scrolling to stop and the pointer to start moving near the edge.
3. Check ordinary scrolling (**普通滚动**), precise scrolling (**精细滚动**) and magnification (**缩放**) separately. These count nonzero events received by the app. One gesture can generate several events. Wheel scrolling also moves content. macOS can intercept gestures such as switching desktops. Try a continuous pinch zoom on a picture in Preview as a separate check.
4. Lift your fingers and select **导出报告到桌面**. Canvas counts start at the last reset. `MT attempts / errors` shows multitouch frame attempts and failures since boot. The totals update at the end of each gesture and survive cover removal. They cannot establish that an app received a gesture.

Check the [gesture settings](https://support.apple.com/guide/mac-help/mchlp1226/mac) in **System Settings → Trackpad → More Gestures**. If set to three fingers, swipe up for Mission Control and down for App Exposé. Use two desktops or one full-screen window to test swiping left and right. To check that macOS controls the action, temporarily turn off the Mission Control gesture, swipe up again, then restore the original setting and repeat.

In `hardware-diag --json`, the item with `key` set to `keyboard` has `metrics` for `mtEndpointSeen`, `trackpadDriverSeen`, `mtRequested`, `mtHostAtLastTouch`, `mtFrameAttempts` and `mtFrameErrors`. Unsampled numeric fields are omitted. Canvas counts appear only in the GUI and its desktop report.

With native multitouch active, the driver waits 80 ms after you lift your finger from a single tap. Starting a two-finger scroll during that interval cancels the pending click to prevent accidental clicks. Physical presses have no such delay.

The optional `piano-keyboard-mt=0` boot argument keeps the pointer, two-finger wheel scrolling and the default three-finger `Control` plus arrow shortcuts. Native pinch is unavailable in this mode. A desktop switch alone may come from the shortcut.

### If the tablet starts Android unexpectedly

If Android starts unexpectedly, check A success and retries. Follow [recovery](INSTALL.en.md#recovery) and keep `EFI/DARWIN/BOOT.PREV.BIN`, `EFI/DARWIN/BOOT.PREV.ID` and all firmware including `previous/`, `update.new/` and `update.old/`. Rotation is conditional. Only a compatible copy with matching 64-hex root hash allows attempts 3–4. Otherwise automatic boot pauses after two unconfirmed attempts. Never clear attempts as a repair.
