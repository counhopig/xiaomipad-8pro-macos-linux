<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Xiaomi Pad 8 Pro (`piano`) Fail-Closed Agent Install Runbook

[中文](INSTALL-RUNBOOK.md)

This runbook governs AI agents (DeepSeek, Codex, Claude Code, etc.) guiding a beginner through the **`main` stable release path (Native Metal V2, `--persistent-data --esp --reset-after 0`)**. All commands and thresholds match live repository code (`v1.3.3`).

## Scope & Invariants

- **Single allowed path**: `main` stable branch with Native Metal V2 enabled by default (`sm8750-metal-v2=1 piano-metal-v2-ws=1`) and `tools/build bundle` locked to `--esp --persistent-data --reset-after 0`.
- **Host baseline**: `x86_64` Linux (or Windows 11 + WSL2 + `usbipd`), Python 3.12+, Docker, `/dev/kvm`, and an `--output` directory outside the repository with `>= 75 GiB` free (`>= 25 GiB` when reusing an existing `desktop/volumes/disk.img`).
- **Installer scope on `v1.3.3`**: `tools/install install` and `--keep-android-linux` reinstall are **read-only previews** (Xiaomi ABL disconnected during large sparse flashes); `tools/install update --execute` performs ESP updates and in-place `blkstream` upgrades (preserving `Data`, guarded by `UPDATE.TXN`); `tools/install restore-android --erase-android` restores stock Android.

## Hard Stops (Non-Negotiable Invariants)

If any rule below is violated, the agent **MUST halt immediately** with zero speculative workarounds:

1. **Never modify repository source or patch scripts**: Do not edit `tools/`, `drivers/`, `kernel/`, or `boards/` during installation or triage.
2. **Never bypass verification gates**: Never skip backup verification, SHA-256 checks, GPT validation, live FDT memory-map checks, or RAM UEFI trial-boot health checks (all six PMIC SDAM2 guard bytes cleared).
3. **Never flash persistent `boot_a` prematurely**: Persistent `boot_a` writes are permitted only after RAM trial-boot health verification passes **and** stock backups (`backup/gpt.bin` and `backup/android/{boot_a,init_boot_a,vendor_boot_a}.img`) match `backup.json` SHA-256 digests.
4. **Never mismatch hardware parameters**: Never pass `--disk-gib 512` on a 256 GB tablet; never omit `--reset-after 0` on daily builds (`tools/build bundle` enforces it); never read, print, or collect `mipps_keys_local.h` or any secret/key file.
5. **Halt and bundle redacted logs on failure**: On any non-zero exit or invariant mismatch, run `python3 tools/piano-doctor.py --collect-logs piano-doctor-logs.zip --work-dir "$WORK"`, report the failure verbatim, and stop.

## Capacity & Parameter Quick Reference

Values come directly from `tools/installer/layout.py` and `boards/piano/board.toml` (4096-byte logical sectors, `--layout android-macos`):

| Storage SKU | Build Flag | Total Sectors | Recommended Android | `macos_esp` / `macos_nvram` | Approx. `macos` Size |
| --- | --- | --- | --- | --- | --- |
| 256 GB UFS | `--disk-gib 256` | `60817408` | `--android-gib 16` | `1 GiB` / `8 MiB` | `201.13 GiB` |
| 512 GB UFS | `--disk-gib 512` | `124552192` | `--android-gib 16` | `1 GiB` / `8 MiB` | `444.26 GiB` |

> If a device reports a different sector count, override `--disk-gib` with `--disk-sectors <N>`. `tools/install` validates against the live GPT.

## Deterministic State Machine (Phase 0 → Phase 6)

### Phase 0: Host, Inputs & Device Preflight

- **Preconditions**: Clean `main` checkout; external `--inputs`, `--output`, and `--work` outside the repository.
- **Command**:
  ```sh
  export SERIAL=YOUR_FASTBOOT_SERIAL
  export INPUTS=/path/to/inputs
  export OUT=/path/to/out-piano
  export WORK=/path/to/install-piano
  python3 tools/piano-doctor.py --inputs "$INPUTS" --output "$OUT" --work-dir "$WORK" --json
  ```
