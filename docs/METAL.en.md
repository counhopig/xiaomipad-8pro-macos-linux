<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# TurnipMetal on Xiaomi Pad 8 Pro

[中文](METAL.md) · [Build guide](BUILD.en.md) · [Architecture](ARCHITECTURE.en.md)

The source integrates **TurnipMetal 1.1.0** (`39d81f48`) and the matching Adreno 830 changes from OnePlus `7e6ee045`. Piano keeps GPU ABI 2 and its board configuration. The suite registers 361 ordinary cases and four deliberate fault cases. Device qualification for this update is pending.

**Deploy and roll back the complete set together.** The Metal driver, display drivers and `gop-shot` now agree on ABGR2101010 for UBWC-compressed `&BGA`. Two alpha bits represent four opacity levels. The FourCC and four-byte pixel size are unchanged. Mixing versions can swap channels or corrupt the desktop. Two-plane surfaces and allocations without space for compression flags keep their linear BGRA8 rows. Ten-bit passes reject compressed sRGB views, resolves between eight-bit and ten-bit attachments, and indirect commands that select their own pipelines.

Earlier results for **TurnipMetal 1.0.0** (upstream `b3a3e7f5`, local `709652c6` and `717ac7a6`). The `piano` tablet recorded `metal-conformance` 358/358, `metal-rays` 411.6 M rays/s and `piano-metal-probe` 2664.8 GFLOPS. Date and full build identity were unspecified for this set. Do not extrapolate to other units, test groups or v2.0.0 qualification.

