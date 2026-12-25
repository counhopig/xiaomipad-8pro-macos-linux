<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# NativeUfs (`drivers/soc/ufs`)

Qualcomm UFS host controller driver for SM8750 (`piano`), backing the persistent macOS system disk and exposing read-only/read-write firmware partition access for sibling drivers.

## Role

- Manages UFS host bring-up, command queue, reset, and failure rollback (`HostLifecycle.h`).
- Uses per-bank SMMU ASID translation (`SmmuTakeover.h`), 150 ms Auto-Hibern8 (`AHIT=0xc96`), and hardware-coherent DMA.
- Built under split `ufs-ro` / `ufs-rw` cache groups (`tools/build-support/drivers.py`).

## Boot Arguments & Defaults

| Boot arg | Default | Purpose |
| --- | --- | --- |
| `data-persist` | `0` (range `0..2`) | Persistent Data store mode |
| `native-ufs-root` | unset | Root volume selection mode |
| `native-ufs-suspend` | `0` | `1` enables UFS suspend path |
| `native-ufs-gdsc-sleep` | `0` | `1` enables GDSC sleep during suspend |
| `native-ufs-suspend-cancel` | `0` | `1` exercises suspend cancellation |
| `native-ufs-suspend-abort-test` | `0` | Diagnostic suspend abort hook |
| `native-ufs-perf` / `native-ufs-diagnostics` | unset | Performance / diagnostic controls |
| `native-ufs-fault-test` | `0` | `1` registers fault-injection test hook |

## Key Files

- `NativeUfs.cpp`, `Piano.h` — main kext and board configuration.
- `HostLifecycle.h`, `UfsReset.h`, `UfsSleepClocks.h`, `UfsAsyncQueue.h`, `UfsCpuQos.h` — lifecycle, power, and queue control.
- `SmmuTakeover.h`, `RootLayout.h`, `RootTransportLayout.h`, `RootCommands.h`, `RootQueue.h`, `RootPower.h`, `RootUnmap.h`, `RootDiagnostics.h`, `TransferPoll.h` — root-store transport and SMMU handover.

## Host Tests

Registered in `tests/host-tests.toml`: `ramblock-data-unmap`, `ufs-host-lifecycle`, `ufs-root-publication`, `ufs-sleep-clocks`, `ufs-smmu-takeover`, `ufs-async-queue`, `ufs-fault-test-gate`, `ufs-reset`, `ufs-auto-hibern8`, `ufs-coherent-dma`.

See [docs/ARCHITECTURE.en.md](../../../docs/ARCHITECTURE.en.md) for system context.
