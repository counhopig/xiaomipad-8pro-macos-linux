<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
<div align="center">

# Xiaomi Pad 8 Pro (`piano`) 原生 macOS 27.3

**在 x86_64 Linux + Docker 上为小米平板 8 Pro（SM8750 / `piano`）构建原生 macOS**

![version](https://img.shields.io/badge/version-1.4.0-brightgreen)
![board](https://img.shields.io/badge/board-Xiaomi%20Pad%208%20Pro%20%28piano%29-blue)
![status](https://img.shields.io/badge/macOS%2027.3-TurnipMetal-blue)
![build](https://img.shields.io/badge/build-Pure%20Linux%20%2B%20Docker-informational)
[![QQ Group](https://img.shields.io/badge/QQ%20Group-1138820925-12B7F5)](#交流群)
[![license](https://img.shields.io/badge/license-PolyForm_NC_AND_MITNC_1.1-blue)](LICENSE)

[快速上手](docs/HOW-TO-START.md) · [安装与恢复](docs/INSTALL.md) · [操作手册](docs/INSTALL-RUNBOOK.md) · [更新记录](CHANGELOG.md)

</div>

---

## 项目简介

本项目在 **x86_64 Linux + Docker** 上编译 XNU 内核，链接[板级清单](boards/piano/kc-modules.txt)中的 34 个原生模块，并组装小米平板 8 Pro 的 macOS 27.3 系统卷与 Android 双启动组件。

16 GB 内存、512 GB UFS 的 BOE 机型已从内置存储冷启动进入 **macOS 27.3 桌面**。实测触控方向正确，3200×2136 显示、Wi-Fi、蓝牙和扬声器可用。

## 1.4.0 更新要点

- **[TurnipMetal v0.17.0](docs/METAL.md)**。`TurnipMetal.bundle` 与 `libAdrenoCompiler.dylib` 配套，支持 Metal 4 和间接命令缓冲区（ICB）。Adreno 830 报告 6 核，WindowServer 独占环 0，可抢占其余三个应用环。样机报告 GPU 内存 11520 MiB，其中为 WindowServer 预留 1536 MiB。DCVS 达到 1100 MHz，ACD 开启，Slumber 唤醒耗时 5.57 ms。
- `500a4b3a` · 2026-12-27 · 16 GB / 512 GB · `/opt/piano/libexec/piano-metal-probe` · `system` PASS · `surface-sync` 0/8 · `tg-barrier` 0/22 · `pass-hazard` 0/4 · FP32 2654–2690 GFLOPS.
- 主机编译并运行一致性测试框架的单元测试，有 `clang++` 时还检查着色器语法。主机未执行 `Metal4.mm` 或 `IndirectCommands.mm`，Metal 4 与 ICB 的实机覆盖和压力测试仍在扩展。早期启动曾有一次 GPU 页故障，无挂起或重置，探针中未复现。
- MiPPS 2:1 默认关闭，默认构建无密钥。私有构建在两款适配器上成功启用，6 A 协商时摘要 65 ms，80% 电量时实测输入 34.2 W，电池峰值 5.952 A。
- **日常使用**。官方键盘盖背光保持至空闲超时。PianoPower 保护恒压收尾和温控旁路、恢复空闲 ICL 并标注分组报价。DWC3 限制 `wall-idle` 轮询间隔，保护新接入的 USB 枚举。
- `tools/piano-doctor.py` 检查 GPU 与 Wi-Fi 固件。Fastboot 仅按原厂精确长度识别容量，其他布局先用 RAM 安装器检查。

> 新装和重装只预览。已有系统按预览分别判断 System/Preboot 替换和 boot_a 重建。确认后才能执行。

> **构建与备份**　仓库含源码、配置和 GPL 模块 `socinfo.ko`，来源见 [NOTICE](NOTICE)。Apple 文件和小米专有固件须在本地准备。请勿分发构建产物。保留与系统版本匹配的原厂 GPT、`boot_a`、`init_boot_a` 和 `vendor_boot_a` 备份。

---

> **双启动前提**　UniXNU 的 Android 菜单项请求启动当前槽位的 Android。安装前请先确认 Android 能从 A 槽正常开机。OTA 后即使 B 槽可用，A 槽校验信息也可能与共享系统分区不匹配。详见[槽位检查](docs/HOW-TO-START.md#23-平板状态检查)。

## 辅助安装

使用获准的 DeepSeek、Codex 或 Gemini 前，先确认授权范围。依项目许可规则排除 Anthropic 和 Claude。可将下列要求交给助手。

> 按[操作手册](docs/INSTALL-RUNBOOK.md)从 Phase 0 开始，逐步报告实证。不得接触密钥或绕过备份。构建 bundle 由工具设置内部桌面参数。新装预览后停止。更新须另行批准，失败时保留原始记录并在仓库外收集脱敏日志。

## 上游项目与致谢

本项目直接基于以下三个核心开源仓库整合移植，特此致谢：

1. **[`yzddmr6/onepluspad-2pro-macos`](https://github.com/yzddmr6/onepluspad-2pro-macos)**（移植基于 `v0.11.0`，图形栈同步至 `v0.17.0`）
   - 提供完整的纯 Linux + Docker XNU 工具链、KernelCollection 链接器、ADT 生成、系统盘构建/签名/信任缓存管线、安装框架以及共享 SM8750 SoC 驱动架构、TurnipMetal 和 Adreno 830 驱动。
2. **[`lenzhang/UniXNU-xiaomipad8pro`](https://github.com/lenzhang/UniXNU-xiaomipad8pro)**（参考 `v0.2.2`）
   - 提供小米平板 8 Pro（`piano`）的硬件 bring-up 事实、DTS/ADT、内核补丁以及板级驱动参考实现（NT36532E 触控、Nanosic WN8030 键盘盖、双 KTZ8866 背光、4× FS19xx 功放、SC8541 / BQ27Z561 / SC96231、BOE/CSOT 面板初始化序列等）。
3. **[Mesa](https://gitlab.freedesktop.org/mesa/mesa)** (Turnip, NIR, ir3, MIT)
   - 图形后端与进程外着色器编译器使用同一份 [Mesa 提交](pins/mesa.lock.toml) 和[补丁序列](userland/metal/mesa/)。

同时参考了 [`yzddmr6/linux-sm8750`](https://github.com/yzddmr6/linux-sm8750)、[`slwyts/Project-SunUEFI`](https://github.com/slwyts/Project-SunUEFI)（SC8541 降档 BUSOCP 保护、WN8030 键盘盖休眠与 VA 麦克风 HPF 恢复）、UniXNU、Droid-VM 与 Mesa（Turnip）等社区项目，完整归属见 [NOTICE](NOTICE)。

### 本仓库的主要贡献

在上述三个上游项目的基础上，本仓库完成了面向小米平板 8 Pro（`piano`）的工程整合与多项原创增强：

- [PianoPower](drivers/soc/power/README.md) 默认 `piano-power-policy=1`。9 V PPS、12/9 V 固定 PD 和 QC 按能力选择。电荷泵需 `piano-power-cp=1`，`piano-power-mipps=0` 可禁认证。
- **Iris VPU 3.5 视频硬编解码默认启用**：接入并默认启用 `Sm8750Video`（`sm8750-video=6 sm8750-video-vt=1`）与 `vpu35_4v.mbn`，实机跑通 1080p H.264/HEVC 零拷贝 VideoToolbox 编解码与休眠唤醒，并扩展 `HardwareDiag.app` 检测 `AppleVideoToolboxParavirtualizationDriver`。
- **`PianoStatus.app` 与 `PianoBootMailbox` 日用增强**：
  - 实时合并展示 Buck + SC8541 合计功率、1 位小数功率、快充协议徽章、泵温与双电芯遥测；
  - PianoStatus 保留 **`100% | 80% | 85% | 旁路`** 电源模式、旁路状态显示和「锁定旋转」开关（`org.piano.sm8750-rotated`）。硬件卡片只读显示已注册的 Metal 插件。
  - 在 `PianoBootMailbox` 新增 `have-fastboot` 与 `request-next = "fastboot"`（经 PMIC `PPID 0x071:0x48`），实现菜单栏一键重启到 Android（A 槽）与 Fastboot；
  - `piano-osk` 识别键盘保护套连接状态（连接物理键盘时自动抑制虚拟键盘误弹，无外接键盘时支持手动重开）。
- **[小米平板上的 TurnipMetal](docs/METAL.md)**。桌面包含一套已签名的驱动包和编译器插件。驱动与内核共用 `gpu_abi.h`，显示和视频编码只等待所读表面的 GPU 写入完成。
  - 默认启用输入预唤醒。最后一次触摸后，GPU 在 300 ms 内请求至少 734 MHz，温控和功耗上限优先。
  - 内核集合、驱动、编译器和信任缓存必须配套，详见[平板验收和回退](docs/METAL.md#平板验收和回退)。
- **内核调度、存储/温控/待机与全栈图形/无线优化**：合入 XNU ARM64 EL0 `mach_absolute_time` 快速路径、SM8750 6+2 Oryon 拓扑/12 MiB L2 ADT、WindowServer 合成线程组 clutch 调度与 `KeyStoreStandIn` handle `-6`；通过 `image/disabled-jobs` 与 `project-links.sh` 精确禁用 7 项有害后台服务并移除 `k27-deny-exec`（保留 Spotlight/应用程序/SMB/SSO）；`Sm8750Thermal` 后台锁六核（`allClusters=0`）治 105 °C 冲顶，显示带宽按当前面板时序计算；`NativeUfs` 启用每 bank 独立 SMMU ASID、150 ms Auto-Hibern8（`AHIT=0xc96`）与硬件一致性 DMA；Wi-Fi 启用 AWDL A-MSDU、默认 STA 省电与事件驱动通路，蓝牙 GENI UART 提升 RX 水位（`rx.depth / 2`）并按背压门控 `bt_kick()`（每 BLE 包 UART 中断 `1.60 -> 1.000`、`bluetoothd` 上下文切换 `-67%`、空闲唤醒 `-96%`）；默认启用 `Sm8750Camera`（`sm8750-camera=5`）与 `Sm8750Torch`（`sm8750-torch=2`），内置 BOE 触控 Y 轴校正（`piano-touch-flip=2`）与 WN8030 键盘盖多点修复。

---

## 硬件支持状态

实测机型：小米平板 8 Pro（`piano`，16 GB RAM / 512 GB UFS，BOE 面板 `gpio100=1`）。

✅ 已在上述 BOE 机型验证　🟡 部分功能或外设待验证　⚪ 尚未集成

| 状态 | 子系统 | 实测与实现说明 |
| :---: | --- | --- |
| ✅ | macOS 持久化冷启与双系统切换 | BOE 样机通过 v4 `boot_a`、UniXNU 与 `BOOT.BIN` 与 HyperOS 4.0.6.0 引导组件组合后已完成持久化冷启；`PianoStatus.app` 一键切换 Android 4.0.6.0（A 槽）与 Fastboot，以及重启后自动回到 macOS 均已实机验证通过。 |
| ✅ | 显示与图形 | [TurnipMetal](docs/METAL.md) 在 BOE 屏通过上列探针。3200×2136、120 Hz 下完成 2515/2515 次 UBWC 翻转，欠载 0 次。其他刷新率分别计算扫描带宽。 |
| ✅ | 视频硬编解码（Iris VPU 3.5） | `Sm8750Video`（`sm8750-video=6 sm8750-video-vt=1`），加载 `vpu35_4v.mbn`，已实机验证 PAS 9 鉴权、10/10 休眠唤醒及零拷贝 VideoToolbox 1080p H.264（311/212 fps）与 4K HEVC（213/172 fps）硬件编解码（需复测 TurnipMetal 与 `CVMetalTextureCache`、Core Image 的互操作），已收口 `Bringup::v3()`/`releaseResidentSession()`/VT 消息路径大栈帧根治冷启 `vn_rdwr` 栈溢出 Panic，并补齐 `Sm8750VideoService.bundle`（只读联合挂载 `/System/Library/Video/Plug-Ins` 支持 `VTDecoderXPCService` 沙盒硬解，实机验证 `avc1`/`hvc1`/`av01` 硬解就绪）、16 路并发宏块预算、多路编码与 HEIC 网格解码，静默常规 SMMU 日志并将账本迁至 `IOMalloc`。 |
| ✅ | 触控屏（NT36532E） | `drivers/board/piano/touch`：默认 SPI2 **19.2 MHz**（`piano-touch-khz=19200`；默认 `piano-touch-bus=0` 下 GENI 失败回退至同引脚 GPIO 模拟 SPI，`--development --boot-arg piano-touch-khz=9600` 用于手动降频）+ GPIO100 双模组识别、BOE 固件 `v0x13` 下载与 HW-CRC 校验；默认纯原生多点直触（`piano-touch-mt=0`，1–10 指直通 `PianoTouchScreen`，不再发布虚拟触控板或旧 `PianoTouchHID` 设备，保留 `piano-touch-mt=1` 显式启用），预分配复用 HID 上报缓冲（`fScreenReportBuf`）并在 `handleReport()` 前触发 GPU slumber 预唤醒；通过 `NativeGopDisplay` publish 通知零轮询绑定 `displayUUID`，默认内置 `piano-touch-flip=2` 修复 BOE 面板 Y 轴方向 |
| ✅ | WCN7860 | `sm8750-wifi-ps=1` · `machdep.sm8750_wifi_ps`。关联后按需启用省电，AWDL 活跃时抑制。蓝牙使用设备固件。 |
| ✅ | 扬声器与麦克风 | 四路 FourSemi FS19xx 功放（本机 `fs19xx.fsm`）与 VA DMIC 麦克风已实测可用，逐声道定位待复测。 |
| ✅ | [WN8030](drivers/board/piano/keyboard/README.md) | 三槽触控板。`piano-keyboard-backlight=50` (0–100) · `piano-keyboard-backlight-idle=30` (0–3600 s)。0 秒禁用超时。 |
| ✅ | UFS / USB | 持久 APFS。DWC3 在 SPI 133 不可用时，或启用 wall-idle 且处于空闲、未配置或链路休眠状态时，角色轮询间隔上限为 250 ms。空端口或符合条件的充电器通常防抖 500 ms，未配置的 PD 可直接进入 wall-idle。非 PD 退出需 1000 ms，确认数据主机立即退出，端口号由主机分配。 |
| ✅ | 电源与充电 | 已验证 `CHLS` 充电上限、智能旁路和双电芯遥测。通过安全检查后，可恢复热旁路有两种独立触发条件。任一电池温度读数落在 `0 < T < 15 °C` 或 `45 ≤ T < 52 °C` 即可触发。即使温度正常，若浮充电压降低（`0x2007` 原始值 ≤ 4520，FV ≤ 4060 mV）且任一电芯电压高于 `FV - 30 mV`，也可触发。`floorSync` 确认空闲输入限流回到 100 mA。`grouped-list` 仅标注 OS4 分组报价，不授权增流。 |
| ✅ | 传感器与 USB Host | `Sm8750Sensors` 监听 `Sm8750DisplayFollow` 和 `PianoKeyboard` 的 `piano-keyboard-attached`、`piano-keyboard-hall` 属性。USB Host 使用共享 SPI 133 中断，正常会话无固定超时，确认拔出或角色丢失后交还控制器。实机鼠标枚举耗时 0.6 s，1,400 次中断、零轮询。USB 3.2 存储吞吐量仍待测。 |
| ✅ | 内置摄像头与闪光灯 | `tools/build` 已对 `piano` 默认启用 `sm8750-torch=2` 与 `sm8750-camera=5`。[闪光灯](drivers/soc/torch/README.md) `on/off/flash`（含 400 mA 硬件定时拍照脉冲）实机通过。[相机](drivers/soc/camera/INTEGRATION.md)完成 `L1 → L2 → L3 → L5` 逐级实机验收并已升级为**按需 4 KiB L3 SMMU 页表**（移除开机 16 MiB 连续物理内存常驻预留）：开机零预留，后摄 S5KJN1（`0x38e1`，`4080×3072` / 4096 个离散 4 KiB 页 + 10 页 L3 页表）与前摄 OV32D40（`0x5632`，`3264×1836` / 2048 个离散 4 KiB 页 + 6 页 L3 页表）单摄 RAW10 AE 收敛、常驻 1080p @ 30 fps Spectra TFE 980 硬件 ISP 与 GT9764 自动对焦通过，空闲退出释放全部缓冲且 4 路相机 GPIO 全 `No`。 |
| ⚪ | Hexagon NPU | macOS 尚无已验证的推理路径。CDSP 保留区与现有传感器和音频内存分配冲突。 |

---

## 默认账户与内置工具

以下为无自定义配方的新 Data 默认值。

| 项目 | 默认值 | 说明 |
|---|---|---|
| 默认管理员账户 | **`admin`** | 管理员权限，默认自动登录 |
| 默认密码 | **`admin`** | 首次进入桌面后请在「系统设置 → 用户与群组」修改 |
| 设备名称 | `Xiaomi Pad 8 Pro (XXXX)` | LocalHostName 为 `Xiaomi-Pad-8-Pro-XXXX`。后缀取 Wi-Fi MAC 末四位，缺失时由 UUID 派生。 |
| 状态栏工具 | **`PianoStatus.app`** | 顶部菜单栏显示 `Xiaomi Pad 8 Pro` 实时 CPU/内存/网速/1 位小数快充功率与协议徽章（`MiPPS 2:1`/`PPS 2:1`/`PPS 9V`/`PD 9V`/`QC 9V`）/SC8541 泵温/双电芯/温控，内置持久化智能旁路与充电上限切换（`100% \| 80% \| 85% \| 旁路`）、只读显示 Metal 驱动及一键重启到 Android / Fastboot |
| 硬件与传感器检测 | **`HardwareDiag.app`** / `hardware-diag` | 应用可测试触控、按键、显示、音频、Wi-Fi 和 BLE。执行 `hardware-diag --json --bench` 后检查 `metal_test` 和 `storage_bench` 的结果。 |

---

首次登录后请立即更改默认密码。ESP 热更新不会改动已有账号。

## 快速开始

按[快速上手](docs/HOW-TO-START.md)准备外部输入，核实设备与备份。已有安装先阅读[升级](docs/INSTALL.md#升级)。

## 交流群

欢迎加入小米平板 8 Pro 原生 macOS 交流群，一起交流构建经验、实机测试反馈与日常使用技巧：

- **QQ 交流群**：**`1138820925`**

<div align="center">
  <img src="docs/images/qq-group.jpg" width="260" alt="小米平板 8 Pro macOS QQ 交流群 1138820925" />
</div>

---

## 许可与免责声明

[许可](LICENSE) `PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1` 适用于 counhopig 指定原创与无其他许可的独立原创。组合分发须同时满足所有条件，限非商业使用，禁止捕获。项目排除 Anthropic 和 Claude 工具。上游逐文件 SPDX 与配套声明优先。

上游组件保留原版权和许可，包括 OnePlus Pad 2 Pro（`BSD-2-Clause-Patent`）、XNU 补丁（`APSL-2.0`）、Linux 衍生代码（`GPL-2.0-only` 或 `GPL-2.0-or-later`）、Mesa/Turnip 补丁（`MIT`）和照片（`CC-BY-4.0`）。混合来源文件和厂商数据的适用条款见各文件的 SPDX 标识或配套许可文件、`ORIGIN.toml`、[LICENSES/](LICENSES/) 和 [NOTICE](NOTICE)。

<details>
<summary>免责声明（点击展开）</summary>

- 本项目为实验性移植版本，按“现状”提供，不附带任何明示或默示担保。
- 解锁 Bootloader、刷写内核或调整分区均有风险，可能导致数据丢失或设备无法启动；请自行做好完整备份并承担风险。
- 本项目与 Apple、Qualcomm、Xiaomi、OnePlus 均无关联，不包含也不分发任何 Apple 二进制或小米原厂固件镜像。

</details>
