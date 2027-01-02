<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# PianoBootMailbox (`drivers/common/boot-mailbox`)

Cross-reset boot-target mailbox bridging macOS userspace (`PianoStatus.app`, `boot-switch`) with Stage 0 (`boot/stage0/`) via PMIC SDAM2 registers.

## Role

- Publishes `have-fastboot = true` when active (`PianoBootMailbox::start` in `PianoBootMailbox.cpp`).
- Root or the active console user can request `macos`, `linux` (`ubuntu`),
  `android`, `menu`, `fastboot` (`bootloader`) or `none`. The last clears
  pending requests including a pending Fastboot reason. Power-off also
  attempts to cancel that reason.
- The same privilege applies to `clear-attempts=true`. Clear the guard
  first, then acknowledge a configured trial. An ACK failure still returns
  failure. SDAM offsets are request 0x50, stage 0x4b and trial 0x45.
- For `"fastboot"`, the mailbox first calls the kernel KPI
  `_sm8750_prepare_fastboot()` to mark the restart in progress. On success
  it clears the SDAM request and writes the PMIC restart reason byte
  (`PPID 0x071`, reg `0x48`) for the next reset. Other targets update the
  SDAM2 cross-reset slot read by Stage 0.
- If reboot fails after `boot-switch next fastboot`, the CLI attempts to
  clear its request only if the mailbox was initially empty and still
  shows Fastboot. It leaves pre-existing and unverified requests intact.
- `BootInventory.h` tracks boot inventory metadata.

## Read-only OTA status

On macOS, `boot-switch --ota-status` prints JSON from the same per-read
`ota-status` dictionary that `preflight.py status` reads via ioreg. A missing
service, unreadable guard or invalid SDAM pair leaves no usable snapshot.
The guard must report healthy with a normal restart reason. `attempts` is the
larger of the macOS and BOOT.BIN counts. `selector` uses Stage 0 target IDs
(zero means none), with Fastboot reported separately. A trial token remains
visible even after acknowledgement until the installer clears it.

The PREV threshold also occurs on a second primary attempt. Login can clear
both counts. Neither counter identifies the running bundle. The mailbox
caches two independent, optional OSData records at startup. It omits a
missing or malformed record without changing the other.

| Device tree property | `ota-status` key | Size | Observation |
| --- | --- | --- | --- |
| `/chosen/piano-ota-v1` | `boot_evidence` | 96 bytes | Loader source, loaded bundle, ESP identity, VERSION claim and probes |
| `/chosen/piano-ota-prev-v1` | `prev_boot_evidence` | 48 bytes | PREV probe and optional measurement |

The PREV record uses the byte layout of `DARWIN_OTA_PREV`.

| Byte offsets | Encoding |
| --- | --- |
| 0 | Version 1 |
| 1 | Probe as in OTA v1 (0 unknown, 1 absent, 2 present, 3 compatible) |
| 2 | Bit 0 marks a valid measurement. Bit 1 indicates reuse of the loaded digest and requires bit 0. Other bits are zero. |
| 3–7 | Reserved, all zero |
| 8–15 | Little-endian unsigned byte count, positive for a valid measurement |
| 16–47 | Raw SHA-256 digest |

With bit 0 clear, the count and digest must both be zero. The probe can
still report a compatible ID even when measurement failed.

Wi-Fi preflight reports `prev_bytes`, lowercase `prev_sha256` and
`prev_reused_loaded` for this record. A streamed measurement yields
`false` for reuse and a reused measurement yields `true`. All three
values are null when unmeasured. Older loaders omit the record and
preflight omits all three keys. The original `prev_probe` still comes
from `boot_evidence`.

These boot-time observations cannot establish the installed generation,
known-good state or recovery readiness. Preflight blocks verification
without those inputs and continues to report writes as unsupported.

`boot-switch --ota-status` reports `write_provider=unsupported`. A reused measurement can be reported but cannot satisfy independent PREV verification. See the Wi-Fi OTA design in [English](../../../docs/WIFI-OTA-DESIGN.en.md) or [中文](../../../docs/WIFI-OTA-DESIGN.md).

## Host Tests

Registered in `tests/host-tests.toml`: `boot-mailbox-inventory`. See also the [boot-switch status tests](../../../tests/boot/test_boot_switch.py).

See [docs/ARCHITECTURE.en.md](../../../docs/ARCHITECTURE.en.md) for the Stage 0 and `UniXNU.efi` boot flow.
