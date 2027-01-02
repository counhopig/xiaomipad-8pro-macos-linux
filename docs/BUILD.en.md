<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Building on Linux

[中文](BUILD.md)

Installation, upgrades and recovery are in [installation](INSTALL.en.md). SDK `settings_sha256` checks only `SDKSettings.json`, not the entire SDK; acquisition sources are the Apple Developer Downloads pages in the lockfile.

## Choose a route

| Goal | Inputs and result |
|---|---|
| Install on the tablet | Verify the published matching `installer.img` and `installer-manifest.json` and boot temporarily. The arm64 RAM environment assembles online and writes after the owner’s hold. Fresh install erases Android user data and reinstall erases macOS data. Back up independently first. The BOE tablet ran the RAM UI, touch and Wi-Fi scan. The full download and wipe remain untested on hardware. |
| Assemble on a host | `tools/build bundle --prebuilt` verifies public components before linking Apple components locally and adding owner firmware. The resulting bundle is private. |
| Build from source | `tools/build bundle` defaults to source, also selected by `--from-source`. The ordinary cache and toolchain notes below apply here. |
| Prepare public candidates | Maintainers run `tools/build prebuilt` and `tools/installer-build` separately. Review only the eight items below for release. Never repack a private output directory. |

## Option A public components

Public assets omit Apple material, proprietary firmware, calibration and private keys. `DIST` must contain exactly six files. The other two sit alongside them on the release page. Adding either to the directory fails verification.

| Location | File | Contents |
|---|---|---|
| `DIST` | `piano-prebuilt-boot.tar.zst` | Stage 0, board UEFI, UniXNU and boot parts |
| `DIST` | `piano-prebuilt-host-tools.tar.zst` | Guest APFS tools and module |
| `DIST` | `piano-prebuilt-kernel.tar.zst` | Self-built XNU and driver objects before linking Apple members |
| `DIST` | `piano-prebuilt-userland.tar.zst` | Graphics, utilities, wireless and rotation services |
| `DIST` | `prebuilt-manifest.json` | Schema, project, board, profile, version, full commit, component, archive and member metadata |
| `DIST` | `PREBUILT-SHA256SUMS` | Four archives and the prebuilt manifest, five records sorted by filename with two spaces after each digest and LF endings |
| Separate | `installer.img` | 96 MiB Android v2 RAM image padded and sealed with an AVB SHA-256 footer, algorithm NONE |
| Separate | `installer-manifest.json` | Format 1, sizes and SHA-256 for the image and its extracted `Image`, `initramfs.img`, `piano.dtb` and `cmdline` |

### Owner assembly on a host

Check out the exact commit in the release manifest. Standard assembly requires x86_64 Linux, Python 3.12+, working Docker, read/write KVM, QEMU, static busybox, mtools, zstd/libzstd and the other preflight tools. This route skips SDK/KDK checks, handles Apple restore members locally and builds its RAM installer separately. Set `DIST` to a trusted six-file directory or `https://github.com/counhopig/xiaomipad-8pro-macos-linux/releases/download/v<VERSION>` (replace `<VERSION>` with the version number). For another HTTPS mirror append a trusted digest of the sums file as `#sha256=<64 lowercase hex digits>`. Downloads use a temporary directory. Plain HTTP is rejected. Supply a directory or URL only.

Keep `PRIVATE_INPUTS`, empty `HOST_OUT` and any local distribution separate outside the repository. Set `OWNER_FW` to the complete 17-file root. Inspect capacity in a separate directory. This dual-boot example uses inspected sectors and approved Android GiB. For updates match the installed layout exactly. Do not combine with `--development` or `--from-source`.

```sh
export PYTHONDONTWRITEBYTECODE=1
tools/build bundle --inputs "$PRIVATE_INPUTS" --output "$HOST_OUT" \
  --layout android-macos --disk-sectors "$DISK_SECTORS" --android-gib "$ANDROID_GIB" \
  --prebuilt "$DIST" --firmware-root "$OWNER_FW" &&
python3 tools/build-support/release_manifest.py verify "$HOST_OUT/bundle-android-macos"
```

The private bundle has its own `BUILD-MANIFEST.json` and optional `SHA256SUMS`. Keep Apple members, linked kernel collections, trust caches, `BOOT.BIN`, APFS volumes, full bundles, private ESPs, keyed products and caches, identities, accounts, sensor packs, backups and logs private.

**Keyless hardware test**. A clean `tools/build prebuilt` produced a six-file `DIST` without vendor firmware or private keys. The host added the 17 owner files from `OS4.0.6.0.XPYCN` as above and verified 28 files in the private manifest. The BOE `p81 35-02-0b` tablet booted macOS 27.3 (`26C62`) on the first attempt. This test updated the ESP on an existing installation and preserved both systems’ user data.

### Maintainer build and verification

Use clean tracked source and dedicated pinned build dependencies and installer inputs free of owner files. Keep repository, inputs, outputs and local `DIST` disjoint and start with fresh empty outputs and dist. Exclude local key headers, firmware, shared product and driver caches, and ambient overrides including `PIANO_BUILD_CACHE`. The builder exports a fixed Git tree, independently recompiles and compares keyless power objects and checks component identity and directory contents.

```sh
export PYTHONDONTWRITEBYTECODE=1
tools/build prebuilt --inputs "$PUBLIC_INPUTS" --output "$PUBLIC_OUT" --dist "$DIST" &&
python3 tools/installer-build --inputs "$INSTALLER_INPUTS" --output "$INSTALLER_OUT" \
  --prebuilt-sums "$DIST/PREBUILT-SHA256SUMS"
```

The `tools/build installer` wrapper also forwards `--prebuilt-sums`. Only direct invocation accepts positive `--session-seconds` (default 900 for the host recovery deadline). Check the pinned kernel and DTB, v2 layout, AVB padding, initrd digest, XZ and nested archive inventory. Content checks cannot establish authorship or distribution rights. Review applicable notices, licenses and corresponding source obligations for each item.

