<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 常见问题

[English](FAQ.en.md)

## 支持哪些机型

本仓库只支持已解锁的小米平板 8 Pro（`piano`）。实测机型为 16 GB 内存、512 GB UFS、BOE 面板。其他容量和面板需要独立验证。
别的 SM8750 设备也不能直接装。代码把芯片通用的部分和每块板子的部分分开了，移植到别的设备要写这块板子的参数和驱动，见[架构](ARCHITECTURE.md)和[参与贡献](../CONTRIBUTING.md)。

## 为什么 Piano 的系统设置里没有触控 ID？

在 macOS 26C62 上，原生系统设置的 `device.touchID` 与 AKS、ACM 之间的接口约定尚未验证，也无法验证 Goodix QTEE 匹配结果的真实来源。原生触控 ID（Route C）默认关闭。Piano 不会伪造系统设置，也不会为此改动 FileVault、查找（Find My）、ADP 或 SecureToken。

这里介绍的实验性 Route B 仅用于所有者在本机图形会话中执行的 `sudo`（例如在终端中），仍可回退到密码。驱动默认关闭（未指定 `piano-fp` 或设为 `piano-fp=0`）。如需试用，请编辑 `EFI/UniXNU/unixnu.toml` 中 `id = "macos"` 的启动项。在原有 `args` 引号内保留其他参数，确保只有一个 `piano-fp=1`。仅当没有该键时才添加 `args = "piano-fp=1"`。修改或移除该参数后需重启。

Route B 需[机主单独配置](../userland/fingerprint/README.md)代理、私有文件、PAM、录入和 `sudo-on`。PianoStatus 检查 ABI 和辅助程序安全性，再读取摘要中的录入数量和 sudo 状态，不代表现场匹配成功。已配置的个人设备以机主身份单独运行 `/private/var/piano/fingerprint/bin/piano-fp-cli doctor`，读取状态，禁用时也可能返回 0。

