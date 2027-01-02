<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
<div align="center">

# Xiaomi Pad 8 Pro (`piano`) 原生 macOS 27.3

**与 Android 双启动，在 macOS 桌面运行 Alpine Linux 和 Docker。**

[![version](https://img.shields.io/github/v/release/counhopig/xiaomipad-8pro-macos-linux)](https://github.com/counhopig/xiaomipad-8pro-macos-linux/releases)
![board](https://img.shields.io/badge/board-piano-465568)
![status](https://img.shields.io/badge/macOS%2027.3-TurnipMetal-blue)
![Gunyah Linux VM](https://img.shields.io/badge/Gunyah-Linux%20VM-147D74)
[![QQ Group](https://img.shields.io/badge/QQ%20Group-1138820925-12B7F5)](#交流群)
[![Buy Me a Coffee](https://img.shields.io/badge/Buy%20Me%20a%20Coffee-FFDD00?logo=buy-me-a-coffee&logoColor=black)](#支持项目)
[![license](https://img.shields.io/badge/license-PolyForm_NC_AND_MITNC_1.1-blue)](LICENSE)

[English](README.en.md) · [快速上手](docs/HOW-TO-START.md) · [安装与恢复](docs/INSTALL.md) · [操作手册](docs/INSTALL-RUNBOOK.md) · [Linux 虚拟机与 Docker](docs/GUNYAH.md) · [构建指南](docs/BUILD.md) · [更新记录](CHANGELOG.md)

<img src="docs/images/piano-macos-hardware.jpg" width="720" alt="小米平板 8 Pro 运行 macOS 27.3，连接亮起背光的小米磁吸键盘">

*机主实拍 · 小米磁吸键盘背光开启，菜单栏显示 PianoStatus 实时读数。*

</div>

## 项目亮点

- **图形与视频**　Adreno 830 通过 TurnipMetal 驱动 3200×2136、120 Hz 桌面，Iris VPU 3.5 为 VideoToolbox 提供硬件编解码。
- **Linux 与 Docker**　签有虚拟化权限的 `gh-linux` 配合 `gh-nat`，普通用户即可通过 Gunyah 运行 Alpine。除 VirtIO 磁盘和网络外，还能只读挂载项目盘（`--seed-ro`）或通过 9P2000.L 共享目录（`--share-ro`）。
- **平板交互**　NT36532E 十指触控、WN8030 背光磁吸键盘、四扬声器与双麦克风、WCN7860 Wi-Fi、自动亮度、四向旋转及双电池充电限制与旁路供电。
- **内置相机**　BOE 机型前后摄在不同版本上分别实测 1080p 30 fps NV12。v2.4.6 RC2 后摄连续完成 8 轮 Photo Booth 取景。
- **原生工具**　用 PianoStatus 看实时状态，用 PianoTouchKeyboard 切换停靠、拆分或浮动键盘，用 HardwareDiag 测试硬件。
- **双启动**　可单次启动 Android A。符合条件的 EFI 系统分区（ESP）升级保留 Android 用户数据和 macOS `Data` 卷。

## 快速开始

> [!WARNING]
> **安全四条**。遇到报错先停下。只运行 `tools/install preflight`，可把默认脱敏结果贴给 AI 或提交到 Issue。不要附加镜像、安装包或 `--show-serial`。
>
> 1. 不刷写 `boot_a` 或 `boot_b`，不强切槽位。
> 2. 不擦除 `userdata`、`super` 或 `metadata`。
> 3. 不运行 `fastboot flashing lock`。
> 4. 不删除陌生 GPT 分区。

> **先备份。** 全新安装会清空 Android 用户数据，重装会清空 macOS 数据，RAM 环境也能写盘。请在平板外分别保存个人文件与可独立恢复的原厂 GPT、同版 `boot_a`、`init_boot_a`、`vendor_boot_a`，并核验备份。实机尚未验证擦盘新装、重装或恢复 Android。

1. **核对设备。** 按[入门指南](docs/HOW-TO-START.md)和[操作手册](docs/INSTALL-RUNBOOK.md)核对 `piano`、Fastboot 序列号和槽位。确认已解锁、Android A 可启动、OTA 合并完成、两颗电量计均 ≥30%、可用内存 ≥3 GiB。
2. **选择安装或升级。** 新装请从[同一稳定版](https://github.com/counhopig/xiaomipad-8pro-macos-linux/releases)下载 `installer.img` 与 `installer-manifest.json`，分别核对发布的 SHA-256，再按清单核对机型、版本和镜像。已有系统先读[升级说明](docs/INSTALL.md#升级)，分别检查 System/Preboot、引导和 ESP，另行授权主机执行。
3. **确认写入范围。** 按[安装与恢复](docs/INSTALL.md)临时启动，核对清除范围。只有机主可在平板最终确认页长按两秒启动写入。安装器用公开组件、Apple 恢复镜像所需文件和只读采集的本机固件在本地组装 macOS 27.3（26C62）。完成后分别检查 macOS 冷启动、Android A 和槽位。

主机下载后，内置六文件校验通过的[平板全新安装](docs/INSTALL.md#在平板上安装)即使联网也跳过 GitHub 和菜单安装器，仍需联网获取 Apple 恢复文件和解密材料。保留已核验镜像，用于 `fastboot boot installer.img` 或稍后在主机执行 `update-installer`。续装和升级可能需要 GitHub。

**保留数据的前提**　macOS 构建号不变、系统与启动钩子匹配且未强制替换 `System` 时，升级主要更新 ESP 启动文件，LUN0 布局不变。PianoStatus 仅提醒新版本。新装和仅升级 ESP 后启动时，piano 在 `/Library/Preferences/com.apple.SoftwareUpdate.plist` 中关闭自动下载、macOS 升级、系统数据与关键安全更新及后台安全改进，并通过 `/Library/Managed Preferences/com.apple.SoftwareUpdate.plist` 设置 CFPreferences 强制策略，同时请求关闭检查。macOS 27.3（`26C62`）强制启用 `autoCheckForUpdates`，因此 `softwareupdate --schedule` 仍可能显示检查已开启。如需[退出](docs/FAQ.md#怎么检查和安装更新)，运行 `sudo touch /var/db/piano-allow-macos-updates` 并重启，即可移除 piano 策略并停止重设默认值。

[实验性 Wi-Fi OTA](docs/WIFI-OTA-DESIGN.md) 仅支持只读 SSH 诊断（`write_provider=unsupported`、`can_stage=false`、`trial=NULL`），不能暂存更新、写入 ESP 或启动 NEXT。

<details>
<summary>辅助安装提示词与构建选项</summary>

使用获准的 DeepSeek、Codex 或 Gemini 前，先确认授权范围。依项目许可规则排除 Anthropic 和 Claude。可将下列要求交给助手。

> 从[操作手册](docs/INSTALL-RUNBOOK.md) Phase 0 开始，每步报告依据。每次设备操作先确认目标和授权。不得接触私钥或绕过备份。主机新装和重装均在预览后停止，绝不代按平板确认。升级和恢复须分别授权。失败时保留私下原始记录，仅提供必要的脱敏片段。

[构建指南](docs/BUILD.md)区分六文件公开目录、单独的安装器与清单及机主私有产物。公开件不含 Apple 资产、专有固件或密钥。私有包须匹配实际磁盘布局。另见[平板校时与下载要求](docs/INSTALL.md#在平板上安装)。

代理和评审仅用隔离的无密钥输入。机主私有构建可能自动读取本地密钥并计算摘要。详见[构建参数](docs/BUILD.md)。`boot` 和 `desktop` 默认 300 秒后复位，持续运行需传 `--reset-after 0`。`bundle` 内部已设置该值，拒绝外部传入。

</details>

## 硬件支持状态

**既往测试参考机型（v2.4.9）**　小米平板 8 Pro（`piano`，16 GB / 512 GB，BOE `gpio100=1`）。CSOT、其他容量、国际版硬件和 Global ROM 均需单独验证。下表沿用既有测试结果，v2.5.0 候选版仍待实机验证。

| 子系统 | 状态 | 实测范围与限制 |
|---|---|---|
| 持久化与双启动 | 实测 | HyperOS 4.0.6.0 可冷启动 macOS，已验证单次进入 Android A 或 Fastboot 后重启返回。取消或重启失败后，重新打开 PianoStatus 并清除残留目标。 |
| 显示与 [TurnipMetal](docs/METAL.md) | 实测 | 无密钥 OS4 桌面在 3200×2136、120 Hz 下无欠载或故障。1.1.0 的 361 项常规测试和 4 项故障测试待实机验证。 |
| [USB-C DisplayPort](drivers/soc/dp/README.md) | 实验 | 默认开启，仅验证未接显示器时连续三次启动及息屏唤醒。外显和整机睡眠唤醒待测，停用方法见表下。 |
| [Iris VPU 3.5](drivers/soc/video/README.md) | 实测 | VideoToolbox 已验证 H.264、HEVC 编解码和 AV1 解码。与 TurnipMetal 的纹理缓存及 Core Image 互操作待复测。 |
| [NT36532E 触控与笔](drivers/board/piano/touch/README.md) | 部分 | BOE 支持 1–10 指直接触控。笔默认关闭，可选鼠标事件，完整 HID Pen 待测。SC96231 硬件仅探测。供电仲裁与故障关断仅在主机建模。启动时的霍尔读数和笔输入均不能证明无线充电可用，也没有充电开关。 |
| [WCN7860 Wi-Fi](drivers/soc/wifi/Sm8750Wifi/README.md) 与[蓝牙](drivers/soc/bluetooth/README.md) | 部分 | Wi-Fi 已连接，蓝牙 H4 已注册。配对、音频和 AirDrop 端到端传输待测。 |
| 扬声器与麦克风 | 实测 | 四路 FS19xx 功放和 VA 数字麦克风可用，逐声道定位待验。 |
| [WN8030 磁吸键盘](drivers/board/piano/keyboard/README.md) | 实测 | 支持三点触控板，背光默认 50%，空闲 30 秒熄灭。 |
| [UFS](drivers/soc/ufs/README.md) 与 USB 主机 | 实测 | APFS 持久化可用，USB 鼠标 0.6 秒完成枚举。USB 3.2 存储吞吐待测，端口号可能变化。 |
| [供电与双电池充电](drivers/soc/power/README.md) | 部分 | 已验证充电上限、智能旁路和双电池读数。67 W MiPPS 首次探测（#253）及恒流转恒压前卸载并联支路（#256）仅通过主机测试，待实机复测。 |
| 环境光、旋转与 HID | 实测 | 自动亮度和四向旋转可用，接键盘盖时暂停旋转，各方向触控对齐需单验。HID 报告温度、电流和电压，读数失效时撤回。 |
| [内置相机](drivers/soc/camera/INTEGRATION.md)与[闪光灯](drivers/soc/torch/README.md) | 部分 | RC2 后摄 S5KJN1（8/8 轮）和 v2.4.5 前摄 OV32D40（153 帧）停流均为 `clean=1`。早期 BOE 已验证开关和 400 mA 定时闪光。 |
| [Gunyah 虚拟化](docs/GUNYAH.md) | 独立工具 | `gh-linux` 与 `gh-nat` 已在实机运行 Alpine 和 Docker，Stage 16 验证了 `--share-ro`。默认包不含两工具。 |
| Hexagon NPU | 未支持 | macOS 无已验证的推理路径，CDSP 预留区与传感器、音频内存重叠。 |

> [!IMPORTANT]
> **外显影响启动时先拔掉转接器或扩展坞**，正常启动后用双启动 Ubuntu 或 RAM 安装器编辑 `macos_esp` 上的 `EFI/UniXNU/unixnu.toml`，也可回退到 `v2.1.1`。在 `id = "macos"` 的 `[[entry]]` 中，**在已有 `args` 结束引号前追加 ` sm8750-dp=0`**。仅当键不存在时添加 `args = "sm8750-dp=0"`。重复键可能导致解析失败。无需重建 `BOOT.BIN` 的停用路径仅核对过代码，待实机复测。

### 已知边界

- **[Goodix 指纹](docs/FAQ.md)** 的匹配来源无法认证。[原生 Touch ID](SECURITY.md)（Route C）默认关闭，显式请求获 AKS 接受也不会解除图形锁屏。Route B 默认关闭，仅支持机主本地图形会话的 `sudo`，保留密码回退，不能解锁屏幕，也没有 SEP 保护。**切勿上传私有文件或原始诊断。**
- **Apple 账户** 可基础登录，App Store 下载与 iCloud 同步待验。没有 Apple 硬件 SEP，不支持查找我的 Mac、激活锁、FileVault 或 iCloud 高级数据保护（ADP）。保留旧 Data 卷升级后，若管理员密码验证失败，请按[常见问题](docs/FAQ.md#如何通过-gatekeeper-的仍要打开批准第三方-arm64-应用)检查软件 SecureToken。
- **NVRAM** 没有持久硬件控制器，预留的 `macos_nvram` 也不提供此能力。`piano-persist.sh` 仅从 Data 回放部分变量。
- **无线互联**　0.11.0 的 AirDrop 记录来自上游。AWDL、Wi-Fi 连接和蓝牙 H4 注册均不能证明本机传输、配对或音频可用。

## 默认账户与内置工具

以下为无自定义配方的新 Data 默认值。账户和工具用法见[入门指南](docs/HOW-TO-START.md)。

| 项目 | 默认值 | 说明 |
|---|---|---|
| 管理员账户 | **`admin` / `admin`** | 默认自动登录，首次进入「系统设置 → 用户与群组」立即改密。 |
| 设备名称 | `Xiaomi Pad 8 Pro (XXXX)` | LocalHostName 为 `Xiaomi-Pad-8-Pro-XXXX`。后缀取 Wi-Fi MAC 末四位，缺失时由 UUID 派生。 |
| 菜单栏 | **`PianoStatus.app`** | 供电、硬件、下次启动与屏幕键盘 |
| 屏幕键盘 | **`PianoTouchKeyboard`** | 停靠、横屏拆分、桌面浮动。触控板模式回到停靠布局。 |
| 硬件与传感器检测 | **`HardwareDiag.app`** / `hardware-diag` | 应用可测试触控、按键、显示、音频、Wi-Fi 和 BLE。执行 `hardware-diag --json --bench` 后检查 `metal_test` 和 `storage_bench` 的结果。 |

首次登录即改默认密码，自动登录须另行关闭，平板自定义账户也默认开启。ESP 更新保留原账户。[独立图形测试](userland/bench/README.md)需另行构建，桌面自带 `/opt/piano/libexec/piano-metal-probe`。

## 工程亮点与验证记录

<details>
<summary>图形、供电、调度与本机认证</summary>

- **TurnipMetal**　内核集合、驱动、编译器与信任缓存应[配套升级或回退](docs/METAL.md)。显示和编码器等待读取表面的 GPU 写入完成。触控预唤醒受温控与功耗限制。公开预编译版线性 QSEED 与常规构建的 OnePlus 滤波表需同模式分别验收。
- BOE 和 CSOT 路径均按启动几何判断 QSEED4 资格，全屏 `VIG0+VIG1 → LM0+LM1`（2×1600）和 4×800 均可。`DMA4+DMA5` 独立硬件光标另需四个混合器。双混合器 BOE 默认 `native-gop-display-hw-cursor=0`，WindowServer 合成光标，仍可直接翻页。
- [PianoPower](drivers/soc/power/README.md) 桌面默认 `piano-power-policy=1`。公开无密钥版保留 5 V、符合条件的 9/12 V 固定 PD、QC、9 V PPS、充电上限和旁路。SC8541 电荷泵默认关闭。显式开启 `piano-power-cp=1` 且通过电源与温控检查后，标准 PPS 2:1 电源预算上限为 5000 mA。仅小米 MiPPS 5 A → 6 A 扩展需本地 `mipps_keys_local.h`、兼容适配器和认证成功，上限 6000 mA。`piano-power-mipps=0` 可禁认证。
- Iris VPU 3.5 默认启用 VideoToolbox。8 位编码支持 8K 级尺寸和客户端低延迟码率控制。最多 16 路共享宏块与吞吐预算。所有 kext（含平台及相机）以 `-Werror -Wframe-larger-than=2048` 限制单帧，不能保证整个调用栈安全。
- **调度**　XNU 按 6+2 Oryon 拓扑调度，后台任务默认限于六核簇。首次采样达到 94°C 即限制睿频，充电监管期间阻止空闲睡眠。挂起前取消不算完成睡眠周期。
- **认证**　个人桌面构建的 `--fingerprint-helpers` 只暂存工具，启用与录入另行操作。`piano-fp-cli doctor` 仅查元数据，`validate-assets.pl --report` 离线检查同机同固件的 16 个文件，均不能证明实时匹配。可选的[平板四文件快照](docs/FAQ.md#为什么-piano-的系统设置里没有触控-id)仅存入私有 Data，不能用于手动安装。
- **本地凭据**　PBKDF2 校验本地密码，`mobileactivationd` 已停用。设备缺少 SEP 支持的 `LocalPolicy`、`UIK`/`UCRT` 和设备所有者凭据。`acm_fastsim` 模式下，仅当 `aks_fv_verify_user_opts` 完成 100,000 轮 PBKDF2 密码与绑定令牌校验且携带合法 16 字节 ACM 句柄时，才经 `performCommandV3` 记录上下文凭据。

</details>

<details>
<summary>早期平板性能实测 · TurnipMetal、视频、UFS、Wi-Fi 与充电</summary>

以下记录来自不同构建，不能作为任何完整版本的验收结论。

| 测试范围 | 观测结果 |
|---|---|
| [TurnipMetal 1.0.0](docs/METAL.md) · 平板 | `metal-conformance` 358/358，`metal-rays` 411.6 M rays/s，`piano-metal-probe` 2664.8 GFLOPS。 |
| 视频与传感器 · 平板 | VideoToolbox 8K HEVC，6 路实时 HID 温度和电池读数。未由此验证 8K60 或环境光联动。 |
| 存储与无线 · 平板 | UFS 读/写 2131/1495 MB/s，Wi-Fi 链路 2402 Mbps。链路速率不代表应用吞吐。 |
| MiPPS · 私有构建 | 曾测得 36–39 W。另一次 `500a4b3a` 测试在 80% 电量时输入 34.2 W，电池峰值 5.952 A。6 A 档认证耗时 65 ms，不代表持续输入 6 A。 |
| 2026-12-27 · `500a4b3a` · 16 GB / 512 GB · 配套 v0.17.0 桌面与引导 | GPU 11520 MiB，WindowServer 预留 1536 MiB，DCVS 1100 MHz，ACD 开启，Slumber 唤醒 5.57 ms。`system` 通过，`surface-sync`、`tg-barrier`、`pass-hazard` 分别失败 0/8、0/22、0/4，FP32 2654–2690 GFLOPS。启动早期曾有 1 次 GPU 缺页，无挂起或复位。 |

</details>

<details>
<summary>v2.0.0 至 v2.4.6 · 实机与主机验证范围</summary>

- **v2.0.0**　BOE 实机从 RAM 启动安装器并识别触控，另一次用六个无密钥公开文件和本机 17 个固件文件启动 macOS 27.3（26C62）。两次均保留数据。原厂平板时钟为 1970 年时的 Wi-Fi 下载和 FAT 重命名时真实断电均未测。
- **v2.1.0–v2.1.1**　BOE 切换五档 QSEED4 HiDPI。安装器回归通过 599 项主机/KVM 测试，实机只读提取触控和 Wi-Fi 固件，未做擦盘验证。
- **v2.2.0–v2.3.0**　未接外显的 BOE 样机通过启动及息屏唤醒。`aa27c10c` 记录 1493 次压缩翻页无欠载，`b921c014` 完成 538/538 次。未验证色准、外显兼容性、键盘双指滚动及正式包完整回退。
- **v2.4.0–v2.4.5**　更新无线电源管理、键盘布局和引导状态检查。Gunyah 从 Alpine 与 Docker 扩展到只读项目盘和目录。Stage 16 在 `f51fb109` 实测 9P2000.L 只读共享，未在平板上验证当前指南的完整双挂载流程。
- **v2.4.6**　BOE RC2（`ea008a79`）上 `hardware-diag --json` 的 12 项检查全部通过。因屏幕锁定，本次未验证前后摄交互切换和 HardwareDiag 的蓝牙授权弹窗。详见[逐版记录](CHANGELOG.md)。

</details>

## 上游项目与致谢

感谢以下三个开源项目及[上游赞助者](SPONSORS.md)的支持。

1. **[`yzddmr6/onepluspad-2pro-macos`](https://github.com/yzddmr6/onepluspad-2pro-macos)**（移植基于 `v0.11.0`，TurnipMetal 1.0.0 来自 `b3a3e7f5`）
   - 提供完整的纯 Linux + Docker XNU 工具链、KernelCollection 链接器、ADT 生成、系统盘构建/签名/信任缓存管线、安装框架以及共享 SM8750 SoC 驱动架构、TurnipMetal 和 Adreno 830 驱动。
2. **[`lenzhang/UniXNU-xiaomipad8pro`](https://github.com/lenzhang/UniXNU-xiaomipad8pro)**（参考 `v0.2.2`）
   - 提供小米平板 8 Pro（`piano`）的硬件 bring-up 事实、DTS/ADT、内核补丁以及板级驱动参考实现（NT36532E 触控、Nanosic WN8030 键盘盖、双 KTZ8866 背光、4× FS19xx 功放、SC8541 / BQ27Z561 / SC96231、BOE/CSOT 面板初始化序列等）。
3. **[Mesa](https://gitlab.freedesktop.org/mesa/mesa)** (Turnip, NIR, ir3, MIT)
   - 图形后端与进程外着色器编译器使用同一份 [Mesa 提交](pins/mesa.lock.toml) 和[补丁序列](userland/metal/mesa/)。

同时参考了 [`yzddmr6/linux-sm8750`](https://github.com/yzddmr6/linux-sm8750)、[`slwyts/Project-SunUEFI`](https://github.com/slwyts/Project-SunUEFI)（SC8541 降档 BUSOCP 保护、WN8030 键盘盖休眠与 VA 麦克风 HPF 恢复）、UniXNU、Droid-VM 与 Mesa（Turnip）等社区项目，完整归属见 [NOTICE](NOTICE)。

参与开发请先阅读[贡献指南](CONTRIBUTING.md)和[代理工作流程](AGENTS.md)。

## 交流群

欢迎加入小米平板 8 Pro 原生 macOS 交流群，一起交流构建经验、实机测试反馈与日常使用技巧：

- **QQ 交流群**：**`1138820925`**

<div align="center">
  <img src="docs/images/qq-group.jpg" width="260" alt="小米平板 8 Pro macOS QQ 交流群 1138820925" />
</div>

## 支持项目

本项目公开源码且面向个人非商业用途免费提供，所有维护与实机验证均由作者个人利用业余时间完成。如果这个项目对你有帮助，欢迎自愿请作者喝杯咖啡（赞助纯属自愿，不附带任何商业授权或优先支持承诺）：

- **[请作者喝杯咖啡 (Buy Me a Coffee)](https://buy.stripe.com/5kQ14o0yt6eX7zk9z04F200)**（通过 Stripe 结账，支持 **微信支付 / 支付宝 / 银行卡 / Apple Pay**，HK$25 / 杯，可在结账页自由调整杯数）

### 支持者致谢

感谢以下朋友对本项目的自愿支持（如需匿名或修改署名，请通过 GitHub Issue 或交流群联系）：

- 明夷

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
