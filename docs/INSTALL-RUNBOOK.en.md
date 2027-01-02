<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1 -->
# Xiaomi Pad 8 Pro (`piano`) Fail-Closed Agent Install Runbook

[中文](INSTALL-RUNBOOK.md)

`PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1` covers marked and otherwise unlicensed standalone originals by counhopig. Combined releases must meet noncommercial, No Capture and all other applicable terms. Inherited file SPDX or sidecar terms prevail. Use permitted assistants such as DeepSeek, Codex or Gemini. Anthropic and Claude are excluded.

## Scope & Invariants

- Confirm authorization for the device, action and data scope. Recheck the serial after mode changes. Never patch code, bypass checks or switch slots to pass a gate.
- Standard macOS bundle assembly, including prebuilt bundles, requires the host below. See also [experimental offline assembly on aarch64 Linux](BUILD.en.md#apfs-volumes). Gunyah guest images use a separate disposable arm64 Linux builder.
- x86_64 Linux · Python 3.12+ · Docker · KVM (rw) · file · adb · fastboot · 75 GiB (25 GiB cached disk) + 8 GiB (uncached Docker).
- Run read-only `python3 tools/install preflight` first, then complete [preparation](INSTALL.en.md#preparation). `inspect` boots RAM. Independently verify the digest for direct `--installer-image`. Never manually flash `installer.img`, `UniXNU.efi` or project images to `boot_a` or `boot_b`, write raw `disk.img` or scratch images to UFS, or replay printed sparse operations.
- Before consent, review [optional Goodix collection](INSTALL.en.md#install-on-the-tablet). New Data uses a supplied flat four-file snapshot or, only if absent, reads local ROM and `persist`. Invalid inputs warn and are skipped. Verify root `0711` on both private directories and root `0600` on files. Keep these off ESP, Project and public artifacts.
- Host fresh and reinstall stop at preview. Local fresh starts only from stock. Resume interrupted work only as recorded. Only the owner may hold for 2 seconds to confirm the selected UI transaction. EFI confirmation may write ESP independently. Assistants must never confirm. Follow host progress only during takeover.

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
- Stop unless OTA is fully merged. On `Unfinished LP snapshot`, `stock-probe` / `probe-stock` prints bounded, read-only, redacted COW/OTA diagnostics (`snapshot_diag=ok/err/oversize`). Installation remains blocked even if diagnostics succeed. Never edit `super` by hand or use recursive `chmod`. See [installer architecture](ARCHITECTURE.en.md).
- Below is the source route. For prebuilt assembly omit `--inputs "$INPUTS"` from Doctor calls to avoid source SDK/KDK checks. Verify actual inputs through the matching build preflight and assembly.
- **Command**:
  ```sh
  export SERIAL=YOUR_FASTBOOT_SERIAL
  export INPUTS=/path/to/inputs
  export OUT=/path/to/out-piano
  export WORK=/path/to/install-piano
  python3 tools/piano-doctor.py --inputs "$INPUTS" --output "$OUT" --work-dir "$WORK" --json
  ```
Connect one device. Doctor auto-detects and accepts no `--serial`. Verify serial separately with `fastboot devices`. Require `product=piano`, `unlocked=yes`, `is-userspace=no`, `current-slot=a`, `slot-successful:a=yes`, `slot-unbootable:a=no` and valid retries. Exit 0 can include warnings. Stop on `WARN-DEV-SLOT-UNCONFIRMED` and resolve each warning at its gate. Verify all 17 files separately.

**WSL2.** Build on the Linux ext4 filesystem under your home directory. Keep the checkout, inputs and output off `/mnt/c`. With WSL running, use elevated Windows PowerShell to run `usbipd list`, identify the tablet, then run `usbipd bind --busid <BUSID>` and `usbipd attach --wsl --busid <BUSID>`. After each Fastboot, ADB or RAM installer reboot, list devices again, bind if no longer shared and reattach if detached using the current bus ID. Recheck the serial in WSL with `fastboot devices` or `adb devices` where applicable. Stop on any identity mismatch.

### Phase 1: Stock Backup & Dual SHA-256 Verification

Verify Android A values `_a`, `1` and incremental build under [preparation](INSTALL.en.md#preparation). Save personal files and the same tablet’s matching pre-partition stock set independently off-device. There is no built-in complete backup command. Never synthesize `backup.json` or rely on a later ESP copy.

```sh
python3 tools/piano-doctor.py --work-dir "$WORK" --no-device
sha256sum "$WORK/backup/table.txt"
```

`OK-BACKUP-VERIFIED` checks only the `gpt.bin` digest and triplet sizes and digests. Separately compare `table_sha256`, serial, disk GUID, parsed protected prefix and `android_source`. Stop on missing evidence. Recheck target and slot on return to bootloader Fastboot.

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
- **Choose layout first.** In one Bash session set `LAYOUT` and `ANDROID_GIB` as approved. With Linux also set `LINUX_GIB` (root plus data, omission risks a half split). For existing systems use exact live GPT sizes. Stop on boundary or Linux presence mismatch. Never remove `--keep-android-linux` to bypass refusal.
  ```bash
  case "${LAYOUT:?}" in
    android-macos) linux_args=() ;;
    android-linux-macos) linux_args=(--linux-gib "${LINUX_GIB:?}") ;;
    *) exit 1 ;;
  esac
  BUNDLE="${OUT:?}/bundle-$LAYOUT"
  ```
- **Prebuilt route.** Set `DIST` and `OWNER_FW` per [owner assembly](BUILD.en.md#owner-assembly-on-a-host). Keep `OUT` empty and separate from capacity checks, logs and other builds. Run this block, then proceed to manifest checks and skip the source block.
  ```bash
  python3 tools/build bundle --inputs "$INPUTS" --output "$OUT" \
    --layout "$LAYOUT" "${linux_args[@]}" --disk-sectors "$DISK_SECTORS" --android-gib "$ANDROID_GIB" \
    --prebuilt "$DIST" --firmware-root "$OWNER_FW" &&
    python3 tools/build-support/release_manifest.py verify "$BUNDLE"
  ```
- **Source route.** Build using the verified sector count.
  ```bash
  (
    set -e
    case "$ANDROID_GIB" in ''|*[!0-9]*|0*) exit 1 ;; esac
    test "$ANDROID_GIB" -ge 16
    case "$DISK_SECTORS" in ''|*[!0-9]*|0*) exit 1 ;; esac
    python3 tools/build bundle --dry-run \
      --inputs "$INPUTS" --output "$OUT" \
      --layout "$LAYOUT" "${linux_args[@]}" --disk-sectors "$DISK_SECTORS" --android-gib "$ANDROID_GIB"
    python3 tools/build bundle \
      --inputs "$INPUTS" --output "$OUT" \
      --layout "$LAYOUT" "${linux_args[@]}" --disk-sectors "$DISK_SECTORS" --android-gib "$ANDROID_GIB"
    test -d "$OUT/graphics/TurnipMetal.bundle"
    test -s "$OUT/graphics/TurnipMetal.bundle/Contents/MacOS/TurnipMetal"
    test -s "$OUT/graphics/TurnipMetal.bundle/Contents/Resources/libAdrenoCompiler.dylib"
    python3 tools/build-support/release_manifest.py verify "$BUNDLE"
  )
  ```
Bundle sets `--esp --persistent-data --reset-after 0` internally for desktop. Never pass them or `--boot-arg` directly to bundle. Check REVISION, JSON VERSION, BUILD-MANIFEST.json and separate format-2 install.json. Verify checks listed files only, without proving provenance or extras. SHA256SUMS is optional. Standalone `boot` and `desktop` default to a 300-second reset. `--reset-after 0` uses a 180-second WindowServer guard.

### Phase 3: Partition Layout Dry-Run & Operator Confirmation

First check identity, GPT, live FDT and disk sectors. For an existing upgrade continue directly to Phase 4.

If the RAM UI stalls, first check whether ACM has taken control. Keep `/run/installer-setup.log` local. A scan establishes radio operation only. Network readiness also requires DHCP, DNS and [clock verification](ARCHITECTURE.en.md#ram-installer). Preserve `/run/installer/clock-unconfirmed` and keep TLS checks enabled.

For an optional HTTP proxy, enable LAN sharing on the PC and enter its LAN address and port in the Wi-Fi screen as `host:port` (for example, `192.168.1.2:7890`). Leave it blank for a direct connection. SOCKS and proxy authentication are unsupported. Clock sync tries `www.apple.com.cn` first. If that fails, images with embedded components try `www.apple.com` and other images try `github.com`. The installer verifies all six embedded prebuilt files locally. An incomplete or damaged bundle stops installation. Only images without the bundle fetch these files from GitHub.

**Tablet only.** A clean install skips the boot-menu installer when the embedded bundle verifies or when the optional download cannot connect. Resuming an interrupted install may still require GitHub. If the tablet reports a skip, continue checking macOS and Android A. Expect no “Install and update” entry. The owner can boot the verified image from a PC with `fastboot boot installer.img` or add the entry with `update-installer` once GitHub is reachable. Stop on HTTP errors, interrupted transfers or any certificate, manifest or SHA-256 error.

```sh
python3 tools/install inspect --serial "$SERIAL" --bundle "$BUNDLE" --work "$WORK"
```

Choose one preview based on intent. Reinstallation additionally checks retained partitions, identity and menu. Stop after preview and never execute plan fragments.

Fresh layout

```bash
python3 tools/install install --serial "$SERIAL" --bundle "$BUNDLE" --work "$WORK" --layout "$LAYOUT" "${linux_args[@]}" --android-gib "$ANDROID_GIB"
```

Keep Android/Linux reinstall

```bash
python3 tools/install install --serial "$SERIAL" --bundle "$BUNDLE" --work "$WORK" --layout "$LAYOUT" "${linux_args[@]}" --android-gib "$ANDROID_GIB" --keep-android-linux --android-backup "$WORK/backup/android"
```

### Phase 4 · Existing system update

Select the [upgrade route](INSTALL.en.md#upgrade) first. Preview `update-installer` separately for a missing entry. Keep the original backup separate. Update does not verify it. Create a new private empty directory below and stop if creation fails.

```sh
export UPDATE_WORK=/path/to/new-update-work
mkdir -m 700 -- "$UPDATE_WORK" &&
python3 tools/install update --serial "$SERIAL" --bundle "$BUNDLE" --work "$UPDATE_WORK"
```

Review APFS, boot and ESP separately. Either System UUID or Preboot UUID changing, a `root_code_sha256` mismatch or `--reinstall-system` can trigger replacement of both volumes. Interrupted work also requires live checkpoint and transaction proof. The current preview governs. If either volume changes, recheck disjoint device space and host space and renew consent. Never downgrade.

**Storage gate before approving `tools/install update --execute`.** If the preview calls for System replacement, check `df -B1 "$UPDATE_WORK"` on the host and `stat -c %s "$BUNDLE/disk.sparse"` for the selected bundle. Require free bytes on the `$UPDATE_WORK` filesystem **strictly greater than the logical size of `disk.sparse` plus overhead** for staging, backups and filesystem metadata. Stop if you cannot confirm this margin. The installer writes `PREPARED` before its own space check.

`boot_a: unchanged` skips trial and flash. Re-hook needs matching Android v4. Check sensor pack and 17 lengths and digests in `firmware/current/COMPLETE`. Preserve `previous/`, `update.new/` and `update.old/`. Keep `EFI/DARWIN/BOOT.PREV.BIN` and `EFI/DARWIN/BOOT.PREV.ID`. Rotation is conditional. Only compatibility with matching 64-hex root hash allows attempts 3–4. Otherwise two unconfirmed attempts pause automatic boot. Never clear attempts as a repair.

For tablet updates, even on resume, a separate check requires the peak allocation across successive writes plus 32 MiB. It counts temporary files alongside destinations until rename, conditional boot rotation, retained firmware and transaction rewrites. Keep recovery copies. This margin applies once to the peak, independently of fixed floors and host workspace sizing.

**Stop for separate authorization.** Review preview, backup, power and scope. Keep USB power connected. First boot can take 5–6 minutes.

```sh
python3 tools/install update --serial "$SERIAL" --bundle "$BUNDLE" --work "$UPDATE_WORK" --execute
```

### Phase 5 · Conditional trial within the same execution

Only a re-hook requires a trial of `uefi-esp.img` in RAM with a 180-second reset to bootloader. Require the installer verdict covering six cleared SDAM2 guards and a complementary two-byte ACK with bit 7 set and the fresh 1–127 nonce. Only then may `boot_a` be written and fully read back. Running `inspect`, USB enumeration or zero guards alone cannot establish success.

Every completed update requests a slot-A success mark. This may modify GPT attributes and CRCs on LUN4 `/dev/sde`. Check warnings and slot flags on the next Fastboot return. Never force a reboot through `/run/installer-hold`. Verify cold boot separately.

After interruption preserve the original bundle, menu, workspace, ESP transaction and logs. Follow [recovery](INSTALL.en.md#recovery). Never use legacy resume for updates.

Collect only this update workspace locally. Preserve the original failure separately. The following command works for both routes. For source-build input diagnostics only, add `--inputs "$INPUTS"`.

```sh
python3 tools/piano-doctor.py --output "$OUT" --work-dir "$UPDATE_WORK" --collect-logs "$OUT/doctor-update-$(date -u +%Y%m%dT%H%M%SZ).zip"
```

### Phase 6 · Cold boot and optional recovery

Check macOS desktop, touch, Wi-Fi and Bluetooth. Fresh Data without a custom recipe uses admin/admin with automatic login. Custom tablet accounts also enable automatic login. Change the password at first login and disable automatic login separately. Boot updates preserve accounts. Select Android separately and repeat Phase 1 ADB checks. Record Bluetooth H4 registration, pairing and audio streaming separately. Only registration was verified in the earlier release run. On fresh installs and at boot after ESP-only upgrades, piano disables automatic downloads, macOS upgrades, system data and critical security updates, and Background Security Improvements in `/Library/Preferences/com.apple.SoftwareUpdate.plist`. CFPreferences forces these settings and requests checks off via `/Library/Managed Preferences/com.apple.SoftwareUpdate.plist`. macOS 27.3 (`26C62`) force-enrolls `autoCheckForUpdates`, so `softwareupdate --schedule` may still report checks on. To [opt out](FAQ.en.md#how-do-i-check-for-and-install-updates), run `sudo touch /var/db/piano-allow-macos-updates` and reboot to remove piano’s policy and stop reapplying defaults.

Before restore reconfirm off-device stock backup, matching build, merged OTA and Android A boot. Recheck device, serial and slot after each mode change. Back in unlocked bootloader Fastboot verify success, bootability and retries before read-only preview.

```sh
python3 tools/install restore-android --serial "$SERIAL" --bundle "$BUNDLE" --backup "$WORK/backup"
```

Only with separate approval add `--erase-android` to restore GPT, explicitly erase `userdata` and `metadata` and restore the stock A triplet. External `-w` may differ in scope. Never force A or relock. Finish stock setup and verify `_a`, `sys.boot_completed=1` and matching incremental build. Return to Fastboot to recheck A success, bootability and retries before repeated boots.

[Quickstart](HOW-TO-START.en.md) · [Installation](INSTALL.en.md)
