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

- 它们含 Apple 的文件。macOS 的系统文件、SDK 和内核调试套件都由你在本地从 Apple 获取，受 Apple 的软件许可协议约束；本仓库不包含、也不分发 Apple 的文件，是否符合 Apple 的许可由你自己确认。
- 它们把许可互不兼容的代码链在了一起。几个取自 Linux 的驱动是 GPL-2.0-only，编进内核集合后和 APSL-2.0 的 XNU、Apple 自己的内核扩展链接在一起，这样的组合不能再分发；具体文件列在 [NOTICE](../NOTICE)。
- 安装包不包含单机身份（安装时按机生成），内存表在每次开机时从实时 ABL 设备树动态计算（见[目标平板的内存表](BUILD.md#目标平板的内存表)）。

请在自己的电脑上为本机生成安装包。小米原厂固件需要在本地准备。仓库中保留的共享配置和维护内核模块均在 [NOTICE](../NOTICE) 标明来源。环境要求见[准备](INSTALL.md#准备)。

## 能用 App Store 和 iCloud 吗

小米平板 8 Pro 上在有效 `EFI/DARWIN/IDENTITY.BIN` 环境下已实测通过 Apple 账户登录（登录确认本地密码时请勿在系统设置弹窗中途切换窗口，以免嵌套远程视图丢失键盘焦点）。App Store 下载和 iCloud 同步仍待独立验证，请保留本地备份。此移植暂不支持 iCloud 高级数据保护和 FileVault。

系统在线更新用不了：系统是在你的电脑上按固定的 macOS 版本组装的。本项目适配新的 macOS 版本后，可用[升级](INSTALL.md#升级)（`tools/install update`）在 RAM 维护环境中通过 `blkstream` 替换 System 与 Preboot 卷并完整保留 Data 卷与个人数据（切勿跨版本降级）。

应用可以从开发者的网站下载 arm64 版本安装，包括只有 ad-hoc 签名的应用。x86 应用不能运行。

## 默认账户和密码是什么

全新构建的默认管理员账号和初始密码均为 `admin`。首次登录请立即改密码。只更新 ESP 不会修改原账号。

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
设备限制见[硬件状态](../README.md#硬件支持状态)。HardwareDiag 未找到外设时，先确认是否已连接并且对应驱动已加载。摄像头与闪光灯已实机适配并默认开启（`sm8750-camera=5`、`sm8750-torch=2`），仅 Hexagon NPU 仍待适配。

## 智能旁路供电与充电上限怎么工作

`PianoPower` 原生调用小米 HyperOS 4 ADSP 硬件充电开关（`0x2003`）实现电源路径旁路（停电池充放电，由 5 V / 9 V 外部电源直供主板 `VSYS`）：

- **默认策略**：默认不设电量上限（`100%`），充到 100% 满电后自动切入硬件旁路，减少浮充损耗；
- **手动切换**：在顶部菜单栏 **`PianoStatus.app`** 电池卡片中可随时切换 **`100% | 80% | 85% | 旁路`**（设置持久化保存）；选 80% / 85% 时到线自动切旁路、跌落 5% 自动回充；选「旁路」时立即切换且若电量低于 20% 会自动补电至 25%；
- **温控与安全兜底**：电芯处于 42–44.9 °C 时保持外部供电并温和限流充电（`FCC ≤ 1500 mA`），45–51.9 °C 或低于 15 °C 时自动切入热旁路（回落至 17–43 °C 自动恢复）；系统休眠走 `McaSleepHandover` 自主交接安全 5 V Buck（若命中上限、满电、手动或 JEITA 旁路条件则保持 `0x2003 = 0`），关机、拔线或硬故障前强制恢复 `0x2003 = 1`，避免跨系统遗留禁充状态。

## 为什么浏览器测出来只有 60 Hz

平板底层显示控制器（`Sm8750Dpu`，实测 `119.95 Hz`）与 macOS `CoreGraphics` 均默认运行在原生 **120 Hz**。如果在 Safari 里用 TestUFO 等网页测出只有 60 Hz，是因为 macOS Safari 默认开启了 60fps 节电限制：

- 打开 **Safari → 设置 → 高级**，勾选「显示网页开发者功能」；
- 切到 **功能标志（Feature Flags）**，搜索 `60fps`，取消勾选 **`Prefer Page Rendering Updates near 60fps`** 并重启 Safari，即可测出 120 Hz（或直接使用 Chrome/Edge 测试）。
- 此外开启 macOS「低电量模式」也会将刷新率限制在 60 Hz。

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

触控、键盘盖、功放、GPU 和 Wi-Fi 固件由用户在本地准备，见[输入清单](BUILD.md#输入)。共享 UEFI 配置的来源与许可记录见 [NOTICE](../NOTICE)。
