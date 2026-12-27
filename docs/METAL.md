<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 小米平板 8 Pro 上的 TurnipMetal

[English](METAL.en.md) · [构建指南](BUILD.md) · [架构](ARCHITECTURE.md)

以下为 2026-12-27 在 16 GB / 512 GB `piano` 上以 `500a4b3a` 配套 TurnipMetal v0.17.0 桌面与启动镜像实测。

`AGXAccelerator` · `MetalPluginName = TurnipMetal` · `MetalPluginClassName = TurnipMetalDevice` · `gpu-core-count = 6` · 11520 MiB GPU / 1536 MiB WindowServer · DCVS 1100 MHz · ACD on · Slumber 5.57 ms.

`/opt/piano/libexec/piano-metal-probe` · `system` PASS · `surface-sync` PASS (0/8) · `tg-barrier` PASS (0/22, ≤32 KiB) · `pass-hazard` PASS (0/4) · `fp32` 2654–2690 GFLOPS.

`Sm8750Dpu` 在 3200×2136 @ 120.0 Hz 完成 2515/2515 次 UBWC 翻转，欠载、延迟锁存和 SMMU 故障均为 0。早期启动曾观察到一次 GPU 页故障，无挂起或重置，探针期间未复现。主机编译并运行一致性测试框架的单元测试，有 `clang++` 时还检查着色器语法。主机未执行 `Metal4.mm` 或 `IndirectCommands.mm`，Metal 4 与 ICB 的实机覆盖和压力测试仍在扩展。

## 从应用到屏幕

1. [加速器描述文件](../drivers/soc/gpu/Sm8750Gpu.json) 指定 `TurnipMetal` 和 `TurnipMetalDevice`。Metal 加载 `/System/Library/Extensions/TurnipMetal.bundle`。PianoStatus 显示检测到的插件，HardwareDiag 还会显示类名。
2. 着色器缓存未命中时，[驱动](../userland/metal/driver/Compiler.mm) 把目标、插件路径和缓存标识交给 `MTLCompiler`。独立进程运行 `Contents/Resources/libAdrenoCompiler.dylib`。编译器读取 AIR 位码，转换为 NIR，再由 ir3 生成 Adreno 机器码。驱动和编译器按 [shader_abi.h](../userland/metal/shader_abi.h) 交换数据。
3. [后端](../userland/metal/backend/) 使用 Mesa Turnip，通过 [gpu_abi.h](../drivers/soc/gpu/Sm8750Gpu/gpu_abi.h) 提交任务。[内核核心](../drivers/soc/gpu/Sm8750Gpu/core/) 管理映射、驻留、调度与完成通知。GPU 使用 39 位虚拟地址空间。每条连接各自持有缓冲对象、队列和时间线事件的句柄。
4. 合成器通过 [GpuFrame.h](../drivers/soc/gpu/GpuFrame.h) 等待底图和叠加层的写入完成。刷新任务可以只查询完成状态，画面未就绪时保留前一帧。视频编码器等待自己的输入表面。截图读取期间暂缓交换完成通知，防止 WindowServer 提前复用画面。

平台签名的 `com.apple.WindowServer` 独占环 0，可抢占应用。环 1–3 按所有者亲和性与 GPU 时间公平分配，通过跨环依赖排序。默认 `sm8750-gpu-mem-ws-reserve-mib=1536`，映射上限为零时按 RAM 计算。静态后端与编译器共用 Mesa。恢复跟踪事件和表面依赖，在归责前复核原环与围栏。

Metal 4 覆盖队列、命令分配器和缓冲、参数表、编译器、计数器及 ICB，支持 8×8 SIMD 组矩阵与资源冒险跟踪。张量、管线归档与纹理视图池不可用。实机扩测需加入桌面竞争、抢占恢复、内存压力和长时间渲染。

## 成套构建

按[构建指南](BUILD.md) 准备 SDK、固件和容器。将 `inputs` 指向输入目录，将 `out` 指向仓库外能容纳完整桌面的可写目录。以下命令把缓存写入 `out`，输入目录可保持只读。

先按[操作手册](INSTALL-RUNBOOK.md)核实扇区数和 Android 空间。下例仅适用于 512 GB、Android 16 GiB，`--esp --persistent-data --reset-after 0` 供 desktop 使用，不可直接传给 bundle。

```sh
export PIANO_BUILD_CACHE="$out/private"
tools/build graphics --inputs "$inputs" --output "$out"
tools/build collection --persistent-data --inputs "$inputs" --output "$out"
tools/build desktop --layout android-macos --disk-gib 512 --persistent-data --esp --reset-after 0 \
    --inputs "$inputs" --output "$out"
```

示例采用 512 GB 持久化布局。请按设备选择布局和容量。`desktop --esp` 在主机上将内核集合、项目映像和信任缓存打包到 `BOOT.BIN`，并生成配套的 `boot-esp-persistent.img`，不会执行安装。

