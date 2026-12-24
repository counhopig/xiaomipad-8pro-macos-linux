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

Keep the original installation directory and set `WORK` to a fresh directory. Build the same layout and preview the update.

```sh
python3 tools/install update --serial "$SERIAL" --bundle /path/to/bundle-android-macos \
  --work "$WORK"
```

The preview inspects the live APFS store on the tablet, compares the System volume UUID and `root_code_sha256`, and reports whether the system volumes or `boot_a` need updating. When the installed system matches, `--execute` updates only the ESP boot files. When moving to a newer macOS build (for example `26C5035r -> 26C62`, or repairing with `--reinstall-system`), the installer streams the new System and Preboot volumes into free blocks over the RAM installer's `blkstream` channel, drops page caches and verifies SHA-256 readback before committing the new APFS checkpoint, and leaves the Data and VM volumes, accounts, GPT, and boot menu untouched (`BOOT.PREV.BIN` is removed because it targeted the replaced system). Upgrades are tracked by the `UPDATE.TXN` crash-recovery state machine, which binds `original_esp` digests and APFS checkpoint `xid`, descriptor block, and superblock SHA-256 proofs (verifying post-commit readback before recording `SYSTEM_COMMITTED`); on interruption or trial-boot failure it performs transactional ESP rollback (plus closed-loop `boot_a` readback when `boot_a` was rewritten) before clearing `UPDATE.TXN`. Do not downgrade to an older macOS build with `update`, as a Data volume used by a newer macOS may not be compatible with an older one.

A change to Stage 0 or board UEFI requires backing up and rebuilding v4 `boot_a` with the Android kernel. A torn `boot_a` from a power cut is reported cleanly in preview and can be recovered with `--execute` only from an intact `--android-backup`. A layout without Android can receive an ESP-only update when `boot_a` already matches. The trial boots `uefi-esp.img` from RAM and checks for six zero guard bytes in PMIC SDAM2. The installer verifies the entire `boot_a` by readback and marks slot A successful in `/dev/sde` GPT via `boot_slot.py` (staging base64 sectors in `/run` under `umask 077` with byte-length and SHA-256 verification, and writing `/run/installer-hold` to halt reboot if rollback cannot be verified). These checks leave final cold boot unverified. Test macOS, Android and slot A separately.

### Reinstalling macOS only

Use `install --keep-android-linux` with the existing layout and matching stock boot images to preview. This path also requires a large system disk transfer and is preview-only.

```sh
python3 tools/install install --serial "$SERIAL" --bundle /path/to/bundle-android-macos \
  --work "$WORK" --layout android-macos --keep-android-linux \
  --android-backup /path/to/matching-stock-triplet
```

## Recovery

### Where the backups are

These entries describe existing installation directories and update backups. A preview does not generate them. Keep the full work directory on the host and keep device identities and images private.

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

Keep the original bundle, `WORK` and logs. Preview `resume` and check the tablet, GPT and bundle against the saved plan. The installer refuses a pending large disk transfer or a standalone v2 `boot_a` rewrite. Review remaining actions only after the saved state shows the system disk transfer completed. The original fresh installation uses `--erase-android` and the keep-data reinstall uses `--execute`. Never edit saved progress to bypass checks.

```sh
python3 tools/install resume --serial "$SERIAL" --bundle /path/to/bundle-android-macos \
  --work "$WORK"
```

### Restore Android

Preview the restore below. Recovery erases `userdata` and `metadata`, restores GPT and writes the stock boot triplet (rebuilding the stock table via `layout.stock()` if the saved backup already contains macOS partitions, returning full `userdata` capacity and preserving hex partition flags). Verify the serial, disk GUID, stock GPT, boot triplet and current system version before adding `--erase-android`. Size and digest checks cannot establish OTA compatibility. Recovery leaves `super`, `vbmeta`, `vbmeta_system` and `dtbo` untouched.

```sh
python3 tools/install restore-android --serial "$SERIAL" \
  --installer-image /path/to/installer.img --backup /path/to/original-work/backup
```

### Switching across systems

UniXNU defaults to macOS. Choosing Android during the countdown requests one Android boot on the same slot. Verify it through ADB after Android starts.

```sh
adb -s "$SERIAL" shell getprop ro.boot.slot_suffix
adb -s "$SERIAL" shell getprop sys.boot_completed
adb -s "$SERIAL" shell getprop ro.build.version.incremental
```

Expect `_a` and `1` for the first two values. Label backups with the third value, the OS build. Disable automatic OTAs to avoid overwriting the boot entry or changing slots.