**v2.0.0 hardware test**. On 2026-12-28 the BOE `p81 35-02-0b` tablet booted `26C62` using keyless Option A components and local `OS4.0.6.0.XPYCN` firmware. GPU and video SHA-256 digests under `/Library/Firmware/` matched OS4. Adreno 830 (`sm8750-gpu=2`) passed ZAP PAS 13 authentication. TurnipMetal loaded and the DPU reported zero underruns and faults at 3200×2136, 120 Hz. Apply the [firmware checks](BUILD.en.md#inputs) to later OTAs and retest conformance and performance separately.

Separate v2.0.0 checks that day covered RAM installer boot and keyless host assembly.

**v2.1.0 (2026-12-28)**. BOE `35-02-0b` switched through five QSEED4 HiDPI modes. Captures show all three PianoStatus tabs over wallpaper and System Settings.

## Historical baseline

Measured on 2026-12-27 on 16 GB / 512 GB `piano` with matching TurnipMetal v0.17.0 desktop and boot images at `500a4b3a`.

`AGXAccelerator` · `MetalPluginName = TurnipMetal` · `MetalPluginClassName = TurnipMetalDevice` · `gpu-core-count = 6` · 11520 MiB GPU / 1536 MiB WindowServer · DCVS 1100 MHz · ACD on · Slumber 5.57 ms.

`/opt/piano/libexec/piano-metal-probe` · `system` PASS · `surface-sync` PASS (0/8) · `tg-barrier` PASS (0/22, ≤32 KiB) · `pass-hazard` PASS (0/4) · `fp32` 2654–2690 GFLOPS.

`Sm8750Dpu` completed 2515/2515 UBWC flips at 3200×2136 @ 120.0 Hz with zero underruns, late latches or SMMU faults. One early-boot GPU page fault caused no hang or reset and did not recur during probes. Host tests build and run unit tests for the conformance harness and check shader syntax when `clang++` is available. They do not execute `Metal4.mm` or `IndirectCommands.mm`. On-device Metal 4 and ICB coverage and pressure testing are ongoing.

## How a frame reaches the panel

1. The [accelerator descriptor](../drivers/soc/gpu/Sm8750Gpu.json) names `TurnipMetal` and `TurnipMetalDevice`. Metal loads `/System/Library/Extensions/TurnipMetal.bundle`. PianoStatus shows the detected plug-in. HardwareDiag also shows the class.
2. On a shader cache miss, the [driver](../userland/metal/driver/Compiler.mm) passes the target, plug-in path and cache identity to `MTLCompiler`. A separate process runs `Contents/Resources/libAdrenoCompiler.dylib`. The compiler reads AIR bitcode, lowers it to NIR and uses ir3 to produce Adreno code. The driver and compiler exchange the format in [shader_abi.h](../userland/metal/shader_abi.h).
3. The [backend](../userland/metal/backend/) uses Mesa Turnip and submits through [gpu_abi.h](../drivers/soc/gpu/Sm8750Gpu/gpu_abi.h). The [kernel core](../drivers/soc/gpu/Sm8750Gpu/core/) owns mappings, residency, scheduling and completion. The GPU uses a 39-bit virtual address space. Each connection has handles for buffer objects, queues and timeline events. `GpuAbiVersion = 2` and `GpuOpenType = 0x41330002`. Selector 7 is `GpuMethodSubmit` and 12 is Bind. Shader ABI and compiler cache identity are separate.
4. The compositor waits on the producers of its base and overlay through [GpuFrame.h](../drivers/soc/gpu/GpuFrame.h). A refresh polls for completion and can leave the last frame displayed. The video encoder waits on its input surface. A screenshot holds swap completion while reading so WindowServer cannot reuse the frame early. Only the four-mixer hardware cursor path, when enabled, lets a scaled cursor move independently while the desktop waits for the GPU. On the two-mixer BOE panel, WindowServer composites the software cursor by default (`native-gop-display-hw-cursor=0`). A moving cursor cannot establish a completed desktop flip.

Platform-signed `com.apple.WindowServer` owns ring 0 and preempts apps. Rings 1–3 use owner affinity, GPU-time fairness and cross-ring dependencies. The default is `sm8750-gpu-mem-ws-reserve-mib=1536`. A zero mapped cap derives the budget from RAM. The static backend shares Mesa with the compiler. Recovery tracks event and surface dependencies and rechecks the original ring and fence before assigning blame.

After 6 ms of continuous desktop contention, the scheduler requests a protected 2 ms application turn. Job boundaries and switching add latency. Compare per-ring contention and switch requests with surface arrival timings before attributing a stall to rendering.

Each device uses two staging slots for texture uploads. For uploads to distinct private backings, the driver can pack the next upload while checking the preceding transfer. Submissions and synchronous readbacks remain strictly ordered. The cache holds at most one idle buffer of up to 4 MiB. The driver recycles retired command buffers in batches under one pool lock, then closes queued buffer objects (BOs) in FIFO order after unlocking. A refused split may leave earlier work running, so the driver checks completion and faults before exposing readback data and quarantines uncertain work. Metal 4 commits without feedback omit implicit end-WFI timing. Explicit samples, classic timing and segment barriers remain in place.

Metal 4 implements queues, command allocators, buffers and encoders, argument tables, compiler, counters, ICB, 8×8 SIMD-group matrices, hazard tracking, single-plane tensors, pipeline archives and texture view pools. Sparse heap, texture, depth and placement paths exist. Mesh shaders run as compute before the render pass. Ray tracing is capability-gated.

Mesh in ICB, multi-plane tensors, ray curves and traversal metrics remain unsupported. Report per-case device results separately from implementation coverage. Exercise compositor contention, preemption recovery, memory pressure and sustained rendering.

## Build a matched set

This is a private source build. Keep this cache configuration out of public release builds. Use the SDKs, firmware and container from the [build guide](BUILD.en.md). Set `inputs` to the input directory and `out` to a writable directory outside the repository with room for the full desktop. The commands below keep writable caches under `out` so the input tree can remain read-only.

Check sector count and Android allocation in the [runbook](INSTALL-RUNBOOK.en.md). The example assumes 512 GB with Android 16 GiB. `--esp --persistent-data --reset-after 0` belong to desktop and cannot be passed directly to bundle.

Boot and desktop reset after 300 seconds by default. `--reset-after 0` disables that timer but keeps a [180-second startup guard](ARCHITECTURE.en.md#boot-guard-and-fallback). If WindowServer fails to execute in time, the device resets to `normal`. Once it executes, the system can run continuously.

```sh
export PIANO_BUILD_CACHE="$out/private"
tools/build graphics --inputs "$inputs" --output "$out"
tools/build collection --persistent-data --inputs "$inputs" --output "$out"
tools/build desktop --layout android-macos --disk-gib 512 --persistent-data --esp --reset-after 0 \
    --inputs "$inputs" --output "$out"
```

The example uses the 512 GB persistent layout. Select the layout and capacity for the target device. `desktop --esp` packages the kernel collection, project image and trust cache in `BOOT.BIN` and produces the matching `boot-esp-persistent.img` on the host. It does not install them.

| Build input | What must agree |
| --- | --- |
| [Mesa](../pins/mesa.lock.toml) and [series](../userland/metal/mesa/series) | Backend and compiler use commit `410402205e4a54f6b596f30afbfa48903b2a574b` and the same ordered patches. The Git object store is `$out/metal-backend/store`. |
| [LLVM](../pins/metal-compiler.lock.toml) | Three LLVM 21.1.8 source archives supply the bitcode reader and build files. The build verifies their hashes. |
| [Bundle assembly](../tools/build-support/metal_driver.py) | Hash the unsigned plug-in and then the shader ABI header in one SHA-256 operation. Store the 32-byte digest in `compiler.identity`. Sign the nested plug-in before the containing bundle. |
| Kernel and system volume | Rebuild both when the GPU ABI changes. Keep the boot products, trust cache, system volume and matching Data seed together. |

The graphics build fetches missing source objects and archives. There is no need to export shaders from a running tablet. To compare upstream, use `tools/upstream-diff` with `drivers/soc/gpu`, `userland/metal` or `tests/metal` as the module. The GPU origin excludes piano's firmware, board inputs and local bandwidth policy.

## Power and scanout

`PianoTouch` requests pre-wake before delivering a native touchscreen HID report. With the default `sm8750-gpu-boost=1`, the DCVS service wakes a sleeping GPU on input and requests a 734 MHz floor for 300 ms after the latest event. The thermal and launch caps apply to the initial wake vote. With screen slumber active, touches on a dark panel do not wake the GPU. Check the run-time switch with `sysctl machdep.sm8750_gpu_boost`.

[Display bandwidth](../drivers/soc/display/Sm8750Dpu/DpuHw.h) for the 3200×2136 panel is independent of CPU requests. The 60 Hz timing has a longer vertical total and uses the same average vote as 120 Hz. Compare scaling and seams in identical modes for public prebuilt separable linear QSEED and ordinary builds using OnePlus `DpuScaleLut.h`. Label version and filter. PianoStatus can corroborate plug-in, mode and refresh. Clock ceilings and IRQ metrics cannot establish an instantaneous GPU clock.

On BOE and CSOT paths, startup geometry determines QSEED4 eligibility. Both full-panel `VIG0+VIG1 → LM0+LM1` (2×1600) and 4×800 qualify. The independent `DMA4+DMA5` hardware cursor requires four mixers. Two-mixer BOE defaults to `native-gop-display-hw-cursor=0` with a WindowServer-composited cursor and direct flips.

The five HiDPI modes use these 2× canvases in order 150% `4266x2848` · 175% `3658x2442` · 200% `3200x2136` · 225% `2844x1898` · 250% `2560x1708`. At 200% a full frame at the origin is native and needs no resampling. For 250%, pass logical dimensions to `piano-bench modes 1280x854`. The BOE `35-02-0b` sweep recorded zero underruns, decode errors, SMMU faults and latch timeouts across all five. Check scaler readiness (`sm8750-dpu-scale-ready=Yes`), presentation (`result=shown`) and copy count (`frames-copied=0`) separately. Compare public linear and ordinary LUT builds at equal mode and refresh rate.

MDSS power loss clears coefficient RAM. Cold wake reloads QSEED4 LUTs before `CTL_FLUSH` only for enabled scalers on VIGs selected by active CTL pipe/fetch masks. Physical CSOT `42-02-0a` and visual checks after scaled cold wake remain pending.

Menu bar readings have compact symmetric margins. “Uncapped · Max 1100 MHz” shows a GPU ceiling. The panel hides empty `--` detail rows and rows without a network interface. A named interface can remain visible at zero traffic. Unknown power is distinct from zero.

| Refresh | Average kB/s | Peak kB/s per channel |
| --- | ---: | ---: |
| 144 Hz | 5,109,350 | 800,000 |
| 120 Hz | 4,257,792 | 800,000 |
| 90 Hz | 3,193,344 | 800,000 |
| 60 Hz | 4,257,792 | 800,000 |

Cluster votes use an 8 ms rise debounce and a 64 ms downvote hold. Wake-unsafe and quantum-expiry callbacks record demand without waking a thread or taking the bandwidth lock. A safe callback flushes that demand. MX stays at NOM_L1 during idle. Consecutive display underruns can raise the GPU bus vote, with a ten-second quiet interval before the extra demand drops.

## Host checks

Use a host with the Mesa development dependencies, LLVM 21 headers and static libraries, `llvm-as`, `libdrm-dev`, Meson and Ninja. The shader tests generate Adreno code and execute the NIR intermediate representation with Mesa’s software Vulkan driver Lavapipe. The Adreno instructions must be tested on hardware. The protocol check requires an extracted arm64e dyld shared cache for the target macOS version.

```sh
export PYTHONDONTWRITEBYTECODE=1
export LLVM_AS="${LLVM_AS:-$llvm21/bin/llvm-as}"
export METAL_MESA_SOURCE="$out/metal-backend/store"
export METAL_DRIVER="$out/graphics/TurnipMetal.bundle/Contents/MacOS/TurnipMetal"
export METAL_COMPILER_LAB="$out/metal-lab"
export PIANO_GPU_FW_DIR="$inputs/piano-firmware/Adreno830"
python3 tests/metal/compiler/build.py "$METAL_MESA_SOURCE" "$llvm21" "$METAL_COMPILER_LAB"
python3 -m unittest discover -s tests/metal/compiler
mkdir -p "$out/backend-host"
OUT="$out/backend-host" python3 tests/metal/backend/run.py
python3 tests/metal/driver_contract.py "$MACOS_SHARED_CACHE" "$METAL_DRIVER"
python3 drivers/soc/gpu/Sm8750Gpu/adreno830/tests/run-host-tests.py --macos --out "$out/a830-host"
```

Set `llvm21` to the LLVM prefix and `MACOS_SHARED_CACHE` to the cache directory. If a shared cache restored the entire bundle, point `METAL_MESA_SOURCE` at a Git repository containing the pinned Mesa commit. The [host test table](../tests/host-tests.toml) also covers input, frame waits, UBWC, display bandwidth, thermal scheduling, recovery, application discovery and build-cache invalidation.

## Tablet acceptance and rollback

Desktop includes `/opt/piano/libexec/piano-metal-probe`. Build the [three standalone tools](../userland/bench/README.en.md) with `python3 tools/build-support/metal_programs.py OUTPUT` **inside the build container**. Both the default desktop and public userland archive omit them. `--driver PATH.bundle` affects only the current process.

- On the tablet, enumerate cases with `metal-conformance --list` and select cases or groups by name. Exclude the deliberate `fault` group from routine runs. The host target runs harness unit tests and conditional shader syntax checks only.
- `metal-bench [submits encoding passes layers meshes memory pipelines]` accepts one or more names. `metal-rays [--frames N] [--picture FILE.png]` times builds, refits and traversal. Record options, temperature, settings and frame count.
- `metal-bench --compare BEFORE.bundle AFTER.bundle [SECTION]...` alternates seven runs per driver. It flags a difference when the two ranges do not overlap. Use offscreen workloads when comparing drivers with different scanout layouts.

Keep a known-working boot and desktop set available before installing a test build. After boot, inspect the registry and run the ordinary probes on the tablet.

```sh
ioreg -r -c AGXAccelerator -l | grep MetalPlugin
/usr/local/bin/hardware-diag --bench
probe=/opt/piano/libexec/piano-metal-probe
"$probe" system
"$probe" surface-sync
"$probe" tg-barrier
"$probe" pass-hazard
"$probe" fp32
```
For a separate Metal copy test and storage benchmark, run `hardware-diag --json --bench`. Inspect `metal_test` and `storage_bench` even if the CLI exits with status 0.

- Verify the plug-in and class above, WindowServer login, the first shader compile and repeat launch. Confirm the compiler service can load its signed plug-in and subsequent runs reuse valid shader cache entries.
- Test scrolling, rotation, scaling, animations and repeated screenshots at every available panel mode. As root, capture a frame with `/usr/local/bin/gop-shot /tmp/frame.png`. Check colors, cursor position, split-pipe seams, underrun counters and SMMU faults under simultaneous GPU and video activity.
- Exercise idle, first touch, screen blanking, suspend and resume. Check the first rendered frame, cap enforcement, panel power and battery temperature under sustained load. Compare the same workload and display settings with the previous build.
- Test Core Image, IOSurface sharing and hardware encode/decode. Run the [device conformance cases](../tests/metal/conformance/) on a development device. The intentional fault group requires a separate recovery test window. Count DPU underruns, late latches, display SMMU faults, GPU page faults, hangs and resets separately, including startup. Record passes, failures and skips by group. For VideoToolbox record 8K HEVC bit depth, frame rate and low-latency settings and check close errors and surface release.

For rollback, follow the [recovery guide](INSTALL.en.md#recovery). Keep the boot products, kernel collection, trust cache and desktop from the same known-good build. A plug-in switch cannot change the kernel ABI. Preserve user data and customized startup files. Avoid downgrading macOS on a Data volume already used by a newer release.
