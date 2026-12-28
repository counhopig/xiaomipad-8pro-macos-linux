<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
[English](README.en.md)

`piano-bench cpu 5 8` 先跑单线程、再跑八线程，输出整数依赖链的百万次迭代/秒，数值越大越好。这是微基准，不是综合 CPU 得分。线程统一起跑，打印 checksum 防止编译器删除工作。

在含有新版 Metal 探针的 macOS 上，运行 `/opt/piano/libexec/piano-metal-probe fp32` 测试 FP32 算术吞吐量。先预热 5 轮，再计时 5 轮。全部输出通过精确校验后才打印结果。每次乘加按 2 次浮点运算计，`gflops` 使用 Metal 的 GPU 时间。`commit_wait_ms` 是主机从提交到等候完成的耗时。此项只衡量该计算内核的速度。

在项目钉住的构建容器内运行 `python3 userland/bench/build.py OUTPUT`；设置 `MACOS_SDK`、`LD`（`/opt/apple-toolchain/bin/aarch64-apple-darwin-ld`）、`SIGNER`（`/usr/local/bin/rcodesign`）。Linux 目标需要 aarch64 glibc 头文件和链接库（Ubuntu 的 `libc6-dev-arm64-cross` 和 `linux-libc-dev-arm64-cross`），Clang 从 `/usr` 的交叉 GCC 工具链读取。输出 macOS arm64e、Linux aarch64 及 `cdhash.txt`；把该 SHA-256 CodeDirectory 的 20 字节摘要交给现有 `trust_bundle`，与原信任清单合并。两平台均用 Clang 21、`-O2`。Ubuntu 本机也可 `gcc -O2 -pthread piano-bench.c -o piano-bench`，但 GCC 与 Clang 结果不应混为同编译器对比。

`piano-bench freq` 读取 Sm8750Thermal 的 SCMI 读回档位或 Linux cpufreq sysfs。这些是固件报告的档位，不是周期计数器测出的瞬时频率。

`kern.piano_cpu.mode` 0 恢复启动级别，1 固定频率，2 默认调频。固定值 0 表示受限最高频，用户上限 0 表示不额外限制。`cpu<d>-ceiling-khz` 含温度与模式限制，`-cap-khz` 为用户或低电量限制。

上下文切换快速更新墙钟和频率缩放需求，目标 80%，墙钟 90% 饱和。交互与 200 ms 输入保底受固件双向限速约束。无法快速切换时回到模式 0。观察 `cpu<d>-demand-khz`、`-csw-updates`、`-level-changes` 和 `-residency-ms`。

`piano-bench frames 10` 在 macOS 读取 NativeGopDisplay 的 `frames-shown` 增量，需显示驱动导出该累计属性；没有属性时明确失败。它对应真正提交到显示硬件的新内容：DPU 目标在 vsync 锁存成功，或全部复制线程完成向面板缓冲的写入；切回面板缓冲时还须确认目标锁存。重复刷新、未锁存的原目标重显、未完成任务及失败复制不计数；成功重试只计一次。它不是完整面板扫描结束的计数，不能用 vblank 数代替。在 Linux 输出 DRM trace 命令；root 下可直接运行 `piano-bench drmframes 10`，用 `trace_clock=mono` 采集 `drm:drm_vblank_event_delivered` 事件，输出与 macOS `trace capture` 同结构的帧间隔 p50/p95/p99 与长帧占比。

按平台选择命令。

- `piano-bench wakeup [s=10] [interval_us=1000] [stress=0]`：cyclictest 式周期性绝对时间唤醒延迟（macOS `mach_wait_until`，Linux `clock_nanosleep(TIMER_ABSTIME)`），支持空闲（`stress=0`）与满载（`stress=8`）。
- `piano-bench stream [mb=64] [iters=10] [threads]`：标准 McCalpin STREAM（Copy、Scale、Add、Triad）多线程内存带宽测试，输出中位数与最佳值（MB/s）。
- `piano-bench storage <dir> [mb=256] [rand_ops=4000]`：在指定目录的临时文件上测 1 MiB 顺序写/读与 4 KiB 随机读/写（macOS `F_NOCACHE`，Linux `O_DIRECT` + `fsync`），完后删除临时文件。
- 仅 macOS 支持实时 `piano-bench trace on|off|dump|capture`。离线 `piano-bench trace analyze <gpu.bin> <disp.bin>` 跨平台。
  `gpu_render_ms` 为提交至显示围栏退役。仅围栏单独退役且合并序列紧前条目恰止于本条 `prev` 时拆分 `gpu_prior_overlap_ms` 与 `gpu_final_tail_ms`。其他环插入会减少样本。分别检查 n，百分位不可相加，驱动时间戳不能证明硬件开始时刻。
- `piano-bench touchlat [samples=50] [settle_ms=150]` 仅支持 Linux，测量从 `uinput` 触摸移动注入到首个 `drm_vblank_event_delivered` 事件的延迟。
- `piano-bench telemetry [s=10]` 采集 CPU 各簇频率驻留时间增量和电池电流、电压及温度（°C）。GPU 频率采样仅在 Linux 上提供。
- `piano-bench modes [WxH]`（macOS）：列出主屏的全部显示模式（含 HiDPI 档位），带 `WxH` 时把当前会话切到该尺寸的 HiDPI 模式；要在控制台用户的会话里运行。

五档 HiDPI 的 2× 画布依次为 150% `4266x2848` · 175% `3658x2442` · 200% `3200x2136` · 225% `2844x1898` · 250% `2560x1708`。200% 从原点覆盖全屏时无需重采样。切换到 250% 用 `piano-bench modes 1280x854`，参数是逻辑尺寸。BOE `35-02-0b` 五档实测欠载、解码错误、SMMU 故障和锁存超时均为零。分别核对缩放就绪 `sm8750-dpu-scale-ready=Yes`、显示结果 `result=shown` 和复制计数 `frames-copied=0`。公开线性滤波与常规 LUT 构建应在相同模式和刷新率下比较。

各系统分别编译同一源码，保持编译选项、负载、线程数、分辨率、刷新率、供电和初始温度一致。

## Metal 测试工具

在构建容器中运行 `python3 tools/build-support/metal_programs.py OUTPUT`。三个程序默认使用系统设备，加 `--driver PATH.bundle` 可仅在当前进程加载指定驱动。 默认桌面和公开用户态归档不含这三项，桌面自带的是 `/opt/piano/libexec/piano-metal-probe`。主机框架测试不能替代平板 GPU 执行。

- `metal-conformance --list` 列出用例。可按名称或分组执行。仅显式选择 `fault` 组时才会故意触发 GPU 故障和挂起。
- `metal-bench [submits encoding passes layers meshes memory pipelines]` 可选一个或多个测试项，如 `metal-bench layers meshes`。比较 CPU 与 GPU 开销、网格绘制和管线编译时保持频率和热状态一致。
- `metal-rays [--frames N] [--picture FILE.png]` 计时加速结构构建、更新与光线遍历，可保存渲染图像。