**两种私有布局。** [平板新建 Data](INSTALL.md#在平板上安装) 可暂存四个平铺文件（`gfpia.mdt`、4 字节的 `fingerprint_version`、`cap-s-2.bin` 和 `mistouch.bin`）。仅当旧版初始化包全部缺失时，运行时才从两个模型合成十个包。手动 `install.sh` 与 `validate-assets.pl --report` 均要求同机同固件的 [16 个分层文件](../userland/fingerprint/README.md#build-and-provision)，平铺文件不能补缺或通过手动校验。助手由个人桌面构建另行暂存。暂存和校验均不能证明匹配成功。

手动安装脚本仅接受 `none` 或 `sudo`。每次录入、重命名、删除指纹或更改策略时，代理服务都会通过 OpenDirectory 验证本机所有者的密码。

**Route C。** 仅同时设置 `piano-fp=1 piano-fp-native=1` 才发布 `/arm-io/mesa`（补齐默认 `gIONameKey` `"mesa"`、`0x52` 内置传感器记录及 `0x50`/`0x54`/`0x2e`/`0x41`/`0x38`/`0x3a` 只读握手与诚实的零录入查询处理，受 `com.apple.private.applemesa.allow` 门控）并启用内核接口。低 32 位 QTEE 预留已纳入采纳的 7 段内存（1306.461 MiB）与 XNU radix 连续页查找，并将未预留空隙（`low-gap`、`qdss-gap`、`ramoops`、`eva-lo`、`eva-hi`）保持严格拒绝、最多跳过 32 个未触碰描述符。合成初始化包将 `cmd 1014` 统一为 `GF_GROUP = 0`，并在分片为三包 `cmd 1113` 前按固定 `1111` 请求装帧（失败仅报告脱敏步骤与长度）。`KeyStoreStandIn` 选择器 42（`kSelVerifyPassword`）始终启用并隔离 16 槽真实 UID 退避，在显式开启原生模式且满足解锁与会话快照条件时，非空密码匹配可刷新 30 秒录入窗口（`fEnrollDeadline`）。用非空密码解锁后须在 30 秒内完成一次录入与保存。“Fingerprint saved. Native unlock unavailable.” 表示已保存但未绑定。已有授权绑定、机主图形会话已锁定且代理正在上报状态时，`piano-fp-cli bio-unlock` 或 `piano_lock_agent --bio-unlock` 可请求[一次匹配](../userland/fingerprint/README.md#trust-and-limits)。成功仅表示 AKS 在 10 秒内接受了单次收据，令牌最长有效 30 秒。普通 verify 和 sudo 均不会触发。当前无自动扫描、ACM 或登录桥接、图形解锁、SEP 保护或 KeyMint MAC 校验；系统设置端到端录入与原生解锁仍待完成与实机验证。

[/options 绑定](../SECURITY.md)最多保存十组 UID 与指纹 ID，用 `InstallationSecret` 认证。Data 回放无硬件防回滚保护。每次重启后首次解锁须用密码。删除或覆盖前先撤销绑定，操作失败也不恢复。应在功能开启时删除录入，避免残留过期绑定。卸载保留状态，原生与驱动参数须分别移除。重启持久性及实际认证仍待实机验证。

**实验性熄屏唤醒。** 在同一 `args` 中保留 `piano-fp=1`，设置 `sm8750-sleep=1 sm8750-sleep-fp-gpio=85`，将 `0x20` 位并入 `sm8750-sleep-wake`。只替换一次掩码，保留其他唤醒源（默认 `0x3` 改为 `sm8750-sleep-wake=0x23`），然后重启。恢复时还原旧掩码并移除 GPIO 参数，再重启。须开盖、传感器已供电就绪，且客户端与控制器均活跃。唤醒不扫描、不认证，也无需原生解锁，尚待实机验证。

## 会清空数据吗，能装回 Android 吗

先执行只读 `python3 tools/install preflight` 和[准备](INSTALL.md#准备)。保存个人文件和本机同版本改分区前的机外原厂备份。`OK-BACKUP-VERIFIED` 只核对 `gpt.bin` 摘要及三镜像大小和摘要。另核对 `table.txt` 的 SHA-256 和来源。没有内置完整备份命令，不能依赖后续 ESP 副本。

禁止手刷 `installer.img`、`UniXNU.efi` 或项目镜像到 `boot_a`、`boot_b`，禁止向 UFS 裸写 `disk.img` 或临时镜像，禁止重放稀疏操作。主机新装和重装仅预览。[平板安装](INSTALL.md#在平板上安装)从 RAM 启动，机主长按 2 秒只批准所选界面事务，EFI 确认可另写 ESP。新装清空 Android 数据，重装清空 macOS，恢复原厂清空各系统数据。

恢复原厂布局前核对备份与当前 Android 版本。旧 GPT 与启动镜像无法恢复 OTA 改动的共享系统数据，详见[恢复 Android](INSTALL.md#恢复-android)。

## 需要自己编译吗

有配套正式版时，机主可核验安装器镜像和清单，在平板联网组装。也可在 Linux 主机核验[六文件公开目录](BUILD.md#option-a-公开组件)后私下组装，或从源码构建。公开件不含 Apple 资产、专有固件或私钥。链接后的内核集合、`BOOT.BIN`、系统盘与完整安装包不得分发。常规主机组装（含预构建组件）需要 x86_64 Linux 和可读写 KVM。例外见[实验性 aarch64 Linux 离线组装](BUILD.md#apfs-系统卷)。Mac Fastboot 支持不代表 Apple Silicon 可构建。

主机下载后，内置六文件校验通过的[平板全新安装](INSTALL.md#在平板上安装)即使联网也跳过 GitHub 和菜单安装器，仍需联网获取 Apple 恢复文件和解密材料。保留已核验镜像，用于 `fastboot boot installer.img` 或稍后在主机执行 `update-installer`。续装和升级可能需要 GitHub。

- 仓库不提供 Apple 专有的恢复镜像、SDK、KDK 镜像或系统二进制文件。请按 Apple 许可自行获取。仓库包含开源 XNU 补丁和 12 份 IONetworkingFamily 头文件（APSL-1.1），来源与许可见 [NOTICE](../NOTICE)。
- 私有内核集合将 GPL-2.0-only 的 Linux 驱动与 APSL-2.0 的 XNU、Apple 自有内核扩展链接在一起。该组合不可再分发。具体文件见 [NOTICE](../NOTICE)。
- 安装包不包含单机身份（安装时按机生成），内存表在每次开机时从实时 ABL 设备树动态计算（见[目标平板的内存表](BUILD.md#目标平板的内存表)）。

内存表适配不代表私有安装包可跨磁盘布局复用。按机型和磁盘实况做[准备](INSTALL.md#准备)。[NOTICE](../NOTICE) 列出共享配置和维护模块等来源，发布候选件仍须逐项核查许可与源码义务。

## 能用 App Store 和 iCloud 吗

基础 Apple 账户登录可用（App Store 下载与 iCloud 同步仍待验），但以下依赖 SEP 的功能仍不受支持：**查找我的 Mac 开关**、激活锁（`mobileactivationd` 已停用）、FileVault 和 iCloud 高级数据保护（ADP）。小米平板 8 Pro 上在有效 `EFI/DARWIN/IDENTITY.BIN` 环境下已实测通过基础登录（登录确认本地密码时请勿在系统设置弹窗中途切换窗口，以免嵌套远程视图丢失键盘焦点）。请保留本地备份。本地密码由 `KeyStoreStandIn::fvVerify` 使用真正的 PBKDF2 校验。`piano` 没有 Apple 硬件 SEP，无法提供由 SEP 支持的 `LocalPolicy`、`UIK`/`UCRT` 或设备所有者凭据。没有持久硬件 NVRAM 控制器，预留的 `macos_nvram` 也不提供此能力。`piano-persist.sh` 仅从 Data 回放部分变量。其中可包括 `sm8750-keystore-fp-bindings`。

## 如何通过 Gatekeeper 的“仍要打开”批准第三方 arm64 应用？

全新安装后，“系统设置 → 隐私与安全性 → 仍要打开”可以验证初始管理员的密码。macOS 可在身份验证时为该账户授予软件 SecureToken。`KeyStoreStandIn` 使用 PBKDF2 校验密码，验证通过后将结果传给运行在软件模式（`acm_fastsim=1`）的 ACM。此过程没有硬件 SEP 保护。

如果从旧版本升级时保留了原来的 Data 卷，初始账户可能仍带有 `;DisabledTags;SecureToken`。在终端运行 `sysadminctl -secureTokenStatus "$(id -un)"` 检查当前账户。若显示 `Secure token is DISABLED`，可在“用户与群组”中新建管理员账户，登录该账户并确认其 SecureToken 已启用，再使用“仍要打开”。

对于已核实来源和完整性的可信应用，也可以只移除该应用的隔离标记。请将示例路径替换为应用的实际路径。

```sh
xattr -dr com.apple.quarantine /Applications/Example.app
```

应用可以从开发者的网站下载 arm64 版本安装，包括只有 ad-hoc 签名的应用。x86 应用不能运行。

## 可以直接连到自己的 Mac，用 Mac 的键盘和触控板控制平板吗？

可以。两端安装同一款开源工具 **Deskflow** 或 **Input Leap**（平板选 arm64 版），按提示授予辅助功能和输入监控权限。将 Mac 设为服务端，在屏幕布局中按平板的客户端名称添加屏幕，放在对应的一侧。平板设为客户端，连接 Mac 的 IP 地址。把指针移过这一侧的屏幕边缘，键盘和指针就会切换到平板。

本机也可从 PianoStatus 开关 `PianoTouchKeyboard`。停靠、分体之外，桌面悬浮键盘可拖动底部手柄，记住相对位置并在旋转后保持可见。受保护会话不要依赖悬浮模式。

- **局域网**：两端接入同一个可互访的 Wi-Fi 或有线网络，填写 Mac 的局域网地址。
- **USB-C 直连**：用支持数据传输的线连接两端。桌面版已通过 `sm8750-usb-net=1` 启用 USB 以太网（NCM），可绕开 Wi-Fi 干扰，降低延迟。可在两端的 USB 网络接口上手动设置同一空闲子网的 IPv4 地址，例如 Mac 用 `192.168.77.1`、平板用 `192.168.77.2`，子网掩码均为 `255.255.255.0`。此时客户端填写 `192.168.77.1`。

苹果的「通用控制」目前无法在 `piano` 上直接使用。根据 [Apple 的要求](https://support.apple.com/en-us/102459)，两台设备都必须是受支持的机型，使用同一个已启用双重认证的 Apple 账户登录，并开启蓝牙、Wi-Fi 和连续互通功能中的「接力」。

## 怎么检查和安装更新

Apple OTA 更新可能导致固定在 `26C62` 的内核和驱动失效。仍不支持手动 OTA 更新。App Store 安装和 PianoStatus 检查独立运行。

新装和每次启动时（含仅升级 ESP 后），piano 将 `/Library/Preferences/com.apple.SoftwareUpdate.plist` 中的五项设为 `false`，分别控制自动下载（`AutomaticDownload`）、macOS 升级（`AutomaticallyInstallMacOSUpdates`）、系统数据（`ConfigDataInstall`）、关键安全更新（`CriticalUpdateInstall`）和后台安全改进（`SplatEnabled`，RSR）。这可能导致安全修复未安装。

可用 `plutil -p` 查看两个文件，含空格的路径需加引号。piano 在 `/Library/Managed Preferences/com.apple.SoftwareUpdate.plist` 中另加 `AutomaticCheckEnabled`。macOS 27.3（`26C62`）实测 CFPreferences 将这六项均读为强制的假值。Apple 在启动时强制启用 `autoCheckForUpdates`，并删除普通偏好中的 `AutomaticCheckEnabled`。因此即使已禁用自动下载和安装，`softwareupdate --schedule` 仍可能显示检查已开启。标准 XML1 管理文件与 `uchg` 保护已通过跨重启及 `ManagedClient` 验证（无 `cfprefsd` plist 报错）。

启动时，piano 设置不可变标志（`uchg`），防止 ManagedClient 删除文件。可用 `ls -lO "/Library/Managed Preferences/com.apple.SoftwareUpdate.plist"` 检查。piano 逐字节比对 XML（包括空白），完全相同的副本也会被视为 piano 的策略。部署替代策略前请先退出。

在未退出时，piano 还会按 `/private/var/db/piano-macos-update-jobs` 标记条件性禁用 `system/com.apple.softwareupdated` 与各用户的 `com.apple.SoftwareUpdateNotificationManager`，并清理过期的更新缓存与软件更新 FollowUp 徽标记录，避免后台扫描和系统设置红点。`/etc/hosts` 保持不变，MobileAsset 字体、词典、语言数据、信任库和 App Store 均不受影响；`softwareupdate` 命令行查询在退出前暂停。

如需退出，运行 `sudo touch /private/var/db/piano-allow-macos-updates` 并重启。系统会移除 piano 写入且未经修改的管理文件，重新启用标记文件记录的系统更新任务，停止重设默认值，保留自定义策略与其他用户禁用的任务。旧值不会自动恢复，请自行调整「软件更新」设置。要重新启用保护，运行 `sudo rm /private/var/db/piano-allow-macos-updates` 并重启。

PianoStatus 从根目录 `VERSION` 取得构建版本，与 main 双语日志中最高合格版本比较。版本相同时依次考虑已装版覆盖、条目数和语言偏好。通常每天自动检查一次，也可手动检查。有更新启动项时可选择重启。

平板安装器另查 GitHub 发布资产。更新安装环境后重启，再进「安装与更新」。同一 macOS 构建且扫描、APFS 检查点、机主数据与引导兼容时可本机更新。缺扫描、需试启或跨构建时用[主机升级](INSTALL.md#升级)。跨构建由主机校验独立空间后用 `blkstream` 在原卷旁写入 System/Preboot，保留 Data。不得降级。 缺入口可用主机 `update-installer`。安装器 Wi-Fi 下载与[实验性 SSH OTA](WIFI-OTA-DESIGN.md)分开，后者 `write_provider=unsupported`、`trial=NULL`。

## 迁移助理传完数据后，每次开机都要求重新启动怎么办？

从另一台 Mac 传来的数据会先放在暂存区，重启后系统才把它们移到目标位置。在“重新启动”页面等几分钟，再按 Command-Q 退出并进入桌面。下次开机如果又出现这一页，在“终端”运行以下只读命令，查看最近一次迁移的记录。

```sh
grep -E 'SMShoveStep|systemmigrationd' /var/log/install.log | tail -n 200
```

如果最后一次尝试出现 `Shove failed`，说明数据未能移到目标位置。请保留原始数据和备份。如果日志显示搬移已完成，且能登录迁入的账户并找到文件，就不必因为页面再次出现而重复迁移。没有报错也不能单凭这一点判断迁移成功。

## 默认账户和密码是什么

新 Data 默认用 admin/admin 自动登录。平板自定义账户也会自动登录。改密码不会关闭自动登录，请单独关闭。启动更新保留账户。

装好以后请在“终端”里运行 `passwd` 改掉这个密码。也可以在构建时用 `--recipe /path/to/private.toml` 换成自己的账户设置，见[构建](BUILD.md#完整桌面构建)。构建输出里有账户数据，请留在自己的电脑上。

## 装坏了怎么救

保留 ESP 的 `EFI/DARWIN/setup/`、`EFI/DARWIN/UPDATE.TXN` 和 `EFI/piano-installer/backup/`，以及主机原工作目录、升级目录和日志。平板仅按界面给出的原模式、布局和地区继续。不要手改事务文件或用旧 `resume` 续跑升级。

- 若主机接管、触控不可用或停在只读提示，先检查 USB 和操作进度。写入期间或存在 `/run/installer-hold` 时不得强制重启。安全返回 Fastboot 后再按[准备](INSTALL.md#准备)检查。
- **能扫描 Wi-Fi 却无法下载**　检查 DHCP、DNS 及 Apple 恢复文件与解密材料是否可达，避免门户跳转。校时 HEAD 先试 `www.apple.com.cn`，失败后内置组件版试 `www.apple.com`，其他版试 `github.com`。未内置组件、补装菜单或升级时再检查 GitHub。内置组件损坏会停止安装。原厂 RTC 可能停在 1970 年。安装器会[分两次校验 HTTPS 时间](ARCHITECTURE.md#ram-安装器)，第二次必须通过完整 TLS 检查。保留未确认标记并重试连接。实测样机已由 RTC 同步，未实测从 1970 年开始的 Wi-Fi 发布下载。
- 不确定停在哪一步时先做只读预检。`inspect` 会启动 RAM，见[平板开不了机](INSTALL.md#平板开不了机)。
- **安装中断**：保存工作目录和日志，先看[恢复步骤](INSTALL.md#安装中途停下)。
- 禁止递归 `chmod`。意外进入 Android 时查槽位成功和重试数，与[启动保护](ARCHITECTURE.md)分开。保留 `EFI/DARWIN/BOOT.PREV.BIN` 和 `EFI/DARWIN/BOOT.PREV.ID`、完整固件（含 `previous/`、`update.new/`、`update.old/`）。轮换有条件，仅兼容且 64 位十六进制根哈希匹配才允许第 3、4 次尝试，否则两次未确认即暂停。禁止清零修复。
- **需要恢复 Android**。先确认备份与当前系统匹配，按[恢复 Android](INSTALL.md#恢复-android)核对前提。

仍无法定位时，可提交 Issue，附上脱敏后的相关输出。详见[怎么取日志](#怎么取日志)。

## 哪些不能用，有哪些限制

不能用：

- iCloud 高级数据保护，其他云服务的验证范围见[上文](#能用-app-store-和-icloud-吗)。
- Apple 系统更新。
- 查找我的 Mac 开关、激活锁和 FileVault。
- x86 应用。

**兼容性限制**

驱动注册 `AppleMetalOpenGLRenderer` 并包含 drawable 和翻译路径。特定 `NSOpenGLPixelFormat` 或应用仍可能失败，请注明版本与具体现象。WezTerm 可尝试在 `~/.wezterm.lua` 设置 `front_end = 'WebGpu'`。

设备限制见[硬件状态](../README.md#硬件支持状态)。HardwareDiag 未找到外设时，先确认连接和驱动。默认启用内置摄像头与闪光灯（`sm8750-camera=5`、`sm8750-torch=2`）。就绪检查通过不能证明摄像头出帧或闪光灯点亮。Wi-Fi 已预留 16 个控制 TX cookie 与 4 个 TCL 槽位保护 EAPOL/EAP 握手，可通过只读 `sysctl machdep.sm8750_wifi_txstats` 排查拥塞，另提供默认关闭的 `sm8750-wifi-peerflush=1` 供拆链 A/B 测试。蓝牙 H4 注册已确认，配对和音频串流未验证。暂不支持红外发射和 Hexagon NPU。手写笔遥测不会创建设备。Metal 4 与 ICB 的实机验证仍在进行。

**实验性 USB-C DisplayPort** 默认开启。影响启动时**先拔掉扩展坞或转接器**再正常启动。仅经授权并备份 `EFI/UniXNU/unixnu.toml` 原件后，在 `id = "macos"` 入口保留所有其他参数，将唯一的 `args` 值内的 DP 参数替换或补成恰好一个 `sm8750-dp=0`。仅缺键时新增 `args = "sm8750-dp=0"`。此方法待实测。保持 KC 与 Project 配套。

显示器睡眠唤醒不证明整机睡眠或外显可用。入睡至少 45 秒后处于稳定 DarkWake 时，新电源键、开盖或实体键盘输入仍可触发完全唤醒。充电监督期间阻止空闲睡眠。CPU 首次采样达到 94°C 即限制睿频。[GPIO85 唤醒](FAQ.md#为什么-piano-的系统设置里没有触控-id)和挂起前取消均不算完成睡眠测试。

`PianoBacklight` 将零亮度请求限制在 `piano` 最低可见亮度。TurnipMetal 的 memoryless 缓冲池保留空闲缓冲区 15 秒，内存紧张时清空。显示唤醒后重新学习失效的矩阵基线，避免残留按压帧造成误触（#34）。手写笔扫描默认关闭（`piano-touch-stylus=0`）。在 BOE 面板上，启用扫描且手写笔服务运行时，驱动可发送鼠标事件。完整的原生 HID Pen 支持仍待实机验证。

0.11.0 的 AirDrop 收发记录来自上游。已为 AirDrop 校验 `en0` 父节点、准备 AirLink TX 池，并默认设置 `PINPairingAirDrop = 0`。`piano` 端到端传输仍待实测。CSOT 和 Global 硬件需分别验证。

[TurnipMetal](METAL.md) 1.1.0 使用 GPU ABI 2。登记的 361 项普通测试和 4 项故意触发故障的测试不代表实机通过。随附 `piano-bench modes`，另见[独立测试](../userland/bench/README.md)。

VideoToolbox 有 8K HEVC 实测和客户端低延迟码率控制路径，8 位编码每边至多 8192 像素，总块预算相当于 8192×4352，P010 测试上限 4096×2176。最多 16 路共享预算，不能推断 16 路全速或 8K60。支持 HEIC 瓦片解码，不支持瓦片编码。

## 能在平板上用 Docker 吗

当前移植不支持 Docker Desktop。[Row-hj 在 #44 中报告](https://github.com/counhopig/xiaomipad-8pro-macos-linux/issues/44)，在 2.0.0（`7dcc47c9e391`）和 macOS 27.3 上，Docker Desktop 4.103.0 查询 `kern.hv_support` 时遇到 `unknown oid`，后端在兼容性检查阶段退出。[原厂 Gunyah 运行在 EL2，XNU 运行在 EL1](ARCHITECTURE.md)。即使让查询返回 0，也无法提供硬件虚拟化加速。

另用临时 arm64 Linux 构建 [Gunyah Alpine 客体](GUNYAH.md)镜像，`--docker` 可在客体内提供 root 权限的 Docker。阶段 16 的只读共享已有独立实机证据，端到端 Docker 仍待验证。

如果只需运行轻量容器，报告者用 Colima 0.10.3 和 QEMU 11.2.0 的 TCG 软件模拟跑通了 `hello-world`。启动可能需要几分钟，运行也很慢。已安装 Docker CLI 的用户可用以下配置新建虚拟机。

```sh
brew install colima qemu
colima start --vm-type=qemu --cpu 2 --memory 4 --disk 20
docker --context colima run --rm hello-world
```

## 智能旁路供电与充电上限怎么工作

PianoStatus 登录时只读。上限为 0（未设）或 55–100%，0 和 100 显示等价。可选 80%、85%、100% 或旁路。上限与手动旁路互相清除，回读确认后才保存。控件可写且无待处理请求时可手动恢复已保存的不同值。未知功率不能当零。

公开版默认关闭充电泵，保留 5 V、符合条件的 9/12 V PD、QC、9 V PPS、上限和旁路。早期私有版测量不能证明新版性能。初始 5 V 有限 MiPPS 探测、CC/CV 切换调整以及下方未列入白名单固件的动态 `probe-os4` 识别均已通过主机测试；涉及小米 67 W 充电泵的路径仍待实机复测。

仅在状态一致时显示 `9V PD` 或 `12V PD` 等徽章。区分泵启动、CC/CV 切换运行、停止、失联与故障，以及认证 MiPPS、标准 PPS 与 SC8541 回退。请求、上限保持、抑制、失败或未知均不能证明旁路生效。手动、上限、温控及满电须按已确认原因判断。优先看实测输入，泵 ADC 勿重复相加，协商功率与带符号的电池净功率另计。

`Sm8750ThermalHidService` 发布两个 CPU 簇与 GPU 温度（°C），缺样撤下。`PowerHidService` 发布电池温度（°C）、净电流（A，充入为正）和电压（V），不代表 USB 输入。采样失败或充电服务复位时撤下三项，直到恢复有效读数。

≤0 °C 或 ≥52 °C 时紧急撤回。0–15 °C（不含端点）或 45 至低于 52 °C 时可恢复热旁路。42–44.9 °C 将 FCC 限到 1500 mA 以内。恢复要求 17–43 °C 且降浮充条件解除。手动、CHLS 与满电保持另计。

单包 FV = (0x2007 原始值 + 3600)/2 mV。超过 FV +20 mV 或达到 4520 mV 拒绝。原始值 ≤4520 时，超过 FV −30 mV 可触发热旁路。9 V PPS、最高 1.5 A 的 12 V 固定 PD（泵不争用时）、9 V 固定 PD 和 QC 均按能力选择。界面标签不能证明实际电压。

发生瞬时总线故障时，驱动先撤回充电请求。确认回退后，等待 10 秒并取得三次新的稳定读数，才可能以 500 mA 重试一次。严重或重复故障须确认拔线才能解除。首次故障读数见 `FirstBusFault`。

睡眠交接尝试先确认旁路再升 ICL，PD 最高 3 A 或回退 1500 mA，SDP 500 mA，旁路最高 1500 mA。保留 `mcaHandoverUnconfirmed` 记录。HardwareDiag 的 `chargePolicy` 有条件出现，`inhibitedBy` 仅用于具名抑制。空闲 `floorSync` 检查 100 mA 基线，`grouped-list` 仅供诊断。

对于未列入白名单的 ADSP 固件，`PianoChargePolicy` 中的 `ProfileSource` 初始为 `none`，在探测未完成、结果 `ambiguous`、出现错误或判定为 `os3-candidate` 时保持 `State=idle`、`Reason=firmware`、`Supervised=0`（驱动仅实现 OS4 属性表，不启用 `os3-candidate`）。仅当已连接的全新 PD 受电合约在收件箱为空时完成两轮一致且零错误的 `os4-candidate` 探测，才将当前启动会话提升为 `probe-os4` 并刷新 UCSI 以读取源列表（所有硬件故障保护、热上限与 MiPPS 密钥门控保持不变）。已识别的 `probe-os4` 在同一次启动的拔插、非 PD 连接及休眠唤醒间保持；若后续任何无错误的完整两轮探测与 OS4 表布局矛盾，则立即撤回并锁定为 `none`。

## 为什么浏览器测出来只有 60 Hz

启动默认 120 Hz，可选 144/120/90/60 Hz。先看实际面板模式，再区分应用提交与扫描。Safari 节流只是可能原因之一。

## 装完和原生 macOS 有哪些设置不同

下表账户和语言为默认主机配方。平板的六种地区预设分别设置系统语言、区域和时区，与安装界面语言无关。

| 设置 | 这里 | 原因 |
| --- | --- | --- |
| 开机设置向导、键盘设置助理 | 跳过 | 装完开机就能直接用 |
| 界面语言、输入法 | 简体中文，另开简体拼音（默认仍是 ABC） | 跳过了本该选语言的设置助理，所以默认用中文；可在“系统设置 → 通用 → 语言与地区”和“键盘 → 输入法”里改 |
| 自动登录 `admin`，管理员 | 开 | 同上 |
| 账户的 SecureToken | 仅软件支持 | 全新安装时，初始管理员与在“用户与群组”中新建的账户一样，可在身份验证时获得软件 SecureToken。没有硬件 SEP 保护（见 [SECURITY](../SECURITY.md)）。 |
| 锁屏延时 | 多了一项系统配置 | 没有安全芯片时系统会一熄屏就锁屏；有了这一项，锁屏按原生的延时 |
| 后台服务：watchdogd、mobileactivationd、prngseedd、xprotectd、endpointsecurityd，以及下载 Apple 智能模型的 modelcatalogd 和 ModelCatalogAgent | 关闭 | 前五个在这台平板上跑起来有害：反复重启、让调用它们的程序一直等待，或者退出时让内核出错。macOS 把所有不是虚拟机的 Mac 都算作支持 Apple 智能，会给这里没有的神经网络引擎下载几 GB 的模型，所以不下载模型，Apple 智能的功能显示为模型不可用；Spotlight 和 Siri（`com.apple.campo`）以及 SMB、SSO、PerfPowerServices 照常可用。原生触控 ID 关闭，Goodix 使用单独的机主路径。清单和每项的原因见 `image/disabled-jobs`。升级时也会在开机时关闭；新版本不再关闭的服务，升级后开机时重新打开 |
| 屏幕共享 | 关闭高性能连接 | 避免请求不兼容的模式 |
| AirPlay 镜像 | 偏好 H.264（`avc1`）与 4:2:0 | 避开 4:4:4，实际协商仍待复测 |

壁纸、屏幕保护程序、唤醒时要不要密码和 Spotlight 都和原生一样。安全方面的不同见[安全说明](../SECURITY.md)。

## 怎么看版本

- 终端运行 `ioreg -p IODeviceTree -n chosen -r -l`：`system-firmware-version` 是项目版本和 12 位提交号，`firmware-version` 是 DarwinBoot 和 UEFI 的钉住提交。
- `uname -v` 显示内核的构建信息。 `sw_vers -buildVersion` 单独确认 Apple 构建号（26C62）。再核对平板安装器的项目版本。
- `/Library/Application Support/xiaomipad-8pro-macos-linux/` 里的 `VERSION` 记着项目版本、提交号和 UTC 构建日期；同一目录还有项目和各组件的声明与许可（`NOTICE`、`LICENSE`、`LICENSES`、`components`）。这个目录和项目的应用、工具一样在 `BOOT.BIN` 里，随升级一起换；要确认当前载入的内核，看上面两条。

项目版本只有一个来源，是源码根目录的 `VERSION`；提交号是构建时仓库的 Git 提交，不包含本地没提交的改动。构建时可以用 `SOURCE_DATE_EPOCH` 固定构建日期。

## 怎么取日志

报告项目版本、提交、Apple 构建号、安装器版本、操作路径和布局，注明无密钥复现步骤、失败阶段及脱敏错误码。固件只报告这一代是否完整及核验状态。

- 仅在本机使用 `log show --last 10m --style compact`、`sudo dmesg` 或检查 `/Library/Logs/DiagnosticReports`、`~/Library/Logs/DiagnosticReports`。
- 只摘录故障附近必要几行，去掉序列号、SSID、地址、身份、账户、路径和凭据。完整日志、诊断归档、原厂文件、校准、Apple 资产、备份和含密钥产物留在本机。不得接触私有 MiPPS 头。
- 安全问题请走[安全说明](../SECURITY.md)中的私密渠道。

## 原厂固件从哪里来

平板从现有缓存或只读的 `super`、`modem_a`、`bluetooth_a` 取得 17 项，核验后发布到 `EFI/DARWIN/firmware/current/`。主机按[完整清单](HOW-TO-START.md)准备，含 `Bluetooth/gngbtfw20.mbn` 和 `Bluetooth/gngbtnv20.b2e`。`SecParti.cfg` 已移除，`--secpart` 已退役。

`OS3.0.303.0.WPYCNXM` 和 `OS4.0.6.0.XPYCN` 是已知参考。后续 OTA 文件须通过[分区、路径、格式与大小检查](BUILD.md#输入)。`COMPLETE` 记录本代长度和 SHA-256，不能证明来源。无线板文件由硬件地区决定，Global 的 `bd_p81gl.elf` 仅有主机合成测试。

OTA 未完全合并即停。禁止手改 `super`。参见[固件检查](BUILD.md#输入)。

传感器包另用 `persist`、SoC 属性和 ROM。主机优先采集 `rom.tar`，仅在缺失时使用本地配置。OS3 参考清单的 66 条记录只覆盖 ODM 与 vendor。平板可使用绑定的缓存或校验过的实时归档，主机可在 `BOOT.BIN` 未变时[独立修复](INSTALL.md#升级)。OS4 真机从 ESP 加载了 318 项、338,483 字节的完整包，机主确认实时环境光、自动亮度、四向重力旋转和接上键盘盖后暂停旋转均正常。
