<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Frequently asked questions

[中文](FAQ.md)

## Which devices are supported

This repository targets the unlocked Xiaomi Pad 8 Pro (`piano`). The tested device has 16 GB of RAM, 512 GB UFS and a BOE panel. Other configurations require separate validation.
Other SM8750 devices cannot be installed directly either. The code keeps the chip's common parts separate from each board's parts; porting to another device means writing that board's parameters and drivers; see [architecture](ARCHITECTURE.en.md) and [contributing](../CONTRIBUTING.en.md).

## Why is Touch ID missing from System Settings on Piano?

On macOS 26C62, the native Settings `device.touchID` contract with AKS and ACM remains unverified. We also cannot authenticate the origin of the Goodix QTEE match result. Native Touch ID (Route C) defaults off. Piano never spoofs Settings or changes FileVault, Find My, ADP or SecureToken for this feature.

Experimental Route B here covers only local `sudo` in the owner's graphical session, such as Terminal. It keeps password fallback. The driver defaults to off (`piano-fp` absent or `piano-fp=0`). To opt in, edit the macOS entry (`id = "macos"`) in `EFI/UniXNU/unixnu.toml`. Preserve the other arguments and set exactly one `piano-fp=1` inside the existing `args` quotes. Add `args = "piano-fp=1"` only if the key is missing. Reboot after changing or removing the token.

Route B requires [owner setup](../userland/fingerprint/README.md) of the broker, private files, PAM, enrollment and `sudo-on`. PianoStatus checks ABI and helper safety, then reads enrollment count and sudo state from a framed summary. This cannot prove a live match. On a provisioned personal device run `/private/var/piano/fingerprint/bin/piano-fp-cli doctor` alone as the owner. Read the state because disabled can exit zero.

