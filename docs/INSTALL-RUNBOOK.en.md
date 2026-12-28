<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1 -->
# Xiaomi Pad 8 Pro (`piano`) Fail-Closed Agent Install Runbook

[中文](INSTALL-RUNBOOK.md)

`PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1` covers marked and otherwise unlicensed standalone originals by counhopig. Combined releases must meet noncommercial, No Capture and all other applicable terms. Inherited file SPDX or sidecar terms prevail. Use permitted assistants such as DeepSeek, Codex or Gemini. Anthropic and Claude are excluded.

## Scope & Invariants

- Confirm authorization for the device, action and data scope. Recheck the serial after mode changes. Never patch code, bypass checks or switch slots to pass a gate.
- x86_64 Linux · Python 3.12+ · Docker · KVM (rw) · file · adb · fastboot · 75 GiB (25 GiB cached disk) + 8 GiB (uncached Docker).
- **Host scope.** `tools/install install` and `--keep-android-linux` reinstall are read-only previews. A large transfer previously disconnected on the host route. A separately authorized `tools/install update --execute` on an installed system can update ESP, replace System/Preboot while preserving Data and conditionally trial and re-hook boot. Android restore requires separate authorization.
- **Owner scope.** A released `installer.img` can write interactively after RAM boot. Clean installation erases Android user data. Reinstallation erases macOS data. For fresh installs and reinstalls, assistants stop at preview and must never perform or bypass tablet confirmation. The BOE `p81 35-02-0b` tablet on `OS4.0.6.0.XPYCN` ran the RAM display, THP, RTC, Wi-Fi scan and owner collection. A separate keyless Option A ESP update booted macOS. Destructive fresh install, reinstall, Android restore and Wi-Fi downloads of GitHub assets from a 1970 clock remain unverified on hardware. If the host takes control, follow host progress only.

