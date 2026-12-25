<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# PianoBootMailbox (`drivers/common/boot-mailbox`)

Cross-reset boot-target mailbox bridging macOS userspace (`PianoStatus.app`, `boot-switch`) with Stage 0 (`boot/stage0/`) via PMIC SDAM2 registers.

## Role

- Publishes `have-fastboot = true` when active (`PianoBootMailbox::start` in `PianoBootMailbox.cpp`).
- Accepts `request-next` values `"macos"`, `"linux"`, `"android"`, `"menu"`, `"fastboot"`, or `"none"`.
- `"fastboot"` writes the PMIC restart reason byte (`PPID 0x071`, reg `0x48`) so the next reset lands directly in Fastboot; other targets update the SDAM2 cross-reset slot read by Stage 0.
- `BootInventory.h` tracks boot inventory metadata.

## Host Tests

Registered in `tests/host-tests.toml`: `boot-mailbox-inventory`.

See [docs/ARCHITECTURE.en.md](../../../docs/ARCHITECTURE.en.md) for the Stage 0 and `UniXNU.efi` boot flow.
