<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Frequently asked questions

[中文](FAQ.md)

## Which devices are supported

This repository targets the unlocked Xiaomi Pad 8 Pro (`piano`). The tested device has 16 GB of RAM, 512 GB UFS and a BOE panel. Other configurations require separate validation.
Other SM8750 devices cannot be installed directly either. The code keeps the chip's common parts separate from each board's parts; porting to another device means writing that board's parameters and drivers; see [architecture](ARCHITECTURE.en.md) and [contributing](../CONTRIBUTING.en.md).

## Why is Touch ID missing from System Settings on Piano?

On macOS 26C62, the native Settings `device.touchID` contract with AKS and ACM remains unverified. We also cannot authenticate the origin of the Goodix QTEE match result. Native Touch ID (Route C) stays disabled. Piano never spoofs Settings or changes FileVault, Find My, ADP or SecureToken for this feature.

Experimental Route B here covers only local `sudo` in the owner's graphical session, such as Terminal. It keeps password fallback. The driver defaults to off (`piano-fp` absent or `piano-fp=0`). To opt in, edit the macOS entry (`id = "macos"`) in `EFI/UniXNU/unixnu.toml`. Preserve the other arguments and set exactly one `piano-fp=1` inside the existing `args` quotes. Add `args = "piano-fp=1"` only if the key is missing. Reboot after changing or removing the token.

The boot option alone cannot enable authentication. The [separate owner setup](../userland/fingerprint/README.md) requires the broker, private assets, PAM installation with the `sudo` option, enrollment and owner opt-in (`sudo-on`). Opening PianoStatus checks the driver ABI and pings the broker without scanning. “Broker reachable” confirms only those checks. It cannot confirm enrollment, PAM policy or a successful match.

Stage 16 private files from the same device and firmware. If the complete TA (`firmware/gfpia.mdt`) and `persist/data/fingerprint_version` are already staged, 14 remain. These are four `init/payload-{1000,1001,1005,1014}.bin`, six `init/payload-1113-{asp,palm}-{0,1,2}.bin` and four `data/vendor_de/0/fpdata/{gf_calibration,gf_fdt_base,gf_module_info_0,gf_otp_info}.so` files. Run `perl userland/fingerprint/validate-assets.pl --report /path/to/assets` for a read-only offline check of all 16 paths.

The installer accepts only `none` or `sudo`. Fingerprint screen unlock cannot be enabled. The broker verifies the local owner's password through OpenDirectory for each enrollment, rename, deletion or policy change.

## Will it erase my data, and can I go back to Android

