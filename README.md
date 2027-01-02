<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
<div align="center">

# Xiaomi Pad 8 Pro (`piano`) 原生 macOS 27.3

**与 Android 双启动（可选预留 Linux），内置离线安装器，在 macOS 桌面运行 Alpine Linux 和 Docker。**

[![version](https://img.shields.io/github/v/release/counhopig/xiaomipad-8pro-macos-linux)](https://github.com/counhopig/xiaomipad-8pro-macos-linux/releases)
![board](https://img.shields.io/badge/board-piano-465568)
![status](https://img.shields.io/badge/macOS%2027.3-TurnipMetal%201.1.0-blue)
![Gunyah Linux VM](https://img.shields.io/badge/Gunyah-Linux%20VM-147D74)
[![QQ Group](https://img.shields.io/badge/QQ%20Group-1138820925-12B7F5)](#交流群)
[![Buy Me a Coffee](https://img.shields.io/badge/Buy%20Me%20a%20Coffee-FFDD00?logo=buy-me-a-coffee&logoColor=black)](#支持项目)
[![license](https://img.shields.io/badge/license-PolyForm_NC_AND_MITNC_1.1-blue)](LICENSE)

[English](README.en.md) · [快速上手](docs/HOW-TO-START.md) · [安装与恢复](docs/INSTALL.md) · [操作手册](docs/INSTALL-RUNBOOK.md) · [Linux 虚拟机与 Docker](docs/GUNYAH.md) · [构建指南](docs/BUILD.md) · [更新记录](CHANGELOG.md)

<img src="docs/images/piano-macos-hardware.jpg" width="720" alt="小米平板 8 Pro 运行 macOS 27.3，连接亮起背光的小米磁吸键盘">

*机主实拍 · 小米磁吸键盘背光开启，菜单栏显示 PianoStatus 实时读数。*

</div>

## 快速开始

> [!WARNING]
> **安全四条**。遇到报错先停下。只运行 `tools/install preflight`，可把默认脱敏结果贴给获准的助手或提交到 Issue。不要附加镜像、安装包或 `--show-serial`。
>
> 1. 不刷写 `boot_a` 或 `boot_b`，不强切槽位。
> 2. 不擦除 `userdata`、`super` 或 `metadata`。
> 3. 不运行 `fastboot flashing lock`。
> 4. 不删除陌生 GPT 分区。

> **先备份。** 全新安装会清空 Android 用户数据，重装会清空 macOS 数据，RAM 环境也能写盘。请在平板外分别保存个人文件与可独立恢复的原厂 GPT、同版 `boot_a`、`init_boot_a`、`vendor_boot_a`，并核验备份。实机尚未验证擦盘新装、重装或恢复 Android。

1. **核对设备与备份。** 按[入门指南](docs/HOW-TO-START.md)、[准备步骤](docs/INSTALL.md#准备)和[操作手册](docs/INSTALL-RUNBOOK.md)核对 `piano`、Fastboot 序列号与槽位，确认已解锁、Android A 可启动、OTA 合并完成、两颗电量计均 ≥30%、可用内存 ≥3 GiB。
2. **下载或升级。** 新装从[同一稳定版](https://github.com/counhopig/xiaomipad-8pro-macos-linux/releases)下载 `installer.img` 与 `installer-manifest.json` 并分别核对 SHA-256。已有系统先查[升级说明](docs/INSTALL.md#升级)，核对 System/Preboot、引导和 ESP 后另行授权。
3. **在平板确认写入。** 临时启动后只有机主可长按两秒确认写入。主机取得镜像后，内置六文件校验通过的[全新安装](docs/INSTALL.md#在平板上安装)即使联网也跳过 GitHub 和菜单安装器，联网校时优先访问 `www.apple.com.cn`；Apple 恢复文件与解密材料仍需联网。完成后分别核查 macOS 冷启动、Android A 和槽位。

**系统更新策略**　piano 默认禁用 macOS 自动更新、通过 `UF_IMMUTABLE`（`uchg`）保护受管策略以抵御 `ManagedClient` 刷新，并条件性禁用 `softwareupdated` / `SoftwareUpdateNotificationManager` 及清理 FollowUp 徽标（`26C62` 仍强制开启 `autoCheckForUpdates`）。退出方式（`sudo touch /private/var/db/piano-allow-macos-updates` 并重启）与细节见[常见问题](docs/FAQ.md#怎么检查和安装更新)。

<details>
<summary>辅助安装提示词与默认提醒</summary>

使用获准的 DeepSeek、Codex 或 Gemini 前先确认授权范围；依项目许可规则排除 Anthropic 和 Claude。

> 从[操作手册](docs/INSTALL-RUNBOOK.md) Phase 0 开始，每步报告依据。每次设备操作先确认目标和授权。不得接触私钥或绕过备份。主机新装和重装均在预览后停止，绝不代按平板确认。升级和恢复须分别授权。失败时保留私下原始记录，仅提供必要的脱敏片段。

新 Data 默认管理员账户为 **`admin` / `admin`**（自动登录开启，首次登录立即改密并另行关闭自动登录）。代理和评审仅用隔离的无密钥输入，机主私有构建可能自动读取本地密钥并计算摘要。`boot` 和 `desktop` 默认 300 秒复位，持续运行需传 `--reset-after 0`；`bundle` 内部已设置该值并拒绝外部传入。详情见[构建指南](docs/BUILD.md)。

</details>

## 硬件支持状态

**参考机型与基线**　小米平板 8 Pro（`piano`，16 GB / 512 GB，BOE `gpio100=1`，HyperOS `OS4.0.6.0.XPYCN` / macOS 27.3 `26C62`）。CSOT、其他容量、国际版硬件和 Global ROM 均需单独验证。当前最新正式发布基线为 `v2.5.0`；下表同时准确标注后续 `dev` 改动中的实测、主机测试与待验状态。

| 子系统 | 状态 | 实测范围与限制 |
|---|---|---|
| 持久化双/三系统与恢复 | 实测 | HyperOS 4.0.6.0 可冷启动 macOS 并单次进入 Android A 或 Fastboot 后返回。三系统清理旧安装环境仅豁免合法的 `linux_rootfs` 路径，畸形路径失败关闭并保留 `confirmed-installer.json`。 |
| 显示与 [TurnipMetal](docs/METAL.md) | 实测 | TurnipMetal 1.1.0（GPU ABI 2）在无密钥 OS4 桌面 3200×2136、120 Hz 下无欠载或故障，支持 5 档 HiDPI 与 QSEED4；1.1.0 的 361+4 一致性用例待实机全量复测。 |
| [USB-C DisplayPort](drivers/soc/dp/README.md) | 实验 | 默认开启热插拔，已验证未接显示器时三次启动与息屏唤醒；外显兼容和整机睡眠唤醒待测，停用方式见表下。 |
| [Iris VPU 3.5](drivers/soc/video/README.md) | 实测 | VideoToolbox 已验证 H.264、HEVC 编解码和 AV1 解码。与 TurnipMetal 纹理缓存及 Core Image 互操作待复测。 |
| [NT36532E 触控与笔](drivers/board/piano/touch/README.md) | 部分 | BOE 支持 1–10 指直触。笔默认关闭（可选鼠标事件，完整 HID Pen 待测）；SC96231 仅探测，供电仲裁仅为主机模型，无充电开关。 |
| [WCN7860 Wi-Fi](drivers/soc/wifi/Sm8750Wifi/README.md) 与[蓝牙](drivers/soc/bluetooth/README.md) | 部分 | 已预留 16 个控制 TX cookie 和 4 个 TCL 槽位保护 EAPOL/EAP，暴露只读 `machdep.sm8750_wifi_txstats` 与默认关闭的 `sm8750-wifi-peerflush=1`。蓝牙 H4 已注册，配对、音频与端到端 AirDrop 待测。 |
| 扬声器与麦克风 | 实测 | 四路 FS19xx 功放与双 VA 数字麦克风可用，逐声道定位待验。 |
| [WN8030 磁吸键盘](drivers/board/piano/keyboard/README.md) | 实测 | 支持三槽触控板、80 ms 轻点延迟防误触、50% 默认背光（空闲 30 秒熄灭）。当 `/chosen/piano-cover-auth` 缺失时 `piano-keyboard-auth` 默认启用（`1`），可显式传 `piano-keyboard-auth=0` 或设 `/chosen/piano-cover-auth` 覆盖；会话生命周期仅通过主机测试，无内置实时后端。 |
| [UFS](drivers/soc/ufs/README.md) 与 USB 主机 | 实测 | APFS 持久化与 USB 鼠标（0.6 s 枚举）可用；USB 3.2 存储吞吐待测。默认关闭的 `native-ufs-rpmb-ro=0` 只读 LU `0xC4` RPMB 会话边界仅通过主机测试，不放宽写入策略。 |
| [供电与双电池充电](drivers/soc/power/README.md) | 部分 | 充电上限、智能旁路和双电池读数已测。公开版默认关闭充电泵；未列入白名单固件可在两轮无误 `os4-candidate` 探测后动态提升为 `probe-os4`（矛盾即撤回锁定）。小米 67 W / 6 A MiPPS 需私有密钥并待实机复测。 |
| 环境光、旋转与 HID | 实测 | 自动亮度和四向旋转可用，接键盘盖暂停旋转；各方向触控对齐需单验。HID 报告温度、电流和电压，失效时撤回。 |
| [内置相机](drivers/soc/camera/INTEGRATION.md)与[闪光灯](drivers/soc/torch/README.md) | 部分 | 后摄 S5KJN1（8/8 轮 Photo Booth）和前摄 OV32D40（153 帧）停流均为 `clean=1`；BOE 已验开关与 400 mA 定时闪光。 |
| [Touch ID / Goodix 生物识别](docs/FAQ.md#为什么-piano-的系统设置里没有触控-id) | 默认关闭/实验 | Route B 仅支持本地图形会话 `sudo`。Route C（`piano-fp=1 piano-fp-native=1`）已发布 `/arm-io/mesa`、只读握手与 `0x52`/`0x50`/`0x54`/`0x2e`/`0x41`/`0x38`/`0x3a` 零录入查询、7 段低 32 位内存与 XNU radix 查找、装帧 `cmd 1113→1111` 合成与 `GF_GROUP=0`、以及 KeyStore 选择器 42 窗口刷新；不含 ACM/登录桥接，系统设置端到端录入与解锁仍待实机验证。 |
| [Gunyah 虚拟化](docs/GUNYAH.md) | 独立工具 | `gh-linux` 与 `gh-nat` 已在实机运行 Alpine 和 Docker，Stage 16 已验 `--share-ro`，可选 `--seed-ro` 与 `--data-disk`。默认包不含两工具。 |
| Hexagon NPU | 未支持 | macOS 无已验证的推理路径，CDSP 预留区与传感器、音频内存重叠。 |

> [!IMPORTANT]
> **外显影响启动时先拔掉转接器或扩展坞**，正常启动后用双启动 Ubuntu 或 RAM 安装器编辑 `macos_esp` 上的 `EFI/UniXNU/unixnu.toml`（或回退到 `v2.1.1`）。在 `id = "macos"` 的 `[[entry]]` 中，**在已有 `args` 结束引号前追加 ` sm8750-dp=0`**；仅当键不存在时添加 `args = "sm8750-dp=0"`。重复键可能导致解析失败。此免重建停用路径仅核对过代码，待实机复测。

### 默认账户与内置工具

以下为无自定义配方的新 Data 默认值，用法见[入门指南](docs/HOW-TO-START.md)。ESP 更新保留已有账户，[独立图形测试](userland/bench/README.md)需另行构建。

| 项目 | 默认值 | 说明 |
|---|---|---|
| 管理员账户 | **`admin` / `admin`** | 默认自动登录，首次进入「系统设置 → 用户与群组」立即改密。 |
| 设备名称 | `Xiaomi Pad 8 Pro (XXXX)` | LocalHostName 为 `Xiaomi-Pad-8-Pro-XXXX`（取 Wi-Fi MAC 末四位，缺失时由 UUID 派生）。 |
| 菜单栏 | **`PianoStatus.app`** | 供电、硬件、下次启动与屏幕键盘。 |
| 屏幕键盘 | **`PianoTouchKeyboard`** | 停靠、横屏拆分、桌面浮动；触控板模式回到停靠布局。 |
| 硬件检测 | **`HardwareDiag.app`** / `hardware-diag` | 测试触控、按键、显示、音频、Wi-Fi 与 BLE；`--json --bench` 含 `metal_test` 与 `storage_bench`。 |

## 核心亮点

- **TurnipMetal 1.1.0 与 Iris VPU 3.5**　Adreno 830 驱动 3200×2136、120 Hz 桌面，Iris VPU 3.5 为 VideoToolbox 提供 H.264/HEVC 硬件编解码与 AV1 解码。
- **离线优先的内置安装器**　`installer.img` 内置并校验全部 6 个无密钥公开产物，全新安装即使联网也跳过 GitHub 与菜单安装器，优先 `www.apple.com.cn` 校时并支持三系统安全清理。
- **Gunyah Linux 虚拟机与 Docker**　非 root 通过具备虚拟化权限的 `gh-linux` 与 `gh-nat` 运行 Alpine，支持只读 `--seed-ro`、`--share-ro` 与持久化 `--data-disk`。
- **电源、无线与键盘改进**　动态 `probe-os4` 识别无需按固件维护 ADSP 白名单，2.4 GHz Wi-Fi 控制 TX 预留与实时 `txstats` 缓解握手饿死，WN8030 增加默认关闭的离线认证会话生命周期。
- **日常平板栈**　十指触控、背光磁吸键盘、四扬声器与双麦、自动亮度、四向旋转、前后摄与闪光灯，以及 `PianoStatus` / `PianoTouchKeyboard` / `HardwareDiag`。
- **跨平台构建工具**　常规组装使用 x86_64 Linux + KVM；实验性原生 `aarch64` Linux 离线组装提供 `tools/prepare-arm64-kit` 生成 14 文件 `inputs/kit/`。

## 安装、升级与三系统支持

| 操作 | Android 用户数据 | macOS Data | 写入范围 |
|---|---|---|---|
| 同构建兼容升级 | **保留** | **保留** | 两卷、根代码与引导匹配且未强制替换时主要更新 ESP。 |
| 跨构建升级 macOS（仅限主机） | **保留** | **保留** | 替换 APFS `System` / `Preboot` 并更新 ESP，保留 `Data`、`VM` 与 LUN0 布局。 |
| 只重装 macOS | **保留**（如有 Linux 也保留） | **清空** | 在 `macos` 分区重新写入全新的 macOS。 |
| 本机全新安装 | **清空** | — | 仅从原厂布局开始，重新分区并擦除 `userdata` 与 `metadata`。 |
| 恢复原厂 Android | **清空** | **清空** | 恢复原厂 GPT，擦除 `userdata` / `metadata` 并移除 macOS 与 Linux 分区。 |

- **双系统与三系统**　`android-macos` 与 `android-linux-macos` 均要求 Android 数据 ≥16 GiB、macOS ≥64 GiB、ESP 1 GiB、NVRAM 8 MiB（三系统另须预留 Linux ≥68 GiB，含 60 GiB 根分区）。清理旧安装器时仅豁免合法的 `linux_rootfs` 绝对路径，畸形路径失败关闭。详情见[升级与恢复](docs/INSTALL.md#升级)。
- **升级与更新边界**　PianoStatus 仅提醒版本；缺「安装与更新」入口可用主机 `update-installer`。默认启动保护见[更新策略 FAQ](docs/FAQ.md#怎么检查和安装更新)。[实验性 Wi-Fi OTA](docs/WIFI-OTA-DESIGN.md) 仅支持只读 SSH 诊断（`write_provider=unsupported`、`can_stage=false`、`trial=NULL`）。
- **主机与 ARM64 组装**　常规预编译与源码组装见[构建指南](docs/BUILD.md)；原生 `aarch64` Linux 可先运行 `tools/prepare-arm64-kit` 准备 `inputs/kit/`（[固定输入](pins/README.md)）。

## 安全边界与已知限制

完整威胁模型与权限边界见[安全说明](SECURITY.md)。

- **无 Apple 硬件 SEP**　不支持查找我的 Mac、激活锁、FileVault 或 iCloud ADP，无持久硬件 NVRAM（`macos_nvram` 仅为预留分区）。软件模式 `acm_fastsim=1` 与 `KeyStoreStandIn`（含始终启用的选择器 42 纯密码校验与 16 槽真实 UID 退避隔离）不提供硬件安全保证。
- **生物识别（Route B 与 Route C）**　均默认关闭且公开包不含任何 Goodix 固件、TA 或模型；Goodix 匹配结果无 Apple SEP 证明。Route B 仅限本地 `sudo`；Route C 仍无 ACM/登录桥接，系统设置端到端录入与解锁待实机验证。
- **RPMB 与键盘认证边界**　`UfsRpmbSession.h`（`native-ufs-rpmb-ro=0`）仅为只读 LU `0xC4` 会话边界与槽位托管（零 `*Rpmb*` 导出符号，不放宽普通 LUN 写入策略）；`PianoKeyboard` 在 `/chosen/piano-cover-auth` 缺失时默认启用 `piano-keyboard-auth=1`（可用 `piano-keyboard-auth=0` 或设备树属性关闭，未内置实时后端）。
- **隐私与零密钥原则**　切勿分享原始诊断、序列号、备份、固件、Apple 载荷、含密钥产物或 `mipps_keys_local.h`；Goodix 仅报告脱敏状态。
- **无线与云服务**　Apple 账户可基础登录，App Store 下载、iCloud 同步、蓝牙配对/音频与端到端 AirDrop 仍待实测。保留旧 Data 升级后若管理员密码验证失败，按[常见问题](docs/FAQ.md#如何通过-gatekeeper-的仍要打开批准第三方-arm64-应用)检查软件 SecureToken。

<details>
<summary>工程细节与历史验证记录</summary>

- **TurnipMetal 与显示**　内核集合、驱动、编译器与信任缓存须[成套升级或回退](docs/METAL.md)。双混合器 BOE 默认 `native-gop-display-hw-cursor=0` 由 WindowServer 合成指针，公开预编译版使用线性 QSEED。
- **供电与调度**　桌面默认 `piano-power-policy=1`，公开无密钥版保留 5/9/12 V PD、QC、9 V PPS、上限与旁路；电荷泵默认关闭，标准 PPS 2:1 上限 5000 mA，6 A MiPPS 需本地 `mipps_keys_local.h` 与认证。XNU 按 6+2 Oryon 调度，≥94°C 限制睿频，充电监管期间阻止空闲睡眠。
- **早期实测快照（跨不同构建，不代表整版验收）**

| 测试范围 | 观测结果 |
|---|---|
| TurnipMetal 1.0.0 · 平板 | `metal-conformance` 358/358，`metal-rays` 411.6 M rays/s，`piano-metal-probe` 2664.8 GFLOPS。 |
| 视频与传感器 · 平板 | VideoToolbox 8K HEVC，6 路实时 HID 温度和电池读数（不代表 8K60）。 |
| 存储与无线 · 平板 | UFS 读/写 2131/1495 MB/s，Wi-Fi 链路 2402 Mbps（非应用吞吐）。 |
| MiPPS · 私有构建 | 曾测得 36–39 W；另一次 `500a4b3a` 在 80% 电量测得 34.2 W 输入、5.952 A 峰值电池电流、65 ms 认证。 |
| `500a4b3a` · v0.17.0 桌面 | GPU 11520 MiB，WindowServer 预留 1536 MiB，DCVS 1100 MHz，Slumber 5.57 ms，FP32 2654–2690 GFLOPS。 |

- **v2.0.0–v2.5.0 里程碑**　v2.0.0 完成无密钥 Option A 与 17 项 OS4 固件保数据启动；v2.1.0–v2.1.1 完成 5 档 QSEED4 HiDPI 与 599 项安装器回归；v2.2.0–v2.3.0 验证无外显启动与压缩翻页无欠载；v2.4.0–v2.4.6 完成 Gunyah 只读共享、12/12 `hardware-diag` 检查与相机取景；v2.5.0 引入 6 文件离线内置安装器、三系统峰值核算与 `uchg` 保护更新策略。逐版记录见[更新记录](CHANGELOG.md)。

</details>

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

## 上游项目与致谢

感谢以下三个开源项目及[上游赞助者](SPONSORS.md)（上游 `yzddmr6` 捐赠者，非本衍生仓库捐赠名单）的支持。

1. **[`yzddmr6/onepluspad-2pro-macos`](https://github.com/yzddmr6/onepluspad-2pro-macos)**（移植基于 `v0.11.0`，TurnipMetal 1.0.0 来自 `b3a3e7f5`；另集成 1.1.0 `7e6ee045` / `39d81f48`）
   - 提供纯 Linux + Docker XNU 工具链、KernelCollection 链接器、ADT 生成、系统盘构建/签名/信任缓存管线、安装框架以及共享 SM8750 SoC 驱动架构、TurnipMetal 和 Adreno 830 驱动。
2. **[`lenzhang/UniXNU-xiaomipad8pro`](https://github.com/lenzhang/UniXNU-xiaomipad8pro)**（参考 `v0.2.2`）
   - 提供小米平板 8 Pro（`piano`）的硬件 bring-up 事实、DTS/ADT、内核补丁以及板级驱动参考实现（NT36532E 触控、Nanosic WN8030 键盘盖、双 KTZ8866 背光、4× FS19xx 功放、SC8541 / BQ27Z561 / SC96231、BOE/CSOT 面板初始化序列等）。
3. **[Mesa](https://gitlab.freedesktop.org/mesa/mesa)** (Turnip, NIR, ir3, MIT)
   - 图形后端与进程外着色器编译器使用同一份 [Mesa 提交](pins/mesa.lock.toml) 和[补丁序列](userland/metal/mesa/)。

同时参考了 [`yzddmr6/linux-sm8750`](https://github.com/yzddmr6/linux-sm8750)、[`slwyts/Project-SunUEFI`](https://github.com/slwyts/Project-SunUEFI)（SC8541 降档 BUSOCP 保护、WN8030 键盘盖休眠与 VA 麦克风 HPF 恢复）、UniXNU、Droid-VM 与 Mesa（Turnip）等社区项目，完整归属见 [NOTICE](NOTICE)。

参与开发请先阅读[贡献指南](CONTRIBUTING.md)和[代理工作流程](AGENTS.md)。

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
