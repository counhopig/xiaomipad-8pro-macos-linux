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
- `"fastboot"` writes the PMIC restart reason byte (`PPID 0x071`, reg `0x48`) so the next reset lands directly in Fastboot; other targets update the SDAM2 cross-reset slot read by Stage 0.
- `BootInventory.h` tracks boot inventory metadata.

## Host Tests

Registered in `tests/host-tests.toml`: `boot-mailbox-inventory`.

See [docs/ARCHITECTURE.en.md](../../../docs/ARCHITECTURE.en.md) for the Stage 0 and `UniXNU.efi` boot flow.
