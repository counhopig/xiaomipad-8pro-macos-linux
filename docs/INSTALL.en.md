<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Installation, upgrades and recovery

[中文](INSTALL.md)

**Back up first.** On the tablet a clean install erases Android user data, reinstalling erases macOS data and stock recovery also erases data. If the system and boot hook match and you do not force `System` replacement, a project update on the same macOS build primarily updates boot files on the EFI System Partition (ESP). It **preserves Android user data and the macOS APFS `Data` volume** and keeps the LUN0 partition layout intact. Save personal files separately from a verified, independently restorable stock GPT and matching slot A boot triplet off the tablet. Keep these even if the ESP has a copy. Host `tools/install install` stops at preview for both fresh installs and reinstalls.

This guide covers macOS 27.3 (`26C62`) on Xiaomi Pad 8 Pro (`piano`) only. The tested tablet had 16 GB RAM, 512 GB UFS, BOE `p81 35-02-0b` and HyperOS `OS4.0.6.0.XPYCN`. Use only verified assets from one published release.

**What ran on hardware**. RAM boot left `boot_a` untouched. Display, THP touch, RTC, Wi-Fi scanning and collection of 17 owner files worked. A separate ESP update using a host-assembled keyless Option A bundle booted macOS and preserved user data on both systems. Hardware testing did not cover destructive fresh installation, reinstall, Android restore, live release downloads from a stock 1970 clock or power loss during a FAT rename. CSOT, Global ROMs and other capacities need separate verification.