**Installer regressions (v2.1.1, #27)**. Alongside `test_install.py` and `test_transport.py`, check directory modes with `tests/image/test_system_disk.py`, synthetic post-merge placeholders and rejection of allocated snapshots with `tests/installer/test_stock.py`, and Git-free resolution with `tests/installer/test_installer_image.py`. Separately verify the packaged image’s identity file and exported value. Live HyperOS 4.0.6.0 read-only RAM and ARM64 tmpfs checks passed. Host fresh installs stop at preview. Destructive fresh installation requires owner confirmation and remains unverified.

`/init` keeps `umask 077` for private `/run` and `/lib/firmware`. Each APFS `volume_job` uses `umask 022`. Overlays include explicit `root:root 0755` parent directories. Data extraction uses `tar --no-overwrite-dir` to preserve existing template directory modes and ownership. On failure keep logs and progress and avoid recursive `chmod`.

## Hard Stops (Non-Negotiable Invariants)

If any rule below is violated, the agent **MUST halt immediately** with zero speculative workarounds:

1. **Never modify repository source or patch scripts**: Do not edit `tools/`, `drivers/`, `kernel/`, or `boards/` during installation or triage.
2. Use keyless inputs only. Never open, copy, hash, collect or upload private MiPPS headers or outputs.
3. Stop on failure or inconsistency. Retain the original failed JSON and logs. Generate a separate local report and redact excerpts before sharing.
4. Use absolute paths outside the repository. Use the existing `WORK` with the stock backup before Phase 4 and a fresh, empty `UPDATE_WORK` for updates.
5. Authorized owners may verify backup and firmware generation digests locally. Keep diagnostic archives local. Share only minimal redacted lines without serials, identities, SSIDs, addresses, paths, accounts, firmware, backups or keyed products. The example below is for source-build diagnostics.

```sh
python3 tools/piano-doctor.py --inputs "$INPUTS" --output "$OUT" --work-dir "$WORK" --collect-logs "$OUT/doctor-$(date -u +%Y%m%dT%H%M%SZ).zip"
```

## Capacity & Parameter Quick Reference

Values come directly from `tools/installer/layout.py` and `boards/piano/board.toml` (4096-byte logical sectors, `--layout android-macos`):

| Storage SKU | Build Flag | Total Sectors | Recommended Android | `macos_esp` / `macos_nvram` | Approx. `macos` Size |
| --- | --- | --- | --- | --- | --- |
| 256 GB UFS | `--disk-gib 256` | `60817408` | `--android-gib 16` | `1 GiB` / `8 MiB` | `201.13 GiB` |
| 512 GB UFS | `--disk-gib 512` | `124552192` | `--android-gib 16` | `1 GiB` / `8 MiB` | `444.26 GiB` |

ADB buckets are estimates. Use Phase 2 inspection for uncertain or conflicting geometry. The reference unit is 16 GB / 512 GB BOE. Other memory configurations require live FDT checks and disk bundles must match actual geometry. Use 8 MiB alignment, ≥16 GiB Android, ≥68 GiB for optional Linux (fixed 60 GiB root included) and ≥64 GiB macOS.

## Deterministic State Machine (Phase 0 → Phase 6)

### Phase 0: Host, Inputs & Device Preflight

- Use a clean checkout matching the release tag and full manifest commit. Check `VERSION`, `git rev-parse HEAD` and Apple build 26C62. Keep keyless inputs, build output and work directories outside the checkout, with none nested inside another. At setup, only `OUT` starts empty. `WORK` must already contain the stock backup, including `$WORK/backup/backup.json`. Use a fresh, empty `UPDATE_WORK` for updates.
- Source builds need KDK 26.5.2 (25F84), `iPhoneOS26.5.sdk`, `MacOSX26.1.sdk` and owner firmware. The `--prebuilt` route needs zstd/libzstd, all 17 private files and the matching six-file directory or HTTPS URL. Both need Apple restore members and RAM installer dependencies. See [offline inputs](BUILD.en.md#inputs).
- Check the [firmware rules](BUILD.en.md#inputs). OS3 and OS4 have reference records. Later OTAs remain subject to partition, path, format and size limits. Check the Wi-Fi board file against `androidboot.hwc` independently of the UI region. Global and CSOT hardware remain unverified.
- A known HyperOS 4.0.6.0 firmware profile does not guarantee older installers can parse `super` LP metadata. Stop until Virtual A/B merge completion is confirmed. After merge, empty `cow` groups and zero-extent `*-cow` placeholders are allowed. Partition attributes are limited to `0x0`, `READONLY` (`0x1`), `UPDATED` (`0x4`) or both (`0x5`). Reject allocated COW or snapshot members including ordinary names in snapshot groups, slot mismatches and invalid flags including disabled and slot-suffixed flags. Never edit `super` by hand.
- `tools/installer-build` stamps the first 12 hex digits of the full commit into `/etc/installer-board`. `/init` exports `PROJECT_REVISION`. Runtime prefers the nonempty environment value, then `commit` in `release-identity.json` under `ROOT.parent` (12–40 hex digits, first 12 lowercased), then `git`. The packaged installer resolves the short revision offline without a Git checkout. Check project `VERSION`, short revision, full commit and Apple build `26C62` separately. Online installation still downloads release and Apple assets.
- Below is the source route. For prebuilt assembly omit `--inputs "$INPUTS"` from Doctor calls to avoid source SDK/KDK checks. Verify actual inputs through the matching build preflight and assembly.
- **Command**:
  ```sh
  export SERIAL=YOUR_FASTBOOT_SERIAL
  export INPUTS=/path/to/inputs
  export OUT=/path/to/out-piano
  export WORK=/path/to/install-piano
  python3 tools/piano-doctor.py --inputs "$INPUTS" --output "$OUT" --work-dir "$WORK" --json
  ```
Connect one device. Doctor auto-detects it and accepts no `--serial`. Verify the serial separately with `fastboot devices`. Require product=piano, unlocked=yes, is-userspace=no and current-slot=a. Review success, bootability and retry flags. Verify required GPU and Wi-Fi files. Exit 0 may include WARN-DEV-NONE, WARN-WSL-USB, WARN-BACKUP-MISSING or WARN-DEV-STORAGE. Resolve the corresponding condition at its gate. `feat/turnipmetal` is the check profile. Doctor checks video, GPU, Wi-Fi and selected optional files for presence. It cannot certify all 17 files or backup ownership.

**WSL2.** Build on the Linux ext4 filesystem under your home directory. Keep the checkout, inputs and output off `/mnt/c`. With WSL running, use elevated Windows PowerShell to run `usbipd list`, identify the tablet, then run `usbipd bind --busid <BUSID>` and `usbipd attach --wsl --busid <BUSID>`. After each Fastboot, ADB or RAM installer reboot, list devices again, bind if no longer shared and reattach if detached using the current bus ID. Recheck the serial in WSL with `fastboot devices` or `adb devices` where applicable. Stop on any identity mismatch.

### Phase 1: Stock Backup & Dual SHA-256 Verification

Boot Android A, verify the ADB serial and authorization and require `_a`, `1` and the stock build. Verify a pre-existing backup. Doctor, inspect and preview do not create a complete one.
- **Command**:
  ```sh
  adb -s "$SERIAL" shell getprop ro.boot.slot_suffix
  adb -s "$SERIAL" shell getprop sys.boot_completed
  adb -s "$SERIAL" shell getprop ro.build.version.incremental
  python3 tools/piano-doctor.py --work-dir "$WORK" --no-device
  ```
Keep the original `$WORK/backup` intact including `backup.json`, `table.txt`, `gpt.bin` and `android/{boot_a,init_boot_a,vendor_boot_a}.img`. Doctor takes its parent. Back up personal files separately. Digests do not establish serial, disk GUID, protected prefix, partition table identity or Android origin. Keep `EFI/piano-installer/backup/` separate. It cannot replace independent copies. Stop for verification of the original A triplet if a stock layout already has a hooked `boot_a`.

Require `OK-BACKUP-VERIFIED`. Return to unlocked bootloader Fastboot on A and recheck the serial.

### Phase 2: TurnipMetal Build / Pack Verification

- **Preconditions**: Phases 0–1 passed. If Fastboot identified the SKU, set `DISK_SECTORS` to the corresponding `detected.disk_sectors` from Phase 0.
- **Unknown capacity**. Fastboot identifies 256 GB and 512 GB only at the stock `userdata` lengths `0x36893fb000` and `0x73517fb000` bytes respectively. A 512 GB device with 192 GiB allocated to Android reports `0x3000000000`. If `WARN-DEV-STORAGE` appears, leave the SKU unset and inspect the disk in RAM with `--installer-image` before building. ADB checks whole-disk size. Confirm the serial and return to unlocked slot-A bootloader Fastboot for this read-only inspection.
  ```sh
  export INSPECT_OUT=/path/to/separate-inspection-output
  python3 tools/installer-build --inputs "$INPUTS" --output "$INSPECT_OUT" &&
    python3 tools/install inspect --serial "$SERIAL" \
      --installer-image "$INSPECT_OUT/installer.img" --work "$WORK"
  ```
  Wait for a successful return to Fastboot. Set `DISK_SECTORS` to the positive integer `N` in `Disk: N sectors` (4096 bytes per sector). Stop if the count is missing, conflicts with known geometry, or GPT or live FDT validation fails. Never infer total capacity from resized `userdata`.
- **Android allocation**. Set `ANDROID_GIB` in the same shell. Use the approved allocation for a fresh layout (minimum 16 GiB). For an existing dual boot, use the exact Android `userdata` size from the inspected GPT in GiB. Stop if unknown. Keep this value through validation and installation.
- **Prebuilt route.** Set `DIST` and `OWNER_FW` per [owner assembly](BUILD.en.md#owner-assembly-on-a-host). Keep `OUT` empty and separate from capacity checks, logs and other builds. Run this block, then proceed to manifest checks and skip the source block.
  ```sh
  python3 tools/build bundle --inputs "$INPUTS" --output "$OUT" \
    --layout android-macos --disk-sectors "$DISK_SECTORS" --android-gib "$ANDROID_GIB" \
    --prebuilt "$DIST" --firmware-root "$OWNER_FW" &&
    python3 tools/build-support/release_manifest.py verify "$OUT/bundle-android-macos"
  ```
- **Source route.** Build using the verified sector count.
  ```sh
  (
    set -e
    case "$ANDROID_GIB" in ''|*[!0-9]*|0*) exit 1 ;; esac
    test "$ANDROID_GIB" -ge 16
    case "$DISK_SECTORS" in ''|*[!0-9]*|0*) exit 1 ;; esac
    python3 tools/build bundle --dry-run \
      --inputs "$INPUTS" --output "$OUT" \
      --layout android-macos --disk-sectors "$DISK_SECTORS" --android-gib "$ANDROID_GIB"
    python3 tools/build bundle \
      --inputs "$INPUTS" --output "$OUT" \
      --layout android-macos --disk-sectors "$DISK_SECTORS" --android-gib "$ANDROID_GIB"
    test -d "$OUT/graphics/TurnipMetal.bundle"
    test -s "$OUT/graphics/TurnipMetal.bundle/Contents/MacOS/TurnipMetal"
    test -s "$OUT/graphics/TurnipMetal.bundle/Contents/Resources/libAdrenoCompiler.dylib"
    python3 tools/build-support/release_manifest.py verify "$OUT/bundle-android-macos"
  )
  ```
Bundle sets `--esp --persistent-data --reset-after 0` internally for desktop. Never pass them or `--boot-arg` directly to bundle. Check REVISION, JSON VERSION, BUILD-MANIFEST.json and separate format-2 install.json. Verify checks listed files only, without proving provenance or extras. SHA256SUMS is optional.

### Phase 3: Partition Layout Dry-Run & Operator Confirmation

First check identity, GPT, live FDT and disk sectors. For an existing upgrade continue directly to Phase 4.

If the RAM UI stalls, first check whether ACM has taken control. Keep `/run/installer-setup.log` local. A scan establishes radio operation only. Network readiness also requires DHCP, DNS and [clock verification](ARCHITECTURE.en.md#ram-installer). Preserve `/run/installer/clock-unconfirmed` and keep TLS checks enabled.

```sh
python3 tools/install inspect --serial "$SERIAL" --bundle "$OUT/bundle-android-macos" --work "$WORK"
```

Choose one preview based on intent. Reinstallation additionally checks retained partitions, identity and menu. Stop after preview and never execute plan fragments.

Fresh layout

```sh
python3 tools/install install --serial "$SERIAL" --bundle "$OUT/bundle-android-macos" --work "$WORK" --layout android-macos --android-gib "$ANDROID_GIB"
```

Keep Android/Linux reinstall

```sh
python3 tools/install install --serial "$SERIAL" --bundle "$OUT/bundle-android-macos" --work "$WORK" --layout android-macos --android-gib "$ANDROID_GIB" --keep-android-linux --android-backup "$WORK/backup/android"
```

### Phase 4 · Existing system update

Preview in a fresh empty directory. Keep the original backup separate. Update does not verify the original backup.json. Only the same macOS build with matching scan and live APFS checkpoint, compatible hook and owner data qualifies for local update by the owner. Missing scans, cross-build Data preservation, boot changes and trials require the host. After refreshing the installer reboot and re-enter “Install and update” to confirm separately from OS update.

```sh
export UPDATE_WORK=/path/to/new-update-work
python3 tools/install update --serial "$SERIAL" --bundle "$OUT/bundle-android-macos" --work "$UPDATE_WORK"
```

Review System/Preboot, boot and ESP independently. Cross-build replacement requires verified disjoint space beside the installed volumes. A System UUID or `root_code_sha256` mismatch or `--reinstall-system` requests System/Preboot replacement via RAM Linux blkstream. Metadata and bitmap checks before commit and superblock and block-0 checks after commit do not verify every data page. Preserve Data, VM and LUN0 layout. Never downgrade.

**Storage gate before approving `tools/install update --execute`.** If the preview calls for System replacement, check `df -B1 "$UPDATE_WORK"` on the host and `stat -c %s "$OUT/bundle-android-macos/disk.sparse"` for the selected bundle (adjust the layout path). Require free bytes on the `$UPDATE_WORK` filesystem **strictly greater than the logical size of `disk.sparse` plus overhead** for staging, backups and filesystem metadata. Stop if you cannot confirm this margin. The installer writes `PREPARED` before its own space check.

Matching boot components (`boot_a: unchanged`) skip trial and flash even after System replacement. Stage 0 or UEFI changes may report `re-hook required` and need matching Android v4 input. Existing layouts without Android require matching boot components. Review firmware generation separately. When needed the host publishes it before replacing `BOOT.BIN`. Even with no payload change, execution checks `EFI/UniXNU/piano-sensors.pack` for independent repair. Capture failure preserves the old copy. Check the 17 lengths and SHA-256 digests in `EFI/DARWIN/firmware/current/COMPLETE` and preserve a valid `previous/`. Real power loss during a FAT rename remains untested.

**Stop for separate authorization.** Review preview, backup, power and scope. Keep USB power connected. First boot can take 5–6 minutes.

```sh
python3 tools/install update --serial "$SERIAL" --bundle "$OUT/bundle-android-macos" --work "$UPDATE_WORK" --execute
```

### Phase 5 · Conditional trial within the same execution

Only a re-hook requires a trial of `uefi-esp.img` in RAM with a 180-second reset to bootloader. Require the installer verdict covering six cleared SDAM2 guards and a complementary two-byte ACK with bit 7 set and the fresh 1–127 nonce. Only then may `boot_a` be written and fully read back. Running `inspect`, USB enumeration or zero guards alone cannot establish success.

Every completed update requests a slot-A success mark. This may modify GPT attributes and CRCs on LUN4 `/dev/sde`. Check warnings and slot flags on the next Fastboot return. Never force a reboot through `/run/installer-hold`. Verify cold boot separately.

After an interrupted update keep the same bundle, original menu, `$UPDATE_WORK/update-backup/<timestamp>/`, logs and `EFI/DARWIN/UPDATE.TXN`. Preview update again with the same bundle and follow transaction proofs. Never use legacy resume or edit state. New ESP components may remain after System replacement. Timeout can leave a trial menu. A boot_a mismatch triggers a verified restoration attempt. A torn image may require intact `--android-backup`. Neither rollback nor return to Fastboot is guaranteed. Tablet install progress, staged updates and pending installer in `EFI/DARWIN/setup/` are separate. Retain previous generations and backups. Resume only the offered matching mode, layout and region.

Collect only this update workspace locally. Preserve the original failure separately. The following command works for both routes. For source-build input diagnostics only, add `--inputs "$INPUTS"`.

```sh
python3 tools/piano-doctor.py --output "$OUT" --work-dir "$UPDATE_WORK" --collect-logs "$OUT/doctor-update-$(date -u +%Y%m%dT%H%M%SZ).zip"
```

### Phase 6 · Cold boot and optional recovery

Check macOS desktop, touch, Wi-Fi and Bluetooth. Fresh Data without a custom recipe uses admin/admin with automatic login. Custom tablet accounts also enable automatic login. Change the password at first login and disable automatic login separately. Boot updates preserve accounts. Select Android separately and repeat Phase 1 ADB checks. Record Bluetooth H4 registration, pairing and audio streaming separately. Only registration was verified in this release run.

After checking Android A, return separately to unlocked bootloader Fastboot and recheck the serial. This read-only preview erases nothing. Direct `--installer-image` bypasses bundle digest checks and needs independent verification.

```sh
python3 tools/install restore-android --serial "$SERIAL" --bundle "$OUT/bundle-android-macos" --backup "$WORK/backup"
```

Only after checking the stock build and full backup and receiving separate authorization does adding `--erase-android` erase userdata and metadata and restore stock GPT and the A-slot triplet. Never rewrite slot B, super, vbmeta, dtbo or calibration data or relock the bootloader. Tablet restore instead verifies the auxiliary images, writes only the original `boot_a` of the triplet, restores GPT and erases metadata and userdata. Assistants must leave tablet confirmation to the owner.

[Quickstart](HOW-TO-START.en.md) · [Installation](INSTALL.en.md)
