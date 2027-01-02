<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Piano Goodix fingerprint authentication

Experimental Route B (Issue #41) supports only local `sudo` in the owner's GUI session with password fallback. [Native Touch ID (Route C) defaults off](../../docs/FAQ.en.md#why-is-touch-id-missing-from-system-settings-on-piano).

Default and public desktop builds omit the helpers. For personal desktop builds, adding `--fingerprint-helpers` to `tools/build` signs and stages `piano_fpd`, `piano-fp-cli`, `piano_lock_agent` and `pam_piano_fp.so` under `/opt/piano/fingerprint/bin` with installation resources in the parent directory. Staging leaves PAM and authentication disabled. Installation, enrollment and owner opt-in are separate steps.

Authentication requires a separate PianoFingerprint driver enabled by
the boot argument `piano-fp=1`. No on-device authentication or power testing is
claimed. The interface follows [PR 18](https://github.com/mccding/Snapdragon8Elite-Hackintosh/pull/18)
at e28f14af, with the isolated ABI v2 header in this directory.
Lane 2 revision 31575381 supplied the original header. ABI v2 now includes selector 9 for TA unload, selector 10 for native unlock and an extended `bindingStatus` result. ABI v1 drivers are incompatible.

## Trust and limits

The root launchd service is the only normal IOKit client. It checks peer UID,
audit session, console owner and account UUID. Only the configured account receives
the Aqua plist in `~/Library/LaunchAgents`. The agent checks real and effective
UID and account UUID against a root-owned public identity file at startup and
before locking. It exits successfully for other users. It reports lock state
and requests lock before sleep and again after wake when password-on-wake is
enabled. This depends on the login framework's SACLockScreenImmediate symbol.
Keep macOS password-on-wake enabled. There is no HUD or synthetic keyboard.
The resident agent never starts a scan. While the owner's local GUI session is
locked and the agent is reporting state, an explicit `piano-fp-cli bio-unlock`
or `piano_lock_agent --bio-unlock` requests one match. This requires
`piano-fp=1 piano-fp-native=1` and a password-authorized kernel binding.
Cancellation accepted before the broker commits to selector 10 prevents the
call. Once committed, cancel returns `FP_NOT_FOUND` and the selector result stands.
Success means AKS accepted the receipt. This does not install a login bridge
or dismiss the lock screen. The result frame carries the selector's IOReturn
in `value` when called. Unsupported and not-ready return `FP_UNAVAILABLE`,
and a refusal returns `FP_DENIED`. Plain verify and sudo never arm unlock.

Both flags gate `/arm-io/mesa` and the kernel interface. Settings integration remains unverified.
After a nonempty password unlock, complete one enrollment and save within 30 seconds.
“Fingerprint saved. Native unlock unavailable.” means the save succeeded without binding.
The single-use receipt expires after 10 seconds and the AKS token lasts at most 30 seconds.
[Software NVRAM](../../SECURITY.en.md) holds up to ten UID/finger pairs in `/options`
under `sm8750-keystore-fp-bindings` authenticated with `InstallationSecret`.
Replay from Data offers no hardware rollback protection. The first unlock after reboot
requires a password. Persistence across reboot remains unverified on hardware.

Trust extends to the kernel, root broker, console session and owner-extracted
Goodix gfpia QTEE TA. A match must carry a fresh 64-bit operation challenge,
a known finger ID and valid HAT fields. KeyMint MAC verification is unavailable
and the TA may return a zero MAC. There is no Apple SEP attestation, ACM login
bridge, Find My or FileVault bypass, or account password storage.
No Apple executable is modified. For each enrollment, rename, deletion or
policy change, the broker verifies the local console owner's password through
OpenDirectory (`authenticate()` in `piano_fpd.c`). Use only on a trusted prototype.

Root-only `metadata.v1` stores version, UID, flags, finger IDs and names. TA
storage under `qtee-storage` is separate and can contain encrypted templates.
Keep templates, metadata, models and provisioning inputs private. Each Route B PAM request
requires a live scan. Lock and power transitions invalidate operations. Idle
IOKit connections close after 60 seconds. Failure, disabled policy, mismatch,
busy or timeout returns PAM_IGNORE so the existing password stack continues.

Keep `metadata.v1` and `metadata.v1.generation` together. After migration, a missing
or mismatched generation anchor blocks access. This stale metadata check is independent
of NVRAM authentication. Delete requests cancel an active verify and wait for serialized
cleanup, which can time out. After an uncertain enrollment, recovery requires reaching
`DbSave` and reconciling the exact new sensor list before compensating for a failed save.
QTEE wipes the full capacity of released reservations before reuse to reduce repeated
contiguous allocations under memory pressure. The 12 MiB staging area cannot rule out `ENOMEM`.

[Experimental screen-off wake](../../docs/FAQ.en.md#why-is-touch-id-missing-from-system-settings-on-piano)
uses the GPIO85 rising edge through PDC 124 and SPI 667. Check the fingerprint wake counter
with the lid open, sensor powered and ready, and client and controller active. Wake alone
does not start a scan, authenticate or require Route C.

## Build and provision

Run `tests/run.sh` with Clang and sanitizer runtimes. On macOS run
`./build.sh /path/to/output` with the macOS 26.1 SDK. SIGN_IDENTITY defaults
to ad hoc. For Linux use the project's build container with Clang and
`/opt/apple-toolchain/bin/aarch64-apple-darwin-ld` and run
`SDKROOT=/MacOSX26.1.sdk ./build.sh /out`. Linux outputs require signing before
installation. The target must already trust the signed executables and PAM
bundle under its normal code signing policy. Signature verification alone
does not establish publisher trust.

[Tablet provisioning](../../docs/INSTALL.en.md#install-on-the-tablet) can stage four flat
files on new private Data only (`gfpia.mdt`, four-byte `fingerprint_version`, `cap-s-2.bin`
and `mistouch.bin`). The runtime prefers `firmware/gfpia.mdt` and tries flat `gfpia.mdt`
only if absent. If `init/payload-1000.bin` and every other legacy packet are absent,
it synthesizes ten packets in memory from the two models. Partial packet sets fail.
The snapshot neither activates helpers nor satisfies the manual installer or Perl validator.

For `install.sh USER BUILD_DIR ASSETS_DIR none|sudo` prepare a private tree from your own matching firmware
and calibration data. Use the complete TA image and the ten matching Goodix
initialization buffers in the order and sizes in piano_gfpia.c. Stage all 16 files
relative to the asset directory.

- `firmware/gfpia.mdt`
- `init/payload-{1000,1001,1005,1014}.bin`
- `init/payload-1113-{asp,palm}-{0,1,2}.bin`
- `data/vendor_de/0/fpdata/{gf_calibration,gf_fdt_base,gf_module_info_0,gf_otp_info}.so`
- `persist/data/fingerprint_version` (4 bytes)

Only after staging `firmware/gfpia.mdt` and `persist/data/fingerprint_version` do 14
files remain, the ten initialization buffers and four owner data files. Split
fragments do not count toward the 16.

For split PIL files from your own firmware, create the destination directory
first and run the following offline from this directory. Keep the adjacent
`.bNN` files under their original names. Use a complete image directly.
如果自有固件为 PIL 分片，请保留同目录下的 `.bNN` 原名，先创建目标目录，
再从本目录离线运行以下命令。已有完整镜像可直接使用。

```sh
./assemble-mdt.py /path/to/split/gfpia.mdt /path/to/assets/firmware/gfpia.mdt
```

Run `perl validate-assets.pl --report /path/to/assets` offline for a read-only
check. Each relative path gets `OK` or `INVALID` (missing or invalid). Exit
status is zero only if all 16 pass. Without `--report`, validation stops at
the first error and prints the path list only on success. Confirm device and
firmware provenance separately.
Keep staging private and immutable throughout installation. Reinstall requires
the complete staging set and either zero retained assets or all 16 identical
files. The installer never fills gaps in a retained set.

Keep a working root shell and a backup of sudo_local. As the local console owner
choose `none` or `sudo`. The installer accepts only these modes. Both biometric
toggles default to off. PAM and `sudo-on` apply only to Route B. The broker rejects lock enablement and retains
`lock-off` for legacy configurations.

```sh
sudo ./install.sh "$(id -un)" /path/to/output /path/to/assets sudo
fp=/private/var/piano/fingerprint/bin/piano-fp-cli
"$fp" doctor
"$fp" status
"$fp" probe-irq
"$fp" enroll Index
"$fp" verify
"$fp" list
"$fp" sudo-on
```

The installed `"$fp" doctor` pings the broker and reads summary and module metadata. A disabled state can return success. Readiness for live testing does not establish a match. Use the offline Perl command above to validate assets.

Run management commands without sudo. Other commands include `rename FID NAME`,
`delete FID`, `delete-all` (owned records only), `cancel`, `sudo-off` and
`lock-off`. Verify password fallback before closing the recovery shell.
The installer reuses only a complete identical legacy set and the same owner’s data.
The existing owner file must belong to root and have mode 0600.

## Rollback

Install and uninstall stop on setup errors before creating jobs. Once installation starts making changes,
the rollback handler restores sudo_local, stops jobs it started and
removes newly installed files. If a job cannot be unloaded, the installer
keeps the binaries and package state. Resolve the error and rerun uninstall.

To remove enrollments, run `"$fp" delete-all` with the driver and Route C still enabled.
Removal and overwrite revoke bindings before mutation even on failure. Changes while
Route C is off can leave stale bindings. To replace a finger, delete it, unlock with
the password again and re-enroll.
Run `sudo ./uninstall.sh` to remove the installed PAM entries, unload the jobs
and remove their property lists and executables. This also removes the legacy
global LaunchAgent and unloads its label in other active GUI domains. The installer records the
services changed and whether it created sudo_local. Uninstall preserves
subsequent unrelated lines, private assets and biometric state. Remove
`piano-fp-native=1` and `piano-fp=1` separately and revert any optional GPIO wake settings before reboot.

For manual recovery, remove only the following line from sudo_local and
any legacy screensaver or screensaver_new entries under /etc/pam.d.
Then rerun uninstall. Leave the system password rules intact.

```text
auth sufficient /private/var/piano/fingerprint/bin/pam_piano_fp.so
```