Host `tools/install install` boots RAM for fresh and reinstall previews without repartitioning, erasing or making full backups. On the tablet, holding for 2 seconds on the final `installer.img` confirmation page permits writes. Clean installation erases Android user data. Reinstallation erases macOS data. Stock restore also erases data. Save personal files and independent stock GPT and slot A triplet copies first. Check [Preparation](INSTALL.en.md#preparation) and [tablet installation](INSTALL.en.md#install-on-the-tablet). The BOE test covered RAM startup, THP touch, RTC sync, Wi-Fi scanning and firmware collection. A separate ESP update booted keyless macOS. The erases described here and power loss during a FAT rename remain untested on hardware.

Check that your backup matches the installed Android build. An old GPT and boot triplet cannot restore shared partitions changed by an OTA. See [Restore Android](INSTALL.en.md#restore-android).

## Do I need to compile everything

With a matching stable release, verify the installer image and manifest and assemble online on the tablet. Alternatively verify the [six-file public distribution](BUILD.en.md#option-a-public-components) on Linux for private assembly or build from source. Public components omit Apple assets, proprietary firmware and private keys. Keep linked kernel collections, `BOOT.BIN`, system disks and full bundles private.

- Obtain proprietary Apple restore images, SDKs, KDK images and system binaries from Apple under its license terms. The repository excludes these assets. It includes open-source XNU patches and twelve IONetworkingFamily headers (APSL-1.1). See [NOTICE](../NOTICE) for sources and licenses.
- The private kernel collection links GPL-2.0-only Linux drivers with APSL-2.0 XNU and Apple’s own kernel extensions. Do not redistribute that combination. See [NOTICE](../NOTICE) for the files.
- A bundle carries no per-tablet identity (generated at installation), and UEFI/DarwinLoader compute the memory map dynamically from ABL's live device tree on every boot (see [Target memory map](BUILD.en.md#target-memory-map)).

Dynamic memory handling does not make private bundles interchangeable across disk layouts. Follow [preparation](INSTALL.en.md#preparation) for the actual disk. [NOTICE](../NOTICE) records shared configuration and maintenance modules. Review licenses and source obligations per release asset.

## Can I use the App Store and iCloud

Basic Apple Account sign-in works (App Store downloads and iCloud sync remain unverified). The following SEP-dependent features remain unsupported: the **Find My Mac toggle**, Activation Lock (`mobileactivationd` is disabled), FileVault and iCloud Advanced Data Protection (ADP). Basic sign-in was tested on Xiaomi Pad 8 Pro with a valid `EFI/DARWIN/IDENTITY.BIN` (avoid switching away from System Settings during the local password prompt, as nested remote views can lose keyboard focus). Keep a local backup. `KeyStoreStandIn::fvVerify` uses real PBKDF2 to verify local passwords. Without an Apple hardware SEP, `piano` cannot provide SEP-backed `LocalPolicy`, `UIK`/`UCRT` or Device Owner Credentials. In `acm_fastsim` software mode, the native macOS ACM kext accepts credential context injection only through the private kernel-only `performCommandV3` interface. The project deliberately neither reverse-engineers ACM's private kernel credential interface nor injects credential contexts. There is no persistent hardware NVRAM controller. The reserved `macos_nvram` partition provides none, and `piano-persist.sh` replays only selected variables from Data.

You can install apps by downloading their arm64 versions from the developers' websites, including apps with only an ad-hoc signature. x86 apps do not run.

## Can I connect the tablet directly to my Mac and use my Mac's keyboard and trackpad?

Yes. Install the same open-source app, **Deskflow** or **Input Leap**, on both devices (use arm64 on the tablet). Grant Accessibility and Input Monitoring permissions when prompted. Set the Mac as the server. Add the tablet by its client name to the correct side of the Mac in the screen layout. Set the tablet as the client and connect to the Mac's IP address. Move the pointer across that edge to switch keyboard and pointer control to the tablet.

- **LAN** — Connect both devices to the same Wi-Fi or wired network with peer access and enter the Mac's LAN address.
- **Direct USB-C** — Connect a data cable. The desktop build already enables USB Ethernet (NCM) with `sm8750-usb-net=1`, so you can avoid Wi-Fi interference for lower latency. You can assign IPv4 addresses manually on both USB network interfaces using an unused subnet. For example, use `192.168.77.1` on the Mac and `192.168.77.2` on the tablet with subnet mask `255.255.255.0` on both. In this example, enter `192.168.77.1` on the client.

Apple Universal Control does not work out of the box on `piano`. [Apple requires](https://support.apple.com/en-us/102459) supported models on both ends. Sign in to the same Apple Account with two-factor authentication on both devices and turn on Bluetooth, Wi-Fi and Handoff.

## How do I check for and install updates

Apple Software Update is unsupported. Opening the PianoStatus panel normally triggers at most one automatic check every 86,400 seconds. If the last check’s timestamp is in the future, the panel can retry sooner. Manual checks are available. In either locale it fetches raw `CHANGELOG.md` and then `CHANGELOG.en.md` from main and rejects redirects. The highest eligible version wins, followed by coverage of the installed version, entry count and language preference. One available file can give partial notes. The build sets `CFBundleShortVersionString` in `PianoStatus.app` to `2.2.0` from the root `VERSION` file. About displays this version and update checks compare it with the latest release. PianoStatus can offer a restart to update when the update boot target is available. The Releases button opens a web page. When `2.2.0` tops both eligible lists, `2.1.0`, `2.1.1` and `2.2.0-rc1` see an update. `2.2.0` is current.

The tablet installer checks GitHub release assets separately. After refreshing it, restart and re-enter “Install and update”. Only the same macOS build with compatible scan, APFS checkpoint, owner data and hook supports local update. Use [host upgrade](INSTALL.en.md#upgrade) for missing scans, trials or cross-build changes. Across builds the host verifies disjoint space and uses `blkstream` to install System/Preboot beside the old volumes while preserving Data. Never downgrade.

## Why does Migration Assistant ask me to restart at every startup?

Data transferred from another Mac first goes into a staging area. macOS moves it into place after the restart. Wait a few minutes on the Restart screen, then press Command-Q to reach the desktop. If the screen returns on the next startup, run this read-only command in Terminal and check the latest migration attempt.

```sh
grep -E 'SMShoveStep|systemmigrationd' /var/log/install.log | tail -n 200
```

If the last attempt shows `Shove failed`, the move failed. Keep the original data and backup. If the log confirms the move finished and you can sign in to the migrated account and find your files, you can skip repeating the migration even if the screen returns. The absence of an error alone does not confirm success.

## What are the default account and password

New Data defaults to admin/admin with automatic login. Custom tablet accounts also log in automatically. Disable automatic login separately after changing the password. Boot updates preserve accounts.

Please change this password after installation by running `passwd` in Terminal. You can also supply your own account settings at build time with `--recipe /path/to/private.toml`; see [building](BUILD.en.md#complete-desktop-build). The build output contains account data; keep it on your own computer.

## How do I rescue a broken installation

Preserve ESP `EFI/DARWIN/setup/`, `EFI/DARWIN/UPDATE.TXN` and `EFI/piano-installer/backup/` along with original host work, update workspace and logs. On the tablet continue only the offered original mode, layout and region. Never edit transaction files or use legacy `resume` for an update.

- If a host takes over, touch fails or the UI is read-only, check USB and progress first. Never force a restart during writes or through `/run/installer-hold`. Once safely back in Fastboot, follow [preparation](INSTALL.en.md#preparation).
- **Wi-Fi scans work but downloads fail**. Check DHCP, DNS and whether GitHub is accessible without a portal redirect. A stock RTC can start in 1970. The installer then [checks HTTPS time twice](ARCHITECTURE.en.md#ram-installer), requiring full TLS validation on the second request. Keep the unconfirmed marker and retry the connection. The tested device synced from RTC. A Wi-Fi release download starting in 1970 remains untested on hardware.
- **Not sure where it stopped**: in fastboot, run the read-only `python3 tools/install inspect --serial "$SERIAL" --bundle "$OUT/bundle-android-macos" --work "$WORK"`; it prints the current partition table without writing; see [the tablet does not boot](INSTALL.en.md#the-tablet-does-not-boot). An independently verified `--installer-image` can replace `--bundle`.
- **Interrupted installation**: preserve the work directory and logs. See [recovery](INSTALL.en.md#installation-stopped-midway).
- `/init` keeps `umask 077` for private `/run` and `/lib/firmware`. Each APFS `volume_job` uses `umask 022`. Overlays include explicit `root:root 0755` parent directories. Data extraction uses `tar --no-overwrite-dir` to preserve existing template directory modes and ownership. On failure keep logs and progress and avoid recursive `chmod`.
- **If macOS fails to start or Android opens unexpectedly**, read the active slot, boot success flag and retry count in Fastboot. The UniXNU [boot guard](ARCHITECTURE.en.md#boot-guard-and-fallback) and Android slot state are independent. Check the installed system version against your backups before attempting recovery. Avoid flashing boot partitions from an older version.
- **To restore Android**, check the backup version and the prerequisites in [restore Android](INSTALL.en.md#restore-android).

If the problem persists, open an issue with the relevant redacted output. See [how to collect logs](#how-to-collect-logs).

## What does not work, and what are the limitations

Not available:

- iCloud Advanced Data Protection. See [above](#can-i-use-the-app-store-and-icloud) for the verification status of other cloud services.
- Apple Software Update.
- The Find My Mac toggle, Activation Lock and FileVault.
- x86 apps.

**Compatibility limits**

The driver registers `AppleMetalOpenGLRenderer` and has drawable and translation paths. Particular `NSOpenGLPixelFormat` requests or apps can still fail. Report the version and specific failure. For WezTerm try `front_end = 'WebGpu'` in `~/.wezterm.lua`.

See [hardware status](../README.en.md#hardware-support-status). If HardwareDiag finds no peripheral, check the connection and driver. Desktop enables internal cameras and flash (`sm8750-camera=5`, `sm8750-torch=2`). Earlier flash tests passed. Internal camera capture remains unverified for this release. Bluetooth H4 registered, with pairing and audio streaming still untested. IR transmission and the Hexagon NPU remain unsupported. Stylus telemetry does not publish a pen device. On-device validation of Metal 4 and ICB continues.

**Experimental USB-C DisplayPort** `sm8750-dp` defaults on for community testing. With no monitor attached, three consecutive boots and wake after `pmset displaysleepnow` passed. External monitors and full system sleep/wake (`pmset sleepnow`) remain unverified on hardware. If a USB-C adapter or dock disrupts boot, **unplug it first** and boot normally. Then use dual-boot Ubuntu or the RAM installer to edit `EFI/UniXNU/unixnu.toml` on `macos_esp`, or roll back to `v2.1.1`. In the `[[entry]]` with `id = "macos"`, **append ` sm8750-dp=0` inside the existing `args` quotes**. A duplicate `args` key can prevent the loader from parsing TOML. Only add `args = "sm8750-dp=0"` if the key is absent. The opt-out without rebuilding `BOOT.BIN` has been verified only in loader and driver code and has yet to be retested on hardware.

`PianoBacklight` clamps zero nits to the lowest visible level on `piano`. TurnipMetal now tracks the 360-case conformance suite. Its memoryless pool keeps idle buffers for 15 s and drains under memory pressure. After display wake, the driver relearns stale matrix references to prevent phantom taps from residual pressed frames (#34). Stylus PR1 provides report and solver foundations only. The default remains `piano-touch-stylus=0`. BOE plane transposition on hardware and live HID Pen integration await PR2a/PR2b.

The 0.11.0 AirDrop transfers were upstream results. AirDrop preparation includes checking the `en0` parent, preparing the AirLink TX pool and defaulting to `PINPairingAirDrop = 0`. End-to-end transfers on `piano` remain unverified. CSOT and Global hardware each need separate qualification.

TurnipMetal 1.0.0 uses GPU ABI 2. Method 7 submits work. Build [standalone tests](../userland/bench/README.en.md) separately.

VideoToolbox has an 8K HEVC observation and a client-controlled low-latency rate-control path. 8-bit encoding allows up to 8192 pixels per side within a macroblock budget equivalent to 8192×4352. P010 tests cap at 4096×2176. Up to 16 sessions share the budget. Neither 16 full-rate sessions nor 8K60 follows. HEIC tiles support decode only.

## Can I run Docker on the tablet

This port does not support Docker Desktop. [Row-hj reported in #44](https://github.com/counhopig/xiaomipad-8pro-macos-linux/issues/44) that on 2.0.0 (`7dcc47c9e391`) with macOS 27.3, Docker Desktop 4.103.0 exited during its compatibility check when querying `kern.hv_support` returned `unknown oid`. [Stock Gunyah runs at EL2 and XNU at EL1](ARCHITECTURE.en.md). Returning 0 would not provide hardware acceleration.

You can also build the [Gunyah Alpine guest](GUNYAH.en.md) with `--docker` for guest administrators to run Docker inside Linux. This path remains unverified on the tablet.

For light workloads, the reporter ran `hello-world` with Colima 0.10.3 and QEMU 11.2.0 using TCG software emulation. Startup can take several minutes and containers run slowly. With the Docker CLI installed, try these settings for a new VM.

```sh
brew install colima qemu
colima start --vm-type=qemu --cpu 2 --memory 4 --disk 20
docker --context colima run --rm hello-world
```

## How do smart power-path bypass and charge limits work

PianoStatus reads driver state at login without writing preferences back. Limits are unset (0) or 55–100%. Display treats 0 and 100 alike. A custom value can leave all presets unselected. A limit and manual bypass clear each other. Only accepted requests confirmed by readback are saved. For a valid differing saved value, writable controls and no pending request, select “Restore saved setting · 80%” (value varies) to request it again. Five signed v2.1.0 suites passed on macOS 27.3. The owner confirmed the icon-to-value spacing on the desktop. Both changelogs returned HTTP 200. After cancelling a restart or a restart failure, reopen the panel. If Next Boot is set, select Cancel and verify clearance.

Overview and Power mirror 80%, 85%, 100% and Bypass. Driver confirmation of a standard preset hides the redundant caption. Unavailable, custom or unselected, pending, error and timeout states retain left-aligned detail.

Menu bar readings have compact symmetric margins. “Uncapped · Max 1100 MHz” shows a GPU ceiling. The panel hides empty `--` detail rows and rows without a network interface. A named interface can remain visible at zero traffic. Unknown power is distinct from zero.

Public keyless builds retain 5 V, eligible 9/12 V PD, QC, 9 V PPS, limits and bypass. Desktop defaults to `piano-power-policy=1` with the pump off. With explicit `piano-power-cp=1` and admission, the standard PPS 2:1 source budget is up to 5000 mA. Only Xiaomi’s 5 A → 6 A MiPPS extension needs local `mipps_keys_local.h`, a compatible source and successful authentication for up to 6000 mA. In the keyless OS4 run, `PianoChargePolicy` was active. `PianoChargePump` showed `Present=1`, `Enabled=1`, `Faults=0` and `HwFaultLatched=0` with no `MiPpsKeys` property. These readings do not establish a 6 A contract.

Badges such as `9V PD` or `12V PD` require consistent state. Distinguish opening, switching in CC/CV, stopping, loss and fault, and verified MiPPS, standard PPS and SC8541 fallback. Requests, held limits, inhibition, failure and unknown state cannot prove bypass. Check confirmed manual, limit, thermal and full reasons. Prefer measured input, avoid counting pump ADC twice and separate contract power and signed net battery power.

`Sm8750ThermalHidService` publishes two CPU cluster and GPU temperatures (°C), withdrawing missing samples. `PowerHidService` reports battery temperature (°C), net current (A, positive into the pack) and voltage (V) separately from USB input. A failed sample or charger reset withdraws all three until valid readings return.

At ≤0 °C or ≥52 °C withdraw in emergency. Above 0 and below 15 °C or at 45 to below 52 °C use recoverable thermal bypass. At 42–44.9 °C cap FCC at 1500 mA. Recovery requires 17–43 °C and clearance of reduced float. Manual, CHLS and full holds are separate.

Pack FV = (raw 0x2007 + 3600)/2 mV. Reject above FV +20 mV or at least 4520 mV. At raw ≤4520, exceeding FV −30 mV can trigger thermal bypass. Capability determines 9 V PPS, 12 V fixed PD up to 1.5 A without pump contention, 9 V fixed PD or QC. UI labels cannot prove rail voltage.

Sleep handover attempts to confirm bypass before raising ICL. PD allows up to 3 A or a 1500 mA fallback, SDP 500 mA and bypass at most 1500 mA. Keep sticky `mcaHandoverUnconfirmed` logs. HardwareDiag includes `chargePolicy` conditionally and `inhibitedBy` only for named inhibition. Idle `floorSync` checks the 100 mA baseline. `grouped-list` is diagnostic.

## Why do browser tests report 60 Hz

Boot defaults to 120 Hz. Check active mode (144/120/90/60 Hz) and separate app submissions from panel scans. Safari throttling is one possible explanation.

The five HiDPI modes use these 2× canvases in order 150% `4266x2848` · 175% `3658x2442` · 200% `3200x2136` · 225% `2844x1898` · 250% `2560x1708`. At 200% a full frame at the origin is native and needs no resampling. For 250%, pass logical dimensions to `piano-bench modes 1280x854`. The BOE `35-02-0b` sweep recorded zero underruns, decode errors, SMMU faults and latch timeouts across all five. Check scaler readiness (`sm8750-dpu-scale-ready=Yes`), presentation (`result=shown`) and copy count (`frames-copied=0`) separately. Compare public linear and ordinary LUT builds at equal mode and refresh rate.

## Which settings differ from native macOS

Account and language rows describe the default host recipe. Six tablet region presets set language, locale and time zone separately from installer UI language.

| Setting | Here | Why |
| --- | --- | --- |
| Setup Assistant, Keyboard Setup Assistant | Skipped | So the tablet is usable straight after installation |
| Language, input sources | Simplified Chinese, with Pinyin – Simplified added (ABC stays selected) | Setup Assistant, where you would pick a language, is skipped, so Chinese is the default; change it in System Settings → General → Language & Region and Keyboard → Text Input |
| Automatic login as `admin`, administrator | On | Same as above |
| SecureToken for the account | Not enabled | The default account logs in with the password check only; accounts created in Users & Groups get a software SecureToken (no security chip behind it, see [SECURITY](../SECURITY.en.md)) |
| Lock delay | One extra system profile setting | Without a security chip the system locks the moment the screen turns off; with this setting, locking follows the native delay |
| Background services: watchdogd, mobileactivationd, prngseedd, xprotectd, endpointsecurityd, and modelcatalogd and ModelCatalogAgent, which download Apple Intelligence's models | Off | The first five do harm when they run on this tablet: they keep restarting, keep the programs that call them waiting, or make the kernel fail when they exit. macOS counts every Mac that is not a virtual machine as supporting Apple Intelligence and would download gigabytes of models for a Neural Engine this tablet does not have, so the models are not downloaded and Apple Intelligence's features show their models as unavailable; Spotlight and Siri (`com.apple.campo`), SMB, SSO, and PerfPowerServices work as usual. Touch ID, NFC, cellular and the like run as usual and find no hardware, as on a Mac without it. `image/disabled-jobs` lists each with its reason. An upgrade turns them off at boot too, and turns back on at boot a service that a newer version no longer turns off |
| Screen Sharing | High-performance connections disabled | Avoid incompatible modes |
| AirPlay mirroring | Prefer H.264 (`avc1`) and 4:2:0 | Avoid 4:4:4. Actual negotiation awaits retesting. |

The wallpaper, screen saver, password on wake and Spotlight are the same as on native macOS. Security differences are described in [security](../SECURITY.en.md).

## How to check the version

- In Terminal, run `ioreg -p IODeviceTree -n chosen -r -l`: `system-firmware-version` is the project version and 12-character commit, `firmware-version` the pinned DarwinBoot and UEFI commits.
- `uname -v` prints kernel build information. Use `sw_vers -buildVersion` separately for the Apple build (26C62). Also check the tablet installer’s project version.
- `VERSION` in `/Library/Application Support/xiaomipad-8pro-macos-linux/` records the project version, commit and UTC build date; the same directory holds the notices and licenses of the project and its components (`NOTICE`, `LICENSE`, `LICENSES`, `components`). Like the project's apps and tools, this directory is in `BOOT.BIN` and is replaced by upgrades; to check the kernel actually loaded, use the two items above.

The project version has a single source, `VERSION` at the source root; the commit is the repository's Git commit at build time and does not cover uncommitted local changes. Set `SOURCE_DATE_EPOCH` at build time to fix the build date.

`tools/installer-build` stamps the first 12 hex digits of the full commit into `/etc/installer-board`. `/init` exports `PROJECT_REVISION`. Runtime prefers the nonempty environment value, then `commit` in `release-identity.json` under `ROOT.parent` (12–40 hex digits, first 12 lowercased), then `git`. The packaged installer resolves the short revision offline without a Git checkout. Check project `VERSION`, short revision, full commit and Apple build `26C62` separately. Online installation still downloads release and Apple assets.

## How to collect logs

Report project version, commit, Apple build, installer version, route, layout, keyless reproduction steps, failure stage and sanitized error code. For firmware give only the generation verification status.

- Use `log show --last 10m --style compact`, `sudo dmesg` or inspect `/Library/Logs/DiagnosticReports` and `~/Library/Logs/DiagnosticReports` locally.
- Quote only essential lines around the failure. Remove serials, SSIDs, addresses, identities, accounts, paths and credentials. Keep full logs, collections, stock files, calibration, Apple assets, backups and keyed products private. Never handle a private MiPPS header.
- Use the private channel in [Security](../SECURITY.en.md) for security issues.

## Stock firmware sources

The tablet uses cached files or reads `super`, `modem_a` and `bluetooth_a` read-only, verifying 17 files before publication to `EFI/DARWIN/firmware/current/`. Hosts follow the [complete list](HOW-TO-START.en.md), including `Bluetooth/gngbtfw20.mbn` and `Bluetooth/gngbtnv20.b2e`. `SecParti.cfg` was removed and `--secpart` retired.

`OS3.0.303.0.WPYCNXM` and `OS4.0.6.0.XPYCN` are known profiles. Later OTA files must pass [partition, path, format and size checks](BUILD.en.md#inputs). `COMPLETE` records lengths and SHA-256 digests for the generation and cannot establish provenance. Hardware region selects the Wi-Fi board file. Global `bd_p81gl.elf` has synthetic host coverage only.

A known HyperOS 4.0.6.0 firmware profile does not guarantee older installers can parse `super` LP metadata. Stop until Virtual A/B merge completion is confirmed. After merge, empty `cow` groups and zero-extent `*-cow` placeholders are allowed. Partition attributes are limited to `0x0`, `READONLY` (`0x1`), `UPDATED` (`0x4`) or both (`0x5`). Reject allocated COW or snapshot members including ordinary names in snapshot groups, slot mismatches and invalid flags including disabled and slot-suffixed flags. Never edit `super` by hand.

The sensor pack combines `persist`, SoC attributes and ROM data. Host capture prefers `rom.tar` and uses local configuration only when absent. The 66 OS3 reference records cover only ODM and vendor. The tablet accepts a bound cache or validated live archive. The host can [repair it independently](INSTALL.en.md#upgrade) with unchanged `BOOT.BIN`. On OS4 the tablet loaded a complete 318-entry, 338,483-byte pack from the ESP. The owner confirmed live ambient light, automatic brightness and four-way gravity rotation that pauses with the keyboard cover attached.
