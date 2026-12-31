<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# NativeUfs (`drivers/soc/ufs`)

SM8750 host controller and bounded macOS store for piano. Firmware consumers use `native_ufs_part_find` and `native_ufs_part_read` for discovery and reads only.

## Role

- Manages UFS host bring-up, command queue, reset, and failure rollback (`HostLifecycle.h`).
- Uses per-bank SMMU ASID translation (`SmmuTakeover.h`), 150 ms Auto-Hibern8 (`AHIT=0xc96`), and hardware-coherent DMA.
- `ufs-ro` and `ufs-rw` are build cache groups. Persistent store writes require the Apple APFS partition type, exact `macos` label and verified range. Nonpersistent builds disable writes.
- Follow GPT validation in [RootLayout.h](RootLayout.h), the store in [NativeUfs.cpp](NativeUfs.cpp) and command submission in [RootCommands.h](RootCommands.h). [EspNextLayout.h](EspNextLayout.h) checks immutable snapshots in host tests only and grants no live ESP write access.

## Boot Arguments & Defaults

| Boot arg | Default | Purpose |
| --- | --- | --- |
| `data-persist` | `0` (range `0..2`) | Persistent Data store mode |
| `native-ufs-root` | 0 (desktop 1) | Root volume selection |
| `native-ufs-suspend` | 0 (desktop 1) | Enable suspend |
| `native-ufs-gdsc-sleep` | `0` | `1` enables GDSC sleep during suspend |
| `native-ufs-suspend-cancel` | `0` | `1` exercises suspend cancellation |
| `native-ufs-suspend-abort-test` | `0` | Diagnostic suspend abort hook |
| `native-ufs-perf` / `native-ufs-diagnostics` | unset | Performance / diagnostic controls |
| `native-ufs-fault-test` | `0` | `1` registers fault-injection test hook |

## Key Files

- `NativeUfs.cpp`, `Piano.h` — main kext and board configuration.
- `HostLifecycle.h`, `UfsReset.h`, `UfsSleepClocks.h`, `UfsAsyncQueue.h`, `Sm8750CpuQos.h` — lifecycle, power, and queue control.
- `SmmuTakeover.h`, `RootLayout.h`, `RootTransportLayout.h`, `RootCommands.h`, `RootQueue.h`, `RootPower.h`, `RootUnmap.h`, `RootDiagnostics.h`, `TransferPoll.h` — root-store transport and SMMU handover.

## Host Tests

Registered in `tests/host-tests.toml`: `ramblock-data-unmap`, `ufs-host-lifecycle`, `ufs-root-publication`, `ufs-sleep-clocks`, `ufs-smmu-takeover`, `ufs-async-queue`, `ufs-fault-test-gate`, `ufs-reset`, `ufs-auto-hibern8`, `ufs-coherent-dma`.

See [docs/ARCHITECTURE.en.md](../../../docs/ARCHITECTURE.en.md) for system context.
