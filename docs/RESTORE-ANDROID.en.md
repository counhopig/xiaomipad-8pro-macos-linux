<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Return Xiaomi Pad 8 Pro (piano) to HyperOS

[中文](RESTORE-ANDROID.md)

**Both routes erase data.** Save personal files from every OS, the original GPT and boot images off the tablet. A GPT backup cannot recover files. Keep the bootloader unlocked. These instructions have not been tested on hardware.

## Try the installer first

Complete [preparation](INSTALL.en.md#preparation) first. Require this tablet’s verified off-device stock backup, an exact incremental build match, fully merged OTA and healthy A. Stop on uncertainty. Never force A or relock. Prefer tablet restore or host read-only preview and separately authorize erasure after reviewing GPT and images. Reconfirm target, serial and slot at every mode change. Both routes require the final boot checks below.

## Manual recovery for a known custom layout

Only the owner should proceed, for example if the installer backup directory is unavailable but independent stock records and images are intact. Resolve any installer refusal first. Verify the exact piano region and build, stock `init_boot_a` and `vendor_boot_a`, and the original images for each slot before changing anything. If any evidence is missing, seek Xiaomi service. Before changing GPT, stop unless a complete recovery and wipe procedure has been validated for this device.

### Identify and back up LUN0

Use a trusted RAM Linux or recovery shell on the **tablet** as root, with affected filesystems unmounted and swap off. Never run these commands on the host. Confirm the internal UFS LUN0 by disk GUID, capacity, 4096-byte logical sectors and protected prefix against the original records and [board manifest](../boards/piano/board.toml). It must be `/dev/sda`. Never edit the boot LUN GPT (`/dev/sde`). Substitute the live partition number for `USERDATA_NUMBER` before uncommenting and use an unused backup path.

```sh
lsblk -o NAME,SIZE,LOG-SEC,PARTLABEL,MOUNTPOINTS
sgdisk -p /dev/sda
sgdisk -v /dev/sda
sgdisk --backup=/tmp/piano-before.bin /dev/sda
# sgdisk -i USERDATA_NUMBER /dev/sda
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

Return to unlocked bootloader Fastboot. Reidentify the tablet with `fastboot devices` and set `SERIAL` to its actual serial. Repeat all preparation queries. Require `piano`, unlocked, `is-userspace=no`, active bootable successful A and valid retries. Stop on any failure.

Only with an owner-approved, device-validated procedure and separate erase consent restore the matching stock `boot_a` and wipe data using that procedure. Verify stock `init_boot_a` and `vendor_boot_a` and leave B on its own stock build. Never copy A to B. Otherwise seek Xiaomi service. External Fastboot `-w` may differ in scope from the project’s explicit `userdata` and `metadata` erases.

Flashing clears success. Complete stock setup, verify the ADB target and require `ro.boot.slot_suffix=_a`, `sys.boot_completed=1` and `ro.build.version.incremental` matching the backup. Check capacity, then return to bootloader Fastboot to recheck target, A bootability, `slot-successful:a=yes` and retries before repeated boots.
