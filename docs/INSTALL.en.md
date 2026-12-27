<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Installation, upgrades and recovery

[中文](INSTALL.md)

This guide covers Xiaomi Pad 8 Pro (`piano`). The test tablet has 16 GB RAM, 512 GB UFS, a BOE panel and an `android-macos` layout. Fresh installs and reinstalls are preview-only. For an installed tablet, check update compatibility, saved progress and stock recovery backups.

## Preparation

Follow [How to Start](HOW-TO-START.en.md) to prepare the host and firmware, then [build a bundle](BUILD.en.md). The USB permission file is `tools/installer/70-piano-macos-installer.rules`. Enter bootloader Fastboot and substitute the actual serial and paths below.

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

## Installation

Save open work first. This command contacts the connected tablet in Fastboot and boots a temporary RAM environment. It previews the layout without writing partitions or creating a full backup.

```sh
python3 tools/install install --serial "$SERIAL" --bundle /path/to/bundle-android-macos \
  --work "$WORK" --layout android-macos --android-gib 16
```

Check capacity, protected partitions, the start of `userdata` and the proposed layout. The example reserves 16 GiB for Android data. **Stop at the preview. Never run individual erase or flash commands from the plan.**

The test tablet disconnected during a roughly 21 GiB sparse disk transfer after the old installer had erased data. RAM-Linux `blkstream` streaming is currently integrated only in `tools/install update` (for replacing System and Preboot inside an existing APFS store), not in fresh install or reinstall. The installer always boots the v2 maintenance image in RAM via Fastboot. Writing that image to `boot_a` previously caused a slot change. Standalone v2 Stage 0 has a different header and rollback index from stock v4 and has no persistent boot validation on this tablet.

## Upgrade

Preserve the original `WORK` and set `UPDATE_WORK` to a fresh empty directory and `OUT` to the matching build output. Add `--execute` only after separate approval of the preview. Verify stock backups independently because update does not read the original backup.json.

For a compatible `26C62` installation, keep `EFI/DARWIN/BOOT.BIN` and `EFI/DARWIN/VERSION` from one build together. The installer records the embedded Project digest as `project_sha256`. The new read-only `/System/Library/Extensions` overlay supplies TurnipMetal on the next boot. `piano-project-links` migrates known unmodified startup scripts and preserves customized files. This path keeps Data intact. Check the preview for changes to System, Preboot or `boot_a` before authorizing any writes.

```sh
python3 tools/install update --serial "$SERIAL" --bundle /path/to/bundle-android-macos \
  --work "$UPDATE_WORK"
```

An applied update also checks `EFI/UniXNU/piano-sensors.pack` when the boot payload is unchanged. A missing or invalid pack triggers a read-only capture of the tablet's sensor registry, SoC attributes and active-slot configuration. A failed capture leaves the ESP copy in place. Both `rom.tar` and local plural ODM inputs must match the OS3.0.303.0.WPYCNXM profile in `pins/stock-piano.toml`. For an unqualified ROM such as OS4, `--allow-unpinned-rom-sensors` skips the reference digests and lengths while retaining path, size and file type checks.

Keep the work directory private and outside the checkout. Before writing a saved pack, `resume` checks its SHA-256 against `install-state.json` and refuses changed files or links. The installer verifies both ESP temporary files and commits the SHA-256 sidecar before the pack. During repair it keeps a previous copy as `piano-sensors.pack.PREV` until readback succeeds. After an interruption, leave the pending files in place for the next update. Legacy packs without a sidecar or evidence of an interrupted write can only be checked for structure and required paths.

The RAM helper `installer-device stock-probe` reports slot, logical mappings, filesystem types, radio partitions and panel file presence. `collect-sensors` stages only allowlisted calibration inputs in RAM. The separate `collect-stock` action verifies the 17 firmware inputs against the A-slot reference before staging them in RAM. It does not select the unqualified global radio variant. These helpers do not write flash or authorize a device operation.

Make two independent decisions for a new transaction. A System UUID or `root_code_sha256` mismatch or `--reinstall-system` requests System/Preboot replacement via RAM Linux blkstream. Metadata and bitmap checks before commit and superblock and block-0 checks after commit do not verify every data page. Preserve Data, VM and LUN0 layout. Never downgrade.

