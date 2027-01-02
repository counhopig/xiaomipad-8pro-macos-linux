<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 小米平板 8 Pro 上的 TurnipMetal

[English](METAL.en.md) · [构建指南](BUILD.md) · [架构](ARCHITECTURE.md)

当前源码集成 **TurnipMetal 1.1.0**（`39d81f48`）及 OnePlus `7e6ee045` 对应的 Adreno 830 改动，保留 Piano 的 GPU ABI 2 和板级配置。一致性测试注册了 361 个常规用例和 4 个主动触发故障的用例。本次更新仍待实机验收。

**部署和回退都要成套进行。** Metal 驱动、显示驱动与 `gop-shot` 对 UBWC 压缩的 `&BGA` 统一采用 ABGR2101010，2 位 alpha 只保留四档透明度。FourCC 和每像素四字节的大小没有变化，混用版本可能造成通道错位或花屏。双平面或容不下压缩标志的表面继续使用线性 BGRA8。10 位渲染通道不支持压缩表面的 sRGB 视图、8 位与 10 位颜色附件之间的多重采样解析，以及自行选择管线的间接命令。

此前集成 **TurnipMetal 1.0.0**（上游 `b3a3e7f5`，本仓 `709652c6`、`717ac7a6`）。已有 `piano` 平板实测为 `metal-conformance` 358/358、`metal-rays` 411.6 M rays/s、`piano-metal-probe` 2664.8 GFLOPS。该组记录未注明日期和完整构建，不能外推到其他机型、测试组或 v2.0.0 整体验收。

