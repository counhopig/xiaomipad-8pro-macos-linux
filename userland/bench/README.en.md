<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
[中文](README.md)

`piano-bench cpu 5 8` runs one thread, then eight threads, and reports millions of dependent integer iterations per second (higher is better). This is a microbenchmark, not a general CPU score. Workers start together and print a checksum to retain the workload.

On macOS with the updated Metal probe, run `/opt/piano/libexec/piano-metal-probe fp32` to measure FP32 arithmetic throughput. It checks every output from five warmup and five timed rounds before printing results. Each multiply-add counts as two operations. `gflops` uses Metal GPU time. `commit_wait_ms` measures elapsed host time from submission until the wait returns. The result applies only to this compute kernel.

Run `python3 userland/bench/build.py OUTPUT` in the pinned project container with `MACOS_SDK`, `LD` (`/opt/apple-toolchain/bin/aarch64-apple-darwin-ld`) and `SIGNER` (`/usr/local/bin/rcodesign`). The Linux target needs aarch64 glibc headers and libraries (Ubuntu packages `libc6-dev-arm64-cross` and `linux-libc-dev-arm64-cross`). Clang discovers the cross GCC toolchain under `/usr`. Outputs are macOS arm64e, Linux aarch64 and `cdhash.txt`. Pass that 20-byte SHA-256 CodeDirectory digest to the existing `trust_bundle` to merge with the original trust cache. Both targets use Clang 21 and `-O2`. Native Ubuntu can also build with `gcc -O2 -pthread piano-bench.c -o piano-bench`; do not treat GCC versus Clang as an identical-compiler comparison.

`piano-bench freq` reads Sm8750Thermal SCMI readback levels or Linux cpufreq sysfs. These are firmware-reported levels, not instantaneous clock measurements.

`kern.piano_cpu.mode` 0 restores boot level, 1 selects fixed, 2 governs by default. Fixed zero requests the allowed maximum. Cap zero adds no user limit. `cpu<d>-ceiling-khz` includes thermal and mode constraints and `-cap-khz` shows user or low-power limits.

Fast context-switch updates use wall and frequency-scaled demand, targeting 80% with 90% wall saturation. Interactive and 200 ms input floors respect symmetric firmware rate limits. Without fast switching fall back to mode 0. Observe `cpu<d>-demand-khz`, `-csw-updates`, `-level-changes` and `-residency-ms`.

`piano-bench frames 10` reads NativeGopDisplay's cumulative `frames-shown` property on macOS, failing explicitly if the display driver does not export it. It counts distinct content after a DPU target has latched at vsync, or after every copy worker has completed its writes to the panel buffer. A return to that buffer also requires a successful target latch. Refresh duplicates, target reshows without a latch, unfinished jobs and failed copies are excluded; a successful retry counts once. This is presentation completion, not completion of a full panel scan. On Linux it prints DRM tracing commands; as root, `piano-bench drmframes 10` records `drm:drm_vblank_event_delivered` with `trace_clock=mono` and emits the same JSON frame-interval summary (avg FPS, p50/p95/p99, long-frame share) as macOS `trace capture`.

Choose commands by platform.

- `piano-bench wakeup [s=10] [interval_us=1000] [stress=0]`: cyclictest-style periodic wakeup latency (`mach_wait_until` on macOS, `clock_nanosleep(TIMER_ABSTIME)` on Linux), idle (`stress=0`) or loaded (`stress=8`).
- `piano-bench stream [mb=64] [iters=10] [threads]`: multi-threaded McCalpin STREAM (Copy, Scale, Add, Triad) memory bandwidth in MB/s (median and best).
- `piano-bench storage <dir> [mb=256] [rand_ops=4000]`: 1 MiB sequential read/write and 4 KiB random read/write on a temporary file inside `<dir>` (`F_NOCACHE` on macOS, `O_DIRECT` + `fsync` on Linux), unlinked on exit.
- Live `piano-bench trace on|off|dump|capture` requires macOS. Offline `piano-bench trace analyze <gpu.bin> <disp.bin>` is portable.
  `gpu_render_ms` spans submission to observed display retirement. Split `gpu_prior_overlap_ms` and `gpu_final_tail_ms` only for a lone display fence whose immediately preceding merged retirement ends at this entry’s `prev`. Other rings may reduce sample counts. Check each n separately. Percentiles do not add and driver timestamps cannot establish hardware start.
- `piano-bench touchlat [samples=50] [settle_ms=150]` runs on Linux and measures the latency from a `uinput` touch move to the first `drm_vblank_event_delivered` event.
- `piano-bench telemetry [s=10]` reports CPU frequency residency deltas per cluster and battery current, voltage and temperature (°C). GPU frequency sampling is available only on Linux.
- `piano-bench modes [WxH]` (macOS): lists the main display's modes, HiDPI modes included; with `WxH` it switches the session to the HiDPI mode of that size. Run it in the console user's session.

The five HiDPI modes use these 2× canvases in order 150% `4266x2848` · 175% `3658x2442` · 200% `3200x2136` · 225% `2844x1898` · 250% `2560x1708`. At 200% a full frame at the origin is native and needs no resampling. For 250%, pass logical dimensions to `piano-bench modes 1280x854`. The BOE `35-02-0b` sweep recorded zero underruns, decode errors, SMMU faults and latch timeouts across all five. Check scaler readiness (`sm8750-dpu-scale-ready=Yes`), presentation (`result=shown`) and copy count (`frames-copied=0`) separately. Compare public linear and ordinary LUT builds at equal mode and refresh rate.

Build the same source separately per OS with matched compiler settings, workload, thread count, resolution, refresh, power and initial temperature.

## Metal programs

Run `python3 tools/build-support/metal_programs.py OUTPUT` in the build container. Each program uses the system device by default. Add `--driver PATH.bundle` to load another driver for that process only. These three tools are absent from the default desktop and public userland archive. Desktop includes `/opt/piano/libexec/piano-metal-probe`. Host harness tests cannot establish on-device GPU execution.

- `metal-conformance --list` lists cases. Pass a case or group to run it. The optional `fault` group deliberately triggers GPU faults and hangs.
- `metal-bench [submits encoding passes layers meshes memory pipelines]` accepts one or more names, e.g. `metal-bench layers meshes`. Match clock and thermal conditions when comparing CPU and GPU costs, meshlet draws and pipeline compilation.
- `metal-rays [--frames N] [--picture FILE.png]` times acceleration structure builds, refits and ray traversal and can save the rendered scene.