**Storage gate before approving `tools/install update --execute`.** If the preview calls for System replacement, check `df -B1 "$UPDATE_WORK"` on the host and `stat -c %s "$OUT/bundle-android-macos/disk.sparse"` for the selected bundle (adjust the layout path). Require free bytes on the `$UPDATE_WORK` filesystem **strictly greater than the logical size of `disk.sparse` plus overhead** for staging, backups and filesystem metadata. Stop if you cannot confirm this margin. The installer writes `PREPARED` before its own space check.

Matching boot components (`boot_a: unchanged`) skip trial and flash even after System replacement. Stage 0 or UEFI changes may report `re-hook required` and need matching Android v4 input. Existing layouts without Android require matching boot components. If both decisions are unchanged, only ESP payloads change apart from slot marking.

Only a re-hook trials `uefi-esp.img` in RAM with a 180-second reset to bootloader. Require the installer verdict covering six cleared SDAM2 guards and a complementary two-byte ACK with bit 7 set and the fresh 1–127 nonce. Only then may boot_a be written and fully read back. Inspect, USB enumeration or zero guards alone cannot establish success.

Every completed update requests a slot-A success mark. This may modify GPT attributes and CRCs on LUN4 `/dev/sde`. Check warnings and slot flags on the next Fastboot return. Never force a reboot through `/run/installer-hold`. Verify cold boot separately.

After an interrupted update keep the same bundle, original menu, `$UPDATE_WORK/update-backup/<timestamp>/`, logs and `EFI/DARWIN/UPDATE.TXN`. Preview update again with the same bundle and follow transaction proofs. Never use legacy resume or edit state. New ESP components may remain after System replacement. Timeout can leave a trial menu. A boot_a mismatch triggers a verified restoration attempt. A torn image may require intact `--android-backup`. Neither rollback nor return to Fastboot is guaranteed.

### Reinstalling macOS only

Use `install --keep-android-linux` with the existing layout and matching stock boot images to preview. This path also requires a large system disk transfer and is preview-only.

```sh
python3 tools/install install --serial "$SERIAL" --bundle /path/to/bundle-android-macos \
  --work "$WORK" --layout android-macos --android-gib "$ANDROID_GIB" --keep-android-linux \
  --android-backup /path/to/matching-stock-triplet
```

## Recovery

### Where the backups are

Keep the original `$WORK/backup` intact including `backup.json`, `table.txt`, `gpt.bin` and `android/{boot_a,init_boot_a,vendor_boot_a}.img`. Doctor takes its parent. Back up personal files separately. Digests do not establish serial, disk GUID, protected prefix, partition table identity or Android origin.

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

Legacy resume below requires a matching device, state, bundle and GPT with the ESP, NVRAM and system transfer prefix verified complete. It cannot finish missing large transfers. Keep mode uses `--execute` and destructive mode requires `--erase-android`. Never resume an interrupted update this way.

```sh
python3 tools/install resume --serial "$SERIAL" --bundle /path/to/bundle-android-macos \
  --work "$WORK"
```

### Restore Android

After checking Android A, return separately to unlocked bootloader Fastboot and recheck the serial. This read-only preview erases nothing. Direct `--installer-image` bypasses bundle digest checks and needs independent verification.

```sh
python3 tools/install restore-android --serial "$SERIAL" --bundle "$OUT/bundle-android-macos" --backup "$WORK/backup"
```

Only after checking the stock build and full backup and receiving separate authorization does adding `--erase-android` erase userdata and metadata and restore stock GPT and the A-slot triplet. Never rewrite slot B, super, vbmeta, dtbo or calibration data or relock the bootloader.

### Switching across systems

UniXNU defaults to macOS. Choosing Android during the countdown requests one Android boot on the same slot. Verify it through ADB after Android starts.

```sh
adb -s "$SERIAL" shell getprop ro.boot.slot_suffix
adb -s "$SERIAL" shell getprop sys.boot_completed
adb -s "$SERIAL" shell getprop ro.build.version.incremental
```

Expect `_a` and `1` for the first two values. Label backups with the third value, the OS build. Disable automatic OTAs to avoid overwriting the boot entry or changing slots.
