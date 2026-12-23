<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Frequently asked questions

[中文](FAQ.md)

## Which devices are supported

This repository targets the unlocked Xiaomi Pad 8 Pro (`piano`). The tested device has 16 GB of RAM, 512 GB UFS and a BOE panel. Other configurations require separate validation.
Other SM8750 devices cannot be installed directly either. The code keeps the chip's common parts separate from each board's parts; porting to another device means writing that board's parameters and drivers; see [architecture](ARCHITECTURE.en.md) and [contributing](../CONTRIBUTING.en.md).

## Will it erase my data, and can I go back to Android

Installation and reinstallation previews boot a RAM environment without repartitioning the tablet, erasing data or creating full backups. A stock restore erases data. Save personal files elsewhere and check the layout in [Preparation](INSTALL.en.md#preparation) and [Installation](INSTALL.en.md#installation).

Check that your backup matches the installed Android build. An old GPT and boot triplet cannot restore shared partitions changed by an OTA. See [Restore Android](INSTALL.en.md#restore-android).

## Why do I have to build it myself instead of downloading it

The build outputs (`BOOT.BIN`, the kernel collection, the system disk and the bundles) must not be distributed:

- They contain Apple files. You obtain the macOS system files, the SDKs and the Kernel Debug Kit from Apple yourself, under Apple's software license agreements; this repository neither contains nor distributes Apple files, and whether your use complies with Apple's licenses is for you to confirm.
- They link together code under incompatible licenses. Several drivers taken from Linux are GPL-2.0-only; compiled into the kernel collection, they are linked with the APSL-2.0 XNU kernel and Apple's own kernel extensions, and such a combination cannot be redistributed. The files are listed in [NOTICE](../NOTICE).
- A bundle carries no per-tablet identity (generated at installation), and UEFI/DarwinLoader compute the memory map dynamically from ABL's live device tree on every boot (see [Target memory map](BUILD.en.md#target-memory-map)).

Build locally for your own tablet and supply the Xiaomi firmware locally. [NOTICE](../NOTICE) records the origins of the shared configuration and the maintenance kernel module. See [preparation](INSTALL.en.md#preparation) for the requirements.

## Can I use the App Store and iCloud

Apple Account sign-in has been verified on Xiaomi Pad 8 Pro with a valid `EFI/DARWIN/IDENTITY.BIN` (avoid switching away from System Settings during the local password prompt, as nested remote views can lose keyboard focus). App Store downloads and iCloud sync still await verification; keep a local backup. This port does not support iCloud Advanced Data Protection or FileVault.

Online system updates do not work: the system is assembled on your computer from a fixed macOS version. Once this project supports a newer macOS version, you can run an [upgrade](INSTALL.en.md#upgrade) (`tools/install update`) to stream the new System and Preboot volumes over RAM-Linux `blkstream` while preserving the Data volume and personal files (do not downgrade across macOS builds).

You can install apps by downloading their arm64 versions from the developers' websites, including apps with only an ad-hoc signature. x86 apps do not run.

## What are the default account and password

New builds use `admin` as both the administrator name and initial password. Change it at first login. Updating the ESP preserves existing accounts.

Please change this password after installation by running `passwd` in Terminal. You can also supply your own account settings at build time with `--recipe /path/to/private.toml`; see [building](BUILD.en.md#complete-desktop-build). The build output contains account data; keep it on your own computer.

## How do I rescue a broken installation

Preserve the host `--work` directory and logs first. Check which backups exist for the stage that failed.

- **No response at all**: hold the power key to force a restart, then enter fastboot as described in [preparation](INSTALL.en.md#preparation).
- **Not sure where it stopped**: in fastboot, run the read-only `tools/install inspect`; it prints the current partition table without writing; see [the tablet does not boot](INSTALL.en.md#the-tablet-does-not-boot).
- **Interrupted installation**: preserve the work directory and logs. See [recovery](INSTALL.en.md#installation-stopped-midway).
- **If macOS fails to start or Android opens unexpectedly**, read the active slot, boot success flag and retry count in Fastboot. The UniXNU [boot guard](ARCHITECTURE.en.md#boot-guard-and-fallback) and Android slot state are independent. Check the installed system version against your backups before attempting recovery. Avoid flashing boot partitions from an older version.
- **To restore Android**, check the backup version and the prerequisites in [restore Android](INSTALL.en.md#restore-android).

If the problem persists, open an issue with the relevant redacted output. See [how to collect logs](#how-to-collect-logs).

## What does not work, and what are the limitations

Not available:

- iCloud Advanced Data Protection. See [above](#can-i-use-the-app-store-and-icloud) for the verification status of other cloud services.
- online system updates;
- FileVault disk encryption;
- x86 apps;
- legacy OpenGL apps (the graphics stack targets Metal/Turnip without `NSOpenGLPixelFormat`; for terminals such as WezTerm, set `front_end = 'WebGpu'` in `~/.wezterm.lua` to use Metal).

Known limitations:
See [hardware status](../README.en.md#hardware-support-status). If HardwareDiag finds no peripheral, check the connection and driver availability. Internal cameras and flash are verified on hardware and enabled by default (`sm8750-camera=5`, `sm8750-torch=2`); only the Hexagon NPU remains pending.

## How do smart power-path bypass and charge limits work

`PianoPower` uses the stock HyperOS 4 ADSP charge-enable register (`0x2003`) to enable hardware power-path bypass (halting battery charging while keeping 5 V / 9 V external power feeding `VSYS`):

- **Default**: charge limit is off (`100%`), automatically switching to bypass once full (`100%`) to avoid trickle wear.
- **Manual controls**: the **`PianoStatus.app`** battery card provides a persistent **`100% | 80% | 85% | Bypass`** selector. Selecting `80%` or `85%` enters bypass at the cap and resumes charging after a 5% drop; manual `Bypass` engages immediately while auto-topping up from `< 20%` to `25%`.
- **Thermal & handover safety**: between 42–44.9 °C, `PianoPower` keeps external input active while tapering battery `FCC ≤ 1500 mA`; at 45–51.9 °C or `< 15 °C`, it enters recoverable thermal bypass (resuming within 17–43 °C). System sleep runs `McaSleepHandover` for autonomous safe 5 V Buck charging (retaining `0x2003 = 0` when limit, full, manual, or JEITA bypass applies); shutdown, detach, or fault recovery always restores `0x2003 = 1`.

## Why do browser tests report 60 Hz

The hardware display pipeline (`Sm8750Dpu`, `119.95 Hz` measured) and macOS `CoreGraphics` run natively at **120 Hz**. If web tests such as TestUFO show 60 Hz in Safari, Safari's default 60 fps power-saving cap is active:

- Open **Safari → Settings → Advanced** and enable **Show features for web developers**;
- Open **Feature Flags**, search for `60fps`, uncheck **`Prefer Page Rendering Updates near 60fps`**, and restart Safari (or test in Chrome/Edge).
- macOS Low Power Mode also caps refresh rate at 60 Hz.

## Which settings differ from native macOS

Only what had to change:

| Setting | Here | Why |
| --- | --- | --- |
| Setup Assistant, Keyboard Setup Assistant | Skipped | So the tablet is usable straight after installation |
| Language, input sources | Simplified Chinese, with Pinyin – Simplified added (ABC stays selected) | Setup Assistant, where you would pick a language, is skipped, so Chinese is the default; change it in System Settings → General → Language & Region and Keyboard → Text Input |
| Automatic login as `admin`, administrator | On | Same as above |
| SecureToken for the account | Not enabled | The default account logs in with the password check only; accounts created in Users & Groups get a software SecureToken (no security chip behind it, see [SECURITY](../SECURITY.en.md)) |
| Lock delay | One extra system profile setting | Without a security chip the system locks the moment the screen turns off; with this setting, locking follows the native delay |
| Background services: watchdogd, mobileactivationd, prngseedd, xprotectd, endpointsecurityd, and modelcatalogd and ModelCatalogAgent, which download Apple Intelligence's models | Off | The first five do harm when they run on this tablet: they keep restarting, keep the programs that call them waiting, or make the kernel fail when they exit. macOS counts every Mac that is not a virtual machine as supporting Apple Intelligence and would download gigabytes of models for a Neural Engine this tablet does not have, so the models are not downloaded and Apple Intelligence's features show their models as unavailable; Spotlight and Siri (`com.apple.campo`), SMB, SSO, and PerfPowerServices work as usual. Touch ID, NFC, cellular and the like run as usual and find no hardware, as on a Mac without it. `image/disabled-jobs` lists each with its reason. An upgrade turns them off at boot too, and turns back on at boot a service that a newer version no longer turns off |

The wallpaper, screen saver, password on wake and Spotlight are the same as on native macOS. Security differences are described in [security](../SECURITY.en.md).

## How to check the version

- In Terminal, run `ioreg -p IODeviceTree -n chosen -r -l`: `system-firmware-version` is the project version and 12-character commit, `firmware-version` the pinned DarwinBoot and UEFI commits.
- `uname -v` prints kernel build information.
- `VERSION` in `/Library/Application Support/xiaomipad-8pro-macos-linux/` records the project version, commit and UTC build date; the same directory holds the notices and licenses of the project and its components (`NOTICE`, `LICENSE`, `LICENSES`, `components`). Like the project's apps and tools, this directory is in `BOOT.BIN` and is replaced by upgrades; to check the kernel actually loaded, use the two items above.

The project version has a single source, `VERSION` at the source root; the commit is the repository's Git commit at build time and does not cover uncommitted local changes. Set `SOURCE_DATE_EPOCH` at build time to fix the build date.

## How to collect logs

When you open an issue, include the version, the installation layout (`--layout`), the steps to reproduce and the relevant logs:

- **Version**: run `ioreg -p IODeviceTree -n chosen -r -l` in Terminal and copy the `system-firmware-version` line, or attach the contents of `/Library/Application Support/xiaomipad-8pro-macos-linux/VERSION`.
- **System log**: soon after the problem, run `log show --last 10m --style compact > ~/Desktop/system-log.txt` and attach the file.
- **App crashes**: crash reports are in `/Library/Logs/DiagnosticReports` and `~/Library/Logs/DiagnosticReports`.
- **Kernel log**: `sudo dmesg > ~/Desktop/kernel-log.txt`.
- **For installation or upgrade errors**, attach redacted `tools/install` output around the failed step. Keep the backups in `--work` private.

Remove personal information such as serial numbers, Wi‑Fi network names and account names before attaching. Do not report security problems in public issues; see [security](../SECURITY.en.md).

## Stock firmware sources

Supply touch, keyboard, amplifier, GPU and Wi-Fi firmware locally. See [inputs](BUILD.en.md#inputs) and the [provenance of the shared UEFI configuration](../NOTICE).