**Installer regressions (v2.1.1, #27)**. Alongside `test_install.py` and `test_transport.py`, check directory modes with `tests/image/test_system_disk.py`, synthetic post-merge placeholders and rejection of allocated snapshots with `tests/installer/test_stock.py`, and Git-free resolution with `tests/installer/test_installer_image.py`. Separately verify the packaged image’s identity file and exported value. Live HyperOS 4.0.6.0 read-only RAM and ARM64 tmpfs checks passed. Host fresh installs stop at preview. Destructive fresh installation requires owner confirmation and remains unverified.

## Preparation

Follow [How to Start](HOW-TO-START.en.md). Check that Android A boots independently, no OTA or snapshot merge is in progress and the bootloader is unlocked. Return to bootloader Fastboot. Substitute the actual serial below and recheck it after every USB reconnection. `WORK` is for host operations only.

```sh
fastboot devices
export SERIAL=YOUR_FASTBOOT_SERIAL
export WORK="$HOME/piano-macos/install-piano"
for key in product unlocked is-userspace current-slot slot-successful:a slot-unbootable:a slot-retry-count:a
do
  fastboot -s "$SERIAL" getvar "$key"
done
```

Expect `piano`, `yes`, `no`, `a`, `yes`, `no` and a retry count. Stop on unexpected values. Before installing, verify that Android A finishes booting even if the bootloader already reports success.

## Install on the tablet

1. Download the image and installer manifest from one complete stable [piano release](https://github.com/counhopig/xiaomipad-8pro-macos-linux/releases). In the download directory run `sha256sum installer.img installer-manifest.json` (on macOS use `shasum -a 256 installer.img installer-manifest.json`). Compare each result with the corresponding SHA-256 in trusted release metadata. Check manifest format 1, `board=piano`, version, image size (96 MiB) and digest. `PREBUILT-SHA256SUMS` covers neither file. Stop on a missing or mismatched asset.
2. Boot temporarily from the download directory. **Never flash this Android v2 image to `boot_a`.**

```sh
fastboot -s "$SERIAL" boot installer.img
```

3. Wait for “Xiaomi Pad 8 Pro · macOS Installer”. Fastboot success alone cannot confirm startup. Choose Chinese or English and check the project version, model, capacity, installed systems and battery. The installer checks `hwid.project=9`, serial, unlock and slot A health, merge state, live FDT and GPT. Both gauges must show ≥30% and available RAM must be ≥3 GiB. A stock layout requires the original Android v4 `boot_a`. If already hooked, in read-only mode, or without working touch or Wi-Fi, stop and inspect over USB with the matching Android originals available. Host ACM takes priority and shares the exclusive writer lock. If “A computer is working on this tablet” appears, follow progress on the host and keep power connected.
4. Choose clean installation when offered. The only choices are `android-macos` and `android-linux-macos`. The latter reserves empty Linux partitions. The UI says GB but computes GiB. Allocate at least 16 GiB to Android data and, if selected, at least 68 GiB to Linux (including a fixed 60 GiB root). macOS gets the remainder, at least 64 GiB. Allow 1 GiB for ESP and 8 MiB for NVRAM. Sectors must be 4096 bytes with 8 MiB partition alignment. The stock boot backup plus 560 MiB must fit strictly below the new ESP size.
5. Choose a region (`zh_CN`, `zh_TW`, `en_US`, `en_GB`, `ja_JP` or `ko_KR`) for system language, locale and time zone independently of the UI language. The default administrator is `admin` with password `admin`. Custom usernames must match `[a-z][a-z0-9_]{0,30}` and avoid reserved names. Enter the same 1–128 character password twice, without NUL. Both choices enable automatic login. Change the default password immediately after login and turn off automatic login separately.
6. Join an open or personal PSK/SAE Wi-Fi network with internet access. Use a printable 1–32 byte SSID and an 8–63 byte passphrase for personal networks. Avoid captive portals and 802.1X. Allow access to GitHub Releases/API, Apple restore members and decryption material. Use the download and time estimates shown during the session.
7. Review “Will be erased”, “Kept” and “Sizes”. **Only the owner should hold for 2 seconds to start the transaction.** Connect the charger and keep power on through completion. Assistants must stop at preview.

Clean installation changes the GPT, formats the ESP, persists recovery files and progress, erases data, stages downloads on `macos` and assembles APFS there, writing the store header last. Compatible interrupted downloads can be reused. The installer checks the ESP and can add the first hook to the original v4 `boot_a`, write it and verify readback. Check macOS cold boot, successful Android A startup and slot state separately.

`/init` keeps `umask 077` for private `/run` and `/lib/firmware`. Each APFS `volume_job` uses `umask 022`. Overlays include explicit `root:root 0755` parent directories. Data extraction uses `tar --no-overwrite-dir` to preserve existing template directory modes and ownership. On failure keep logs and progress and avoid recursive `chmod`.

`tools/installer-build` stamps the first 12 hex digits of the full commit into `/etc/installer-board`. `/init` exports `PROJECT_REVISION`. Runtime prefers the nonempty environment value, then `commit` in `release-identity.json` under `ROOT.parent` (12–40 hex digits, first 12 lowercased), then `git`. The packaged installer resolves the short revision offline without a Git checkout. Check project `VERSION`, short revision, full commit and Apple build `26C62` separately. Online installation still downloads release and Apple assets.

**Owner inputs**. The installer validates cached files or collects 17 files read-only from `vendor_a` and `odm_a` in `super`, plus `modem_a` and `bluetooth_a`. Known profiles include `OS3.0.303.0.WPYCNXM` and `OS4.0.6.0.XPYCN`. Later OTAs must pass [path, format and size checks](BUILD.en.md#inputs). The device’s hardware region selects the Wi-Fi board file independently of the system region in the UI. Calibration uses `persist`, SoC attributes and ROM configuration. Local installation needs a bound sensor pack or a validated live ROM archive. Use the host for conflicts. Keep stock data private.

A known HyperOS 4.0.6.0 firmware profile does not guarantee older installers can parse `super` LP metadata. Stop until Virtual A/B merge completion is confirmed. After merge, empty `cow` groups and zero-extent `*-cow` placeholders are allowed. Partition attributes are limited to `0x0`, `READONLY` (`0x1`), `UPDATED` (`0x4`) or both (`0x5`). Reject allocated COW or snapshot members including ordinary names in snapshot groups, slot mismatches and invalid flags including disabled and slot-suffixed flags. Never edit `super` by hand.

**Clock and downloads**. The installer tries to set time from the read-only PMIC RTC. If the clock is below `CLOCK_FLOOR` or a previous correction is unconfirmed, joining a network requires [two-phase HTTPS time verification](ARCHITECTURE.en.md#ram-installer). If that fails, check direct access to GitHub. Never bypass certificate checks or delete `/run/installer/clock-unconfirmed` manually.

## Host preview

[Build a private bundle](BUILD.en.md) for the actual disk on Linux from matching public components or from source. USB permissions are in `tools/installer/70-piano-macos-installer.rules`. Save open work. The following command boots a temporary RAM environment from Fastboot and previews the layout without writing partitions or creating a full backup.

```sh
python3 tools/install install --serial "$SERIAL" --bundle /path/to/bundle-android-macos \
  --work "$WORK" --layout android-macos --android-gib 16
```

Check capacity, protected partitions, the start of `userdata` and the proposed layout. The example reserves 16 GiB for Android data. **Stop at the preview. Never run individual erase or flash commands from the plan.**

The old host path disconnected during a roughly 21 GiB sparse transfer after erasure. Host RAM Linux `blkstream` replaces System and Preboot only during update. Writing the v2 maintenance image to `boot_a` once caused a slot change. Standalone v2 Stage 0 differs from stock v4 in format and rollback index and lacks persistent boot validation.

## Upgrade

| Operation | Android user data | macOS Data | What changes |
|---|---|---|---|
| Compatible project update on the same build (e.g. `2.1.1`, `2.1.0`, `2.0.0` or `1.4.0` → `2.2.0` on `26C62`) | **Kept** | **Kept** | Primarily updates `BOOT.BIN`, `UniXNU.efi`, `VERSION` and the firmware inventory on the FAT32 ESP. Preserves the LUN0 partition layout. |
| Upgrade to a different macOS build (host `tools/install update` only) | **Kept** | **Kept** | Replaces APFS `System` and `Preboot` and updates the ESP. Keeps `Data`, `VM` and the LUN0 partition layout. |
| Reinstall macOS only | **Kept** (Linux too, if present) | **Erased** | Rewrites the `macos` partition with a fresh installation. |
| Clean install | **Erased** | **Erased** | Creates a new partition layout, erases Android `userdata` and `metadata` and removes any existing macOS and Linux partitions and their data. |
| Restore stock Android | **Erased** | **Erased** | Restores the stock GPT, erases Android `userdata` and `metadata` and removes any existing macOS and Linux partitions and their data. |

Check System/Preboot, the boot hook and ESP independently. On the same build with a matching system and hook and no forced System replacement, the installer updates the ESP and preserves System, Preboot, the LUN0 partition layout and both systems’ user data. Marking the boot slot may also update slot attributes and CRCs in both copies of the LUN4 GPT.

### Why upgrades keep your macOS data

Your installed apps, files, accounts and settings live on the APFS `Data` volume inside the `macos` partition on UFS storage. The project boots from a separate FAT32 partition, `macos_esp`. Its `EFI/DARWIN/BOOT.BIN` contains the kernel collection and a read-only `Project` RAM disk with drivers, TurnipMetal and `PianoStatus`.

On the same Apple build (e.g. `26C62`), if the system and boot hook match and you do not force `System` replacement, the installer leaves the `macos` partition intact. It stages ESP files, replaces them one at a time by atomic rename and keeps rollback copies such as `BOOT.PREV.BIN`.

The host can also refresh a missing or damaged `piano-sensors.pack` on the ESP or re-hook `boot_a` if the hook needs to change. Even with a matching hook, the installer may update LUN4 slot attributes and GPT checksums. These boot changes preserve the LUN0 partition layout and both systems’ user data.

**Back up both systems off the tablet before every update.** Power loss or an unexpected error can interrupt the update between files.

### Choosing an update route

PianoStatus reads `CHANGELOG.md` and `CHANGELOG.en.md` directly from main for project versions and notes only. The installer looks up GitHub release assets separately. Avoid Apple Software Update and never downgrade.

| Situation | Route |
|---|---|
| UniXNU offers “Install and update” | Open it and check for updates. After refreshing the installer, restart and re-enter that item to confirm the new generation. Choose OS update separately. |
| Same macOS build, matching scan, live APFS checkpoint, owner data and hook | The tablet can use the installed scan and download matching components and the Apple kernel collection member to update the project while retaining Data. |
| Legacy or host installation (including 1.4.0) without a matching scan, damaged boot, required re-hook or trial, or different macOS build | Use host inspection or recovery. For a cross-build update preserving Data, the host verifies disjoint space and installs new System/Preboot volumes beside the old ones before switching. |
| Unfinished transaction | Keep all staged files. Continue only the original operation offered by the UI. Return to the host if validation fails. |

**Installer refresh.** The menu switches to a verified `EFI/installer/<version>-<manifest-sha256>/{Image,initramfs.img,piano.dtb,cmdline,.installer-manifest.json}`. The four boot parts come from the image. Only the next matching EFI launch validates the pending record, confirms the generation and cleans up the old one. This can write the ESP without an OS installation. A direct Fastboot boot cannot confirm it. This Linux-type entry consumes no installed-OS attempt. If macOS pauses and the entry exists, the menu can wait there without a countdown. Automatic recovery is not guaranteed. A host bundle alone does not guarantee this entry.

Existing ESP free-space gates are 128 MiB for installer refresh, 256 MiB for reinstall, 320 MiB for ordinary update and 4 MiB for staged update resume. Publishing an installer generation also requires strictly more free space than its four parts plus 4 MiB. Actual staged files and rollback copies have additional space checks.

### Host update

Preserve the original `WORK` and set `UPDATE_WORK` to a fresh empty directory and `OUT` to the matching build output. Add `--execute` only after separate approval of the preview. Verify stock backups independently because update does not read the original backup.json.

For a compatible `26C62` installation, keep `EFI/DARWIN/BOOT.BIN` and `EFI/DARWIN/VERSION` from one build together. The installer records the embedded Project digest as `project_sha256`. The new read-only `/System/Library/Extensions` overlay supplies TurnipMetal on the next boot. `piano-project-links` migrates known unmodified startup scripts and preserves customized files. This path keeps Data intact. Check the preview for changes to System, Preboot or `boot_a` before authorizing any writes.

```sh
python3 tools/install update --serial "$SERIAL" --bundle /path/to/bundle-android-macos \
  --work "$UPDATE_WORK"
```

The host evaluates System/Preboot, boot and ESP updates separately. When needed it publishes the complete 17-file private firmware generation before replacing `BOOT.BIN`. Sensor repair is independent. Read-only capture prefers `persist.tar`, SoC attributes and `rom.tar`, falling back to `firmware/vendor/piano/sensors/` only without a ROM archive. The pins cover 66 records across ODM and vendor. Distinguish plural `/odm/etc/sensors/config/json.lst` and `sns_reg_config` from legacy singular `/odm/etc/sensor/config/json_list`.

An applied update checks `EFI/UniXNU/piano-sensors.pack` even with an unchanged boot payload. Missing or damaged packs trigger read-only capture of the sensor registry, SoC attributes and active-slot configuration. Failed host capture warns and preserves the ESP copy. Plural-directory inputs default to the OS3 reference in `pins/stock-piano.toml`. Only a validated live `rom.tar` can retry automatically with a notice on specific file-list, length or digest differences. Path, type, size and final pack checks still apply. Local files have no automatic exception. The explicit host option `--allow-unpinned-rom-sensors` skips reference matching and is unnecessary for routine OS4 capture.

Keep the work directory private and outside the checkout. Before writing a saved pack, `resume` checks its SHA-256 against `install-state.json` and refuses changed files or links. The installer verifies both ESP temporary files and commits the SHA-256 sidecar before the pack. During repair it keeps a previous copy as `piano-sensors.pack.PREV` until readback succeeds. After an interruption, leave the pending files in place for the next update. Legacy packs without a sidecar or evidence of an interrupted write can only be checked for structure and required paths.

The RAM helper `installer-device stock-probe` reports slot, logical mappings, filesystem types, radio partitions and panel file presence. `collect-sensors` stages only allowlisted calibration inputs. `collect-stock` stages 17 firmware files and `COMPLETE` in RAM. `collect-owner` also collects touch calibration. Explicit CN hardware uses only `bd_p81.elf` and explicit non-CN hardware only `bd_p81gl.elf`. Global selection has synthetic host tests only. These helpers never write flash or authorize a device operation.

A System UUID or `root_code_sha256` mismatch or `--reinstall-system` requests System/Preboot replacement via RAM Linux blkstream. Metadata and bitmap checks before commit and superblock and block-0 checks after commit do not verify every data page. Preserve Data, VM and LUN0 layout. Never downgrade.

**Storage gate before approving `tools/install update --execute`.** If the preview calls for System replacement, check `df -B1 "$UPDATE_WORK"` on the host and `stat -c %s "$OUT/bundle-android-macos/disk.sparse"` for the selected bundle (adjust the layout path). Require free bytes on the `$UPDATE_WORK` filesystem **strictly greater than the logical size of `disk.sparse` plus overhead** for staging, backups and filesystem metadata. Stop if you cannot confirm this margin. The installer writes `PREPARED` before its own space check.

Matching boot components (`boot_a: unchanged`) skip trial and flash even after System replacement. Stage 0 or UEFI changes may report `re-hook required` and need matching Android v4 input. Existing layouts without Android require matching boot components. ESP repairs and slot marking may still be needed.

Only a re-hook requires a trial of `uefi-esp.img` in RAM with a 180-second reset to bootloader. Require the installer verdict covering six cleared SDAM2 guards and a complementary two-byte ACK with bit 7 set and the fresh 1–127 nonce. Only then may `boot_a` be written and fully read back. Running `inspect`, USB enumeration or zero guards alone cannot establish success.

Every completed update requests a slot-A success mark. This may modify GPT attributes and CRCs on LUN4 `/dev/sde`. Check warnings and slot flags on the next Fastboot return. Never force a reboot through `/run/installer-hold`. Verify cold boot separately.

After an interrupted update keep the same bundle, original menu, `$UPDATE_WORK/update-backup/<timestamp>/`, logs and `EFI/DARWIN/UPDATE.TXN`. Preview update again with the same bundle and follow transaction proofs. Never use legacy resume or edit state. New ESP components may remain after System replacement. Timeout can leave a trial menu. A boot_a mismatch triggers a verified restoration attempt. A torn image may require intact `--android-backup`. Neither rollback nor return to Fastboot is guaranteed.

### Reinstalling macOS only

Tablet reinstall needs a valid saved backup and a compatible hook. Confirmation preserves Android/Linux, erases macOS and invalidates the old payload and its rollback copy. For **host preview only**, use `install --keep-android-linux` with the existing layout and matching stock boot images.

```sh
python3 tools/install install --serial "$SERIAL" --bundle /path/to/bundle-android-macos \
  --work "$WORK" --layout android-macos --android-gib "$ANDROID_GIB" --keep-android-linux \
  --android-backup /path/to/matching-stock-triplet
```

## Recovery

### Where the backups are

**Tablet ESP.** Preserve these directories and their verification files separately from the host work directory.

- `EFI/DARWIN/{BOOT.BIN,VERSION,IDENTITY.BIN,UPDATE.TXN}` holds the payload, version, identity and update transaction. `EFI/UniXNU/{UniXNU.efi,unixnu.toml,piano-sensors.pack}` holds the loader, menu and sensor pack.
- `EFI/DARWIN/firmware/current/COMPLETE` records observed lengths and SHA-256 digests for all 17 files. Keep the full directory and any available `previous/`. Never mix generations or edit the inventory. `EFI/DARWIN/scan/{root-inventory.json,apple.trustcache,disk.json,recipe.toml}` supports same-build verification.
- `EFI/DARWIN/setup/{state.json,update/target.json,pending-installer.json}` records local installation progress, staged update and pending installer respectively. `EFI/piano-installer/backup/` holds local recovery files.

**Host.** Keep the original `$WORK/backup` intact including `backup.json`, `table.txt`, `gpt.bin` and `android/{boot_a,init_boot_a,vendor_boot_a}.img`. Doctor takes its parent. Back up personal files separately. Digests do not establish serial, disk GUID, protected prefix, partition table identity or Android origin. Installation paths below are relative to `$WORK` and upgrade backups to `$UPDATE_WORK`.

| Location | Contents | When it is used |
| --- | --- | --- |
| `backup/gpt.bin`, `backup/table.txt`, `backup/backup.json` | The partition table from before installation and its record | Restoring the partition table when restoring Android |
| `backup/current/` | `boot_a.img`, `init_boot_a.img`, `vendor_boot_a.img` of slot A from before installation | Returning to the previous system while the partition table is still unchanged |
| `backup/android/` | The stock Android versions of these three boot partitions | Restoring Android; composing `boot_a` on the host for layouts with Android |
| `install-state.json` | How far the installation got | Resuming an interrupted installation |
| `identity/IDENTITY.BIN` | The v2 identity generated for this tablet at installation (ECID, Wi‑Fi address/ROM, serial number and MLB) | Record; restores the ESP's identity file should it be lost |
| `update-backup/<time>/` | `BOOT.BIN`, `VERSION`, `UniXNU.efi` and other replaced ESP files from before an upgrade (plus the prior `boot_a.img` when `boot_a` is updated) | Comparing and rolling back after a problem with an upgrade |

### The tablet does not boot

```sh
python3 tools/install inspect --serial "$SERIAL" --bundle /path/to/bundle-android-macos \
  --work "$WORK"
```

Record slot state and partition layout. The boot menu, macOS health check and Android slot flags are independent. If Android shows a black screen after an OTA, compare `vbmeta`, `vbmeta_system` and `super`. A slot switch, a replacement `boot_a` or a data wipe alone cannot reconcile different system and verification data.

### Installation stopped midway

On the tablet resume only the saved mode, layout and region. A staged local update must revalidate the target, files, APFS checkpoint and hook. Preserve state and return to the host for missing files, System replacement or failed checks.

Legacy resume below requires a matching device, state, bundle and GPT with the ESP, NVRAM and system transfer prefix verified complete. It cannot finish missing large transfers. Keep mode uses `--execute` and destructive mode requires `--erase-android`. Never resume an interrupted update this way.

```sh
python3 tools/install resume --serial "$SERIAL" --bundle /path/to/bundle-android-macos \
  --work "$WORK"
```

### Restore Android

See the [recovery guide](RESTORE-ANDROID.en.md) for eligibility and manual recovery limits.

**Tablet restore erases data.** It requires the saved backup, verifies the existing `init_boot_a` and `vendor_boot_a` in full, writes the original `boot_a`, restores the partition table and erases `metadata` and `userdata`. Save personal files from every OS first.

**Host restore.** After checking Android A, return separately to unlocked bootloader Fastboot and recheck the serial. This read-only preview erases nothing. Direct `--installer-image` bypasses bundle digest checks and needs independent verification.

```sh
python3 tools/install restore-android --serial "$SERIAL" --bundle "$OUT/bundle-android-macos" --backup "$WORK/backup"
```

Only after checking the stock build and full backup and receiving separate authorization does adding `--erase-android` erase userdata and metadata and restore stock GPT and the A-slot triplet. Never rewrite slot B, super, vbmeta, dtbo or calibration data or relock the bootloader.

### Switching across systems

The PianoStatus Liquid Glass Control Center has three tabs. Overview offers a configurable boot switcher, Power shows power and both batteries, and Hardware shows the GPU. All three share the Next Boot banner.

PianoStatus can request one boot after confirmation. After a cancelled or failed restart, reopen the panel. If Next Boot still shows a target, select Cancel and verify clearance. This leaves the default unchanged. UniXNU defaults to macOS. Choosing Android during the countdown requests one Android boot on the same slot. Verify it through ADB after Android starts.

```sh
adb -s "$SERIAL" shell getprop ro.boot.slot_suffix
adb -s "$SERIAL" shell getprop sys.boot_completed
adb -s "$SERIAL" shell getprop ro.build.version.incremental
```

Expect `_a` and `1` for the first two values. Label backups with the third value, the OS build. Disable automatic OTAs to avoid overwriting the boot entry or changing slots.
