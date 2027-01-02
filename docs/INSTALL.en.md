<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Installation, upgrades and recovery

[中文](INSTALL.md)

**Back up before choosing an operation.** Review [what each route erases](#upgrade). Host `install` stops at preview for both fresh installs and reinstalls.

Only for Xiaomi Pad 8 Pro (`piano`) and macOS 27.3 (`26C62`). Reference hardware is 16 GB / 512 GB BOE `p81 35-02-0b`. `OS4.0.6.0.XPYCN` identifies the firmware profile. The recorded full build is `OS4.0.6.0.XPYCNXM`.

**What ran on hardware**. RAM boot left `boot_a` untouched. Display, THP touch, RTC, Wi-Fi scanning and collection of 17 owner files worked. A separate ESP update using a host-assembled keyless Option A bundle booted macOS and preserved user data on both systems. Hardware testing did not cover destructive fresh installation, reinstall, Android restore, live release downloads from a stock 1970 clock or power loss during a FAT rename. CSOT, Global ROMs and other capacities need separate verification.

## Preparation

Run `python3 tools/install preflight` first on the host (optional `--serial` selection and `--json`). This read-only diagnostic redacts by default, needs no image and boots nothing. Complete the checks below as well. Reidentify the tablet and set `SERIAL` for the current connection after every mode change or reconnect.

Set `WORK` to the private off-device parent of the backup directory. Save personal files from every OS. Also require a trusted off-device stock capture from this tablet before repartitioning, matching the current Android build. Keep the original `$WORK/backup/backup.json`, `gpt.bin`, `table.txt` and `android/{boot_a,init_boot_a,vendor_boot_a}.img`. The plan only prints capture steps. There is no built-in complete backup command. Never fabricate records or rely on a later ESP copy.

`OK-BACKUP-VERIFIED` from `python3 tools/piano-doctor.py --no-device --work-dir "$WORK"` checks the `gpt.bin` SHA-256 and triplet sizes and SHA-256 digests only. Compare `sha256sum "$WORK/backup/table.txt"` separately with the original `table_sha256`. Verify serial, disk GUID, parsed protected partition prefix and stock provenance of `android_source`. Stop on missing or mismatched evidence.

Require fully merged OTA with no pending snapshots. On `Unfinished LP snapshot`, `stock-probe` / `probe-stock` prints bounded, read-only, redacted COW/OTA diagnostics (`snapshot_diag=ok/err/oversize`). Installation remains blocked even if diagnostics succeed. Never edit `super` manually. Boot Android A independently and confirm authorization and serial with `adb devices` before these checks.

```sh
adb -s "$SERIAL" shell getprop ro.boot.slot_suffix
adb -s "$SERIAL" shell getprop sys.boot_completed
adb -s "$SERIAL" shell getprop ro.build.version.incremental
```

Expect `_a` and `1` for the first two values. Label backups with the third value, the OS build. Disable automatic OTAs to avoid overwriting the boot entry or changing slots. Require an exact match with the backup build.

Then enter unlocked bootloader Fastboot and substitute the actual serial.

```sh
fastboot devices
export SERIAL=YOUR_FASTBOOT_SERIAL
for key in product unlocked is-userspace current-slot slot-successful:a slot-unbootable:a slot-retry-count:a
do
  fastboot -s "$SERIAL" getvar "$key"
done
```

Require `piano`, `yes`, `no`, `a`, `yes`, `no` and a valid retry count in order. Stop on `WARN-DEV-SLOT-UNCONFIRMED` or any anomaly. Never force A or relock.

**Never manually flash** `installer.img`, `UniXNU.efi` or project images to `boot_a` or `boot_b`, write raw `disk.img` or scratch images to UFS, or replay printed sparse operations. `inspect` boots RAM code. Direct `--installer-image` skips bundle digest checks and requires independent verification.

## Install on the tablet

1. Download the image and installer manifest from one complete stable [piano release](https://github.com/counhopig/xiaomipad-8pro-macos-linux/releases). In the download directory run `sha256sum installer.img installer-manifest.json` (on macOS use `shasum -a 256 installer.img installer-manifest.json`). Compare each result with the corresponding SHA-256 in trusted release metadata. Check manifest format 1, `board=piano`, version, image size (96 MiB) and digest. `PREBUILT-SHA256SUMS` covers neither file. Stop on a missing or mismatched asset.
2. Boot temporarily from the download directory. **Never flash this Android v2 image to `boot_a`.**

```sh
fastboot -s "$SERIAL" boot installer.img
```

3. Wait for “Xiaomi Pad 8 Pro · macOS Installer”. Fastboot success alone cannot confirm startup. Choose Chinese or English and check the project version, model, capacity, installed systems and battery. The installer checks `hwid.project=9`, serial, unlock and slot A health, merge state, live FDT and GPT. Both gauges must show ≥30% and available RAM must be ≥3 GiB. A stock layout requires the original Android v4 `boot_a`. If already hooked, in read-only mode, or without working touch or Wi-Fi, stop and inspect over USB with the matching Android originals available. Host ACM takes priority and shares the exclusive writer lock. If “A computer is working on this tablet” appears, follow progress on the host and keep power connected.
4. Choose clean installation only on a stock layout. The only choices are `android-macos` and `android-linux-macos`. The latter reserves empty Linux partitions. The UI says GB but computes GiB. Allocate at least 16 GiB to Android data and, if selected, at least 68 GiB to Linux (including a fixed 60 GiB root). macOS gets the remainder, at least 64 GiB. Allow 1 GiB for ESP and 8 MiB for NVRAM. Sectors must be 4096 bytes with 8 MiB partition alignment. The stock boot backup plus 560 MiB must fit strictly below the new ESP size.
5. Choose a region (`zh_CN`, `zh_TW`, `en_US`, `en_GB`, `ja_JP` or `ko_KR`) for system language, locale and time zone independently of the UI language. The default administrator is `admin` with password `admin`. Custom usernames must match `[a-z][a-z0-9_]{0,30}` and avoid reserved names. Enter the same 1–128 character password twice, without NUL. Both choices enable automatic login. Change the default password immediately after login and turn off automatic login separately.
6. Join an open or personal PSK/SAE Wi-Fi network with internet access. Use a printable 1–32 byte SSID and a printable 8–63 byte passphrase for personal networks. Avoid captive portals and 802.1X. Allow access to Apple restore members and decryption material. For an optional HTTP proxy, enable LAN sharing on the PC and enter its LAN address and port in the Wi-Fi screen as `host:port` (for example, `192.168.1.2:7890`). Leave it blank for a direct connection. SOCKS and proxy authentication are unsupported. Use the download and time estimates shown during the session.

   **Before confirming**, review local collection. New Data assembly checks `/run/owner/fingerprint`. Only if absent does it automatically read the active-slot ROM and `persist` locally for optional Goodix files. Invalid supplied files are skipped without recollection. Missing or invalid inputs trigger a warning and installation continues without them. Data write failures can still stop installation.
7. Review erasures, retained data and sizes. Keep power connected. Only the owner may hold for 2 seconds to start the selected UI transaction. Assistants stop at preview. A matching EFI launch can independently confirm the installer and clean the ESP.

Clean installation changes the GPT, formats the ESP, persists recovery files and progress, erases data, stages downloads on `macos` and assembles APFS there, writing the store header last. Compatible interrupted downloads can be reused. The installer checks the ESP and can add the first hook to the original v4 `boot_a`, write it and verify readback. Check macOS cold boot, successful Android A startup and slot state separately.

**Optional boot-menu installer.** A clean install with the verified embedded bundle skips the optional copy without contacting GitHub. Other builds need GitHub for components and skip the copy only if a connection cannot be established. The progress screen reports the skip. Resuming an interrupted install may still require GitHub. macOS installation continues without an “Install and update” entry. Keep the verified image on your PC for `fastboot boot installer.img`. Once GitHub is reachable directly or through a proxy, use `update-installer` below to add the entry. HTTP errors, interrupted transfers and certificate, manifest or digest failures stop installation.

Keep failure logs and progress. Never use recursive `chmod`. See [installer architecture](ARCHITECTURE.en.md#ram-installer).

**Owner inputs**. The installer validates cached files or collects 17 files read-only from `vendor_a` and `odm_a` in `super`, plus `modem_a` and `bluetooth_a`. Known profiles include `OS3.0.303.0.WPYCNXM` and `OS4.0.6.0.XPYCN`. Later OTAs must pass [path, format and size checks](BUILD.en.md#inputs). The device’s hardware region selects the Wi-Fi board file independently of the system region in the UI. Calibration uses `persist`, SoC attributes and ROM configuration. Local installation needs a bound sensor pack or a validated live ROM archive. Use the host for conflicts. Keep stock data private.

**Optional Goodix snapshot.** Exactly four flat files (`gfpia.mdt`, `fingerprint_version` of 4 bytes, `cap-s-2.bin` and `mistouch.bin`) go to `/private/var/piano/fingerprint`. That directory and `/private/var/piano` are root-owned `0711` (others can traverse only), files root `0600`. These inputs are separate from required firmware and sensors. Nothing goes to ESP, Project or public builds. No helpers are activated and no fingers enrolled. Updates preserve Data without backfilling these files.

**Clock and downloads**. The installer tries to set time from the read-only PMIC RTC. If the clock is below `CLOCK_FLOOR` or a previous correction is unconfirmed, joining a network requires [two-phase HTTPS time verification](ARCHITECTURE.en.md#ram-installer). Clock sync tries `www.apple.com.cn` first. If that fails, images with embedded components try `www.apple.com` and other images try `github.com`. The installer verifies all six embedded prebuilt files locally. An incomplete or damaged bundle stops installation. Only images without the bundle fetch these files from GitHub. Fetching the ESP installer still requires GitHub. Never bypass certificate checks or delete `/run/installer/clock-unconfirmed` manually.

## Host preview

Use x86_64 Linux with read/write KVM. Select the layout in the [runbook](INSTALL-RUNBOOK.en.md) before [building a private bundle](BUILD.en.md). Choose `android-macos` for dual boot or `android-linux-macos` with Linux. Pass `--android-gib` to both build and install preview. For triple boot also pass `--linux-gib` for total Linux size or risk a half split. Use the same layout-specific bundle directory throughout. Check capacity, protected entries and `userdata` start. Stop unless existing boundaries match exactly. Host preview boots RAM and creates no complete backup.

## Upgrade

| Operation | Android user data | macOS Data | What changes |
|---|---|---|---|
| Compatible same-build update | **Kept** | **Kept** | Primarily updates ESP when both volumes, root code and hook match and replacement is not forced. |
| Upgrade to a different macOS build (host `tools/install update` only) | **Kept** | **Kept** | Replaces APFS `System` and `Preboot` and updates the ESP. Keeps `Data`, `VM` and the LUN0 partition layout. |
| Reinstall macOS only | **Kept** (Linux too, if present) | **Erased** | Rewrites the `macos` partition with a fresh installation. |
| Local fresh install | **Erased** | — | Starts only on stock layout, repartitions and erases `userdata` and `metadata`. Interrupted work follows its saved transaction. |
| Restore stock Android | **Erased** | **Erased** | Restores the stock GPT, erases Android `userdata` and `metadata` and removes any existing macOS and Linux partitions and their data. |

### Why upgrades keep your macOS data

Your installed apps, files, accounts and settings live on the APFS `Data` volume inside the `macos` partition on UFS storage. The project boots from a separate FAT32 partition, `macos_esp`. Its `EFI/DARWIN/BOOT.BIN` contains the kernel collection and a read-only `Project` RAM disk with drivers, TurnipMetal and `PianoStatus`.

**Back up both systems off the tablet before every update.** Power loss or an unexpected error can interrupt the update between files.

### Choosing an update route

PianoStatus reads both changelogs on main and can offer a restart when the target exists. The installer checks release assets independently. Avoid Apple Software Update and never downgrade. On fresh installs and at boot after ESP-only upgrades, piano disables automatic downloads, macOS upgrades, system data and critical security updates, and Background Security Improvements in `/Library/Preferences/com.apple.SoftwareUpdate.plist`. CFPreferences forces these settings and requests checks off via `/Library/Managed Preferences/com.apple.SoftwareUpdate.plist`. macOS 27.3 (`26C62`) force-enrolls `autoCheckForUpdates`, so `softwareupdate --schedule` may still report checks on. To [opt out](FAQ.en.md#how-do-i-check-for-and-install-updates), run `sudo touch /var/db/piano-allow-macos-updates` and reboot to remove piano’s policy and stop reapplying defaults.

| Situation | Route |
|---|---|
| UniXNU offers “Install and update” | Open it and check for updates. After refreshing the installer, restart and re-enter that item to confirm the new generation. Choose OS update separately. |
| Same macOS build, matching scan, live APFS checkpoint, owner data and hook | The tablet can use the installed scan and download matching components and the Apple kernel collection member to update the project while retaining Data. |
| Legacy or host installation (including 1.4.0) without a matching scan, damaged boot, required re-hook or trial, or different macOS build | Use host inspection or recovery. For a cross-build update preserving Data, the host verifies disjoint space and installs new System/Preboot volumes beside the old ones before switching. |
| Unfinished transaction | Keep all staged files. Continue only the original operation offered by the UI. Return to the host if validation fails. |

If “Install and update” reports `Volume Corrupt` on Chinese HyperOS `OS4.0.6.0.XPYCNXM`, use the [host update](#host-update) to upgrade `EFI/UniXNU/UniXNU.efi` on `macos_esp` to v2.4.7 or later. Refreshing the installer image alone leaves the boot menu’s bootconfig parser unchanged.

To add or refresh “Install and update”, require an installed macOS layout, healthy A, no unfinished transaction and a release supporting host-only startup and EFI confirmation before touch setup. Preview in bootloader Fastboot. The host verifies both files online against the same tag before starting a temporary USB-only copy. No bundle is needed.

```sh
python3 tools/install update-installer --serial "$SERIAL" \
  --installer-image installer.img --installer-manifest installer-manifest.json
```

Back in Fastboot, recheck the target, generation and space. With separate approval repeat with `--execute` to publish original components only on `macos_esp`. Reboot into that EFI entry to confirm. Validated Android v4 `bootconfig` can recover the serial. Stop on duplicate identity or conflicting state. Installer Wi-Fi downloads are separate from [experimental SSH OTA](WIFI-OTA-DESIGN.en.md) with `write_provider=unsupported` and `trial=NULL`.

**Installer refresh.** The menu switches to a verified `EFI/installer/<version>-<manifest-sha256>/{Image,initramfs.img,piano.dtb,cmdline,.installer-manifest.json}`. The four boot parts come from the image. A matching EFI launch validates the pending record and confirms the generation. If any ESP menu path cannot be resolved safely, cleanup keeps `confirmed-installer.json` for the next matching boot. If both records are missing, cleanup of older releases requires the exact GitHub release digests and a verified running installer. Startup confirmation is offline. When both records are missing, setup verifies the release online only after you start a system or installer update, before checking free space. Referenced, modified and unknown directories are kept. This can write the ESP without an OS installation. A direct Fastboot boot cannot confirm it. This Linux-type entry consumes no installed-OS attempt. If macOS pauses and the entry exists, the menu can wait there without a countdown. Automatic recovery is not guaranteed. A host bundle alone does not guarantee this entry.

Existing ESP free-space gates are 128 MiB for installer refresh, 256 MiB for reinstall, 320 MiB for ordinary update and 4 MiB for staged update resume. Publishing an installer generation also requires strictly more free space than its four parts plus 4 MiB. Actual staged files and rollback copies have additional space checks.

For tablet updates, even on resume, a separate check requires the peak allocation across successive writes plus 32 MiB. It counts temporary files alongside destinations until rename, conditional boot rotation, retained firmware and transaction rewrites. Keep recovery copies. This margin applies once to the peak, independently of fixed floors and host workspace sizing.

### Host update

Keep the original backup intact. Follow the [host checklist](INSTALL-RUNBOOK.en.md) to preview in a new private empty directory. Update does not validate the original `backup.json`. Keep `BOOT.BIN` and `VERSION` from one build together. The host publishes all 17 firmware files first when needed and checks the sensor pack separately. Capture failure preserves the original.

An applied update checks `EFI/UniXNU/piano-sensors.pack` even with an unchanged boot payload. Missing or damaged packs trigger read-only capture of the sensor registry, SoC attributes and active-slot configuration. Failed host capture warns and preserves the ESP copy. Plural-directory inputs default to the OS3 reference in `pins/stock-piano.toml`. Only a validated live `rom.tar` can retry automatically with a notice on specific file-list, length or digest differences. Path, type, size and final pack checks still apply. Local files have no automatic exception. The explicit host option `--allow-unpinned-rom-sensors` skips reference matching and is unnecessary for routine OS4 capture.

Keep the work directory private and outside the checkout. Before writing a saved pack, `resume` checks its SHA-256 against `install-state.json` and refuses changed files or links. The installer verifies both ESP temporary files and commits the SHA-256 sidecar before the pack. During repair it keeps a previous copy as `piano-sensors.pack.PREV` until readback succeeds. After an interruption, leave the pending files in place for the next update. Legacy packs without a sidecar or evidence of an interrupted write can only be checked for structure and required paths.

**The current preview decides.** Review APFS, boot and ESP independently. A difference in either System UUID or Preboot UUID, a `root_code_sha256` mismatch or `--reinstall-system` can trigger replacement of both volumes. Interrupted work also requires transaction and live checkpoint proof. Even a Preboot-only change requires renewed consent and rechecking host staging and disjoint device space. `PREPARED` precedes the execution-time space check. Data, VM and LUN0 layout remain intact. Metadata checks cannot verify every data page.

Matching boot components (`boot_a: unchanged`) skip trial and flash even after System replacement. Stage 0 or UEFI changes may report `re-hook required` and need matching Android v4 input. Existing layouts without Android require matching boot components. ESP repairs and slot marking may still be needed.

Re-hook requires the 180-second RAM trial and acknowledgment checks in the runbook. Completion requests A success and can change LUN4 GPT attributes and CRCs. Recheck in Fastboot. Never force reboot through `/run/installer-hold`.

After an interrupted update keep the same bundle, original menu, `$UPDATE_WORK/update-backup/<timestamp>/`, logs and `EFI/DARWIN/UPDATE.TXN`. Preview update again with the same bundle and follow transaction proofs. Never use legacy resume or edit state. New ESP components may remain after System replacement. Timeout can leave a trial menu. A boot_a mismatch triggers a verified restoration attempt. A torn image may require intact `--android-backup`. Neither rollback nor return to Fastboot is guaranteed.

### Reinstalling macOS only

Local reinstall needs a valid backup and compatible hook. It keeps Android and existing Linux, wipes macOS and deletes both PREV files. Host preview requires the matching stock triplet. To keep Linux use the triple layout and original sizes above. Stop on mismatch and never remove `--keep-android-linux`.

## Recovery

### Where the backups are

**Tablet ESP.** Preserve these directories and their verification files separately from the host work directory.

- `EFI/DARWIN/{BOOT.BIN,VERSION,IDENTITY.BIN,UPDATE.TXN}` holds the payload, version, identity and update transaction. `EFI/UniXNU/{UniXNU.efi,unixnu.toml,piano-sensors.pack}` holds the loader, menu and sensor pack.
- Save all of `EFI/DARWIN/firmware/` including the 17 lengths and SHA-256 digests in `current/COMPLETE`, `previous/` and host rotation directories `update.new/` and `update.old/`. `previous/` may predate the last generation. Leave interrupted moves to the updater. Never mix files. Preserve `EFI/DARWIN/scan/`.
- `EFI/DARWIN/setup/{state.json,update/target.json,pending-installer.json}` records local installation progress, staged update and pending installer respectively. `EFI/piano-installer/backup/` holds local recovery files.

Keep `EFI/DARWIN/BOOT.PREV.BIN` with `EFI/DARWIN/BOOT.PREV.ID`. Update can skip rotation or remove incompatible copies. Only a compatible pair with matching 64-hex root hash allows attempts 3–4 after two unconfirmed primary boots. Otherwise automatic boot pauses after two. Errors before exiting boot services may trigger earlier fallback. Android retries are independent. Never clear attempts as a repair or rename an arbitrary payload. Paths below are relative to `WORK` or, for update backups, `UPDATE_WORK`.

| Location | Contents | When it is used |
| --- | --- | --- |
| `backup/gpt.bin`, `backup/table.txt`, `backup/backup.json` | The partition table from before installation and its record | Restoring the partition table when restoring Android |
| `backup/current/` | `boot_a.img`, `init_boot_a.img`, `vendor_boot_a.img` of slot A from before installation | Returning to the previous system while the partition table is still unchanged |
| `backup/android/` | The stock Android versions of these three boot partitions | Restoring Android; composing `boot_a` on the host for layouts with Android |
| `install-state.json` | How far the installation got | Resuming an interrupted installation |
| `identity/IDENTITY.BIN` | The v2 identity generated for this tablet at installation (ECID, Wi‑Fi address/ROM, serial number and MLB) | Record; restores the ESP's identity file should it be lost |
| `update-backup/<time>/` | `BOOT.BIN`, `VERSION`, `UniXNU.efi` and other replaced ESP files from before an upgrade (plus the prior `boot_a.img` when `boot_a` is updated) | Comparing and rolling back after a problem with an upgrade |

### The tablet does not boot

Start with read-only preflight under [preparation](#preparation). Confirm the device, slot and backup before RAM inspection with the matching bundle in the runbook.

Record slot state and partition layout. The boot menu, macOS health check and Android slot flags are independent. If Android shows a black screen after an OTA, compare `vbmeta`, `vbmeta_system` and `super`. A slot switch, a replacement `boot_a` or a data wipe alone cannot reconcile different system and verification data.

### Installation stopped midway

On the tablet resume only the saved mode, layout and region. A staged local update must revalidate the target, files, APFS checkpoint and hook. Preserve state and return to the host for missing files, System replacement or failed checks.

Legacy resume below requires a matching device, state, bundle and GPT with the ESP, NVRAM and system transfer prefix verified complete. It cannot finish missing large transfers. Keep mode uses `--execute` and destructive mode requires `--erase-android`. Never resume an interrupted update this way. Use the same layout-specific `BUNDLE` from the runbook.

```sh
python3 tools/install resume --serial "$SERIAL" --bundle "$BUNDLE" \
  --work "$WORK"
```

### Restore Android

First complete [preparation](#preparation) including verified off-device stock backup, current build match, fully merged OTA and healthy A. Reconfirm the target at each mode change. Stop on any failure. Never force A or relock. Only the owner may evaluate [manual recovery limits](RESTORE-ANDROID.en.md#manual-recovery-for-a-known-custom-layout).

**Tablet restore erases data.** It requires the saved backup, verifies the existing `init_boot_a` and `vendor_boot_a` in full, writes the original `boot_a`, restores the partition table and erases `metadata` and `userdata`. Save personal files from every OS first.

On the host preview per the runbook. Only separately approved `--erase-android` restores GPT, explicitly erases `userdata` then `metadata`, restores the stock A triplet and reboots. External Fastboot `-w` may differ in scope. Never modify B, `super`, `vbmeta`, `dtbo` or calibration data.

Flashing clears success. Complete stock Android setup and repeat the ADB checks for `_a`, `sys.boot_completed=1` and matching incremental build. Return to bootloader Fastboot to verify serial, A bootability, success and retries before repeated boots.

### Switching across systems

Standalone `boot` and `desktop` default to a 300-second reset. `--reset-after 0` enables continuous operation with a 180-second WindowServer guard and is used internally by bundle. Only with authorization use `boot-switch next android --no-reboot` on macOS for one boot. macOS offers `--ota-status`, Linux offers `list` and `default`. On macOS, use PianoStatus or `sudo boot-switch next fastboot` to restart into Fastboot. Add `--no-reboot` to set the next target without restarting.

PianoStatus can request one boot after confirmation. After a cancelled or failed restart, reopen the panel. If Next Boot still shows a target, select Cancel and verify clearance. This leaves the default unchanged. UniXNU defaults to macOS. Choosing Android during the countdown requests one Android boot on the same slot. Verify it through ADB after Android starts.