**Two private layouts.** [New tablet Data](INSTALL.en.md#install-on-the-tablet) can contain four flat files (`gfpia.mdt`, four-byte `fingerprint_version`, `cap-s-2.bin` and `mistouch.bin`). The runtime synthesizes ten packets from the two models only if all legacy packets are absent. Manual `install.sh` and `validate-assets.pl --report` require the [16 nested files](../userland/fingerprint/README.md#build-and-provision) from one device and firmware. The flat set cannot fill gaps or pass manual validation. Personal desktop builds stage helpers separately. Neither staging nor validation proves a match.

The manual installer accepts only `none` or `sudo`. The broker verifies the local owner's password through OpenDirectory for each enrollment, rename, deletion or policy change.

**Route C.** Both `piano-fp=1 piano-fp-native=1` are required for `/arm-io/mesa` (with default `gIONameKey` `"mesa"`, opcode `0x52` built-in sensor record, and read-only handshake/honest zero-enrolled queries `0x50`/`0x54`/`0x2e`/`0x41`/`0x38`/`0x3a` gated by `com.apple.private.applemesa.allow`) and the kernel interface. Low32 QTEE reservation covers the seven adopted spans (1306.461 MiB) and XNU radix contiguous page lookup, keeping unreserved gaps (`low-gap`, `qdss-gap`, `ramoops`, `eva-lo`, `eva-hi`) strictly denied and skipping at most 32 untouched descriptors. Synthesized init packets unify `cmd 1014` on `GF_GROUP = 0` and frame models as a fixed `1111` request before splitting into three `cmd 1113` packets (errors report sanitized step/size fields only). `KeyStoreStandIn` selector 42 (`kSelVerifyPassword`) is always enabled with 16-slot real-UID backoff isolation; strictly under opt-in native mode with an unlocked bag, no pending grace-period lock, matching `uid`, and unchanged `fSession` snapshot, a nonempty match refreshes the 30 s enrollment window (`fEnrollDeadline`). After unlocking with a nonempty password, complete one enrollment and save within 30 seconds. “Fingerprint saved. Native unlock unavailable.” means the save did not bind. With an authorized binding, the owner’s GUI locked and the agent reporting, `piano-fp-cli bio-unlock` or `piano_lock_agent --bio-unlock` requests [one match](../userland/fingerprint/README.md#trust-and-limits). Success means AKS accepted a single-use receipt within 10 seconds. The token lasts at most 30 seconds. Ordinary verify and sudo never arm it. There is no automatic scan, ACM/login bridge, GUI dismissal, SEP protection or KeyMint MAC verification; end-to-end Settings enrollment and native unlock remain pending completion and live validation.

[/options bindings](../SECURITY.en.md) hold up to ten UID/finger pairs authenticated with `InstallationSecret`. Data replay provides no hardware rollback protection. After each reboot unlock with the password first. Removal and overwrite revoke first, even on failure. Remove enrollments while enabled to avoid stale bindings. Uninstall retains state. Remove the native and driver flags separately. Reboot persistence and live authentication still need hardware verification.

**Experimental screen-off wake.** In the same `args` keep `piano-fp=1`, set `sm8750-sleep=1 sm8750-sleep-fp-gpio=85` and include bit `0x20` in `sm8750-sleep-wake`. Replace the mask once, preserving other sources (default `0x3` becomes `sm8750-sleep-wake=0x23`). Reboot. To revert, restore the old mask and remove the GPIO argument, then reboot. This requires an open lid, a powered ready sensor and an active client and controller. Wake neither scans nor authenticates and needs no native unlock. Hardware verification is pending.

## Will it erase my data, and can I go back to Android

Start with read-only `python3 tools/install preflight` and [preparation](INSTALL.en.md#preparation). Save personal files and this tablet’s matching pre-partition stock set off-device. `OK-BACKUP-VERIFIED` checks only the `gpt.bin` digest and triplet sizes and digests. Verify `table.txt` SHA-256 and provenance separately. There is no built-in complete backup command. Never rely on a later ESP copy.

Never manually flash `installer.img`, `UniXNU.efi` or project images to `boot_a` or `boot_b`, write raw `disk.img` or scratch images to UFS, or replay sparse operations. Host fresh and reinstall stop at preview. [Tablet installation](INSTALL.en.md#install-on-the-tablet) boots RAM. The owner’s 2-second hold approves only the selected UI transaction. EFI confirmation may separately write ESP. Fresh wipes Android data, reinstall wipes macOS and stock restore wipes all systems’ data.

Check that your backup matches the installed Android build. An old GPT and boot triplet cannot restore shared partitions changed by an OTA. See [Restore Android](INSTALL.en.md#restore-android).

## Do I need to compile everything

With a matching stable release, verify the installer image and manifest and assemble online on the tablet. Alternatively verify the [six-file public distribution](BUILD.en.md#option-a-public-components) on Linux for private assembly or build from source. Public components omit Apple assets, proprietary firmware and private keys. Keep linked kernel collections, `BOOT.BIN`, system disks and full bundles private. Standard host assembly, including prebuilt bundles, requires x86_64 Linux and read/write KVM. For the exception, see [experimental offline assembly on aarch64 Linux](BUILD.en.md#apfs-volumes). Mac Fastboot support does not imply Apple Silicon build support.

After host download, a [clean tablet install](INSTALL.en.md#install-on-the-tablet) with six verified embedded files skips GitHub and the menu installer even online. It still needs network access to Apple restore assets and decryption material. Keep the verified image for `fastboot boot installer.img` or later host `update-installer`. Resume and updates may need GitHub.

- Obtain proprietary Apple restore images, SDKs, KDK images and system binaries from Apple under its license terms. The repository excludes these assets. It includes open-source XNU patches and twelve IONetworkingFamily headers (APSL-1.1). See [NOTICE](../NOTICE) for sources and licenses.
- The private kernel collection links GPL-2.0-only Linux drivers with APSL-2.0 XNU and Apple’s own kernel extensions. Do not redistribute that combination. See [NOTICE](../NOTICE) for the files.
- A bundle carries no per-tablet identity (generated at installation), and UEFI/DarwinLoader compute the memory map dynamically from ABL's live device tree on every boot (see [Target memory map](BUILD.en.md#target-memory-map)).

Dynamic memory handling does not make private bundles interchangeable across disk layouts. Follow [preparation](INSTALL.en.md#preparation) for the actual disk. [NOTICE](../NOTICE) records shared configuration and maintenance modules. Review licenses and source obligations per release asset.

## Can I use the App Store and iCloud

Basic Apple Account sign-in works (App Store downloads and iCloud sync remain unverified). The following SEP-dependent features remain unsupported: the **Find My Mac toggle**, Activation Lock (`mobileactivationd` is disabled), FileVault and iCloud Advanced Data Protection (ADP). Basic sign-in was tested on Xiaomi Pad 8 Pro with a valid `EFI/DARWIN/IDENTITY.BIN` (avoid switching away from System Settings during the local password prompt, as nested remote views can lose keyboard focus). Keep a local backup. `KeyStoreStandIn::fvVerify` uses real PBKDF2 to verify local passwords. Without an Apple hardware SEP, `piano` cannot provide SEP-backed `LocalPolicy`, `UIK`/`UCRT` or Device Owner Credentials. There is no persistent hardware NVRAM controller. The reserved `macos_nvram` partition provides none, and `piano-persist.sh` replays only selected variables from Data. This can include `sm8750-keystore-fp-bindings`.

## How do I approve a third-party arm64 app with Gatekeeper?

On a fresh install, **System Settings → Privacy & Security → Open Anyway** can verify the initial administrator’s password. On authentication, macOS can grant the account a software SecureToken. `KeyStoreStandIn` verifies the password with PBKDF2 before passing the result to ACM in software mode (`acm_fastsim=1`). This does not provide hardware SEP protection.

If you upgraded and kept the old Data volume, the initial account may still have `;DisabledTags;SecureToken`. Check the current account in Terminal with `sysadminctl -secureTokenStatus "$(id -un)"`. If it reports `Secure token is DISABLED`, create an administrator in Users & Groups, sign in to that account and confirm that its token is enabled before using Open Anyway.

For a trusted app whose source and integrity you have verified, you can instead remove quarantine from just that app. Replace the example path with the app’s actual path.

```sh
xattr -dr com.apple.quarantine /Applications/Example.app
```

You can install apps by downloading their arm64 versions from the developers' websites, including apps with only an ad-hoc signature. x86 apps do not run.

## Can I connect the tablet directly to my Mac and use my Mac's keyboard and trackpad?

Yes. Install the same open-source app, **Deskflow** or **Input Leap**, on both devices (use arm64 on the tablet). Grant Accessibility and Input Monitoring permissions when prompted. Set the Mac as the server. Add the tablet by its client name to the correct side of the Mac in the screen layout. Set the tablet as the client and connect to the Mac's IP address. Move the pointer across that edge to switch keyboard and pointer control to the tablet.

For local input toggle `PianoTouchKeyboard` in PianoStatus. Choose docked, split or desktop floating mode. Drag the bottom grip to move the floating keyboard. It remembers relative position and stays visible after rotation. Avoid relying on floating mode in protected sessions.

- **LAN** — Connect both devices to the same Wi-Fi or wired network with peer access and enter the Mac's LAN address.
- **Direct USB-C** — Connect a data cable. The desktop build already enables USB Ethernet (NCM) with `sm8750-usb-net=1`, so you can avoid Wi-Fi interference for lower latency. You can assign IPv4 addresses manually on both USB network interfaces using an unused subnet. For example, use `192.168.77.1` on the Mac and `192.168.77.2` on the tablet with subnet mask `255.255.255.0` on both. In this example, enter `192.168.77.1` on the client.

Apple Universal Control does not work out of the box on `piano`. [Apple requires](https://support.apple.com/en-us/102459) supported models on both ends. Sign in to the same Apple Account with two-factor authentication on both devices and turn on Bluetooth, Wi-Fi and Handoff.

## How do I check for and install updates

Apple OTA updates can break the kernel and drivers pinned to `26C62`. Manual OTA remains unsupported. App Store installs and PianoStatus checks run independently.

On fresh installs and at each boot, including ESP-only upgrades, piano sets five values to `false` in `/Library/Preferences/com.apple.SoftwareUpdate.plist`. They cover automatic downloads (`AutomaticDownload`), macOS upgrades (`AutomaticallyInstallMacOSUpdates`), system data (`ConfigDataInstall`), critical security updates (`CriticalUpdateInstall`) and Background Security Improvements (`SplatEnabled`, RSR). Security fixes may go unapplied.

Inspect both files with `plutil -p`, quoting paths with spaces. In `/Library/Managed Preferences/com.apple.SoftwareUpdate.plist`, piano adds `AutomaticCheckEnabled` to the five keys. On macOS 27.3 (`26C62`), CFPreferences reported all six as forced and false. Apple force-enrolls `autoCheckForUpdates` at boot and removes the ordinary `AutomaticCheckEnabled` default. Consequently, `softwareupdate --schedule` may still report checking on even with downloads and installation disabled. The standard XML1 managed file and `uchg` flag passed cross-reboot and `ManagedClient` verification with no `cfprefsd` plist errors.

At boot, piano sets the immutable flag (`uchg`) to prevent ManagedClient from deleting the file. Check it with `ls -lO "/Library/Managed Preferences/com.apple.SoftwareUpdate.plist"`. Piano recognizes its XML by exact bytes, including whitespace. An identical copy is treated as piano’s own. Opt out before deploying a replacement policy.

While suppression is active, piano also conditionally disables `system/com.apple.softwareupdated` and per-user `com.apple.SoftwareUpdateNotificationManager` (recorded in `/private/var/db/piano-macos-update-jobs`) and clears stale update offers and Software Update FollowUp badge state to prevent background scans and the System Settings badge. `/etc/hosts` is untouched, so MobileAsset fonts, dictionaries, linguistic data, the trust store and the App Store keep working; `softwareupdate` CLI lookups pause until you opt out.

To opt out, run `sudo touch /private/var/db/piano-allow-macos-updates` and reboot. This removes piano’s unchanged managed file, re-enables the Software Update jobs recorded in the marker, and stops reapplying defaults. Custom policies and unrelated user-disabled jobs remain intact. Previous values are not restored. Adjust Software Update settings yourself. To reapply piano’s policy, run `sudo rm /private/var/db/piano-allow-macos-updates` and reboot.

PianoStatus compares its build version from root `VERSION` with the highest eligible version in both changelogs on main. Ties favor installed-version coverage, entry count and then language preference. Checks normally run daily or on demand. A restart is optional when an update target exists.

The tablet installer checks GitHub release assets separately. After refreshing it, restart and re-enter “Install and update”. Only the same macOS build with compatible scan, APFS checkpoint, owner data and hook supports local update. Use [host upgrade](INSTALL.en.md#upgrade) for missing scans, trials or cross-build changes. Across builds the host verifies disjoint space and uses `blkstream` to install System/Preboot beside the old volumes while preserving Data. Never downgrade. Host `update-installer` can add a missing entry. Installer Wi-Fi downloads are separate from [experimental SSH OTA](WIFI-OTA-DESIGN.en.md) with `write_provider=unsupported` and `trial=NULL`.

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
- **Wi-Fi scans work but downloads fail**. Check DHCP, DNS and access to Apple restore files and decryption material without portal redirects. Clock HEAD tries `www.apple.com.cn` first, then `www.apple.com` with embedded components or `github.com` otherwise. Check GitHub for missing bundles, menu provisioning or updates. A damaged embedded set stops installation. A stock RTC can start in 1970. The installer then [checks HTTPS time twice](ARCHITECTURE.en.md#ram-installer), requiring full TLS validation on the second request. Keep the unconfirmed marker and retry the connection. The tested device synced from RTC. A Wi-Fi release download starting in 1970 remains untested on hardware.
- If the failure stage is unclear, run read-only preflight first. `inspect` boots RAM. See [the tablet does not boot](INSTALL.en.md#the-tablet-does-not-boot).
- **Interrupted installation**: preserve the work directory and logs. See [recovery](INSTALL.en.md#installation-stopped-midway).
- Never use recursive `chmod`. Check Android success and retries separately from the [boot guard](ARCHITECTURE.en.md). Preserve `EFI/DARWIN/BOOT.PREV.BIN` and `EFI/DARWIN/BOOT.PREV.ID` and all firmware including `previous/`, `update.new/` and `update.old/`. Rotation is conditional. Only compatibility with a matching 64-hex root hash permits attempts 3–4. Otherwise two unconfirmed attempts pause automatic boot. Never clear attempts as a repair.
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

See [hardware status](../README.en.md#hardware-support-status). If HardwareDiag finds no peripheral, check the connection and driver. Desktop enables internal cameras and flash (`sm8750-camera=5`, `sm8750-torch=2`). A passing readiness check does not confirm video output or flash operation. Wi-Fi reserves 16 control TX cookies and 4 TCL slots for EAPOL/EAP handshakes; use read-only `sysctl machdep.sm8750_wifi_txstats` to inspect stalls, and default-off `sm8750-wifi-peerflush=1` for teardown A/B testing. Bluetooth H4 registered, with pairing and audio streaming still untested. IR transmission and the Hexagon NPU remain unsupported. Stylus telemetry does not publish a pen device. On-device validation of Metal 4 and ICB continues.

**Experimental USB-C DisplayPort** defaults on. If boot is disrupted, **unplug the dock or adapter first** and boot normally. Only with authorization and an original `EFI/UniXNU/unixnu.toml` backup, edit the `id = "macos"` entry. Preserve other arguments and replace or add the DP token inside the single `args` value so exactly one `sm8750-dp=0` remains. Add `args = "sm8750-dp=0"` only if absent. This workaround awaits hardware retest. Keep KC and Project matched.

Display wake does not prove full system sleep or external monitor support. In stable DarkWake at least 45 seconds after sleep entry, fresh power button, lid-open or physical keyboard input can still trigger full wake. Charging supervision prevents idle sleep. CPU turbo is limited on the first sample at or above 94°C. Neither [GPIO85 wake](FAQ.en.md#why-is-touch-id-missing-from-system-settings-on-piano) nor cancellation before suspend counts as a completed sleep test.

`PianoBacklight` clamps zero nits to the lowest visible level on `piano`. TurnipMetal’s memoryless pool keeps idle buffers for 15 s and drains under memory pressure. After display wake, the driver relearns stale matrix references to prevent phantom taps from residual pressed frames (#34). Stylus scanning is off by default (`piano-touch-stylus=0`). On BOE panels, enabling scanning lets the driver post mouse events when the pen service is active. Full native HID Pen support remains unverified on hardware.

The 0.11.0 AirDrop transfers were upstream results. AirDrop preparation includes checking the `en0` parent, preparing the AirLink TX pool and defaulting to `PINPairingAirDrop = 0`. End-to-end transfers on `piano` remain unverified. CSOT and Global hardware each need separate qualification.

[TurnipMetal](METAL.en.md) 1.1.0 uses GPU ABI 2. Registration of 361 ordinary and 4 intentional fault cases does not establish hardware passes. The desktop ships `piano-bench modes`. See also [standalone tests](../userland/bench/README.en.md).

VideoToolbox has an 8K HEVC observation and a client-controlled low-latency rate-control path. 8-bit encoding allows up to 8192 pixels per side within a macroblock budget equivalent to 8192×4352. P010 tests cap at 4096×2176. Up to 16 sessions share the budget. Neither 16 full-rate sessions nor 8K60 follows. HEIC tiles support decode only.

## Can I run Docker on the tablet

This port does not support Docker Desktop. [Row-hj reported in #44](https://github.com/counhopig/xiaomipad-8pro-macos-linux/issues/44) that on 2.0.0 (`7dcc47c9e391`) with macOS 27.3, Docker Desktop 4.103.0 exited during its compatibility check when querying `kern.hv_support` returned `unknown oid`. [Stock Gunyah runs at EL2 and XNU at EL1](ARCHITECTURE.en.md). Returning 0 would not provide hardware acceleration.

Use a separate disposable arm64 Linux builder for the [Gunyah Alpine guest](GUNYAH.en.md). Optional `--docker` provides rootful Docker inside the guest. Stage 16 read-only sharing has separate hardware evidence. End-to-end Docker remains unverified.

For light workloads, the reporter ran `hello-world` with Colima 0.10.3 and QEMU 11.2.0 using TCG software emulation. Startup can take several minutes and containers run slowly. With the Docker CLI installed, try these settings for a new VM.

```sh
brew install colima qemu
colima start --vm-type=qemu --cpu 2 --memory 4 --disk 20
docker --context colima run --rm hello-world
```

## How do smart power-path bypass and charge limits work

PianoStatus reads state at login. Limits are 0 (unset) or 55–100%. The display treats 0 and 100 alike. Select 80%, 85%, 100% or bypass. Manual bypass and limits clear each other. Only confirmed readback is saved. Restore a differing saved setting manually when writable with no pending request. Unknown power differs from zero.

Public builds default to pump off and retain 5 V, eligible 9/12 V PD, QC, 9 V PPS, limits and bypass. Earlier private measurements cannot establish current performance. The bounded initial 5 V MiPPS probe, CC/CV transition changes and dynamic `probe-os4` detection for unlisted firmware below passed host tests; Xiaomi 67 W charge-pump paths still await hardware retest.

Badges such as `9V PD` or `12V PD` require consistent state. Distinguish opening, switching in CC/CV, stopping, loss and fault, and verified MiPPS, standard PPS and SC8541 fallback. Requests, held limits, inhibition, failure and unknown state cannot prove bypass. Check confirmed manual, limit, thermal and full reasons. Prefer measured input, avoid counting pump ADC twice and separate contract power and signed net battery power.

`Sm8750ThermalHidService` publishes two CPU cluster and GPU temperatures (°C), withdrawing missing samples. `PowerHidService` reports battery temperature (°C), net current (A, positive into the pack) and voltage (V) separately from USB input. A failed sample or charger reset withdraws all three until valid readings return.

At ≤0 °C or ≥52 °C withdraw in emergency. Above 0 and below 15 °C or at 45 to below 52 °C use recoverable thermal bypass. At 42–44.9 °C cap FCC at 1500 mA. Recovery requires 17–43 °C and clearance of reduced float. Manual, CHLS and full holds are separate.

Pack FV = (raw 0x2007 + 3600)/2 mV. Reject above FV +20 mV or at least 4520 mV. At raw ≤4520, exceeding FV −30 mV can trigger thermal bypass. Capability determines 9 V PPS, 12 V fixed PD up to 1.5 A without pump contention, 9 V fixed PD or QC. UI labels cannot prove rail voltage.

After a transient bus fault, the driver first withdraws the charging request. If rollback succeeds, it can try 500 mA once after a 10 s backoff and three fresh stable reviews. Hard or repeated faults require a confirmed disconnect. See `FirstBusFault` for the initial readings.

Sleep handover attempts to confirm bypass before raising ICL. PD allows up to 3 A or a 1500 mA fallback, SDP 500 mA and bypass at most 1500 mA. Keep sticky `mcaHandoverUnconfirmed` logs. HardwareDiag includes `chargePolicy` conditionally and `inhibitedBy` only for named inhibition. Idle `floorSync` checks the 100 mA baseline. `grouped-list` is diagnostic.

For unlisted ADSP firmware, `ProfileSource` in `PianoChargePolicy` starts as `none` and remains at `State=idle`, `Reason=firmware` and `Supervised=0` while the probe is incomplete, `ambiguous`, errored or `os3-candidate` (only the OS4 property table is implemented). Only two consistent, error-free `os4-candidate` rounds on a fresh connected PD sink snapshot with an empty inbox promote the boot session to `probe-os4` and refresh UCSI to fetch the source list, keeping all hardware fault guards, thermal ceilings and MiPPS key gating unchanged. Once identified, `probe-os4` persists across unplug/replug, non-PD attachments and sleep wake for that boot; any later clean, error-free contradictory round revokes it immediately and locks it back to `none`.

## Why do browser tests report 60 Hz

Boot defaults to 120 Hz. Check active mode (144/120/90/60 Hz) and separate app submissions from panel scans. Safari throttling is one possible explanation.

## Which settings differ from native macOS

Account and language rows describe the default host recipe. Six tablet region presets set language, locale and time zone separately from installer UI language.

| Setting | Here | Why |
| --- | --- | --- |
| Setup Assistant, Keyboard Setup Assistant | Skipped | So the tablet is usable straight after installation |
| Language, input sources | Simplified Chinese, with Pinyin – Simplified added (ABC stays selected) | Setup Assistant, where you would pick a language, is skipped, so Chinese is the default; change it in System Settings → General → Language & Region and Keyboard → Text Input |
| Automatic login as `admin`, administrator | On | Same as above |
| SecureToken for the account | Software only | On fresh installs, the initial administrator can receive a software SecureToken on authentication, just like accounts created in Users & Groups. There is no hardware SEP protection (see [SECURITY](../SECURITY.en.md)). |
| Lock delay | One extra system profile setting | Without a security chip the system locks the moment the screen turns off; with this setting, locking follows the native delay |
| Background services: watchdogd, mobileactivationd, prngseedd, xprotectd, endpointsecurityd, and modelcatalogd and ModelCatalogAgent, which download Apple Intelligence's models | Off | The first five do harm when they run on this tablet: they keep restarting, keep the programs that call them waiting, or make the kernel fail when they exit. macOS counts every Mac that is not a virtual machine as supporting Apple Intelligence and would download gigabytes of models for a Neural Engine this tablet does not have, so the models are not downloaded and Apple Intelligence's features show their models as unavailable; Spotlight and Siri (`com.apple.campo`), SMB, SSO, and PerfPowerServices work as usual. Native Touch ID remains off. Goodix uses the separate owner path. `image/disabled-jobs` lists each with its reason. An upgrade turns them off at boot too, and turns back on at boot a service that a newer version no longer turns off |
| Screen Sharing | High-performance connections disabled | Avoid incompatible modes |
| AirPlay mirroring | Prefer H.264 (`avc1`) and 4:2:0 | Avoid 4:4:4. Actual negotiation awaits retesting. |

The wallpaper, screen saver, password on wake and Spotlight are the same as on native macOS. Security differences are described in [security](../SECURITY.en.md).

## How to check the version

- In Terminal, run `ioreg -p IODeviceTree -n chosen -r -l`: `system-firmware-version` is the project version and 12-character commit, `firmware-version` the pinned DarwinBoot and UEFI commits.
- `uname -v` prints kernel build information. Use `sw_vers -buildVersion` separately for the Apple build (26C62). Also check the tablet installer’s project version.
- `VERSION` in `/Library/Application Support/xiaomipad-8pro-macos-linux/` records the project version, commit and UTC build date; the same directory holds the notices and licenses of the project and its components (`NOTICE`, `LICENSE`, `LICENSES`, `components`). Like the project's apps and tools, this directory is in `BOOT.BIN` and is replaced by upgrades; to check the kernel actually loaded, use the two items above.

The project version has a single source, `VERSION` at the source root; the commit is the repository's Git commit at build time and does not cover uncommitted local changes. Set `SOURCE_DATE_EPOCH` at build time to fix the build date.

## How to collect logs

Report project version, commit, Apple build, installer version, route, layout, keyless reproduction steps, failure stage and sanitized error code. For firmware give only the generation verification status.

- Use `log show --last 10m --style compact`, `sudo dmesg` or inspect `/Library/Logs/DiagnosticReports` and `~/Library/Logs/DiagnosticReports` locally.
- Quote only essential lines around the failure. Remove serials, SSIDs, addresses, identities, accounts, paths and credentials. Keep full logs, collections, stock files, calibration, Apple assets, backups and keyed products private. Never handle a private MiPPS header.
- Use the private channel in [Security](../SECURITY.en.md) for security issues.

## Stock firmware sources

The tablet uses cached files or reads `super`, `modem_a` and `bluetooth_a` read-only, verifying 17 files before publication to `EFI/DARWIN/firmware/current/`. Hosts follow the [complete list](HOW-TO-START.en.md), including `Bluetooth/gngbtfw20.mbn` and `Bluetooth/gngbtnv20.b2e`. `SecParti.cfg` was removed and `--secpart` retired.

`OS3.0.303.0.WPYCNXM` and `OS4.0.6.0.XPYCN` are known profiles. Later OTA files must pass [partition, path, format and size checks](BUILD.en.md#inputs). `COMPLETE` records lengths and SHA-256 digests for the generation and cannot establish provenance. Hardware region selects the Wi-Fi board file. Global `bd_p81gl.elf` has synthetic host coverage only.

Stop until OTA is fully merged. Never edit `super` manually. See [firmware checks](BUILD.en.md#inputs).

The sensor pack combines `persist`, SoC attributes and ROM data. Host capture prefers `rom.tar` and uses local configuration only when absent. The 66 OS3 reference records cover only ODM and vendor. The tablet accepts a bound cache or validated live archive. The host can [repair it independently](INSTALL.en.md#upgrade) with unchanged `BOOT.BIN`. On OS4 the tablet loaded a complete 318-entry, 338,483-byte pack from the ESP. The owner confirmed live ambient light, automatic brightness and four-way gravity rotation that pauses with the keyboard cover attached.