- **Operator Action**: Connect the tablet in bootloader Fastboot (or booted Android with USB debugging). On WSL2, attach the USB device from an elevated Windows PowerShell using `usbipd`.
- **Postconditions**: Exit code `0`; in **Fastboot mode** (required for Phases 3–5), `detected.product == "piano"`, `detected.unlocked == true`, `detected.slot == "a"`, and record `detected.disk_gib` (`256` or `512`); in **ADB mode** (used in Phase 1 to confirm Android A booted), `detected.product == "piano"` and `detected.slot == "a"` while `detected.unlocked == null` (unlock state is queried only in bootloader Fastboot).
- **On Failure**: Stop on non-zero exit; run `python3 tools/piano-doctor.py --collect-logs piano-doctor-logs.zip --work-dir "$WORK"` and report all `[ERR-...]` codes and `action` lines.

### Phase 1: Stock Backup & Dual SHA-256 Verification

- **Preconditions**: Phase 0 passed; Android slot A has booted cleanly (`ro.boot.slot_suffix=_a`, `sys.boot_completed=1`), and `ro.build.version.incremental` is recorded.
- **Command**:
  ```sh
  adb -s "$SERIAL" shell getprop ro.boot.slot_suffix
  adb -s "$SERIAL" shell getprop sys.boot_completed
  adb -s "$SERIAL" shell getprop ro.build.version.incremental
  python3 tools/piano-doctor.py --work-dir "$WORK" --no-device
  ```
- **Operator Action**: Confirm `$WORK/backup/` holds matching stock `gpt.bin`, `table.txt`, `backup.json`, and `backup/android/{boot_a,init_boot_a,vendor_boot_a}.img` for the current Android build (back up personal files separately). Fresh-install previews do not create full backups.
- **Postconditions**: `piano-doctor.py` prints `[OK-BACKUP-VERIFIED]` confirming `gpt.bin` and all three stock boot images match `backup.json` SHA-256 digests; for upgrades, keep the original backup directory untouched.
- **On Failure**: Stop immediately if any backup file is missing or fails SHA-256; collect redacted logs and wait for intact stock backups.

### Phase 2: Stable Build / Pack Verification

- **Preconditions**: Phases 0–1 passed; `DISK_GIB` matches the detected SKU (`256` or `512`).
- **Command**:
  ```sh
  export DISK_GIB=512   # Must be 256 on a 256 GB tablet
  python3 tools/build bundle --dry-run \
    --inputs "$INPUTS" --output "$OUT" \
    --layout android-macos --disk-gib "$DISK_GIB" --android-gib 16
  python3 tools/build bundle \
    --inputs "$INPUTS" --output "$OUT" \
    --layout android-macos --disk-gib "$DISK_GIB" --android-gib 16
  ```
- **Operator Action**: None (build never connects to the tablet). `tools/build bundle` locks `--esp --persistent-data --reset-after 0` and Native Metal V2 defaults.
- **Postconditions**: `$OUT/bundle-android-macos/` contains `install.json`, `VERSION`, `BOOT.BIN`, `esp.fat`, `disk.sparse`, `disk-header.sparse`, `stage0.bin`, and `uefi-esp.img`.
- **On Failure**: Fix only the missing host package, disk space, or Apple/firmware input reported by preflight; collect logs and stop rather than editing build scripts.

### Phase 3: Partition Layout Dry-Run & Operator Confirmation

- **Preconditions**: Phase 2 bundle ready; tablet in bootloader Fastboot (`is-userspace: no`, `current-slot: a`).
- **Command**:
  ```sh
  python3 tools/install inspect --serial "$SERIAL" \
    --bundle "$OUT/bundle-android-macos" --work "$WORK"
  python3 tools/install install --serial "$SERIAL" \
    --bundle "$OUT/bundle-android-macos" --work "$WORK" \
    --layout android-macos --android-gib 16
  ```
- **Operator Action**: Review the printed GPT layout with the user (protected partitions 1–33 unchanged; `userdata` start/size; `macos_esp`, `macos_nvram`, and `macos` sizes) and confirm the target serial and data impact.
- **Postconditions**: Tablet returns cleanly to Fastboot with zero storage writes. **Stop here for fresh installs and `--keep-android-linux` reinstalls** — never replay individual `erase`/`flash` commands from preview output.
- **On Failure**: Halt on any GPT, FDT, or capacity mismatch; export diagnostic logs and re-check `--disk-gib` / `--disk-sectors`.