| 构建输入 | 一致性要求 |
| --- | --- |
| [Mesa](../pins/mesa.lock.toml) 和[补丁序列](../userland/metal/mesa/series) | 后端和编译器都使用 `410402205e4a54f6b596f30afbfa48903b2a574b` 和相同顺序的补丁。Git 对象库位于 `$out/metal-backend/store`。 |
| [LLVM](../pins/metal-compiler.lock.toml) | 三个 LLVM 21.1.8 源码包提供位码读取器和构建文件。构建时逐一验证摘要。 |
| [驱动包组装](../tools/build-support/metal_driver.py) | 把未签名插件与着色器 ABI 头文件按此顺序拼接，计算 SHA-256，所得 32 字节写入 `compiler.identity`。先签内部插件，再签外层驱动包。 |
| 内核和系统卷 | GPU ABI 变更后两侧都要重建。启动产物、信任缓存、系统卷与 Data 初始文件应来自同一构建。 |

构建会获取缺失的源码对象和压缩包，无需从运行中的平板导出着色器。使用 `tools/upstream-diff` 比对 `drivers/soc/gpu`、`userland/metal` 或 `tests/metal`。GPU 来源清单排除了小米固件、板级输入和本地带宽策略。

## 功耗和扫描输出

`PianoTouch` 在提交原生触摸屏 HID 报告前请求预唤醒。默认启用 `sm8750-gpu-boost=1`，触摸时 DCVS 服务唤醒休眠的 GPU，在最后一次事件后 300 ms 内请求至少 734 MHz。首次唤醒的投票也遵守温控和启动提频上限。启用熄屏休眠策略时，黑屏触摸不会唤醒 GPU。用 `sysctl machdep.sm8750_gpu_boost` 查看运行时开关。

3200×2136 面板的[扫描带宽](../drivers/soc/display/Sm8750Dpu/DpuHw.h) 独立于 CPU 请求。60 Hz 模式的垂直总行数较大，平均投票与 120 Hz 相同。

| 刷新率 | 平均 kB/s | 每通道峰值 kB/s |
| --- | ---: | ---: |
| 144 Hz | 5,109,350 | 800,000 |
| 120 Hz | 4,257,792 | 800,000 |
| 90 Hz | 3,193,344 | 800,000 |
| 60 Hz | 4,257,792 | 800,000 |

CPU 簇升带宽防抖 8 ms，降带宽保持 64 ms。禁止唤醒的回调和时间片到期回调只记录需求，不唤醒线程也不获取带宽锁。后续安全的回调再提交。空闲时 MX 保持 NOM_L1。连续显示欠载可以提高 GPU 总线投票，连续十秒无新增欠载后撤销额外请求。

## 主机检查

主机需具备 Mesa 开发依赖、LLVM 21 头文件和静态库、`llvm-as`、`libdrm-dev`、Meson 和 Ninja。着色器测试会生成 Adreno 机器码，并用 Mesa 的软件 Vulkan 驱动 Lavapipe 执行 NIR 中间表示。Adreno 指令仍需在平板上验证。协议检查还需要目标 macOS 已提取的 arm64e dyld 共享缓存。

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

将 `llvm21` 设为 LLVM 安装前缀，`MACOS_SHARED_CACHE` 设为共享缓存目录。若整个驱动包来自构建缓存，请将 `METAL_MESA_SOURCE` 指向包含固定 Mesa 提交的 Git 仓库。[主机测试表](../tests/host-tests.toml) 还覆盖输入、帧等待、UBWC、显示带宽、温控调度、故障恢复、应用识别和构建缓存失效。

## 平板验收和回退

安装测试版本前，保留一组成套可启动的旧版产物。平板启动后先检查注册表，再运行常规探针。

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
`hardware-diag --json --bench` 还会检测 Metal 拷贝和存储读写。检查 `metal_test` 与 `storage_bench`，退出码为 0 不代表两项均通过。

- 确认插件名、类名、WindowServer 登录、首次着色器编译与重复启动。验证编译服务能加载签名插件，后续启动能复用有效的着色器缓存。
- 各可用面板模式分别验证滚动、旋转、缩放、动画和连续截图。以 root 运行 `/usr/local/bin/gop-shot /tmp/frame.png`。检查颜色、光标、分屏接缝，以及 GPU 与视频并发时的欠载计数和 SMMU 故障。
- 验证空闲、首次触摸、熄屏、系统挂起与恢复。持续负载下核对首帧、频率上限、面板功耗和电池温度。在相同任务和显示设置下与前一版对比。
- 验证 Core Image、IOSurface 共享与硬件编解码。在开发设备运行[一致性测试](../tests/metal/conformance/)。主动注入故障的用例另行安排恢复测试窗口。

回退时请参阅[恢复指南](INSTALL.md#恢复)。启动产物、内核集合、信任缓存和桌面应来自同一套已知可用的构建。切换插件无法改变内核 ABI。保留用户数据和自行修改的启动文件。若 Data 卷已被较新版 macOS 使用，请勿降级系统。
