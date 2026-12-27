<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 常见问题

[English](FAQ.en.md)

## 支持哪些机型

本仓库只支持已解锁的小米平板 8 Pro（`piano`）。实测机型为 16 GB 内存、512 GB UFS、BOE 面板。其他容量和面板需要独立验证。
别的 SM8750 设备也不能直接装。代码把芯片通用的部分和每块板子的部分分开了，移植到别的设备要写这块板子的参数和驱动，见[架构](ARCHITECTURE.md)和[参与贡献](../CONTRIBUTING.md)。

## 会清空数据吗，能装回 Android 吗

预览安装和重装会临时启动 RAM 环境，不会重分区或清空数据，也不会制作完整备份。原厂恢复会清空数据。请先另存个人文件，并按[准备](INSTALL.md#准备)和[安装](INSTALL.md#安装)核对布局与容量。

恢复原厂布局前核对备份与当前 Android 版本。旧 GPT 与启动镜像无法恢复 OTA 改动的共享系统数据，详见[恢复 Android](INSTALL.md#恢复-android)。

## 为什么要自己构建，不提供下载

构建产物（`BOOT.BIN`、内核集合、系统盘、安装包）不能分发：

- 仓库不提供 Apple 专有的恢复镜像、SDK、KDK 镜像或系统二进制文件。请按 Apple 许可自行获取。仓库包含开源 XNU 补丁和 12 份 IONetworkingFamily 头文件（APSL-1.1），来源与许可见 [NOTICE](../NOTICE)。
- 它们把许可互不兼容的代码链在了一起。几个取自 Linux 的驱动是 GPL-2.0-only，编进内核集合后和 APSL-2.0 的 XNU、Apple 自己的内核扩展链接在一起，这样的组合不能再分发；具体文件列在 [NOTICE](../NOTICE)。
- 安装包不包含单机身份（安装时按机生成），内存表在每次开机时从实时 ABL 设备树动态计算（见[目标平板的内存表](BUILD.md#目标平板的内存表)）。

请在自己的电脑上为本机生成安装包。小米原厂固件需要在本地准备。仓库中保留的共享配置和维护内核模块均在 [NOTICE](../NOTICE) 标明来源。环境要求见[准备](INSTALL.md#准备)。

## 能用 App Store 和 iCloud 吗

小米平板 8 Pro 上在有效 `EFI/DARWIN/IDENTITY.BIN` 环境下已实测通过 Apple 账户登录（登录确认本地密码时请勿在系统设置弹窗中途切换窗口，以免嵌套远程视图丢失键盘焦点）。App Store 下载和 iCloud 同步仍待独立验证，请保留本地备份。此移植暂不支持 iCloud 高级数据保护和 FileVault。

系统在线更新用不了：系统是在你的电脑上按固定的 macOS 版本组装的。本项目适配新的 macOS 版本后，可用[升级](INSTALL.md#升级)（`tools/install update`）在 RAM 维护环境中通过 `blkstream` 替换 System 与 Preboot 卷并完整保留 Data 卷与个人数据（切勿跨版本降级）。

应用可以从开发者的网站下载 arm64 版本安装，包括只有 ad-hoc 签名的应用。x86 应用不能运行。

## 默认账户和密码是什么

无自定义配方的新 Data 默认 admin/admin 自动登录。首次登录后立即改密并核实自动登录设置。已有账户不受启动更新影响。

装好以后请在“终端”里运行 `passwd` 改掉这个密码。也可以在构建时用 `--recipe /path/to/private.toml` 换成自己的账户设置，见[构建](BUILD.md#完整桌面构建)。构建输出里有账户数据，请留在自己的电脑上。

## 装坏了怎么救

先保留电脑上的 `--work` 目录和现场日志。按故障发生的阶段检查已有备份。

- **完全没有反应**：长按电源键强制重启，再进 fastboot，方法见[准备](INSTALL.md#准备)。
- **不知道停在哪**：在 fastboot 下运行只读的 `tools/install inspect`，它打印当前分区表，不写盘，见[平板开不了机](INSTALL.md#平板开不了机)。
- **安装中断**：保存工作目录和日志，先看[恢复步骤](INSTALL.md#安装中途停下)。
- **进不了桌面或意外进入 Android**。先从 Fastboot 读取活动槽、启动成功位和剩余重试次数。UniXNU 的[启动守卫](ARCHITECTURE.md#启动守卫与回退)与 Android 槽位状态相互独立。先核对系统版本和备份，再判断如何恢复，切勿直接刷入旧版启动分区。
- **需要恢复 Android**。先确认备份与当前系统匹配，按[恢复 Android](INSTALL.md#恢复-android)核对前提。

仍无法定位时，可提交 Issue，附上脱敏后的相关输出。详见[怎么取日志](#怎么取日志)。

## 哪些不能用，有哪些限制

不能用：

- iCloud 高级数据保护，其他云服务的验证范围见[上文](#能用-app-store-和-icloud-吗)。
- 系统在线更新；
- FileVault 磁盘加密；
- x86 应用；
- 传统 OpenGL 应用（图形栈基于 Metal/Turnip 实现，不支持旧 `NSOpenGLPixelFormat`；如使用 WezTerm 等终端，在 `~/.wezterm.lua` 中配置 `front_end = 'WebGpu'` 走 Metal 即可运行）。

已知限制：
设备限制见[硬件状态](../README.md#硬件支持状态)。HardwareDiag 未找到外设时，先确认连接和驱动。内置摄像头与闪光灯已通过实机验证并默认开启（`sm8750-camera=5`、`sm8750-torch=2`）。暂不支持手写笔输入、外接显示输出、红外发射和 Hexagon NPU。手写笔遥测不会创建设备。Metal 4 与 ICB 的实机验证仍在进行。

## 智能旁路供电与充电上限怎么工作

≤0 °C 或 ≥52 °C 时紧急撤回。0–15 °C（不含端点）或 45 至低于 52 °C 时可恢复热旁路。42–44.9 °C 将 FCC 限到 1500 mA 以内。恢复要求 17–43 °C 且降浮充条件解除。手动、CHLS 与满电保持另计。

单包 FV = (0x2007 原始值 + 3600)/2 mV。超过 FV +20 mV 或达到 4520 mV 拒绝。原始值 ≤4520 时，超过 FV −30 mV 可触发热旁路。9 V PPS、最高 1.5 A 的 12 V 固定 PD（泵不争用时）、9 V 固定 PD 和 QC 均按能力选择。界面标签不能证明实际电压。

睡眠交接尝试先确认旁路再升 ICL，PD 最高 3 A 或回退 1500 mA，SDP 500 mA，旁路最高 1500 mA。保留 `mcaHandoverUnconfirmed` 记录。HardwareDiag 的 `chargePolicy` 有条件出现，`inhibitedBy` 仅用于具名抑制。空闲 `floorSync` 检查 100 mA 基线，`grouped-list` 仅供诊断。

## 为什么浏览器测出来只有 60 Hz

启动默认 120 Hz，可选 144/120/90/60 Hz。先看实际面板模式，再区分应用提交与扫描。Safari 节流只是可能原因之一。

## 装完和原生 macOS 有哪些设置不同

只改了不得不改的：

| 设置 | 这里 | 原因 |
| --- | --- | --- |
| 开机设置向导、键盘设置助理 | 跳过 | 装完开机就能直接用 |
| 界面语言、输入法 | 简体中文，另开简体拼音（默认仍是 ABC） | 跳过了本该选语言的设置助理，所以默认用中文；可在“系统设置 → 通用 → 语言与地区”和“键盘 → 输入法”里改 |
| 自动登录 `admin`，管理员 | 开 | 同上 |
| 账户的 SecureToken | 不启用 | 默认账户只用密码校验登录；在“用户与群组”里新建的账户使用纯软件的 SecureToken（没有安全芯片保护，见 [SECURITY](../SECURITY.md)） |
| 锁屏延时 | 多了一项系统配置 | 没有安全芯片时系统会一熄屏就锁屏；有了这一项，锁屏按原生的延时 |
| 后台服务：watchdogd、mobileactivationd、prngseedd、xprotectd、endpointsecurityd，以及下载 Apple 智能模型的 modelcatalogd 和 ModelCatalogAgent | 关闭 | 前五个在这台平板上跑起来有害：反复重启、让调用它们的程序一直等待，或者退出时让内核出错。macOS 把所有不是虚拟机的 Mac 都算作支持 Apple 智能，会给这里没有的神经网络引擎下载几 GB 的模型，所以不下载模型，Apple 智能的功能显示为模型不可用；Spotlight 和 Siri（`com.apple.campo`）以及 SMB、SSO、PerfPowerServices 照常可用。触控 ID、NFC、蜂窝等服务照常运行，自己发现没有硬件，和没有这些硬件的 Mac 一样。清单和每项的原因见 `image/disabled-jobs`。升级时也会在开机时关闭；新版本不再关闭的服务，升级后开机时重新打开 |

壁纸、屏幕保护程序、唤醒时要不要密码和 Spotlight 都和原生一样。安全方面的不同见[安全说明](../SECURITY.md)。

## 怎么看版本

- 终端运行 `ioreg -p IODeviceTree -n chosen -r -l`：`system-firmware-version` 是项目版本和 12 位提交号，`firmware-version` 是 DarwinBoot 和 UEFI 的钉住提交。
- `uname -v` 显示内核的构建信息。
- `/Library/Application Support/xiaomipad-8pro-macos-linux/` 里的 `VERSION` 记着项目版本、提交号和 UTC 构建日期；同一目录还有项目和各组件的声明与许可（`NOTICE`、`LICENSE`、`LICENSES`、`components`）。这个目录和项目的应用、工具一样在 `BOOT.BIN` 里，随升级一起换；要确认当前载入的内核，看上面两条。

项目版本只有一个来源，是源码根目录的 `VERSION`；提交号是构建时仓库的 Git 提交，不包含本地没提交的改动。构建时可以用 `SOURCE_DATE_EPOCH` 固定构建日期。

## 怎么取日志

提 Issue 时请附上版本、安装形态（`--layout`）、复现步骤和相关的日志：

- **版本**：在终端运行 `ioreg -p IODeviceTree -n chosen -r -l`，复制 `system-firmware-version` 一行；或者附上 `/Library/Application Support/xiaomipad-8pro-macos-linux/VERSION` 的内容。
- **系统日志**：问题出现后尽快运行 `log show --last 10m --style compact > ~/Desktop/system-log.txt`，附上这个文件。
- **应用崩溃**：崩溃报告在 `/Library/Logs/DiagnosticReports` 和 `~/Library/Logs/DiagnosticReports`。
- **内核日志**：`sudo dmesg > ~/Desktop/kernel-log.txt`。
- **安装或升级出错时**，附上 `tools/install` 失败步骤附近的脱敏输出。请将 `--work` 中的备份保存在本机。

附上之前去掉序列号、Wi‑Fi 名称、账户等个人信息。安全问题不要公开提 Issue，见[安全说明](../SECURITY.md)。

## 原厂固件从哪里来

按[准备清单](HOW-TO-START.md)在 `$INPUTS/piano-firmware` 下准备触控、键盘、功放、`Sm8750Video/vpu35_4v.mbn`、Adreno830 和 WCN7860。可选传感器配置单独管理。
