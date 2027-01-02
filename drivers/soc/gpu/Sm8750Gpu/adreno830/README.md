# Adreno830

This driver originated in OnePlus 13T bring-up. For Xiaomi Pad 8 Pro (`piano`), see the [architecture guide](../../../../../docs/ARCHITECTURE.en.md).

A830 (Gen8, chip id `0x44050001`) kernel GPU driver for SM8750. Source-level: every power, SMMU, GMU, command-processor and ZAP step is in this repository; no closed binary is patched. User space talks to it through `../gpu_abi.h`.

## Piano startup

[Sm8750GpuBoard.cpp](../board/Sm8750GpuBoard.cpp) maps upstream knobs to `sm8750-` names. [Desktop builds](../../../../../tools/build) select `sm8750-gpu=2`. Level 1 always stops after S0. Trace defaults to 0, status rows default to 0 at level 2, and interrupt-driven fences default on.

| Stage | Overlay | Work |
| --- | --- | --- |
| S0 | `INPUTS` | board and firmware pins, cmd-db snapshot, SMEM socinfo (SoC 618), speed-bin fuse, level table, vote tables, GMU image |
| S1 | `POWER` | optional AOSS QMP ACD message, host mx/cx votes, `Sm8750GpuPowerOn`, CX_AHB timeouts, `CM3_SYSRESET` recorded |
| S2 | `SECCX` | SCM wait-queue interrupt, `GPU_INIT_REGS`, host CN0 and DDR votes, software fuses recorded |
| S3 | `SMMU` | survey, sACR/sGFSR, CB2/CB0 reset, 710/712, GMU context (CB2), GPU context (CB0, LPAC), aperture |
| S4 | `FWMEM` | CX timer seed (once per boot), GMU DDR blocks, SQE/AQE, ring/memptrs/pwrup |
| S5 | `GMU-HFI` | B1-B8 (at most 3 cold boots), HFI M1-M9, host DDR floor, OOB_GPU, GX confirmation, GMU counters |
| S6 | `CP` | optional LLCC slices, Gen8 hw_init, microcode bases, ring, `CP_SQE_CNTL`, `CP_ME_INIT` |
| S7 | `ZAP` | PAS 13, `CP_SET_SECURE_MODE 0`, GMEM_PROTECT, pwrup list, HWCG, OOB_GPU cleared |
| S8 | `FENCE` | interrupt 332, fences, GMU AO timer, self-test (CP_MEM_WRITE, IRQ or polled fence, the coherence the mappings rely on: V4, V9a, V9b, V9c) |
| S9 | `METAL` | `GpuPublish`: the device starts and the service programs open appears |
| S10 | `DCVS` | power state machine, recovery and the DCVS service thread |

`A830Rings` requests an application switch after 6 ms of desktop contention.
The protected 2 ms turn starts on arrival. Memory diagnostics count PM4
framing at publication and distinguish contention, requests and arrivals.
Surface timings separate queue delay, charging, wiring, mapping and job
scans. SMMU counters track invalidations and status retries.
`machdep.sm8750_gpu_memory` groups TLBI cuts by origin (unmap, release,
purge, evict, rebind) and page span (`<=16`, `17–64`, `65–128`, `129–256`,
`257–512`, `>512`). Each bucket reports cuts, transactions and elapsed
microseconds excluding wake settle. Total TLBI time includes settle.

Submissions hold the GPU awake through `A830PowerState::acquire/release`. The clock is `A830Governor.h`'s: what the work and the
frames the display waits for need, no more; `machdep.sm8750_gpu_busy` shows the time spent at each clock.

## Layout

- `../core/`: what programs see. `GpuDevice` (clients, handles, queues, events, recovery), `GpuScheduler` (which job goes on the ring
  next, what is done, what runs again after a hang), `GpuSpace` (addresses, page tables, TLB), `GpuMemory`, `GpuResidency` (when pages are the GPU's), `GpuUserClient` (IOKit).
- Generation-independent: `NativeAdrenoRing` (one ring), `Firmware`, `Sha256`, the SMMU contexts and the GMU's memory.
- Gen8: `A830Rings` (the four rings, whose turn it is and the switch between them), `A830Smmu`, `A830Gmu`, `A830GmuFirmware`, `A830Hfi`, `A830Votes`,
  `A830Cp`, `A830Zap`, `A830Irq`, `A830Fence`, `A830SelfTest`, `A830Dcvs`, `A830PowerState`, `A830Recovery`, `A830HwInit.h` (generated),
  `A830Regs.h`.
- Orchestration and diagnostics: `Adreno830Start`, `Adreno830Status`, `Adreno830Board.h`, `Adreno830Device.h`.
- SM8750 platform layer: `platform/sm8750/` (power, RPMh, SCM, SoC info, AOSS QMP, LLCC, TSENS).
- [AdrenoPM4](../kits/AdrenoPM4/) encodes PM4 packets for native submissions. [ArmSmmu4K](../kits/ArmSmmu4K/) translates GPU addresses with 4 KiB pages. NativeUfs uses [SmmuTakeover.h](../../../ufs/SmmuTakeover.h).

## Build and tests

- Kernel build: `tools/build` (via `tools/build-support/drivers.py` and `boards/piano/kc-modules.txt`).
- Host tests: `tests/host-tests.toml` (the `gpu-*` entries, ASan/UBSan over the host doubles in `tests/`).
- Board glue and input checks: `drivers/soc/gpu/Sm8750Gpu/board/Sm8750Gpu.cpp`, `drivers/soc/gpu/Sm8750Gpu/board/Sm8750GpuBoard.cpp`, and `sm8750-gpu-inputs.json`.

On `piano` the public build contains no vendor firmware. The private desktop supplies `gen80000_gmu.bin`, `gen80000_sqe.fw`,
`gen80000_aqe.fw` and `gen80000_zap.mbn` from `/Library/Firmware/Adreno830/`. OS3 and OS4 are known profiles.
Later owner files must pass [board checks](../../../../../docs/BUILD.en.md#inputs), including SQE ≥32 KiB, AQE ≥8 KiB,
nonzero version words and a non-overlapping MDT hash for ZAP. PAS 13 authenticated the OS4 ZAP on the BOE tablet.

License: MIT.
