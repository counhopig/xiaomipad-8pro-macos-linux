<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
<div align="center">

# Xiaomi Pad 8 Pro (`piano`) 原生 macOS 27.3

**在 x86_64 Linux + Docker 上为小米平板 8 Pro（SM8750 / `piano`）构建原生 macOS**

![version](https://img.shields.io/badge/version-1.3.3-brightgreen)
![board](https://img.shields.io/badge/board-Xiaomi%20Pad%208%20Pro%20%28piano%29-blue)
![status](https://img.shields.io/badge/macOS%2027.3-Native%20Metal%20V2-brightgreen)
![build](https://img.shields.io/badge/build-Pure%20Linux%20%2B%20Docker-informational)
[![QQ Group](https://img.shields.io/badge/QQ%20Group-1138820925-12B7F5)](#交流群)
[![license](https://img.shields.io/badge/license-BSD--2--Clause--Patent-blue)](LICENSES/)

[新手快速入门](docs/QUICKSTART.md) · [AI Agent 辅助安装](#使用-ai-agentdeepseek--codex--claude-code-等辅助安装) · [快速上手（How to Start）](docs/HOW-TO-START.md) · [硬件支持状态](#硬件支持状态) · [默认账户与内置工具](#默认账户与内置工具) · [上游致谢](#上游项目与致谢) · [交流群](#交流群) · [许可与免责声明](#许可与免责声明) · [English](README.en.md)

</div>

---

## 项目简介

本项目在 **x86_64 Linux + Docker** 上编译 XNU 内核，链接[板级清单](boards/piano/kc-modules.txt)中的 34 个原生模块，并组装小米平板 8 Pro 的 macOS 27.3 系统卷与 Android 双启动组件。

16 GB 内存、512 GB UFS 的 BOE 机型已从内置存储冷启动进入 **macOS 27.3 桌面**。实测触控方向正确，3200×2136 显示、Wi-Fi、蓝牙和扬声器可用。

> **安装与升级说明**　全新安装 `tools/install install` 仍为只读预览（小米 ABL 曾在 fastboot 刷写约 21 GiB 稀疏系统盘时断连）；已有系统的升级 `tools/install update` 现已内置 RAM-Linux 原始 USB 流式写入器（`blkstream`），支持跨版本原地替换 System/Preboot 卷（如 `26C5035r -> 26C62`）并保留 Data 卷。详见[安装与恢复](docs/INSTALL.md)。

> **构建与备份**　仓库含源码、配置和 GPL 模块 `socinfo.ko`，来源见 [NOTICE](NOTICE)。Apple 文件和小米专有固件须在本地准备。请勿分发构建产物。保留与系统版本匹配的原厂 GPT、`boot_a`、`init_boot_a` 和 `vendor_boot_a` 备份。

---

> **双启动前提**　UniXNU 的 Android 菜单项请求启动当前槽位的 Android。安装前请先确认 Android 能从 A 槽正常开机。OTA 后即使 B 槽可用，A 槽校验信息也可能与共享系统分区不匹配。详见[槽位检查](docs/HOW-TO-START.md#23-平板状态检查)。

## 使用 AI Agent（DeepSeek / Codex / Claude Code 等）辅助安装

如果你使用 DeepSeek、Codex、Claude Code、Cursor、Antigravity 等 AI Agent 辅助新手安装或升级，请直接粘贴下面的 Fail-Closed 工程提示词。Agent 会严格锁定 `main` 稳定版路径（Native Metal V2、`--persistent-data --esp --reset-after 0`），按 [Agent 安装运行手册](docs/INSTALL-RUNBOOK.md)（并参考[开发规范](AGENTS.md)、[快速上手指南](docs/HOW-TO-START.md)、[构建文档](docs/BUILD.md)与[安装与恢复](docs/INSTALL.md)）执行预检与安全门控：

```text
请先阅读本仓库的 docs/INSTALL-RUNBOOK.md、docs/QUICKSTART.md 和 AGENTS.md，然后作为 Fail-Closed 安装工程师协助我在小米平板 8 Pro（piano）上完成 main 稳定版原生 macOS 27.3（Native Metal V2，--persistent-data --esp --reset-after 0）的预检、构建/校验、布局预览或升级：

1. 先运行 `python3 tools/piano-doctor.py --inputs <INPUTS> --output <OUT> --work-dir <WORK> --json`，核验宿主环境、WSL2 usbipd、磁盘空间、本地输入元数据、备份 SHA-256 与设备状态（product=piano、unlocked=yes、slot=a、256/512 GB）。
2. 严禁修改仓库源码或补丁脚本；严禁绕过备份、SHA-256、GPT、实时 FDT 或 RAM 试启动健康检查；严禁读取或打印 mipps_keys_local.h 及任何密钥文件；严禁在 256 GB 机型传入 --disk-gib 512 或在日常构建中省略 --reset-after 0。
3. 严格遵守 v1.3.3 安装器边界：tools/install install 与重装仅为只读预览，预览后停止且不得逐条执行 erase/flash；仅在已装系统并获我明确确认后执行 tools/install update --execute（内置 blkstream 与 RAM UEFI 试启动门控）。
4. 任意步骤出现非零退出或不变量不匹配时立即停止，运行 `python3 tools/piano-doctor.py --collect-logs piano-doctor-logs.zip --work-dir <WORK>` 并汇报全部错误码，不做猜测性变通。

现在先从 Phase 0（piano-doctor 预检）开始，汇报结果并等待我确认下一步。
```

## 上游项目与致谢

本项目直接基于以下三个核心开源仓库整合移植，特此致谢：

1. **[`yzddmr6/onepluspad-2pro-macos`](https://github.com/yzddmr6/onepluspad-2pro-macos)**（基于 `v0.11.0`，并持续同步至 `v0.15.0` 通用修复）
   - 提供完整的纯 Linux + Docker XNU 工具链、KernelCollection 链接器、ADT 生成、系统盘构建/签名/信任缓存管线、安装框架以及共享 SM8750 SoC 驱动架构。
2. **[`lenzhang/UniXNU-xiaomipad8pro`](https://github.com/lenzhang/UniXNU-xiaomipad8pro)**（参考 `v0.2.2`）
   - 提供小米平板 8 Pro（`piano`）的硬件 bring-up 事实、DTS/ADT、内核补丁以及板级驱动参考实现（NT36532E 触控、Nanosic WN8030 键盘盖、双 KTZ8866 背光、4× FS19xx 功放、SC8541 / BQ27Z561 / SC96231、BOE/CSOT 面板初始化序列等）。
3. **[`mccding/Snapdragon8Elite-Hackintosh`](https://github.com/mccding/Snapdragon8Elite-Hackintosh)**（`NativeAdrenoMetalV2`，锁定 `17ff3d2`，`BSD-2-Clause-Patent`）
   - 提供 Adreno 830 原生零转译 Metal V2 用户态栈（`AIR -> NIR -> IR3 -> PM4`），已与本仓内核 NTNL 隧道、双后端切换与 `PianoStatus` 深度整合为 `main` 默认图形后端。

同时参考了 [`yzddmr6/linux-sm8750`](https://github.com/yzddmr6/linux-sm8750)、[`slwyts/Project-SunUEFI`](https://github.com/slwyts/Project-SunUEFI)（SC8541 降档 BUSOCP 保护、WN8030 键盘盖休眠与 VA 麦克风 HPF 恢复）、UniXNU、Droid-VM 与 Mesa（Turnip）等社区项目，完整归属见 [NOTICE](NOTICE)。

### 本仓库的主要贡献

在上述三个上游项目的基础上，本仓库完成了面向小米平板 8 Pro（`piano`）的工程整合与多项原创增强：

- **纯 Linux + Docker 单机型完整构建链与全仓 `piano` 独立化**：整合 34 个原生模块、XNU 补丁、`/opt/piano` 用户态目录、`UniXNU.efi` 引导配置与 Data 卷自动迁移脚本（`project-links.sh`），打通纯 Linux 环境编译、签名、信任缓存校验与 ESP 热更新流程。
- **v1.3.0 调度、中断功耗、外设与安装器可靠性优化（同步 `yzddmr6/onepluspad-2pro-macos` `v0.15.0` 与 `slwyts/Project-SunUEFI`）**：
  - **CPU/GPU/DDR 与显示**：恢复对称 CPU 调频限速并在抢占间保留 `UTIL_EST`；新增按需 split-BCM DDR 投票（8 ms CPU 升频防抖、64 ms 降频回滞，适配 `piano` 3200×2136 扫描输出）；`wakeBoostKhz` 对齐至 734 MHz 并阻尼慢速视频节奏；GPU 挂起自动跳过非 0 号范围同源任务、60 s 内 3 次挂起封禁并允许 10 s 活跃计算（`sm8750-gpu-hang-ms` 覆盖 10001..60000 ms 时同步抬升 `busyMs` 并记录初始化错误）；DPU SMMU 启用 `SCTLR.HUPCF` 抗瞬态故障、`gop-shot` 读帧保持及 Mesa `85fda3b` `ir3_legalize.c` 循环出口修复。
  - **中断驱动功耗与休眠**：Wi-Fi 改走根端口 MSI（GIC SPI 141）且仅在收到对端帧后开启 AWDL RX 选择；`PianoButtons` 改为等待 PMIC SPMI 中断；`Sm8750Dwc3` 接入 `console_pstore_follow` 与截止时间等待并保留 `Sm8750UsbSpiMux`；`Sm8750Sensors` 改为截止时间等待；修正 `piano` 霍尔 PDC 唤醒（GPIO 80 / PDC 122 / INTID 665）与 `Sm8750TlmmIrq` v2 `wakeSlot`；参考 `slwyts/Project-SunUEFI` 修复 WN8030 键盘盖休眠误唤醒、合盖关触控板与唤醒恢复。
  - **外设、媒体、KeyStore 与电源**：USB xHCI 排空等时完成并保留 5 个 Apple USB kext（补齐 `AppleAudioClock::Utility::getUSBAudioAlignment()` 桩）；参考 `slwyts/Project-SunUEFI` 加入 SC8541 并联 Buck 降档 BUSOCP 保护与 VA 麦克风 150 Hz HPF 恢复；立体声四扬声器按屏幕旋转方向映射声道；视频发布对齐的 `IOSurfaceAllocSize` 并收敛至 level-6 事件日志；相机支持休眠 `waitForWake()` 及 CMIO 默认/占用策略；KeyStore 补齐 26C62 查询与 selector 43 软件 EC/Kyber 引用密钥；`piano-torch` 支持控制台用户免 `sudo` 访问。
  - **XNU 与安装器**：合入瞬态共享缓存缺页重试（`#548`）与 `piano_panic_trace`；`boot_slot.py` 支持在 `/dev/sde` 标记 `boot_a` A 槽成功（`/run` 暂存、SHA-256 校验与 `/run/installer-hold`），支持含 macOS 备份时重建原厂 GPT、断电撕裂 `boot_a` 恢复、完整保留账户名拦截、`--disk-sectors` 提示与 `xnu-tree` `refs/notes/xnu-tree` 补丁名保留。
- **HyperOS 4 全协议快充引擎（`PianoPower`）**：适配小米 OS4 ADSP 专有属性（`0x21018` PPS、`0x21019` Fixed PD、`0x21012` 未映射 PDO 列表等），实机打通 5 V Buck、DCP、9 V Fixed PD、9 V PPS Buck（3.5 s 续期）、QC 9 V 与 opt-in SC8541 2:1 直充电荷泵（`piano-power-cp=1`）+ 并联 Buck，集成 OS4 MiPPS 认证引擎（可选本地未跟踪 `mipps_keys_local.h`，`piano-power-mipps=0` 可关闭，`cmd 4/5` 500 ms settle，认证后保留 `pdVerified_` 跨越 `ActiveRDO` 刷新）；引入 `StartDetachGuard`、`SET_START` 实测裕量收敛 + 2 A 软启动、泵优先爬坡与并行 Buck 退让、高电流线损 PPS 确认窗口、`CHLS` 80% / 手动旁路 `health_hold`、热拔线 `isDetachSignature`、`PBM_OWNER` 无刷代号刷新（15 s 分组 TTL）、2 次封顶 `retryHold()` 及休眠自主 5 V Buck 交接（`McaSleepHandover`），并新增 `McaUcsiTrace`、`McaMippsTrace`、`McaSleepHandover` 只读诊断属性。
- **硬件级智能旁路供电（OS4 `0x2003`）**：原生调用 ADSP 充电开关实现 5 V / 9 V 硬件电源路径旁路，支持默认 100% 满电自动旁路、80%/85% 充电上限（5% 回滞）、手动旁路（<20% 自动补电至 25%）、JEITA 15–45 °C 温控旁路、4 秒 `bypassGrace` 状态过渡宽限；休眠经 `McaSleepHandover` 交接自主 5 V Buck（按需保留旁路），关机/拔线前强制恢复 `0x2003 = 1`。
- **Iris VPU 3.5 视频硬编解码默认启用**：接入并默认启用 `Sm8750Video`（`sm8750-video=6 sm8750-video-vt=1`）与 `vpu35_4v.mbn`，实机跑通 1080p H.264/HEVC 零拷贝 VideoToolbox 编解码与休眠唤醒，并扩展 `HardwareDiag.app` 检测 `AppleVideoToolboxParavirtualizationDriver`。
- **`PianoStatus.app` 与 `PianoBootMailbox` 日用增强**：
  - 实时合并展示 Buck + SC8541 合计功率、1 位小数功率、快充协议徽章、泵温与双电芯遥测；
  - 新增持久化 **`100% | 80% | 85% | 旁路`** 电池电源模式控制、青色旁路状态显示、「锁定旋转」（`org.piano.sm8750-rotated`）开关与一键 Metal V1/V2 后端切换（菜单栏与展开硬件卡片经 `AGXAccelerator::setProperties("piano-metal-v2")` 实时写入）；
  - 在 `PianoBootMailbox` 新增 `have-fastboot` 与 `request-next = "fastboot"`（经 PMIC `PPID 0x071:0x48`），实现菜单栏一键重启到 Android（A 槽）与 Fastboot；
  - `piano-osk` 识别键盘保护套连接状态（连接物理键盘时自动抑制虚拟键盘误弹，无外接键盘时支持手动重开）。
- **原生零转译 Metal V2 后端（默认启用，`AIR -> NIR -> IR3 -> PM4`）**：
  - `main` 默认启用全桌面零转译模式（`sm8750-metal-v2=1 piano-metal-v2-ws=1`），与 Turnip V1 双后端并存并保留三重回退路径：`--boot-arg sm8750-metal-v2=0 --boot-arg piano-metal-v2-ws=0`、`PianoStatus.app` 一键切换 / `sysctl machdep.sm8750_gpu_metal_v2=0|1`（含按进程 `machdep.sm8750_gpu_metal_v2_pid`）及 `/Library/GPUBundles/NativeAdrenoMetalV2.disable_ws`；
  - 全桌面实机全项门禁验证通过：`WindowServer` 及 19+ 进程零加载 `libvulkan_freedreno.dylib`，Wired 内存下降 **48.1%**（`2,846 -> 1,476 MiB`），GPU `owned-unmapped` 下降 **72.8%**，6.88 分钟深度休眠（`cxsd`/`ddr`/`apss` 99.9% 驻留）与唤醒解锁 0 崩溃/0 GPU 故障/0 DPU 欠载，1080p H.264（311/212 fps）与 4K HEVC（213/172 fps）VideoToolbox 硬编硬解 + `CVMetalTextureCache`/`CoreImage` Metal V2 零拷贝（`30/30` 帧、0 SMMU 故障）；
  - 小米平板 8 Pro（骁龙 8 Elite / Adreno 830）实机 **Geekbench 7.1.2** 成绩：**GPU Metal** 由 V1 Turnip `6,168`（`Path Tracer` 校验失败）跃升至 **V2 Native `10,331`（`+67.5%`，全部子项通过）**；**CPU**（`4.32 GHz` Interactive 满血）达 **Single-Core `2,157` / Multi-Core `6,988`**（峰值 `67.8 °C`，零降频）。
- **内核调度、存储/温控/待机与全栈图形/无线优化**：合入 XNU ARM64 EL0 `mach_absolute_time` 快速路径、SM8750 6+2 Oryon 拓扑/12 MiB L2 ADT、WindowServer 合成线程组 clutch 调度与 `KeyStoreStandIn` handle `-6`；通过 `image/disabled-jobs` 与 `project-links.sh` 精确禁用 7 项有害后台服务并移除 `k27-deny-exec`（保留 Spotlight/应用程序/SMB/SSO）；`Sm8750Thermal` 后台锁六核（`allClusters=0`）治 105 °C 冲顶，并将 `idle_ddr_level` 从 `8` 降至 `5`（`6,671 MB/s`，`3200×2136@120 Hz` 保留 2× 带宽余量，0 DPU 欠载，亮屏静置降至约 `3.9 W`、息屏约 `1.5–1.7 W`）；`NativeUfs` 启用每 bank 独立 SMMU ASID、150 ms Auto-Hibern8（`AHIT=0xc96`）与硬件一致性 DMA；GPU 放宽 512 GiB 地址空间（WindowServer 63.5 GiB / 应用 7 GiB）、休眠掩码与低唤醒邮箱；补齐 Metal P0（未用 memoryless 附件解绑、内存池空闲回收、`DontCareStore`、OOM 重试、磁盘着色器缓存、异步管线编译）与 59 个 Turnip 补丁（0001..0060，缺 0052）；Wi-Fi 启用 AWDL A-MSDU、默认 STA 省电与事件驱动通路，蓝牙 GENI UART 提升 RX 水位（`rx.depth / 2`）并按背压门控 `bt_kick()`（每 BLE 包 UART 中断 `1.60 -> 1.000`、`bluetoothd` 上下文切换 `-67%`、空闲唤醒 `-96%`）；默认启用 `Sm8750Camera`（`sm8750-camera=5`）与 `Sm8750Torch`（`sm8750-torch=2`），内置 BOE 触控 Y 轴校正（`piano-touch-flip=2`）与 WN8030 键盘盖多点修复。

---

## 硬件支持状态

实测机型：小米平板 8 Pro（`piano`，16 GB RAM / 512 GB UFS，BOE 面板 `gpio100=1`）。

✅ 已在上述 BOE 机型验证　🟡 部分功能或外设待验证　⚪ 尚未集成

| 状态 | 子系统 | 实测与实现说明 |
| :---: | --- | --- |
| ✅ | macOS 持久化冷启与双系统切换 | BOE 样机通过 v4 `boot_a`、UniXNU 与 `BOOT.BIN` 与 HyperOS 4.0.6.0 引导组件组合后已完成持久化冷启；`PianoStatus.app` 一键切换 Android 4.0.6.0（A 槽）与 Fastboot，以及重启后自动回到 macOS 均已实机验证通过。 |
| ✅ | 显示与图形（GPU / Metal / Turnip） | BOE 面板以 3200×2136 @ 120 Hz（实测 `119.88–120.88 Hz`，0 欠载）进入桌面，已为 4×800 分割通道补齐连续相位的 QSEED4 跨管线缩放（消除非原生 HiDPI 接缝锯齿）、10×33 原厂 QSEED3LITE LUT 表与全活跃 DSPP 夜览 PCC 唤醒重放。[单层显示实测](docs/HOW-TO-START.md#指针与显示测试)中，指针残影消失，轻负载连续动画期间显示控制器平均每秒翻页 119.91 次（Safari 默认限 60 fps，解除方式见 [FAQ](docs/FAQ.md#为什么浏览器测出来只有-60-hz)）。`Sm8750Gpu` 放宽至 512 GiB 地址空间（实机核验 WindowServer 63.5 GiB、应用 7.0 GiB、0 recovery/故障）、休眠清 `CX_MISC_INT_0_MASK` 与 1000 ms 空闲邮箱唤醒，默认启用 `sm8750-gpu-boost=1` 输入提频与 slumber 预唤醒（`sm8750-gpu-boost=0` 禁用，运行时可切 `machdep.sm8750_gpu_boost`），并经 91 项跨翻译单元 `gpu-abi-contract` 测试锁死 ABI v2 与 `nmv2_transport.h` 一致性；V1 路径已实机验证 **28 补丁 `metal2vulkan`**（消除 `setenv` 竞争、Metal Performance HUD `FramePacing` 耗时上报、全局零拷贝 4:2:0 YCbCr 就地采样与 `kIOSurfaceYCbCrMatrix`/`iosurfacePlane` 透传、P0 memoryless 颜色附件解绑/内存池空闲回收、WindowServer ~484–534 MiB/`DontCareStore`/OOM 重试/磁盘着色器缓存/异步管线编译 + P1 Blender EEVEE/Telegram 修复）及 59 个 Turnip 补丁（0001..0060，缺 0052）；默认启用全桌面 **原生零转译 Metal V2**（`AIR -> NIR -> IR3 -> PM4`，`sm8750-metal-v2=1 piano-metal-v2-ws=1`，保留启动参数、`sysctl machdep.sm8750_gpu_metal_v2`（`0`/`1`）、按进程 `machdep.sm8750_gpu_metal_v2_pid`、`PianoStatus.app` 一键切换 `AGXAccelerator::setProperties("piano-metal-v2")` 与 `.disable_ws` 回退）：`WindowServer` + 19+ 进程零加载 `libvulkan_freedreno.dylib`，Wired 内存 `-48.1%`（`2,846 -> 1,476 MiB`），GPU `owned-unmapped` `-72.8%`，6.88 分钟深睡（`cxsd`/`ddr`/`apss` 99.9%）与 4K HEVC/1080p H.264 零拷贝联测均 0 崩溃/0 GPU 故障/0 DPU 欠载；实机 **Geekbench 7.1.2 GPU Metal** 由 V1 Turnip `6,168`（`Path Tracer` 校验失败）跃升至 **V2 Native `10,331`（`+67.5%`，全部子项通过）**，**CPU** 达 **`2,157 / 6,988`**（`67.8 °C` 零降频）。`PianoBacklight` 改用独立工作线程与请求去重避免背光渐变拖慢 UFS。CSOT 面板初始化和时序仅通过主机模拟测试。 |
| ✅ | 视频硬编解码（Iris VPU 3.5） | `Sm8750Video`（`sm8750-video=6 sm8750-video-vt=1`，加载 `vpu35_4v.mbn`）已实机验证 PAS 9 鉴权、10/10 休眠唤醒及零拷贝 VideoToolbox 1080p H.264（311/212 fps）与 4K HEVC（213/172 fps）硬件编解码 + `CVMetalTextureCache`/`CoreImage` Metal V2 渲染（`30/30` 帧零拷贝、0 SMMU 故障），已收口 `Bringup::v3()`/`releaseResidentSession()`/VT 消息路径大栈帧根治冷启 `vn_rdwr` 栈溢出 Panic，并补齐 `Sm8750VideoService.bundle`（只读联合挂载 `/System/Library/Video/Plug-Ins` 支持 `VTDecoderXPCService` 沙盒硬解，实机验证 `avc1`/`hvc1`/`av01` 硬解就绪）、16 路并发宏块预算、多路编码与 HEIC 网格解码，静默常规 SMMU 日志并将账本迁至 `IOMalloc`。 |
| ✅ | 触控屏（NT36532E） | `drivers/board/piano/touch`：默认 SPI2 **19.2 MHz**（`piano-touch-khz=19200`；默认 `piano-touch-bus=0` 下 GENI 失败回退至同引脚 GPIO 模拟 SPI，`--boot-arg piano-touch-khz=9600` 用于手动降频）+ GPIO100 双模组识别、BOE 固件 `v0x13` 下载与 HW-CRC 校验；默认纯原生多点直触（`piano-touch-mt=0`，1–10 指直通 `PianoTouchScreen`，不再发布虚拟触控板或旧 `PianoTouchHID` 设备，保留 `piano-touch-mt=1` 显式启用），预分配复用 HID 上报缓冲（`fScreenReportBuf`）并在 `handleReport()` 前触发 GPU slumber 预唤醒；通过 `NativeGopDisplay` publish 通知零轮询绑定 `displayUUID`，默认内置 `piano-touch-flip=2` 修复 BOE 面板 Y 轴方向 |
| ✅ | Wi-Fi 与蓝牙（WCN7860） | `Sm8750Wifi`（PCIe0 + 8 路供电 + OS4.0.6.0 固件，支持 AWDL A-MSDU、按信号强度优选 5 GHz/DFS AP 与弱信号自动刷新扫描、默认 STA 省电 `sm8750_wifi_ps=1`、事件驱动通路及 WMI 密钥安装校验与凭据内存擦除）与 `Sm8750Bluetooth`（UART14 + `PM8550VE_F` GPIO3 `BT_EN` + `gngbtfw20`/`gngbtnv20.b2e`，保留经典/低功耗扩展扫描；GENI UART RX 水位提升至 `rx.depth / 2` 并按背压门控 `bt_kick()`，每 BLE 包 UART 中断 `1.60 -> 1.000`、`bluetoothd` 上下文切换 `-67%`、空闲唤醒 `-96%`）；屏幕共享锁定标准模式（`preventHighPerformanceConnections=1`）。 |
| ✅ | 扬声器与麦克风 | 四路 FourSemi FS19xx 功放（本机 `fs19xx.fsm`）与 VA DMIC 麦克风已实测可用，逐声道定位待复测。 |
| ✅ | 键盘盖与触控板（WN8030） | [官方键盘盖实测](docs/HOW-TO-START.md#官方键盘盖的触控板手势)中，单指移动、点按、捏合缩放、双指滚到底边再返回、三指手势、热插拔以及合盖休眠与开盖唤醒均已实机验证通过。硬件触控板固定 3 指报告槽位，不支持四指手势。 |
| ✅ | UFS、SMMU 与 USB 设备模式 | `NativeUfs` 实机验证每 bank 独立 SMMU ASID（`bank=82 asid=82`）、150 ms Auto-Hibern8（`AHIT=0xc96`）、硬件一致性 DMA 与 `NativeRamBlock` 5 stages，零 SMMU/UFS 故障；`F_NOCACHE` 128 MiB 实测写 `1,609.5 MiB/s` / 读 `1,275.5 MiB/s`。主机已识别 USB 串口和 CDC-NCM。 |
| ✅ | 电源、快充、智能旁路与温控 | 默认启用 `piano-power-policy=1`（9 V PPS / Fixed PD Buck 与 OS4 `0x2003` 硬件级智能旁路供电），SC8541 2:1 电荷泵（`piano-power-cp=1`）保持 opt-in。已接入 macOS 低电量模式端到端联动（实机验证开启 `lowpowermode=1` 时 Perf 锁 2.4 GHz / Prime 锁 2.2464 GHz / GPU 锁 342 MHz，关闭恢复）、`AppleSMC` / `AppleSMCClient`（`CHLS` 充电上限 + type-0 `0xb8` 防 `PerfPowerServices` 占满单核）与 `ChargerData[NotChargingReason] = 0x01000000`（实机验证 80% 限充触发旁路与 bit 24 上报、`PerfPowerServices` 0.0% 空载）。Wave-5 已实机闭环验证：**酷态科 10 号 mini 达 `47.70 W`（`+37.46 W` / `+9.45 A` 入电池）**、**小米官方 45 W C2C 达 `34.08 W`（`+27.50 W` / `+6.18 A` 入电池）**，连续无缝热换 0 故障、0 误锁存；合盖休眠通过 `McaSleepHandover` 自主交接安全 5 V Buck；`Sm8750Dwc3` `wall-idle`（接入 `0x2000c` `McaReadings.type`、`sm8750-dwc3-wall-idle=0` 可回滚）保障墙充不误拉 D+ 且 PC COM7 秒连（墙充唤醒保持 `wall-idle` 与 SPI 133 unmasked）。温控 `allClusters=0` 后台锁六核、6+2 Oryon 拓扑/12 MiB L2 与空闲 DDR 降档 `idle_ddr_level = 8 -> 5`（`6,671 MB/s`，`3200×2136@120 Hz` 保留 2× 带宽余量，0 DPU 欠载）已实机验证，亮屏稳态 CPU/GPU 约 41–43 °C，亮屏静置降至约 `3.9 W`（息屏约 `1.5–1.7 W`），不再 105 °C 冲顶；launchd 精确 7 项禁用已在二次开机实测全部清零并保留 Spotlight。 |
| ✅ | 传感器与 USB Host | `Sm8750Sensors` 已切换为 `Sm8750DisplayFollow` 与 `PianoKeyboard`（`attached` + 霍尔 `hall`）事件驱动通知。USB Host 默认启用 **`ARMPlatformStandIn` 共享 GICv3 SPI 133 零轮询中断复用**（`sm8750-usb-irq=1`）、**USB 3.2 5 Gbps QMP PIPE + 实时 UEFI 校准快照/恢复**（`sm8750-usbhost-utmi=0`，`CSFTRST` 超时自动无毛刺回退 UTMI）、`IOPlatformExpert::PMRegisterDevice` 真实电源层级、`NubPowerPolicy` 功率预算与 `xhci-abi.py route-ir0`；已在实机完成全链路闭环验证（开机捕获 `155/166` UEFI 校准寄存器、1.4 ms `reverse -> normal` 正反盲插、0.6 s 枚举外接鼠标 `046d:c52b`、Host 期间 `1,400/1,400` 硬件 SPI 133 中断零轮询、拔出自动恢复 UTMI 并无缝交还 Device 串口与 USB-NCM；外接 USB 3.2 高速存储吞吐待补测）。未接外设时，USB 列表为空属正常现象。 |
| ✅ | 内置摄像头与闪光灯 | `tools/build` 已对 `piano` 默认启用 `sm8750-torch=2` 与 `sm8750-camera=5`。[闪光灯](drivers/soc/torch/README.md) `on/off/flash`（含 400 mA 硬件定时拍照脉冲）实机通过。[相机](drivers/soc/camera/INTEGRATION.md)完成 `L1 → L2 → L3 → L5` 逐级实机验收并已升级为**按需 4 KiB L3 SMMU 页表**（移除开机 16 MiB 连续物理内存常驻预留）：开机零预留，后摄 S5KJN1（`0x38e1`，`4080×3072` / 4096 个离散 4 KiB 页 + 10 页 L3 页表）与前摄 OV32D40（`0x5632`，`3264×1836` / 2048 个离散 4 KiB 页 + 6 页 L3 页表）单摄 RAW10 AE 收敛、常驻 1080p @ 30 fps Spectra TFE 980 硬件 ISP 与 GT9764 自动对焦通过，空闲退出释放全部缓冲且 4 路相机 GPIO 全 `No`。 |
| ⚪ | Hexagon NPU | macOS 尚无已验证的推理路径。CDSP 保留区与现有传感器和音频内存分配冲突。 |

---

## 默认账户与内置工具

全新构建的系统盘包含以下默认配置。

| 项目 | 默认值 | 说明 |
|---|---|---|
| 默认管理员账户 | **`admin`** | 管理员权限，默认自动登录 |
| 默认密码 | **`admin`** | 首次进入桌面后请在「系统设置 → 用户与群组」修改 |
| 默认本机名 | `Xiaomi Pad 8 Pro (XXXX)` | 首次启动自动按 Wi-Fi MAC 后四位生成 |
| 状态栏工具 | **`PianoStatus.app`** | 顶部菜单栏显示 `Xiaomi Pad 8 Pro` 实时 CPU/内存/网速/1 位小数快充功率与协议徽章（`MiPPS 2:1`/`PPS 2:1`/`PPS 9V`/`PD 9V`/`QC 9V`）/SC8541 泵温/双电芯/温控，内置持久化智能旁路与充电上限切换（`100% \| 80% \| 85% \| 旁路`）、一键 Metal V1/V2 后端切换（经 `AGXAccelerator::setProperties("piano-metal-v2")`）及一键重启到 Android / Fastboot |
| 硬件与传感器检测 | **`HardwareDiag.app`** / `hardware-diag` | 图形界面提供光照、加速度计方向与霍尔读数，支持触控、按键、显示、音频回放、Wi-Fi 和 BLE 交互测试。命令行提供快照、Metal 自检和存储测速。 |

---

首次登录后请立即更改默认密码。ESP 热更新不会改动已有账号。

## 快速开始

以下示例使用实测 512 GB 机型的 124552192 个 4096 字节扇区，分配 16 GiB 给 Android。请按目标平板的 GPT 调整（UEFI 与 DarwinLoader 会在每次启动时按 ABL 实时设备树动态计算内存表，同一安装包支持 8/12/16 GB 机型）。预览会临时启动 RAM 维护环境，操作前先保存工作。

[快速上手指南](docs/HOW-TO-START.md)列出了构建依赖、固件清单、启动菜单和诊断工具的用法。

```sh
export SERIAL=YOUR_FASTBOOT_SERIAL  # 替换为 fastboot devices 显示的序列号
export LD_LIBRARY_PATH=$HOME/.local/lib

# 1. 构建完整 android-macos 持久化安装包（约 22 GiB）
python3 tools/build bundle \
  --inputs /path/to/inputs --output /path/to/out-piano \
  --layout android-macos --disk-sectors 124552192 --android-gib 16

# 2. 通过 USB 预览分区布局，不写入系统盘
python3 tools/install --serial "${SERIAL:?Set SERIAL first}" \
  --bundle /path/to/out-piano/bundle-android-macos \
  --layout android-macos --android-gib 16 \
  --work /path/to/install-piano

# 3. 回归测试
python3 -m unittest tests.boot.test_memory_map tests.boot.test_dynamic_memory \
  tests.boot.test_boot_hook tests.boot.test_boot_compose \
  tests.build.test_build_cache tests.image.test_persist_name
```

更多底层文档见 [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)、[docs/BUILD.md](docs/BUILD.md) 与 [docs/FAQ.md](docs/FAQ.md)。

---

## 交流群

欢迎加入小米平板 8 Pro 原生 macOS 交流群，一起交流构建经验、实机测试反馈与日常使用技巧：

- **QQ 交流群**：**`1138820925`**

<div align="center">
  <img src="docs/images/qq-group.jpg" width="260" alt="小米平板 8 Pro macOS QQ 交流群 1138820925" />
</div>

---

## 许可与免责声明

原创代码采用 `BSD-2-Clause-Patent`，XNU 补丁采用 `APSL-2.0`，取自 Linux 的代码采用 `GPL-2.0-only`，Mesa/Turnip 补丁采用 `MIT`，项目图片采用 `CC-BY-4.0`。以各文件 SPDX 标识为准，全文见 [LICENSES/](LICENSES/)，第三方归属见 [NOTICE](NOTICE)。

<details>
<summary>免责声明（点击展开）</summary>

- 本项目为实验性移植版本，按“现状”提供，不附带任何明示或默示担保。
- 解锁 Bootloader、刷写内核或调整分区均有风险，可能导致数据丢失或设备无法启动；请自行做好完整备份并承担风险。
- 本项目与 Apple、Qualcomm、Xiaomi、OnePlus 均无关联，不包含也不分发任何 Apple 二进制或小米原厂固件镜像。

</details>
