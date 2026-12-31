<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
<div align="center">

# Xiaomi Pad 8 Pro (`piano`) 原生 macOS 27.3

**小米平板 8 Pro（SM8750 / `piano`）原生 macOS 27.3 · 平板安装与 Linux 构建**

[![version](https://img.shields.io/github/v/release/counhopig/xiaomipad-8pro-macos-linux)](https://github.com/counhopig/xiaomipad-8pro-macos-linux/releases)
![board](https://img.shields.io/badge/board-Xiaomi%20Pad%208%20Pro%20%28piano%29-blue)
![status](https://img.shields.io/badge/macOS%2027.3-TurnipMetal-blue)
![build](https://img.shields.io/badge/host-x86__64%20Linux%20%2B%20Docker-informational)
[![QQ Group](https://img.shields.io/badge/QQ%20Group-1138820925-12B7F5)](#交流群)
[![license](https://img.shields.io/badge/license-PolyForm_NC_AND_MITNC_1.1-blue)](LICENSE)

[English](README.en.md) · [快速上手](docs/HOW-TO-START.md) · [安装与恢复](docs/INSTALL.md) · [操作手册](docs/INSTALL-RUNBOOK.md) · [Linux 虚拟机与 Docker](docs/GUNYAH.md) · [更新记录](CHANGELOG.md)

</div>

---

## 快速开始

**安全四条**。遇到报错先停下。只运行 `tools/install preflight`，可把默认脱敏结果贴给 AI 或提交到 Issue。不要附加镜像、安装包或 `--show-serial`。

1. 不刷写 `boot_a` 或 `boot_b`，不强切槽位。
2. 不擦除 `userdata`、`super` 或 `metadata`。
3. 不运行 `fastboot flashing lock`。
4. 不删除陌生 GPT 分区。

> **先备份再操作。** 平板全新安装会清空 Android 用户数据，重装会清空 macOS 数据。若 macOS 构建号不变、系统和启动钩子匹配且未强制替换 `System` 卷，[项目升级](docs/INSTALL.md#升级)主要更新 EFI 系统分区（ESP）上的启动文件，**保留 Android 用户数据和 macOS 的 APFS `Data` 卷**，并保持 LUN0 分区布局不变。个人文件和可独立恢复的原厂 GPT、同版 `boot_a`、`init_boot_a`、`vendor_boot_a` 必须在平板外分别保存并核验。临时启动的环境也能写盘。
>
> **v2.0.0 实测范围**　BOE 样机已从 RAM 启动安装器并识别触控，也已用无密钥公开组件配合本机固件启动 macOS。真机未做全新擦盘安装、重装或恢复 Android。请先确认同版正式资产已发布并核验，勿混用不同版本。

1. 仅限 `piano`。确认已解锁、Android A 能独立启动、OTA 合并已结束、两颗电量计均 ≥30%。按[平板检查](docs/INSTALL.md#准备)核对 Fastboot 序列号 `SERIAL`、型号和槽位。已有样机是 16 GB / 512 GB、BOE 3200×2136。CSOT 及其他容量组合需另验。
2. 从 [piano 发布页](https://github.com/counhopig/xiaomipad-8pro-macos-linux/releases) 取同版 `installer.img` 和 `installer-manifest.json`，分别核对发布元数据的 SHA-256，再按清单核对机型、版本和镜像。用数据线连接装有 Fastboot 的电脑。进入引导程序 Fastboot，在下载目录临时启动。**禁止刷入 `boot_a`。**

```sh
fastboot -s "$SERIAL" boot installer.img
```

3. 等待平板显示安装界面。核对设备和版本，选择双启动或另给 Linux 预留空分区，分配空间，选择地区和管理员账户，连接 Wi-Fi。核对「将清空」和「保留」，仅机主在最终确认页**长按 2 秒**开始写入。接好电源。触控、网络或校验失败时停止，按[安装与恢复](docs/INSTALL.md)转主机检查。
4. 安装器联网取得配套公开组件及 Apple 恢复镜像所需成员，在本机组装 macOS 27.3（26C62，Mac17,11 内核集合）和 [34 个本机模块](boards/piano/kc-modules.txt)。机主固件从 `super`、`modem_a`、`bluetooth_a` 只读采集，配合 `persist` 和本机信息校准。完成后分别检查 macOS 冷启动、Android A 和槽位状态。

```text
机主 → 核验同版 installer.img → 平板触控确认 → 在 UFS 上安装
主机 → 核验预编译组件或从源码构建 → 私有安装包 → 新装或重装预览后停止
已有系统 → 同 macOS 构建且检查通过可在平板更新 → 跨构建或需重建引导则交主机
```

[构建指南](docs/BUILD.md)区分六文件公开目录、另发的安装器镜像与清单，以及私有产物。公开件不带 Apple 资产、专有固件或密钥。私有安装包须匹配实际磁盘布局。既有安装先读[升级](docs/INSTALL.md#升级)，分开判断 System/Preboot、引导和 ESP，再单独授权主机执行。PianoStatus 直接读取 main 的 `CHANGELOG.md` 和 `CHANGELOG.en.md` 提示版本，不安装更新。平板安装器另查发布资产。Apple 系统更新不受支持。

**从电脑补装或更新 EFI 入口。** 已安装 macOS、A 槽正常且没有中断的安装或更新时，进入引导加载器 Fastboot。请选择支持 USB 独占启动且先于触屏初始化确认 EFI 的版本。主机会联网读取 GitHub 对应版本的发布元数据，核对两个本地文件后临时启动 USB 独占副本。EFI 使用原始镜像中的已验证部件。无需安装包。

```sh
python3 tools/install update-installer --serial "$SERIAL" \
  --installer-image installer.img --installer-manifest installer-manifest.json
```

默认只预览并返回 Fastboot。核对版本与可用空间后，在同一命令末尾加 `--execute`，仅发布到 `macos_esp`。命令不改 GPT、`boot_a`、`super` 或 `disk.img`。重启后在 UniXNU 选择「安装与更新」。EFI 确认先于触屏初始化。缺少校准缓存且 Android 快照未合并时，触屏仍可能不可用。请保留回退文件，在 Android 中处理 OTA。

## v2.0.0 真机验证

2026-12-28，小米平板 8 Pro（`piano`，BOE `p81 35-02-0b`，HyperOS `OS4.0.6.0.XPYCN`）。两次测试均保留了 Android 和 macOS 用户数据。

| 路径 | 结果 |
|---|---|
| `fastboot boot installer.img` | 未刷写 `boot_a`。200 ms 后 `msmdrmfb` 接管 3200×2136 显示，面板供电持续超过 133 秒。THP 首帧耗时 124 ms，PMIC RTC 在启动后 6.37 秒同步 UTC。WCN7860 以 PCIe Gen 3 ×2 连接，扫到 20 多个 2.4/5 GHz 接入点。 |
| 本机固件 | 只读采集并核验 17 项，更新 ESP 的 `EFI/DARWIN/firmware/current/COMPLETE`，保留 `previous/`。支持 OS3、OS4 和通过结构校验的后续 OTA，详见[输入要求](docs/BUILD.md#输入)。 |
| 无密钥 Option A | 六个公开文件不含厂商固件。主机加入本机 OS4 固件后核验 28 项私有清单，首次启动即进入 macOS 27.3（`26C62`）。Adreno 830 ZAP 和 VPU35 分别通过 PAS 13 和 PAS 9 鉴权。触控、键盘、功放及充电策略均已启动。 |
| PianoStatus | 5 组签名 `arm64e` 测试通过，含中英文 1×/2× 菜单栏测试。机主确认桌面间距正常，两份 GitHub 更新日志均返回 HTTP 200。 |

从初始时间为 1970 年的原厂平板经 Wi-Fi 下载 GitHub 发布资产，以及 FAT 重命名中途真实断电，仍缺真机验证。CSOT 面板和 Global ROM 也未在真机上测试。

## 后续版本验证

**v2.1.0（2026-12-28）**　BOE `35-02-0b` 通过 QSEED4 五档 HiDPI 切换，PianoStatus 三页均在壁纸和系统设置上方截屏留档。

**安装器回归（PR #31，修复 #27，合入 `c66b6b1f94eb`）**　599 项主机/KVM 测试通过。国行 16+512 BOE（HyperOS `4.0.6.0.XPYCNXM`）只读 RAM 验证覆盖无 `git` 离线解析 `01ca31b651fd`、读取真实 `super`（`SUPER_HDR_FLAGS=0x1`）及提取 BOE 触控和 Wi-Fi 固件。真实 ARM64 内核、`apfs.ko` 和 `apfs_vm.Local` 在外层 `umask 077` 下用 tmpfs 测得 13 个覆盖目录及父目录均为 `0755`，私有目录仍为 `0700`。这些记录未验证 v2.1.1 真机擦盘新装、重装或恢复。

## 早期平板实测

以下是 `piano` 的历史观测。各次测试版本不同，未记录的日期、提交或构建类型不作推断，不能作为 v2.0.0 整体验收。

| 测试范围 | 观测结果 |
|---|---|
| [TurnipMetal 1.0.0](docs/METAL.md) · 平板 | `metal-conformance` 358/358，`metal-rays` 411.6 M rays/s，`piano-metal-probe` 2664.8 GFLOPS。 |
| 视频与传感器 · 平板 | VideoToolbox 8K HEVC，6 路实时 HID 温度和电池读数。未由此验证 8K60 或环境光联动。 |
| 存储与无线 · 平板 | UFS 读/写 2131/1495 MB/s，Wi-Fi 链路 2402 Mbps。链路速率不代表应用吞吐。 |
| MiPPS · 私有构建 | 曾测得 36–39 W。另一次 `500a4b3a` 测试在 80% 电量时输入 34.2 W，电池峰值 5.952 A。6 A 档认证耗时 65 ms，不代表持续输入 6 A。 |
| 2026-12-27 · `500a4b3a` · 16 GB / 512 GB · 配套 v0.17.0 桌面与引导 | GPU 11520 MiB，WindowServer 预留 1536 MiB，DCVS 1100 MHz，ACD 开启，Slumber 唤醒 5.57 ms。`system` 通过，`surface-sync`、`tg-barrier`、`pass-hazard` 分别失败 0/8、0/22、0/4，FP32 2654–2690 GFLOPS。启动早期曾有 1 次 GPU 缺页，无挂起或复位。 |

## 辅助安装

使用获准的 DeepSeek、Codex 或 Gemini 前，先确认授权范围。依项目许可规则排除 Anthropic 和 Claude。可将下列要求交给助手。

> 从[操作手册](docs/INSTALL-RUNBOOK.md) Phase 0 开始，每步报告依据。每次设备操作先确认目标和授权。不得接触私钥或绕过备份。主机新装和重装均在预览后停止，绝不代按平板确认。升级和恢复须分别授权。失败时保留私下原始记录，仅提供必要的脱敏片段。

## 上游项目与致谢

本项目直接基于以下三个核心开源仓库整合移植，特此致谢：

1. **[`yzddmr6/onepluspad-2pro-macos`](https://github.com/yzddmr6/onepluspad-2pro-macos)**（移植基于 `v0.11.0`，TurnipMetal 1.0.0 来自 `b3a3e7f5`）
   - 提供完整的纯 Linux + Docker XNU 工具链、KernelCollection 链接器、ADT 生成、系统盘构建/签名/信任缓存管线、安装框架以及共享 SM8750 SoC 驱动架构、TurnipMetal 和 Adreno 830 驱动。
2. **[`lenzhang/UniXNU-xiaomipad8pro`](https://github.com/lenzhang/UniXNU-xiaomipad8pro)**（参考 `v0.2.2`）
   - 提供小米平板 8 Pro（`piano`）的硬件 bring-up 事实、DTS/ADT、内核补丁以及板级驱动参考实现（NT36532E 触控、Nanosic WN8030 键盘盖、双 KTZ8866 背光、4× FS19xx 功放、SC8541 / BQ27Z561 / SC96231、BOE/CSOT 面板初始化序列等）。
3. **[Mesa](https://gitlab.freedesktop.org/mesa/mesa)** (Turnip, NIR, ir3, MIT)
   - 图形后端与进程外着色器编译器使用同一份 [Mesa 提交](pins/mesa.lock.toml) 和[补丁序列](userland/metal/mesa/)。

同时参考了 [`yzddmr6/linux-sm8750`](https://github.com/yzddmr6/linux-sm8750)、[`slwyts/Project-SunUEFI`](https://github.com/slwyts/Project-SunUEFI)（SC8541 降档 BUSOCP 保护、WN8030 键盘盖休眠与 VA 麦克风 HPF 恢复）、UniXNU、Droid-VM 与 Mesa（Turnip）等社区项目，完整归属见 [NOTICE](NOTICE)。

### 本仓库的主要贡献

在上述三个上游项目的基础上，本仓库完成了面向小米平板 8 Pro（`piano`）的工程整合与多项原创增强：

- [PianoPower](drivers/soc/power/README.md) 桌面默认 `piano-power-policy=1`。公开无密钥版保留 5 V、符合条件的 9/12 V 固定 PD、QC、9 V PPS、充电上限和旁路。SC8541 电荷泵默认关闭。显式开启 `piano-power-cp=1` 且通过电源与温控检查后，标准 PPS 2:1 电源预算上限为 5000 mA。仅小米 MiPPS 5 A → 6 A 扩展需本地 `mipps_keys_local.h`、兼容适配器和认证成功，上限 6000 mA。`piano-power-mipps=0` 可禁认证。
- Iris VPU 3.5 默认启用 VideoToolbox。8 位编码支持 8K 级尺寸和客户端低延迟码率控制。最多 16 路共享宏块与吞吐预算。所有 kext（含平台及相机）以 `-Werror -Wframe-larger-than=2048` 限制单帧，不能保证整个调用栈安全。
- **PianoStatus 与 PianoBootMailbox**
  - PianoStatus 的 Liquid Glass 控制中心分为概览、供电和硬件三页。概览可配置启动切换，供电显示功率和双电池，硬件显示 GPU。三页共用「下次启动」提示。
  - 概览和供电同步显示 80%、85%、100% 和旁路。驱动确认标准预设后隐藏重复说明。不可用、自定义未选中、等待、错误或超时时保留左对齐详情。
  - 菜单栏读数采用紧凑对称留白。「未限频 · 最高 1100 MHz」中的频率是 GPU 上限。面板隐藏仅有 `--` 的详情行和缺少接口的网络行，已有名称的接口即使流量为零也可显示。未知功率不等于零。
  - 优先显示实测输入，合格时由驱动合并 Buck 与泵功率。带符号的「电池」是电池净功率。协商档位仅为额定值，泵 ADC 不再相加。
  - 启动时以驱动回读为准，登录不自动写回。不一致时可点「恢复已保存的设置 · 80%」（数值随设置变化）。硬件页只读显示已注册插件。旋转锁独立控制。
  - 确认后请求一次 Android A 或 Fastboot。PMIC `PPID 0x071` 下，Android 请求写 SDAM2 `0x50`，Fastboot 重启原因写 `0x48`。取消重启或重启报错后重开面板，若「下次启动」仍有目标，点「取消」清除并复核。
  - `piano-osk` 区分可编程鼠标和打字键盘，接入实体键盘盖可抑制误弹。
- **[小米平板上的 TurnipMetal](docs/METAL.md)**。桌面包含一套已签名的驱动包和编译器插件。驱动与内核共用 `gpu_abi.h`，显示和视频编码只等待所读表面的 GPU 写入完成。GPU ABI 为 2，7 是提交方法编号。
  - 默认启用输入预唤醒。最后一次触摸后，GPU 在 300 ms 内请求至少 734 MHz，温控和功耗上限优先。
  - 内核集合、驱动、编译器和信任缓存必须配套，详见[平板验收和回退](docs/METAL.md#平板验收和回退)。
- **调度与温控**　XNU 使用 ARM64 EL0 `mach_absolute_time` 快速路径、SM8750 6+2 Oryon 拓扑、12 MiB L2 ADT 和 WindowServer 合成线程组 clutch 调度。`Sm8750Thermal` 默认将后台任务限制在六核簇（`allClusters=0`），显示带宽按当前面板时序计算。
- **系统服务与存储**　`KeyStoreStandIn` 支持句柄 `-6`。`image/disabled-jobs` 与 `project-links.sh` 禁用 7 项后台服务，移除 `k27-deny-exec`，保留 Spotlight、应用程序、SMB 和 SSO。`NativeUfs` 启用每 bank 独立 SMMU ASID、150 ms Auto-Hibern8（`AHIT=0xc96`）与硬件一致性 DMA。
- **无线与外设**　Wi-Fi 采用 AWDL A-MSDU、默认 STA 省电和事件驱动通路。蓝牙 GENI UART 提升 RX 水位（`rx.depth / 2`）并按背压控制 `bt_kick()`。此前实测每 BLE 包 UART 中断由 1.60 降至 1.000，`bluetoothd` 上下文切换减少 67%，空闲唤醒减少 96%。桌面默认启用 `Sm8750Camera`（`sm8750-camera=5`）与 `Sm8750Torch`（`sm8750-torch=2`），包含 BOE 触控 Y 轴校正和 WN8030 键盘盖多点修复。

---

## 硬件支持状态

实测机型：小米平板 8 Pro（`piano`，16 GB RAM / 512 GB UFS，BOE 面板 `gpio100=1`）。

✅ BOE 样机上有实测记录，版本和范围见各项说明　🟡 部分功能待测　⚪ 尚未集成

| 状态 | 子系统 | 实测与实现说明 |
| :---: | --- | --- |
| ✅ | 持久启动与双启动 | HyperOS 4.0.6.0 v4 `boot_a`、UniXNU、`BOOT.BIN` 冷启及旧版 PianoStatus 切换 Android A / Fastboot、重启回 macOS 已验证。新版已通过 Darwin 启动状态测试，取消重启后仍须核对「下次启动」。 |
| ✅ | 显示与图形 | 无密钥 OS4 桌面以 3200×2136、120 Hz 运行，双 KTZ8866 工作正常，欠载和故障均为 0。此前 `500a4b3a` 的 [TurnipMetal](docs/METAL.md) 在 3200×2136、120 Hz 完成 2515/2515 次 UBWC 翻转，欠载 0 次。公开预编译版使用线性 QSEED 滤波，常规构建使用 OnePlus `DpuScaleLut.h`，同模式缩放需分别验收。 `PianoBacklight` 将零亮度请求限制在 `piano` 最低可见亮度。TurnipMetal 1.1.0 已注册 361 项常规测试和 4 项故障测试，尚待实机验证。memoryless 缓冲池保留空闲缓冲区 15 秒，内存紧张时清空。 |
| 🟡 | 实验性 USB-C DisplayPort | `sm8750-dp` 默认开启，供社区试用。未接显示器时已连续启动 3 次并验证 `pmset displaysleepnow` 后唤醒。外接显示器和整机睡眠唤醒（`pmset sleepnow`）仍待实测。若 USB-C 转接器或扩展坞影响启动，**先拔掉转接器或扩展坞**，恢复正常启动。随后从双启动 Ubuntu 或 RAM 安装器编辑 `macos_esp` 上的 `EFI/UniXNU/unixnu.toml`，或回退到 `v2.1.1`。在 `id = "macos"` 的 `[[entry]]` 中，若已有 `args`，**在原值的结束引号前追加 ` sm8750-dp=0`**。重复的 `args` 键可能导致加载器无法解析 TOML。仅在该键不存在时添加 `args = "sm8750-dp=0"`。无需重建 `BOOT.BIN` 即可停用 DP 的路径仅在加载器和驱动代码中核对过，尚未在实机上复测。|
| ✅ | 视频硬编解码（Iris VPU 3.5） | `Sm8750Video`（`sm8750-video=6 sm8750-video-vt=1`），加载 `vpu35_4v.mbn`，已实机验证 PAS 9 鉴权、10/10 休眠唤醒及零拷贝 VideoToolbox 1080p H.264（311/212 fps）与 4K HEVC（213/172 fps）硬件编解码（需复测 TurnipMetal 与 `CVMetalTextureCache`、Core Image 的互操作），已收口 `Bringup::v3()`/`releaseResidentSession()`/VT 消息路径大栈帧根治冷启 `vn_rdwr` 栈溢出 Panic，并补齐 `Sm8750VideoService.bundle`（只读联合挂载 `/System/Library/Video/Plug-Ins` 支持 `VTDecoderXPCService` 沙盒硬解，实机验证 `avc1`/`hvc1`/`av01` 硬解就绪）、16 路并发宏块预算、多路编码与 HEIC 网格解码，静默常规 SMMU 日志并将账本迁至 `IOMalloc`。 |
| ✅ | 触控屏（NT36532E） | `drivers/board/piano/touch`：默认 SPI2 **19.2 MHz**（`piano-touch-khz=19200`；默认 `piano-touch-bus=0` 下 GENI 失败回退至同引脚 GPIO 模拟 SPI，`--development --boot-arg piano-touch-khz=9600` 用于手动降频）+ GPIO100 双模组识别、BOE 固件 `v0x13` 下载与 HW-CRC 校验；默认纯原生多点直触（`piano-touch-mt=0`，1–10 指直通 `PianoTouchScreen`，不再发布虚拟触控板或旧 `PianoTouchHID` 设备，保留 `piano-touch-mt=1` 显式启用），预分配复用 HID 上报缓冲（`fScreenReportBuf`）并在 `handleReport()` 前触发 GPU slumber 预唤醒；通过 `NativeGopDisplay` publish 通知零轮询绑定 `displayUUID`，默认内置 `piano-touch-flip=2` 修复 BOE 面板 Y 轴方向。公开驱动可从 ESP 读取核验过的本机固件。 显示唤醒后重新学习失效的矩阵基线，避免残留按压帧造成误触（#34）。 |
| ⚪ | 手写笔 | PR1 仅提供笔报告和解算基础，默认 `piano-touch-stylus=0`。BOE 实机平面转置和 HID Pen 接入仍待 PR2a/PR2b。 |
| ✅ | WCN7860 | OS4 桌面 `en0` 链路为 2402 Mbps、−25 dBm。`sm8750-wifi-ps=1` · `machdep.sm8750_wifi_ps`。关联后按需启用省电，AWDL 活跃时抑制。蓝牙 H4 已注册，配对和音频串流未经真机验证。 已为 AirDrop 校验 `en0` 父节点、准备 AirLink TX 池，并默认设置 `PINPairingAirDrop = 0`。`piano` 端到端传输仍待实测。 |
| ✅ | 扬声器与麦克风 | 四路 FourSemi FS19xx 功放（本机 `fs19xx.fsm`）与 VA DMIC 麦克风已实测可用，逐声道定位待复测。 |
| ✅ | [WN8030](drivers/board/piano/keyboard/README.md) | 三槽触控板。`piano-keyboard-backlight=50` (0–100) · `piano-keyboard-backlight-idle=30` (0–3600 s)。0 秒禁用超时。 |
| ✅ | UFS / USB | 持久 APFS。DWC3 在 SPI 133 不可用时，或启用 wall-idle 且处于空闲、未配置或链路休眠状态时，角色轮询间隔上限为 250 ms。空端口或符合条件的充电器通常防抖 500 ms，未配置的 PD 可直接进入 wall-idle。非 PD 退出需 1000 ms，确认数据主机立即退出，端口号由主机分配。 |
| ✅ | 电源与充电 | 已验证 `CHLS` 充电上限、智能旁路和双电芯遥测。通过安全检查后，可恢复热旁路有两种独立触发条件。任一电池温度读数落在 `0 < T < 15 °C` 或 `45 ≤ T < 52 °C` 即可触发。即使温度正常，若浮充电压降低（`0x2007` 原始值 ≤ 4520，FV ≤ 4060 mV）且任一电芯电压高于 `FV - 30 mV`，也可触发。`floorSync` 确认空闲输入限流回到 100 mA。`grouped-list` 仅标注 OS4 分组报价，不授权增流。 |
| ✅ | 环境光与旋转 | `sm8750-sensors=4 sm8750-rotate=3 piano-touch-flip=2 piano-touch-rotate=1`。从 ESP 加载 318 项、338,483 字节的传感器包，机主确认自动亮度随环境光变化、四向重力旋转及接上键盘盖暂停旋转均正常。各方向触控对齐需另验。 |
| ✅ | HID | `Sm8750ThermalHidService` 报告两个 CPU 簇与 GPU 温度（°C），缺样即撤下。`PowerHidService` 报告电池温度（°C）、净电流（A，充入为正）和电压（V），采样失败或充电器复位后撤下三项，等有效样本恢复。 |
| ✅ | 键盘盖事件与 USB Host | `Sm8750Sensors` 监听 `Sm8750DisplayFollow` 和 `PianoKeyboard` 的 `piano-keyboard-attached`、`piano-keyboard-hall` 属性。USB Host 使用共享 SPI 133 中断，正常会话无固定超时，确认拔出或角色丢失后交还控制器。实机鼠标枚举耗时 0.6 s，1,400 次中断、零轮询。USB 3.2 存储吞吐量仍待测。 |
| 🟡 | 内置摄像头与闪光灯 | 默认启用 `sm8750-camera=5` 和 `sm8750-torch=2`。[相机](drivers/soc/camera/INTEGRATION.md)使用按需分配的 4 KiB L3 SMMU 页表，本版未实测内置摄像头采集。此前 BOE 样机已通过[闪光灯](drivers/soc/torch/README.md) `on/off/flash` 测试，含 400 mA 硬件定时脉冲。 |
| ⚪ | Hexagon NPU | macOS 尚无已验证的推理路径。CDSP 保留区与现有传感器和音频内存分配冲突。 |

BOE 和 CSOT 路径均按启动几何判断 QSEED4 资格，全屏 `VIG0+VIG1 → LM0+LM1`（2×1600）和 4×800 均可。`DMA4+DMA5` 独立硬件光标另需四个混合器。双混合器 BOE 默认 `native-gop-display-hw-cursor=0`，WindowServer 合成光标，仍可直接翻页。

基础 Apple 账户登录可用（App Store 下载与 iCloud 同步仍待验），但以下依赖 SEP 的功能仍不受支持：**查找我的 Mac 开关**、激活锁（`mobileactivationd` 已停用）、FileVault 和 iCloud 高级数据保护（ADP）。本地密码由 `KeyStoreStandIn::fvVerify` 使用真正的 PBKDF2 校验。`piano` 没有 Apple 硬件 SEP，无法提供由 SEP 支持的 `LocalPolicy`、`UIK`/`UCRT` 或设备所有者凭据。macOS 原生 ACM 内核扩展在 `acm_fastsim` 软件模式下仅通过内核私有接口 `performCommandV3` 接受凭据上下文注入。项目明确不逆向 ACM 的私有内核凭据接口，也不注入凭据上下文。没有持久硬件 NVRAM 控制器，预留的 `macos_nvram` 也不提供此能力。`piano-persist.sh` 仅从 Data 回放部分变量。

0.11.0 的 AirDrop 收发记录来自上游。AWDL 代码、Wi-Fi 链路和蓝牙 H4 注册均不能证明传输成功。`piano` 的端到端 AirDrop、蓝牙配对与音频仍待实测，CSOT 和 Global 硬件需分别验证。

---

## 默认账户与内置工具

以下为无自定义配方的新 Data 默认值。

| 项目 | 默认值 | 说明 |
|---|---|---|
| 默认管理员账户 | **`admin`** | 管理员权限，默认自动登录 |
| 默认密码 | **`admin`** | 首次进入桌面后请在「系统设置 → 用户与群组」修改 |
| 设备名称 | `Xiaomi Pad 8 Pro (XXXX)` | LocalHostName 为 `Xiaomi-Pad-8-Pro-XXXX`。后缀取 Wi-Fi MAC 末四位，缺失时由 UUID 派生。 |
| 菜单栏 | **`PianoStatus.app`** | CPU、内存、网速、输入或电池净功率、协议与温度。充电设置以驱动为准，登录不自动写回，可手动恢复。取消重启后检查「下次启动」。 |
| 硬件与传感器检测 | **`HardwareDiag.app`** / `hardware-diag` | 应用可测试触控、按键、显示、音频、Wi-Fi 和 BLE。执行 `hardware-diag --json --bench` 后检查 `metal_test` 和 `storage_bench` 的结果。 |

---

首次登录即改默认密码，自动登录须另行关闭，平板自定义账户也默认开启。ESP 更新保留原账户。[独立图形测试](userland/bench/README.md)需另行构建，桌面自带 `/opt/piano/libexec/piano-metal-probe`。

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

公开候选件仍须逐项审查许可、声明及源码提供义务。不得分发机主固件、校准、含密钥产物、Apple 资产、链接后的内核集合、信任缓存、`BOOT.BIN`、APFS 卷、完整安装包、身份或备份。

<details>
<summary>免责声明（点击展开）</summary>

- 本项目为实验性移植版本，按“现状”提供，不附带任何明示或默示担保。
- 解锁 Bootloader、刷写内核或调整分区均有风险，可能导致数据丢失或设备无法启动；请自行做好完整备份并承担风险。
- 本项目与 Apple、Qualcomm、Xiaomi、OnePlus 均无关联，不包含也不分发任何 Apple 二进制或小米原厂固件镜像。

</details>