### Phase 4: System Upgrade Write & RAM Trial Boot

- **Preconditions**: **Existing macOS installations only (`tools/install update`)**; Phases 0–3 passed, `$UPDATE_WORK` is a **fresh empty directory** (kept separate from the original backup directory in Phase 1), and the bundle is not a downgrade to an older macOS build.
- **Command**:
  ```sh
  export UPDATE_WORK=/path/to/update-piano
  # 1) Read-only upgrade preview showing System/Preboot/boot_a actions
  python3 tools/install update --serial "$SERIAL" \
    --bundle "$OUT/bundle-android-macos" --work "$UPDATE_WORK"
  # 2) Execute only after explicit user confirmation (runs blkstream + RAM UEFI trial automatically)
  python3 tools/install update --serial "$SERIAL" \
    --bundle "$OUT/bundle-android-macos" --work "$UPDATE_WORK" --execute
  ```
- **Operator Action**: Keep USB power connected throughout. On WSL2, re-attach USB via `usbipd attach` if the tablet re-enumerates across maintenance reboots. **First boot into macOS can take 5–6 minutes — do not force power off.**
- **Postconditions**: When System/Preboot is replaced, `blkstream` drops page caches and verifies SHA-256 readback before recording `SYSTEM_COMMITTED`; when Stage 0 or UEFI changes, the RAM UEFI trial boot runs automatically.
- **On Failure**: Stop immediately; preserve `$UPDATE_WORK`, `update-backup/`, and `UPDATE.TXN` on the ESP, collect logs, and run `tools/install inspect`. Never hand-edit `UPDATE.TXN` or `install-state.json`.

### Phase 5: Health Verification & Persistent `boot_a` Install

- **Preconditions**: Phase 4 RAM UEFI trial cleared all six PMIC SDAM2 guard bytes and `backup/backup.json` digests matched.
- **Command**: Gated automatically inside `tools/install update --execute` (no bypass flag exists). To re-check state after interruption:
  ```sh
  python3 tools/install inspect --serial "$SERIAL" \
    --bundle "$OUT/bundle-android-macos" --work "$WORK"
  ```
- **Operator Action**: Confirm the installer reports full SHA-256 readback verification of `boot_a` and slot-A confirmation (or confirms `boot_a` was unchanged and only ESP files were updated).
- **Postconditions**: `UPDATE.TXN` is cleared and the tablet reboots from internal UFS into macOS; retain `$UPDATE_WORK/update-backup/` and original stock backups.
- **On Failure**: If `boot_a` readback mismatches, the installer attempts automatic rollback and halts in Fastboot on incomplete recovery; follow the reported backup path and never overwrite backups.

### Phase 6: Dual-Boot Verification & Stock Recovery Reference

- **Preconditions**: Phase 5 complete and cold-booted.
- **Command**:
  ```sh
  # Verify Android slot A after selecting Android once in UniXNU
  adb -s "$SERIAL" shell getprop ro.boot.slot_suffix
  adb -s "$SERIAL" shell getprop sys.boot_completed
  # Preview stock Android restore (erases userdata and metadata when --erase-android is added)
  python3 tools/install restore-android --serial "$SERIAL" \
    --installer-image "$OUT/ram-installer/installer.img" \
    --backup /path/to/original-work/backup
  ```
- **Operator Action**: Verify macOS cold-boots to the desktop with working touch, Wi-Fi, and Bluetooth (change the default `admin` password after first login); then boot Android once from the UniXNU menu and confirm `ro.boot.slot_suffix=_a` and `sys.boot_completed=1`.
- **Postconditions**: Both macOS and Android A cold-boot independently; verified backups remain stored offline.
- **On Failure**: Keep all logs and backups, consult [Installation and Recovery](INSTALL.en.md), and add `--erase-android` to `restore-android` only after confirming the stock backup matches the current OTA version.

## Related Documentation

- [Beginner Quickstart](QUICKSTART.en.md)
- [Build Guide](BUILD.en.md)
- [Installation, Upgrades, and Recovery](INSTALL.en.md)
- [Install Checklist](AGENT-INSTALL.md)
