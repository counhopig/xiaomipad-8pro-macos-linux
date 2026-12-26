<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Xiaomi Pad 8 Pro (`piano`) 3-Minute Beginner Quickstart

[中文](QUICKSTART.md)

This guide covers only the **`main` stable release path (Native Metal V2, `--persistent-data --esp --reset-after 0`)** so you can verify prerequisites, understand the safety flow, know what to expect on real hardware, and restore stock Android cleanly. For full details, see [BUILD](BUILD.en.md), [INSTALL](INSTALL.en.md), and the [Agent Install Runbook](INSTALL-RUNBOOK.en.md).

## Safe Installation Flow

```mermaid
flowchart LR
  S1["1. Unlock BL"] --> S2["2. Dual Stock Backups"]
  S2 --> S3["3. Partition Plan"]
  S3 --> S4["4. Build & Verify"]
  S4 --> S5["5. RAM Trial Boot"]
  S5 --> S6["6. Dual Boot Ready"]
  S5 -. "Check failed: boot_a untouched" .-> R1["Safe Fallback to Fastboot"]
```

> **Important (`v1.3.3`)**: Fresh `tools/install install` and reinstall commands are **preview-only** (Xiaomi ABL disconnected during large sparse transfers). Upgrades on existing installations use `tools/install update --execute` (built-in `blkstream` upgrade preserving the Data volume).

## Prerequisites & Storage Table

- **Host**: `x86_64` Linux (or Windows 11 + WSL2), 8+ CPU cores / 16+ GiB RAM recommended, an external `--output` directory with **>= 75 GiB free** (>= 25 GiB when reusing an existing system disk), Docker, `/dev/kvm`, `fastboot`, and `adb`.
- **Tablet**: Xiaomi Pad 8 Pro (`piano`) with an unlocked bootloader, active slot **A**, and a working Android A boot.
- **One-command preflight**: `python3 tools/piano-doctor.py --inputs /path/to/inputs --output /path/to/out-piano --work-dir /path/to/install-piano`.

| Storage SKU | Build Flag | Total Sectors (4096 B) | Recommended Android | `macos_esp` / `macos_nvram` | Approx. `macos` Size |
| --- | --- | --- | --- | --- | --- |
| 256 GB UFS | `--disk-gib 256` | `60817408` | `--android-gib 16` | `1 GiB` / `8 MiB` | `201.13 GiB` |
| 512 GB UFS | `--disk-gib 512` | `124552192` | `--android-gib 16` | `1 GiB` / `8 MiB` | `444.26 GiB` |

## Windows 11 + WSL2 Checklist

1. **Docker & filesystem**: Enable Docker inside WSL2 and add your user to the `docker` group. Keep `--output` on the WSL2 ext4 filesystem (not `/mnt/c` or `/tmp`) with at least 75 GiB free.
2. **USB passthrough (`usbipd`)**: In an elevated Windows PowerShell run `usbipd list`, `usbipd bind --busid <BUSID>`, and `usbipd attach --wsl --busid <BUSID>`.
3. **Re-attach after reboot**: Whenever Fastboot or the RAM maintenance environment re-enumerates USB, run `usbipd attach --wsl --busid <BUSID>` again if WSL2 stops seeing the tablet.

## What to Expect on Real Hardware

- **Slow first boot**: The very first boot into the macOS desktop can take **5–6 minutes**. Do not force power off while it initializes.
- **Stylus status**: The **stylus is currently unsupported**. Touch, the official keyboard cover (up to 3-finger gestures), Wi-Fi, Bluetooth, quad speakers, and 120 Hz display work on the tested BOE unit.
- **Occasional cold-boot watchdog reset**: A single cold-boot watchdog reset on battery is normal protection; the tablet automatically retries the boot.
- **Default account**: Freshly built system disks ship with admin user/password `admin` (auto-login). Change the password immediately in System Settings → Users & Groups.

## 1-Minute Stock Android Recovery

To return to the factory partition layout (**erases `userdata` and `metadata`** — verify that your stock backup matches the installed Android OTA version first):

```sh
# 1. Read-only preview to confirm serial, GPT, and stock boot triplet paths
python3 tools/install restore-android --serial YOUR_FASTBOOT_SERIAL \
  --installer-image /path/to/out-piano/ram-installer/installer.img \
  --backup /path/to/original-work/backup

# 2. Add --erase-android only after confirming everything matches
python3 tools/install restore-android --serial YOUR_FASTBOOT_SERIAL \
  --installer-image /path/to/out-piano/ram-installer/installer.img \
  --backup /path/to/original-work/backup --erase-android
```

## Further Reading

- [Fail-Closed Agent Install Runbook](INSTALL-RUNBOOK.en.md)
- [How to Start (Full Guide)](HOW-TO-START.en.md)
- [Build Guide](BUILD.en.md)
- [Installation, Upgrades, and Recovery](INSTALL.en.md)