**v2.0.0 实测**　2026-12-28，BOE `p81 35-02-0b` 样机用无密钥 Option A 组件与本机 `OS4.0.6.0.XPYCN` 固件启动 `26C62`。`/Library/Firmware/` 中 GPU 与视频文件的 SHA-256 均匹配 OS4。Adreno 830（`sm8750-gpu=2`）通过 ZAP PAS 13 鉴权，TurnipMetal 正常加载，3200×2136、120 Hz 下 DPU 欠载与故障均为 0。新 OTA 须通过[固件检查](BUILD.md#输入)，另行复测一致性和性能。

同日 v2.0.0 另验 RAM 安装器启动和无密钥主机组装。

**v2.1.0（2026-12-28）**　BOE `35-02-0b` 通过 QSEED4 五档 HiDPI 切换，PianoStatus 三页均在壁纸和系统设置上方截屏留档。

## 历史基线

以下为 2026-12-27 在 16 GB / 512 GB `piano` 上以 `500a4b3a` 配套 TurnipMetal v0.17.0 桌面与启动镜像实测。

`AGXAccelerator` · `MetalPluginName = TurnipMetal` · `MetalPluginClassName = TurnipMetalDevice` · `gpu-core-count = 6` · 11520 MiB GPU / 1536 MiB WindowServer · DCVS 1100 MHz · ACD on · Slumber 5.57 ms.

`/opt/piano/libexec/piano-metal-probe` · `system` PASS · `surface-sync` PASS (0/8) · `tg-barrier` PASS (0/22, ≤32 KiB) · `pass-hazard` PASS (0/4) · `fp32` 2654–2690 GFLOPS.

`Sm8750Dpu` 在 3200×2136 @ 120.0 Hz 完成 2515/2515 次 UBWC 翻转，欠载、延迟锁存和 SMMU 故障均为 0。早期启动曾观察到一次 GPU 页故障，无挂起或重置，探针期间未复现。主机编译并运行一致性测试框架的单元测试，有 `clang++` 时还检查着色器语法。主机未执行 `Metal4.mm` 或 `IndirectCommands.mm`，Metal 4 与 ICB 的实机覆盖和压力测试仍在扩展。

## 从应用到屏幕

1. [加速器描述文件](../drivers/soc/gpu/Sm8750Gpu.json) 指定 `TurnipMetal` 和 `TurnipMetalDevice`。Metal 加载 `/System/Library/Extensions/TurnipMetal.bundle`。PianoStatus 显示检测到的插件，HardwareDiag 还会显示类名。
2. 着色器缓存未命中时，[驱动](../userland/metal/driver/Compiler.mm) 把目标、插件路径和缓存标识交给 `MTLCompiler`。独立进程运行 `Contents/Resources/libAdrenoCompiler.dylib`。编译器读取 AIR 位码，转换为 NIR，再由 ir3 生成 Adreno 机器码。驱动和编译器按 [shader_abi.h](../userland/metal/shader_abi.h) 交换数据。
3. [后端](../userland/metal/backend/) 使用 Mesa Turnip，通过 [gpu_abi.h](../drivers/soc/gpu/Sm8750Gpu/gpu_abi.h) 提交任务。[内核核心](../drivers/soc/gpu/Sm8750Gpu/core/) 管理映射、驻留、调度与完成通知。GPU 使用 39 位虚拟地址空间。每条连接各自持有缓冲对象、队列和时间线事件的句柄。 `GpuAbiVersion = 2`，`GpuOpenType = 0x41330002`。7 是 `GpuMethodSubmit` 选择器，12 是 Bind。着色器接口与编译器缓存标识分别维护。
4. 合成器通过 [GpuFrame.h](../drivers/soc/gpu/GpuFrame.h) 等待底图和叠加层的写入完成。刷新任务可以只查询完成状态，画面未就绪时保留前一帧。视频编码器等待自己的输入表面。截图读取期间暂缓交换完成通知，防止 WindowServer 提前复用画面。只有启用四混合器硬件光标路径，缩放后的指针才可能在桌面等待 GPU 时独立移动。双混合器 BOE 面板默认 `native-gop-display-hw-cursor=0`，由 WindowServer 合成软件指针。指针移动不能证明桌面已翻转。

平台签名的 `com.apple.WindowServer` 独占环 0，可抢占应用。环 1–3 按所有者亲和性与 GPU 时间公平分配，通过跨环依赖排序。默认 `sm8750-gpu-mem-ws-reserve-mib=1536`，映射上限为零时按 RAM 计算。静态后端与编译器共用 Mesa。恢复跟踪事件和表面依赖，在归责前复核原环与围栏。

桌面持续争用 6 ms 后，调度器请求给应用一个受保护的 2 ms 时间片。作业边界和切换仍会增加延迟。排查卡顿时，先对照各环争用、切换请求及表面到达各阶段耗时，再判断是否为渲染瓶颈。

每台设备用两个暂存槽上传纹理。若两次上传使用不同的独立私有存储，驱动可在检查前一次传输时打包下一次上传。提交和同步回读仍严格按序执行，最多缓存一个不超过 4 MiB 的空闲缓冲区。驱动只需获取一次命令池锁即可批量回收已退役的命令缓冲区，解锁后按先进先出顺序关闭排队的缓冲区对象（BO）。分段提交遭拒时，先前的工作可能仍在运行。驱动在交付回读数据前检查完成状态和故障，并隔离状态不明的工作。无需反馈的 Metal 4 提交省去末尾隐式 WFI 计时，保留显式采样、经典路径计时和分段屏障。

Metal 4 已实现队列、命令分配器、缓冲与编码器、参数表、编译器、计数器、ICB、8×8 SIMD 组矩阵、冒险跟踪、单平面张量、管线归档和纹理视图池。另有稀疏堆、纹理、深度及放置路径。网格着色器在渲染前以计算方式执行。光线追踪受能力检查约束。

仍不支持 ICB 中的网格、多平面张量、曲线光追或遍历指标。实现范围与逐项真机通过率须分开，另验桌面竞争、抢占恢复、内存压力和持续渲染。

## 成套构建

以下为私有源码构建，公开预编译流程禁止沿用该缓存配置。按[构建指南](BUILD.md) 准备 SDK、固件和容器。将 `inputs` 指向输入目录，将 `out` 指向仓库外能容纳完整桌面的可写目录。以下命令把缓存写入 `out`，输入目录可保持只读。

先按[操作手册](INSTALL-RUNBOOK.md)核实扇区数和 Android 空间。下例仅适用于 512 GB、Android 16 GiB，`--esp --persistent-data --reset-after 0` 供 desktop 使用，不可直接传给 bundle。

boot 和 desktop 默认 300 秒复位。`--reset-after 0` 关闭定时复位，仍保留 [180 秒启动守卫](ARCHITECTURE.md#启动守卫与回退)。若 WindowServer 未及时执行，设备会复位至 `normal`。执行后可持续运行。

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

3200×2136 面板的[扫描带宽](../drivers/soc/display/Sm8750Dpu/DpuHw.h) 独立于 CPU 请求。60 Hz 模式的垂直总行数较大，平均投票与 120 Hz 相同。 公开预编译版用可分离线性 QSEED 滤波，常规版使用 OnePlus `DpuScaleLut.h`。同模式比对缩放与接缝，标注版本及滤波类型。PianoStatus 可辅助核对插件、模式和刷新率。时钟上限或 IRQ 指标不代表 GPU 瞬时频率。

BOE 和 CSOT 路径均按启动几何判断 QSEED4 资格，全屏 `VIG0+VIG1 → LM0+LM1`（2×1600）和 4×800 均可。`DMA4+DMA5` 独立硬件光标另需四个混合器。双混合器 BOE 默认 `native-gop-display-hw-cursor=0`，WindowServer 合成光标，仍可直接翻页。

五档 HiDPI 的 2× 画布依次为 150% `4266x2848` · 175% `3658x2442` · 200% `3200x2136` · 225% `2844x1898` · 250% `2560x1708`。200% 从原点覆盖全屏时无需重采样。切换到 250% 用 `piano-bench modes 1280x854`，参数是逻辑尺寸。BOE `35-02-0b` 五档实测欠载、解码错误、SMMU 故障和锁存超时均为零。分别核对缩放就绪 `sm8750-dpu-scale-ready=Yes`、显示结果 `result=shown` 和复制计数 `frames-copied=0`。公开线性滤波与常规 LUT 构建应在相同模式和刷新率下比较。

MDSS 掉电后系数 RAM 丢失。冷唤醒时仅对活跃 CTL 的 pipe/fetch 掩码选中且启用缩放的 VIG 在 `CTL_FLUSH` 前重载 QSEED4 LUT。实机 CSOT `42-02-0a` 与缩放冷唤醒目视检查仍待验证。

菜单栏读数采用紧凑对称留白。「未限频 · 最高 1100 MHz」中的频率是 GPU 上限。面板隐藏仅有 `--` 的详情行和缺少接口的网络行，已有名称的接口即使流量为零也可显示。未知功率不等于零。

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

桌面包含 `/opt/piano/libexec/piano-metal-probe`。另在**构建容器内**运行 `python3 tools/build-support/metal_programs.py OUTPUT` 生成[三种独立程序](../userland/bench/README.md)。默认桌面和公开用户态归档均不含这三项。`--driver PATH.bundle` 只更改当前进程。

- 在平板用 `metal-conformance --list` 列举用例，再按用例或分组名运行。常规验证排除故意制造故障的 `fault` 组。主机同名检查只运行框架单测与有条件的着色器语法检查。
- `metal-bench [submits encoding passes layers meshes memory pipelines]` 可选一项或多项。`metal-rays [--frames N] [--picture FILE.png]` 测量构建、重拟合和遍历。记录参数、温度、设置和帧数。
- `metal-bench --compare BEFORE.bundle AFTER.bundle [SECTION]...` 交替运行两个驱动，各跑七次。两组范围没有重叠时才报告差异。对比扫描输出布局不同的驱动时，请用离屏负载。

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
- 验证 Core Image、IOSurface 共享与硬件编解码。在开发设备运行[一致性测试](../tests/metal/conformance/)。主动注入故障的用例另行安排恢复测试窗口。 区分 DPU 欠载、延迟锁存、显示 SMMU 故障、GPU 页故障、挂起和复位，计入启动阶段。对每组记录通过、失败和跳过数。VideoToolbox 另记 8K HEVC 的位深、帧率与低延迟设置，检查关闭错误及表面释放。

回退时请参阅[恢复指南](INSTALL.md#恢复)。启动产物、内核集合、信任缓存和桌面应来自同一套已知可用的构建。切换插件无法改变内核 ABI。保留用户数据和自行修改的启动文件。若 Data 卷已被较新版 macOS 使用，请勿降级系统。
