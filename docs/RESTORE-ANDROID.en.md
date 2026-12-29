<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Return Xiaomi Pad 8 Pro (piano) to HyperOS

[中文](RESTORE-ANDROID.md)

**Both routes erase data.** Save personal files from every OS, the original GPT and boot images off the tablet. A GPT backup cannot recover files. Keep the bootloader unlocked. These instructions have not been tested on hardware.

## Try the installer first

With a verified stock backup from this tablet matching the installed HyperOS build, successful active slot A and completed Virtual A/B merge, use [tablet restore or the read-only host preview](INSTALL.en.md#restore-android). Review the partition changes and boot images before separately authorizing any erase. Stop on a slot change, pending OTA, backup mismatch or unknown layout. Never force A or edit a backup to pass validation.

## Manual recovery for a known custom layout

Only the owner should proceed, for example if the installer backup directory is unavailable but independent stock records and images are intact. Resolve any installer refusal first. Verify the exact piano region and build, stock `init_boot_a` and `vendor_boot_a`, and the original images for each slot before changing anything. If any evidence is missing, seek Xiaomi service.

### Identify and back up LUN0

Use a trusted RAM Linux or recovery shell on the **tablet** as root, with affected filesystems unmounted and swap off. Never run these commands on the host. Confirm the internal UFS LUN0 by disk GUID, capacity, 4096-byte logical sectors and protected prefix against the original records and [board manifest](../boards/piano/board.toml). It must be `/dev/sda`. Never edit the boot LUN GPT (`/dev/sde`).

```sh
lsblk -o NAME,SIZE,LOG-SEC,PARTLABEL,MOUNTPOINTS
sgdisk -p /dev/sda
sgdisk -v /dev/sda
sgdisk --backup=/tmp/piano-before.bin /dev/sda
sgdisk -i <live-userdata-number> /dev/sda
```

Use a fresh backup filename. Copy the binary and listings off-device and verify the copies. Stop on any warning or mismatch. Inspect each tail entry with `-i`. **Never copy partition numbers from another table.** Confirm the original `userdata` number, first LBA, exact name, full type GUID (Partition GUID code), separate unique GUID and hexadecimal attributes. Use the live last usable LBA as the end.

### Rebuild only the tail

Never delete or edit factory entries other than recreating `userdata`. Leave `super`, `persist`, `modemst*`, `fsg`, `abl`, `vbmeta*` and `dtbo*` alone. Only remove verified project partitions physically after `userdata` in the [supported layout](../tools/installer/layout.py). These may be `linux_rootfs`, `linux_data`, `macos_esp`, `macos_nvram` and `macos`. Stop on any unknown entry.

This is a template. Replace every placeholder from the verified records. Repeat the custom deletion once per confirmed entry, highest LBA first. Keep the entire operation in one invocation.

```text
sgdisk --pretend --set-alignment=1 \
  --delete=<custom-number> \
  --delete=<U> --new=<U>:<original-start>:<last-usable> \
  --change-name=<U>:userdata --typecode=<U>:<type-guid> \
  --partition-guid=<U>:<unique-guid> '--attributes=<U>:=:0x<flags>' \
  --print --verify /dev/sda
```

Use the same live `userdata` number for every U. Check the [sgdisk preview](https://manpages.debian.org/bookworm/gdisk/sgdisk.8.en.html) against the intended stock layout. Only after a clean preview and explicit erase decision, repeat once without `--pretend`. Run `sgdisk -v /dev/sda`, `sgdisk -p /dev/sda` and the same `-i` again. Require no errors, an unchanged protected prefix and exact full-size `userdata`. On failure stop, retain the backup and seek help before rebooting or formatting.

### Restore stock boot and wipe

Return to unlocked bootloader Fastboot. On the host check the serial, product, slot and bootloader mode first.

```sh
fastboot devices
fastboot -s "$SERIAL" getvar product
fastboot -s "$SERIAL" getvar current-slot
fastboot -s "$SERIAL" getvar is-userspace
```

Require the intended `piano`, slot `a` and `is-userspace: no`. This project replaces only `boot_a`. Verify `boot_b` is still stock for its own build and leave it untouched. If B also needs restoration, stop for vendor recovery. Never duplicate A onto B. Set `BOOT_A` to the verified stock HyperOS boot image for A. Run each command separately and stop at the first error.

```sh
fastboot -s "$SERIAL" flash boot_a "$BOOT_A"
fastboot -s "$SERIAL" -w
fastboot -s "$SERIAL" reboot
```

The wipe destroys Android user data. Complete HyperOS setup and check storage capacity. Keep the independent backups.
