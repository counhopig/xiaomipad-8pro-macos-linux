<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Sm8750Video (`drivers/soc/video`)

Iris VPU 3.5 hardware video decode and encode driver for SM8750 (`piano`), serving zero-copy VideoToolbox sessions through `userland/video-service/` (`Sm8750VideoService.bundle`).

## Role

- The OS3 and OS4 pins identify known images. Other owner images still require size and ELF/MDT validation, including a hash segment clear of the headers and load segments. PAS 9 always applies. On `OS4.0.6.0.XPYCN` the keyless desktop used the 2,413,256-byte owner file with the expected SHA-256. The VideoToolbox native V11 AVC/HEVC/VP9/AV1 probe returned 0.
- Brings up Iris VPU 3.5 (`vpu35_4v.mbn`, PAS 9 authentication) with SMMU isolation, HFI command/response queues, and power collapse/resume cycles.
- Supports AVC (H.264), HEVC, VP9 and AV1 decode and multi-session AVC/HEVC encode. HEIC tiles support decode only.
- VideoToolbox lets clients request low-latency rate control and selects a codec level for the stream. Tested 8-bit encode geometry allows up to 8192 per side within the 8192×4352 macroblock budget. P010 tests cap at 4096×2176 (or portrait equivalent).
- `VideoLoad.h` admits up to 16 sessions sharing per-frame capacity equivalent to two 8192×4352 frames and throughput equivalent to 7680×4320 at 60 fps. Earlier piano 8K HEVC use does not demonstrate 8K60 or 16 full-rate encodes.
- The VT host wakes workers and waits before teardown, propagates close errors and releases retained surfaces. Check concurrent close/reopen, sleep and IOSurface ownership separately.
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

Geometry and admission tests run on the host. For device results record codec, bit depth, resolution, latency, frame rate, drops and concurrency. Retest Core Image and `CVMetalTextureCache` with the matched TurnipMetal build.

See [docs/ARCHITECTURE.en.md](../../../docs/ARCHITECTURE.en.md) for system context.