The release build verifies all six files in `DIST` and embeds them read-only under `/opt/installer/prebuilt/`. The tablet rechecks them against `/opt/installer/prebuilt.sha256` and the release identity before use. A normal `bundle` builds its installer without that argument. In its absence the tablet resolves the exact release and checks the API digest of the sums file. Both paths verify manifest and archive identity. Invalid embedded sets stop installation. After host acquisition, a [verified embedded fresh install](INSTALL.en.md#install-on-the-tablet) skips GitHub and the ESP installer even online. Apple restore assets and decryption material still require network access. Resume and updates may need GitHub. Fetching the menu installer requires GitHub metadata, a canonical three-part version tag, matching URLs and independent API digests for the image and installer manifest. Plan for network access.

Regenerate all eight assets at the final commit if merging changes it. Check tag, version, full revision, unique names, URLs, digests and the four boot parts. Repeat fresh private assembly and the published tablet flow. The installer automatically discovers stable releases only. Coordinate asset availability with both changelogs because PianoStatus reads them directly from main.

For QA start a fresh process with `-OpenTabAtLaunch overview`, substituting `power` or `hardware` for the other tabs. Check both languages in light and dark appearances. `-OpenTab` is an alias. Without a tab, `-OpenExpandedAtLaunch YES` selects Hardware. `-OpenMenuAtLaunch YES` opens the panel and `-OpenCustomizeAtLaunch YES` opens customization. `-OpenAboutAtLaunch YES` takes precedence over all of them.

## Host requirements for source builds

Run `tools/build` from the clone on x86_64 Linux. The host needs Python 3.12+, Git, GNU patch, GNU tar, cpio, dpkg-deb, make, a C compiler and gcc-13, a static busybox, x86_64 QEMU with read and write access to `/dev/kvm`, mtools, the libelf runtime, and a Docker daemon this user can reach (a single unprivileged native `ld64-957.1` container; Darling, SYS_ADMIN/SYS_PTRACE, and Apple CLTools are no longer needed). On Ubuntu 24.04: `sudo apt install git patch tar cpio dpkg make gcc gcc-13 busybox-static qemu-system-x86 mtools libelf1t64 python3-cryptography liblzfse1 docker.io zstd libzstd1 fastboot`. `tools/build bundle` checks selected host tools, disk space, Apple inputs and SDK settings. With a built kernel present it skips the iOS SDK and KDK checks. Verify firmware and device tools separately. See the [Metal host checks](METAL.en.md#host-checks) for extra graphics test dependencies. Keep the input and output directories outside the repository. The kernel, drivers, graphics libraries, userland and board firmware compile in a local x86_64 container built from a fixed Ubuntu snapshot (if the lockfile configures a `registry`, set `PIANO_PULL_IMAGE=1` to pull the prebuilt image; the current lockfile has no `registry`, so it builds locally). Allow about 8 GiB of working space for a boot image with cached sources. The system disk requires additional space for the Apple inputs and its image. Install the Python cryptography package for IPSW downloads and liblzfse when decrypting AEA members. Build products (kernel, drivers, kernel collection, system disk, empty seed, project image, trust caches and similar) are cached by content hash under `products/` in the input directory, shared across output directories, keeping the two most recent entries per kind; use a fresh output directory after changing a source or pin, and unchanged parts are restored from the cache.
Also install file, adb and fastboot. Eight CPUs are recommended. Keep `PIANO_BUILD_JOBS` within host capacity. Allow 75 GiB fresh or 25 GiB with a disk image, plus 8 GiB for uncached Docker.
For a read-only input set, point `PIANO_BUILD_CACHE` at a separate writable directory. The build stores `products/` and `compile-cache/` there and keeps downloaded archives in the output directory. The default remains to cache under the input directory.

## Apple Silicon build host

Use a remote x86_64 Linux builder with read/write KVM from Apple Silicon. Supported macOS hosts can preview or update compatible existing installations.

## Target memory map

UEFI SEC (`BuildDynamicMemoryMap`) and `DarwinLoader` parse ABL's live flattened device tree (FDT) on every boot to derive the UEFI memory map and `/chosen` memory properties dynamically, combined with the fixed board carve-outs declared in `boards/piano/piano.dts` and `boards/piano/board.toml` (display, CVP mailbox/console, ADSP, Video, etc.). Builds no longer require extracting `piano-memory.json` or passing `--memory-map`, and can adapt to 8/12/16 GB memory configurations. Disk bundles still require matching storage geometry. Prior tests used 16 GB / 512 GB BOE. The installer still validates the live device tree against the same rules in `inspect`, `install`, and `update` before writing anything and refuses unsupported FDTs.

To inspect a tablet's FDT layout offline, you can run the extractor manually:

```sh
ssh user@tablet 'sudo -n cat /sys/firmware/fdt' | \
  python3 tools/piano-memory.py --fdt /dev/stdin --output /tmp/piano-memory.json
```

## Complete desktop build

To produce an install bundle, run [`tools/build bundle`](#standalone-installer-and-bundle) instead; it includes this step. After placing the inputs below, run one command from this clone. Use a fresh output directory and a local filesystem that supports sparse files. The build stages sources, compilers, firmware, graphics libraries, APFS volumes and the boot image locally. Allow about 75 GiB of free working space in addition to input archives and Docker images.

```sh
tools/build desktop --inputs /path/to/inputs --output /path/to/build --persistent-data --reset-after 0
```

The results are `boot-persistent.img`, the system disk `desktop/volumes/disk.img` (installed as a store on the `macos` partition), its empty seed `desktop/volumes/scratch-disk.img` and the project image `desktop/volumes/scratch-project.img`. The boot image carries the empty seed (it gives only the system disk's size; the contents are all in the store), the project image (the project's own components, shown read-only over the project's own directories at boot) and their matching `graphics.trustcache`. The driver accepts only the Apple APFS type and the partition named `macos`; the empty seed goes only with a system disk store of its own size and never creates or resets a store. The desktop has only this persistent configuration.

The default profile logs in automatically to the default account (see the [FAQ](FAQ.en.md#what-are-the-default-account-and-password)) and skips Setup Assistant, so the tablet starts straight into the desktop. To supply account options or additional files, pass `--recipe /path/to/private.toml`. The output contains account data and locally assembled Apple and vendor components. Keep it private. The build creates files on the host and performs no device operations.

Only a personal `tools/build desktop` for `piano` accepts `--fingerprint-helpers`. It adds optional userspace utilities such as `piano-fp-cli`. Public mode, `bundle` and other targets reject it. The option controls neither the `PianoFingerprint` kext nor MiPPS key selection. Staging does not enable authentication. The [16-file manual installer](FAQ.en.md#why-is-touch-id-missing-from-system-settings-on-piano) cannot use the four-file private Data snapshot.

## Load the desktop from the ESP

Boot and desktop reset after 300 seconds by default. `--reset-after 0` disables that timer but keeps a [180-second startup guard](ARCHITECTURE.en.md#boot-guard-and-fallback). If WindowServer fails to execute in time, the device resets to `normal`. Once it executes, the system can run continuously. Bundle passes `--esp --persistent-data --reset-after 0` internally to desktop. Never pass those flags or `--boot-arg` directly to bundle.

The example below is for the 512 GB dual-boot layout with 16 GiB allocated to Android. Match the installed layout and allocation before updating.

```sh
tools/build desktop --inputs /path/to/inputs --output /path/to/build --esp --persistent-data --reset-after 0 --layout android-macos --disk-gib 512 --android-gib 16
```

This produces `boot-esp-persistent.img` and a separate `BOOT.BIN`. The boot image contains the shim, board UEFI and ABL device tree. `BOOT.BIN` contains the KC, Apple device tree, the system disk's empty seed, project image and trust cache. `tools/build boot` also accepts `--esp` with an existing empty seed, project image and trust cache.

Each build writes the matched `boot-esp-persistent.img` and `BOOT.BIN` pair under the output directory; use a fresh output directory to keep the previous generation intact.

The ESP firmware uses its own `firmware-esp/` build tree and `piano-esp.fd` output. An existing output directory can supply the kernel, matching collection, graphics and system disk. The UFS reader sources are in `firmware/ufs-loader/`. UEFI identifies the read-only window by its ESP type GUID and `macos_esp` GPT name and opens `EFI/DARWIN/BOOT.BIN` on FAT32. UEFI no longer includes `SecParti.cfg` and `--secpart` is retired. The RAW exclusion exists only to prevent packaging.

To build a local FAT32 partition image, install mtools and set the ESP start and length from the target device's existing GPT, both in 4096-byte blocks. The tool reads back the bundle from the completed image and verifies its SHA-256.

```sh
tools/esp-image /path/to/build/BOOT.BIN /path/to/build/esp.fat \
  --first-lba "$esp_first_lba" --blocks "$esp_blocks"
```

## Inputs

The default board is `piano`. Follow [How to Start](HOW-TO-START.en.md) to stage device firmware in `piano-firmware/` under `--inputs`. Both `bundle --prebuilt` and `bundle --firmware-root` require all 17 files for ESP staging. The standalone `wifi --firmware-root` target reads only the six WCN7860 firmware files from the specified directory. The default firmware root is `$INPUTS/piano-firmware`. Read-only collection uses `vendor_a` and `odm_a` on `super` for four GPU files, two touch files, keyboard, audio and Iris. `modem_a` supplies six WCN7860 files and `bluetooth_a` supplies `Bluetooth/gngbtfw20.mbn` and `Bluetooth/gngbtnv20.b2e`.

The [firmware manifest](../pins/stock-piano.toml) identifies known lengths and SHA-256 digests for `OS3.0.303.0.WPYCNXM` and `OS4.0.6.0.XPYCN`. Owner files from later HyperOS OTAs must meet the partition, path, format and size rules. SQE needs at least 32 KiB and AQE at least 8 KiB. Both require 4-byte alignment and a nonzero version word. ZAP and VPU35 need an inline ELF/MDT hash segment clear of headers and load segments. PAS authentication still applies. Bluetooth NVM is limited to 16,384 bytes. Structural validation cannot predict whether a new ROM will boot.

Stop until Virtual A/B merge completion is confirmed. Never edit `super` by hand. Check the [LP metadata rules](../pins/README.en.md) before proceeding.

After an Android OTA, check the active slot and the installed HyperOS build before attempting [Android recovery](INSTALL.en.md#restore-android). Restore stops on active B or changed protected A/B metadata. Even on A, verify that the backup matches the running build. Never force a slot switch or edit the backup to pass validation.

The collector uses `androidboot.hwc` to select the board file under `modem_a:image/peach/`. CN requires `bd_p81.elf` and an explicit non-CN region requires `bd_p81gl.elf`. Only a missing or unknown region permits trying the latter if the former is absent. Both map to `WCN7860/bdwlan.elf`. Global coverage is limited to synthetic host tests. `EFI/DARWIN/firmware/current/COMPLETE` records the observed lengths and SHA-256 digests. Packaging, desktop assembly and ESP updates recheck the same generation. Bind `persist`, SoC, ROM sensors and panel calibration separately.

The build compiles the driver groups selected in [kc-modules.txt](../boards/piano/kc-modules.txt) and links the modules in that order. The collection includes `Sm8750Camera`, `Sm8750Torch`, and `Sm8750Video` (Iris VPU 3.5); `tools/build` appends `sm8750-video=6 sm8750-video-vt=1 sm8750-torch=2 sm8750-camera=5` by default on `piano` (each driver still declines to probe when its boot-arg is absent). `Sm8750Dp` defaults to hotplug on `piano`. Power-up requires an attached client. The driver implements link training and scanout, but physical monitor compatibility still needs testing. For a desktop build, supply the local `piano-firmware/Sm8750Video/vpu35_4v.mbn` under the inputs directory. `pins/vendor-firmware.lock.toml` identifies both known versions by size and digest. Other owner versions still need the checks above.

`tools/build virt` compiles `Sm8750Gunyah`. `tools/build utilities` builds `/usr/local/bin/piano-virt`. The desktop collection retains `IOUserEthernet` for vmnet. After installing a matching build, `piano-virt --probe` reads the startup HYP_IDENTIFY and RM VMID from IORegistry without opening a VM or disk. A missing service is a failed probe. Check the loader handoff and driver log before attempting a guest. For the separate `gh-linux` and `gh-nat` launchers, see [Gunyah guests](GUNYAH.en.md).

Put the local files in the directory passed to `--inputs`. The build downloads the remaining fixed dependencies as needed. Versions, URLs, names and SHA-256 values are in `pins/kernel-build.lock.toml`, `pins/apple.lock.toml` and `pins/firmware.lock.toml`.

| Path under the input directory | Source and use |
|---|---|
| `iPhoneOS26.5.sdk/` | The iPhoneOS SDK in Xcode 26.5, under `Contents/Developer/Platforms/iPhoneOS.platform/Developer/SDKs/`. Needed for XNU. On Linux, extract it from the `.xip` with `tools/apple-sdk` ([below](#apple-sdks-on-linux)). |
| `MacOSX26.1.sdk/` | The macOS SDK in Xcode 26.1, under `Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/`. Needed for kernel extensions and the desktop programs. On Linux, extract it with `tools/apple-sdk`; when copying from a Mac, copy the SDK contents and preserve internal symbolic links. |
| `Kernel_Debug_Kit_26.5.2_build_25F84.dmg` | Matching KDK from Apple Developer Downloads (sign-in required). Put the `.dmg` here unchanged: the build reads it on Linux itself and checks its SHA-256. |
| `apple/<build>/<filename>` | Optional IPSW members extracted from the exact build in the Apple lock. The collection and display ABI use `26C62/kernelcache.release.mac17j` directly. For volumes, supply the three OS images (plain names from the lock) and the static, System and App trust caches from `26C62` if Apple's URLs expire. |
| `piano-ubuntu-v1.6.7-boot.zip` | The build downloads and checks the archive, extracts `boot/boot-ram-maintenance.img` and verifies the image, kernel and DTB. Offline, supply the ZIP or the extracted `piano-ubuntu-v1.6.7-maintenance-boot.img`. See [kernel build pins](../pins/kernel-build.lock.toml). |

Stage pinned files offline. Where supported use verified extracted members instead of the full IPSW. Include complete `git/uefi` subtrees, `git/UniXNU`, `git/ext4` even for Android ESP, pinned `git/mesa`, `llvm-21.1.8.src.tar.xz`, `cmake-21.1.8.src.tar.xz` and `third-party-21.1.8.src.tar.xz`. Preflight checks selected Apple inputs and SDK settings and skips iOS SDK and KDK with a built kernel. Check firmware and device tools separately.

For an offline RAM installer also stage `linux-sm8750-e8702034.tar.gz`, the full arm64 kernel package matching `7.4.0-rc2-piano113`, runtime and build packages, kernel build tools and THP sources in `pins/installer.lock.toml`, LVGL, cJSON, Noto font, licenses and development packages in `pins/installer-ui.lock.toml` and both APFS source trees with the pinned patches below. Verify the module package and each extracted member.

Use the [installer module checklist](../pins/README.en.md) to recount paths and verify dependencies and symbol imports on the final `installer.img`.

`tools/installer-build` sets `CLOCK_FLOOR` in `/etc/installer-board` to the later of the commit timestamp and 2026-01-01 UTC, using the latter when Git time is unavailable. The image uses `clk_ignore_unused pd_ignore_unused regulator_ignore_unused` to retain clocks, power domains and supplies through display handover. See [RAM installer startup and clock checks](ARCHITECTURE.en.md#ram-installer).

### Apple SDKs on Linux

Download Xcode 26.5 and Xcode 26.1 as `.xip` from Apple Developer Downloads (the links are in `pins/kernel-build.lock.toml`, sign-in required) and pass both to one command:

```sh
tools/apple-sdk --inputs /path/to/inputs Xcode_26.5_Apple_silicon.xip Xcode_26.1_Apple_silicon.xip
```

A `.xip` is a xar archive whose `Content` member is a pbzx stream of a cpio archive; the tool decompresses the stream in parallel and reads the odc cpio archive directly (resolving cross-directory hardlinks) to keep only the `iPhoneOS*.sdk` and `MacOSX*.sdk` directories, then installs an SDK only when the SHA-256 of its `SDKSettings.json` matches the lock. Other SDK versions are reported and discarded, SDKs already in place are skipped, and only the SDK directories are kept. The Xcode archives are not needed afterwards. A Command Line Tools `.pkg`, the same xar, pbzx and cpio layering, is read the same way; its macOS SDK is accepted only if it matches the lock too.

### Reuse encrypted Apple images

Place each pinned `.dmg.aea` under `inputs/apple/<build>/`. If you already have its Apple FCS PEM, place it at `inputs/apple/<build>/keys/<full .aea filename>.fcs.pem`. The builder verifies the ciphertext and key digests and decrypts in the output directory; when a local key is absent, it retrieves the key from Apple. Alternatively, place decrypted images under their locked plaintext names in the same build directory. [Apple members and digests](../pins/apple.lock.toml)

## Kernel, firmware and boot image

```sh
tools/build boot --inputs /path/to/inputs --output /path/to/build
```

This builds the patched arm64e XNU, links ArmCpu and ArmDTPlatform, compiles the native drivers, links the mac17j kernel collection via the in-tree `tools/build-support/kc/` scripts, and compiles the board UEFI with DarwinBoot. The output is a temporary-boot Android v2 image at `boot.img`. With no Data seed, it is a diagnostic kernel boot. For individual components use the same command with the target `kernel`, `collection` or `firmware`. Their outputs are `builder/out/k27/kernel.macho`, `kernelcollection.bin` and `piano.fd`.

To package an existing configured desktop, add `--persistent-data --data-seed /path/to/scratch-disk.img --project-image /path/to/scratch-project.img --trust-cache /path/to/graphics.trustcache --root-image /path/to/disk.img`. The empty seed, project image and trust cache must match the prepared system disk. The `desktop` target builds these matching inputs automatically.
Keep `disk.json` beside disk.img with the matching root UUID and artifacts.
The desktop build finishes bundle metadata, signing and all file overlays before assembling the system disk. It then scans Mach-O files in the disk's System, Preboot and Data volumes and in the project image read-only and generates the trust cache using XNU's CodeDirectory selection order. The packager reads its actual output payload, checks that its empty seed is the scanned one, and checks each hash against the embedded trust cache. Missing entries list their paths and fail the build before replacing an existing artifact. `inventory.json` records the inventory; `non-user-executable.json` separately records GPU shaders and boot kernels without a userspace CodeDirectory, plus unselected unsigned x86 FAT slices whose signed ARM64 counterparts are checked. An unsigned ARM64 userspace program always fails. Direct invocations of `tools/boot-build-kc.py` with an empty seed also require `--root-image /path/to/disk.img --root-volume-uuid "$ROOT_UUID" --trust-inventory /path/to/inventory.json`. Set `ROOT_UUID` to the `uuid` of the System entry (`role == 1`) in `main.volumes` in the adjacent `disk.json`. Use the inventory from the final scan. If programs on an installed system disk are replaced, regenerate the trust cache from those replacement bytes.

`/init` keeps `umask 077` for private `/run` and `/lib/firmware`. Each APFS `volume_job` uses `umask 022`. Overlays include explicit `root:root 0755` parent directories. Data extraction uses `tar --no-overwrite-dir` to preserve existing template directory modes and ownership. On failure keep logs and progress and avoid recursive `chmod`.

## APFS volumes

A Linux build host needs x86_64 QEMU with access to `/dev/kvm`, busybox-static, GNU tar, cpio, make, gcc-13, dpkg-deb, and the libelf runtime used by the kernel tools. The `desktop` and `volumes` targets fetch the guest kernel image, common headers and amd64 generic headers from a fixed Ubuntu snapshot, extract the three packages (about 31.5 MiB) into the output directory, and build the APFS module there. The host keeps its own kernel. For offline builds, place the three files named under `guest.debs` in `pins/image-tools.lock.toml` directly in `--inputs`. A disposable Linux guest reads and writes the local APFS images.

For synthetic image tests, explicitly select `Arm64Tools` (single disk) or `Arm64VolumeTools` (multiple volumes, up to three disks with at most one writable) in `image/apfs_vm.py` to run an ARM64 Linux guest under QEMU TCG. Keep the trusted offline kit read-only throughout. Construction verifies it against the [ARM64 pins](../pins/arm64-apfs.lock.toml). Standard host builds still use x86_64 KVM. Tablet Local and installer entry points are unchanged.

The experimental [ARM64 assembler](../tools/build-support/arm64_bundle.py) builds a private `android-macos` bundle in `/work/bundle`. In an isolated process with trusted read-only inputs, `assemble` uses a verified system disk and `assemble_from_apple` creates one from seven pinned Apple members. Both require matching release artifacts and firmware.

On `aarch64` Linux, a non-root user can try offline assembly of prebuilt bundles with Python 3.12+ and Bubblewrap (`bwrap`) for isolation. First prepare the 14-file offline kit (`0700` dir, `0500`/`0400` files) on Ubuntu 26.04 arm64 (GCC 15, binutils, `/usr/bin/bwrap`, `dpkg-deb`, `build-essential`, `libelf-dev`, `zstd`, `tar`, `patch`, and `git` for online fetch) with `tools/prepare-arm64-kit --output "$INPUTS/kit"` (fetches 11 pinned Ubuntu packages and 2 pinned Git commits by default, or accepts `--offline DIR` with pre-supplied `.debs` and source tarballs). Supply host QEMU runtime libraries separately. Native execution still awaits validation.

```sh
tools/build bundle --board piano --prebuilt "$DIST" --arm64-release "$RELEASE" \
  --inputs "$INPUTS" --output "$OUT" --layout android-macos \
  --disk-sectors "$SECTORS" --android-gib "$ANDROID_GIB" \
  --sums-sha256 "$SUMS_SHA256" --manifest-sha256 "$MANIFEST_SHA256"
```

Use a local directory for `DIST`, a clean release Git checkout for `RELEASE` and a new or empty directory for `OUT`. Supply two positive integers for the exact target GPT sector count (4096 bytes per sector) and Android userdata size in GiB. Obtain the SHA-256 digests of `PREBUILT-SHA256SUMS` and `installer-manifest.json`, respectively, from an independent trusted source (64 lowercase hex digits each). Provide `kit/`, `apple/26C62/`, `installer.img`, `installer-manifest.json` and `piano-firmware/` under `INPUTS`, or specify the firmware directory separately with `--firmware-root`.

Standard host assembly and scanning require x86_64 Linux. See [Apple Silicon build host](#apple-silicon-build-host). The tablet uses native APFS tools inside its arm64 RAM environment. The 1 GiB iSC has three volumes (xART, Hardware, iSCPreboot) and four slots. At `1988ee6a` the pinned `apfsprogs-volume-limit.patch` lets `apfsck` accept four slots while retaining the size-based minimum and upper bound of 100. Rebuild stale tools from current pins if they report `bad maximum volume number`.

```sh
tools/build volumes --inputs /path/to/inputs --output /path/to/build
```

This writes `volumes/disk.img` (the system disk: an iSC container holding xART, Hardware and iSCPreboot, and a main container grown from Apple's OS container holding System, Data, Preboot and VM, with System and Data in one volume group), `volumes/disk.json` (where the two containers are and their volumes), `volumes/scratch-disk.img` (the empty seed of the same size), `volumes/scratch-project.img` (packed project image, built when the recipe has `volume = "Project"` files) and `volumes/apple.trustcache` (Apple modules). Only the volume group field of Apple's System volume is written; the OS and App cryptexes go to Preboot's `Cryptexes/`, where the System volume's `/System/Cryptexes` links point. `--cryptex-in-system` lays the OS cryptex over the System volume instead (it changes that volume and is off by default). `--layout` sizes the disk; `--disk-size-mib` sets it directly. Pass a private `--recipe /path/to/desktop.toml` to supply account settings and local file overlays. Files go into a volume only through `volume_job` in `image/apfs_vm.py`; `image/system_disk.py` lays out, grows and groups the containers by editing the image file. The APFS tools can use the pinned Git commits or the corresponding `apfsprogs-1bd1c1c2.tar.gz` and `linux-apfs-rw-03187127.tar.gz` archives in the input directory.

## Graphics userspace sources

```sh
tools/build graphics --inputs /path/to/inputs --output /path/to/build
```

`graphics` builds [TurnipMetal](METAL.en.md), its out-of-process `MTLCompiler` plug-in, the probe and the firmware loader. The signed bundle is written to `graphics/TurnipMetal.bundle`. A full `desktop` build installs it under `/System/Library/Extensions` and includes the executable and plug-in in the trust inventory. This is TurnipMetal 1.1.0, GPU ABI 2 (7 selects submit). Compile [standalone tests](../userland/bench/README.en.md) separately in the container. Platform, camera and other kexts enforce `-Wframe-larger-than=2048` with `-Werror`. The limit applies to individual frames and cannot prove total stack safety.

A private source desktop requires video, Adreno830 and WCN7860 files. Doctor’s `feat/turnipmetal` is a profile name. `tools/piano-doctor.py` checks presence of these and selected optional files. It cannot certify a complete private generation.

An ordinary source build automatically prefers a source-local override, then optional `$INPUTS/mipps_keys_local.h` (0600 outside the checkout, mounted read-only for the power compile only). Reproduce keyless with both absent. Never inspect, copy, hash or collect private headers. Keep keyed objects, caches and kernel collections private (0600) and the payload owner-readable only (0400). Disabling authentication at boot cannot sanitize a build.

The isolated public path sets `PIANO_PUBLIC_PREBUILT=1`, `PIANO_MIPPS_KEYS_MODE=none` and `PIANO_DISABLE_LOCAL_MIPPS_KEYS=1` internally. Public builds retain 5 V, eligible 9/12 V PD, QC, 9 V PPS, limits and bypass. Desktop defaults to `piano-power-policy=1` with the pump off. After explicit `piano-power-cp=1` and admission, standard PPS 2:1 has a 5000 mA source budget ceiling. Only Xiaomi’s 5 A → 6 A MiPPS extension needs local keys, a compatible adapter and successful authentication (up to 6000 mA). `piano-power-mipps=0` disables authentication.

The first build fetches the Git object in [mesa.lock.toml](../pins/mesa.lock.toml) and the three LLVM 21.1.8 source archives in [metal-compiler.lock.toml](../pins/metal-compiler.lock.toml). It applies [the Mesa series](../userland/metal/mesa/series) to a work copy. Keep `metal-backend/store` for the host tests and set `PIANO_BUILD_CACHE` to a writable directory outside shared inputs. The compiler and driver share the same Mesa pin and shader ABI. An earlier Mesa checkout alone cannot supply the new revision.

## Kernel source

See the [kernel guide](../kernel/README.en.md) for patch order, sync and export.

After appending implementation-only XNU patches, run `tools/build kernel-update --inputs /path/to/inputs --output /path/to/build` on a clean generated tree to fast-forward and rebuild changed objects. Run `boot` or `desktop` again to relink the collection. Use fresh output for changes to toolchain pins, kernel headers, graphics sources or the account/volume recipe.

## Wi-Fi on an existing Data volume (development debugging)

A fresh `desktop` build includes Sm8750Wifi, Sm8750WifiEthernet, the WCN7860 firmware, the firmware loader, the supplicant, the desktop controls, the CoreWLAN join helper and launchd jobs; regular updates replace `BOOT.BIN` (the read-only project image) via `tools/install update`, see [Upgrade](INSTALL.en.md#upgrade). The standalone `wifi` target below is only for incremental developer debugging against an existing persistent Data volume, supplying its current trust cache:

```sh
tools/build wifi --persistent-data --inputs /path/to/inputs --output /path/to/build \
  --trust-cache /path/to/current.trustcache
```

The development Data archive has 16 items (4 Mach-Os, 1 script, 6 firmware files and 5 plists). Normal desktop maps read-only `/Library/Firmware/WCN7860` and LaunchDaemons via Project. Avoid overwriting or duplicating jobs. Rebuild matched desktop/KC/Project by default. Only deploy the archive to isolated development Data without that overlay or matching jobs. Restore pre-existing files on rollback and remove only new ones. The privileged loader submits chunks from that directory. The driver verifies the complete set before starting its worker.

## Transfer the install tar over USB NCM

The desktop boot argument `sm8750-usb-net=1` enables USB Ethernet. Connect the tablet to the Linux build host, add a temporary IPv6 link-local address to its NCM interface and serve the install tar on that interface.

```sh
ncm=$(ip -o link | awk '/link\/ether 02:50:49:41:4e:03 / {gsub(/:$/, "", $2); print $2; exit}')
test -n "$ncm" || exit 1
managed=$(LC_ALL=C nmcli -g GENERAL.NM-MANAGED device show "$ncm" 2>/dev/null) || managed=no
if [ "$managed" = yes ]; then sudo nmcli device set "$ncm" managed no || exit 1; fi
sudo ip link set "$ncm" up && sudo ip -6 addr add fe80::1/64 dev "$ncm" nodad || exit 1
python3 -m http.server 8765 --bind "fe80::1%$ncm" --directory /path/to/build/wifi
```

macOS configures its link-local address automatically. Find the NCM interface by its device MAC and download the file through that interface.

```sh
ncm=$(/sbin/ifconfig -a | awk '/^[^[:space:]]/ {n=$1; sub(/:$/, "", n)} /ether 02:50:49:41:4e:02/ {print n; exit}')
test -n "$ncm" || exit 1
/usr/bin/curl --noproxy '*' --interface "$ncm" -fS "http://[fe80::1%25${ncm}]:8765/install.tar" -o /private/tmp/wifi-install.tar
```

After the transfer, press Ctrl-C on the Linux host to stop the server. In the same terminal, remove the temporary address and restore the previous NetworkManager setting.

```sh
sudo ip -6 addr del fe80::1/64 dev "$ncm"
if [ "$managed" = yes ]; then sudo nmcli device set "$ncm" managed yes; fi
```

### Internal speaker and ADSP firmware

`PianoAdsp` reads the stock modem partition. The [FS19xx generator](../drivers/board/piano/audio/fs19xx-preset.py) processes `piano-firmware/fs19xx.fsm` when supplied to ordinary source builds. Public drivers omit amplifier, touch and keyboard blobs and can load verified owner files at runtime from `EFI/DARWIN/firmware/current/`. `EFI/UniXNU/firmware/` is a legacy read path. Private Project can supply GPU, video and Wi-Fi files.

## Bluetooth and suspend-to-idle (WCN7860 / `s2idle`)

Desktop builds include `Sm8750Bluetooth`, `Sm8750Policy` and `s2idle`. The driver loads WCN7860 firmware from stock `bluetooth_a` and provides an in-kernel H4 UART interface to stock `BlueTool` and `bluetoothd`. The OS4 tablet registered H4. Pairing and audio streaming remain untested on hardware. For Bluetooth updates on a persistent installation, rebuild the matching `bundle` or run `tools/build collection --persistent-data --inputs "$INPUTS" --output "$OUT"` and repackage the matching persistent boot files. Read [Security](../SECURITY.en.md) before enabling `--development` for `/usr/local/bin/piano-bt-probe`.

## Display and peripherals

The [board configuration](../boards/piano/board.toml) defines the NT36532 panel, dual KTZ8866 backlight and keyboard pins. The [driver list](../boards/piano/kc-modules.txt) selects the modules in the kernel collection.

The keyboard firmware is `piano-firmware/MCU_Upgrade.bin`. Public prebuilt builds exclude OnePlus `DpuScaleLut.h` and generate a separable linear QSEED filter. Label the build variant and use identical modes when comparing with the ordinary build.

The built-in panel has 3200 × 2136 pixels. These are the modes requested by the display override. macOS may show a subset in System Settings → Displays.

| Scale | Logical desktop | 2× backing buffer |
|---:|---:|---:|
| 150% | 2133 × 1424 | 4266 × 2848 |
| 175% | 1829 × 1221 | 3658 × 2442 |
| 200% | 1600 × 1068 | 3200 × 2136 |
| 225% | 1422 × 949 | 2844 × 1898 |
| 250% | 1280 × 854 | 2560 × 1708 |

At 200% the backing buffer matches the physical panel. [desktop.py](../tools/build-support/desktop.py) generates the override from the panel dimensions and scale list in [board.toml](../boards/piano/board.toml). When reporting clipping or seams, include the active mode, panel type and a photo alongside a screenshot.
- Desktop defaults to `sm8750-sensors=4 sm8750-rotate=3 piano-touch-flip=2 piano-touch-rotate=1`. Check lux, actual brightness response, orientation and touch alignment separately in HardwareDiag. The owner confirmed ambient-light auto-brightness, four-way gravity rotation and the pause with the keyboard cover attached on the BOE unit.

## Version identity

The root `VERSION` file and the Git revision at build time identify a build. See [version checks](FAQ.en.md#how-to-check-the-version). Check the Apple build separately with `sw_vers -buildVersion` (26C62). For a stable build, check that `CFBundleVersion`, `CFBundleShortVersionString`, project kext compatibility and in-project dependency versions all match the checked-out root `VERSION` file. Only pre-release builds need XNU stage suffixes.

`tools/installer-build` stamps the first 12 hex digits of the full commit into `/etc/installer-board`. `/init` exports `PROJECT_REVISION`. Runtime prefers the nonempty environment value, then `commit` in `release-identity.json` under `ROOT.parent` (12–40 hex digits, first 12 lowercased), then `git`. The packaged installer resolves the short revision offline without a Git checkout.

`boot-products/current` → `boot-products/<build-id>/`. REVISION, JSON VERSION, BUILD-MANIFEST.json, format-2 install.json. SHA256SUMS is optional. Verification covers listed files, excluding install.json itself, extras and source provenance.

Project bundle attribution comes from the required `copyright` field in each driver JSON descriptor. When link descriptors remain in pinned upstream sources, the local same-name JSON owns only bundle metadata. An explicit empty string denotes original project code; the build appends the project copyright. Missing or non-string fields fail the build.

## Standalone installer and bundle

Host `tools/install install` stops at preview for fresh installs and reinstalls. Owners can confirm writes through [tablet installation](INSTALL.en.md#install-on-the-tablet). This example builds a dual-boot bundle from source.

```sh
tools/build bundle --inputs /path/to/inputs --output /path/to/build \
  --layout android-macos --disk-sectors "$DISK_SECTORS" --android-gib "$ANDROID_GIB" &&
python3 tools/build-support/release_manifest.py verify /path/to/build/bundle-android-macos
```

Build and planning layouts · macos, linux-macos, android-macos, android-linux-macos. No standalone v2 persistent write. Existing non-Android installations require matching boot components. Use verified sizes from the [runbook](INSTALL-RUNBOOK.en.md). Tablet fresh installation offers only the two Android-inclusive layouts.

The following reuse applies to source builds only. In an output directory where `desktop` has already run, the kernel, drivers, firmware, graphics libraries and the system disk are reused once their own inputs check out. A size mismatch with the layout triggers a rebuild of the system disk followed by a new BOOT.BIN. `tools/installer-build` can reuse only a verified `installer.img` in the same output directory (`$OUT/ram-installer/` for `bundle`). It rebuilds if the image, `.installer-version` or `ram-inventory.json` is missing or if the stamp fails to match the current build identity and inventory digest. If the stamp matches but the image or its exports fail verification, the tool stops with an error. Building both layouts in turn in one output directory rebuilds the system disk and BOOT.BIN for the later one. The bundle built first carries its own BOOT.BIN and system disk store and stays valid. `--dry-run` previews commands and estimates system disk reuse from size alone. Matching sizes do not establish cache validity.

`--esp-files /path/to/esp-files` adds shared files at relative ESP paths. Omit identity and sensor packs. `--recipe` works as for `desktop`. Source bundles without `--firmware-root` can omit an ESP firmware generation only when all six WCN7860 files match their original pins. With a complete generation, format 2 includes `esp-firmware-00.bin` through `esp-firmware-16.bin` and `esp-firmware.json` bound by `esp_firmware_sha256`. Rebuild early image-only firmware bundles. They cannot be treated as legacy embedded builds. Host updates publish a required generation before replacing `BOOT.BIN` and can repair the sensor pack independently.

The [Wi-Fi OTA design](WIFI-OTA-DESIGN.en.md) covers read-only diagnostics only. It grants no staging or trial boot authority.

While macOS runs, the USB debug device reports `piano macOS debug` with the fixed serial `PIANODBG`. Serial-based port names may change after an upgrade. The RAM installer uses the tablet’s own serial number. Do not pass `PIANODBG` as the installation target.

Desktop, bundle and seeded boot enable NCM and console. Bare boot differs. Development enables unauthenticated USB shell and remote HID and adds piano-bt-probe and piano-abi-probe to desktop and bundle only. Restrict access to trusted isolated hosts. See [security](../SECURITY.en.md).

A development `boot` or `desktop` build also accepts `--boot-arg NAME[=VALUE]` (repeatable): it adds a kernel boot argument, or replaces the default of the same name. Notable experimental arguments include default-off `sm8750-wifi-peerflush=0` (flush TIDs before peer delete) and `native-ufs-rpmb-ro=0` (scoped read-only RPMB LU `0xC4` session boundary), plus `piano-keyboard-auth` (defaults enabled to `1` when `/chosen/piano-cover-auth` is absent; pass `piano-keyboard-auth=0` to disable the WN8030 offline auth state machine).

Bundles can be large and contain Apple files and device inputs; keep them local. See [installation](INSTALL.en.md#host-preview). Offline regressions do not touch devices:

```sh
python3 tests/installer/test_install.py --logs /path/to/private-test-logs -v
python3 tests/installer/test_transport.py -v
```

The first command also accepts `--recorded-gpt /path/to/private-gpt-capture.txt` containing this tablet's `sgdisk --print`, `--info` and `lsblk` capture. Source fixtures retain only shared geometry; real device GUIDs remain in local logs.

**Installer regressions**. Alongside `test_install.py` and `test_transport.py`, check directory modes with `tests/image/test_system_disk.py`, synthetic post-merge placeholders and rejection of allocated snapshots with `tests/installer/test_stock.py`, and Git-free resolution with `tests/installer/test_installer_image.py`. Separately verify the packaged image’s identity file and exported value. Live HyperOS 4.0.6.0 read-only RAM and ARM64 tmpfs checks passed. Host fresh installs stop at preview. Destructive fresh installation requires owner confirmation and remains unverified.

### Step by step (developers)

Source `bundle` · kernel → RAM installer → desktop → Stage 0 → installer-pack. `boot-esp-persistent.img` → `uefi-esp.img`.

```sh
python3 tools/installer-build --inputs /path/to/inputs --output /path/to/ram-installer
```

Only `installer.img` and `installer-manifest.json` are installer release candidates. Keep `esp/`, `build.json`, `initramfs.list`, `ram-inventory.json`, `.installer-version` and UI intermediates in the build directory. Verify a direct image independently before using inspect to check GPT and live FDT.

```sh
python3 tools/install inspect --serial DEVICE_SERIAL \
  --installer-image /path/to/ram-installer/installer.img
```

`tools/boot-hook.py --android` preserves the stock v4 kernel and rollback index. The standalone v2 output of `--no-android` is unsuitable for persistent writes on this tablet. The trial boots `uefi-esp.img` in RAM. Cold boot from the final `boot_a` needs separate testing. Stage 0 can be built separately.

```sh
tools/build stage0 --inputs /path/to/inputs --output /path/to/build
```

For temporary development boot on an installed tablet, combine `BOOT.BIN` and `UniXNU.efi` in an unsealed image for `fastboot boot` only (maximum 240 MiB). It reads ESP identity and menu and drivers may also read ESP firmware. A persistent system booted from RAM can still write UFS.

```sh
python3 tools/boot-hook.py --no-android --stage0 /path/to/build/stage0.bin --uefi /path/to/build/boot-esp-persistent.img \
  --bundle /path/to/build/BOOT.BIN --boot-manager /path/to/build/UniXNU.efi -o /path/to/ram.img
```

The system disk's size must match the target layout. `tools/build desktop --persistent-data --layout linux-macos` (or `macos`, `android-macos`, `android-linux-macos`) derives it from the size of the `macos` partition the layout gives, and rebuilds an existing disk of another size. To query it:

```sh
python3 tools/installer-pack --print-disk-size-mib --layout android-macos
```

```sh
python3 tools/installer-pack --inputs /path/to/inputs \
  --installer-image /path/to/ram-installer/installer.img \
  --disk /path/to/build/desktop/volumes/disk.img --payload /path/to/build/BOOT.BIN \
  --stage0 /path/to/build/stage0.bin --uefi-esp /path/to/build/boot-esp-persistent.img \
  --esp-files /path/to/esp-files \
  --layout android-macos --version "$(cat VERSION)" --output /path/to/bundle
```

Use the same `--layout` and size arguments for the query and the packer. The packer checks both `disk.img` and the empty disk seed in BOOT.BIN against the queried size. Supply `EFI/UniXNU/` and other shared files with `--esp-files /path/to/esp-files`, keeping their ESP paths. Sensor data and device identity are specific to each tablet and stay out of the bundle.

Host fresh and reinstall operations stop at preview. Private format uses `disk.sparse` (block 0 zeroed) and `disk-header.sparse` (block 0).

The bundle also contains `installer.img`, a 1 GiB `esp.fat`, `BOOT.BIN`, `VERSION`, `stage0.bin`, `uefi-esp.img`, `UniXNU.efi`, `unixnu.toml` and a format-2 `install.json`. Linux layouts also include `Ext4Dxe.efi`. The installer patches the FAT hidden-sector fields with the calculated ESP LBA before converting the ESP to sparse format. `VERSION` records the version, disk size and `root_code_sha256`; `tools/install update` inspects the live APFS store, compares the installed System volume UUID and `root_code_sha256`, and determines whether System and Preboot need replacement. For cross-build upgrades, the host verifies disjoint workspace and writes new volumes beside the old ones while preserving Data. Assess re-hook and trial independently. Same-build tablet updates need matching scan, live checkpoint, hook and owner data.

Preview the device layout with `tools/install`. The installer preserves the first 33 partitions on LUN0. Use the capacity in the preview for this tablet.
