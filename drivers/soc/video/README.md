<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Sm8750Video (`drivers/soc/video`)

Iris VPU 3.5 hardware video decode and encode driver for SM8750 (`piano`), serving zero-copy VideoToolbox sessions through `userland/video-service/` (`Sm8750VideoService.bundle`).

## Role

- Brings up Iris VPU 3.5 (`vpu35_4v.mbn`, PAS 9 authentication) with SMMU isolation, HFI command/response queues, and power collapse/resume cycles.
- Supports H.264, HEVC, and AV1 decode, multi-session encode, 16-session macroblock budgeting, and HEIC tile decoding.
- Publishes aligned `IOSurfaceAllocSize` attributes and concise level-6 lifecycle logging with a failure diagnostic ring.

## Boot Arguments & Defaults

| Boot arg | Default | Purpose |
| --- | --- | --- |
| `sm8750-video` | `6` (desktop via `tools/build`; `0` skips probe) | Progressive bring-up level (`1..6`) |
| `sm8750-video-vt` | `1` (desktop via `tools/build`; `0` off) | Enable VideoToolbox service integration |
| `sm8750-video-cc` | `1` | Enable video clock-controller handling |
| `sm8750-video-carveout` | `0` | Request a read-only survey of the first 32 bytes at firmware carveout 0x9c300000 |
| `sm8750-video-unload` | `1` at level `4`, else `0` | Unload firmware after level-4 check |

## Key Files

- `Sm8750Video.cpp`, `VideoBringup.h`, `VideoHfi.h`, `VideoFirmware.h`, `VideoPower.h`, `VideoRpmh.h`, `VideoSmmu.h`, `VideoIrq.h` — VPU bring-up and transport.
- `VideoSession.h`, `VideoEncSession.h`, `VideoEncGeometry.h`, `VideoGeometry.h`, `VideoBuffers.h`, `VideoZeroCopy.h`, `VideoArena.h` — session and zero-copy buffer management.
- `VideoDiagnostics.h`, `VideoSurvey.h`, `VideoStreamState.h`, `VideoHw.h`, `vt/` — diagnostics and VideoToolbox integration.

## Host Tests

Registered in `tests/host-tests.toml`: `video-service-info`, `video-bringup`, `video-zerocopy`, `video-encode`, `video-irq`, `video-vt-paravirt`.

See [docs/ARCHITECTURE.en.md](../../../docs/ARCHITECTURE.en.md) for system context.
