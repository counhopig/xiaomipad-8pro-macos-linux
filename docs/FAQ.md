<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 常见问题

[English](FAQ.en.md)

## 支持哪些机型

本仓库只支持已解锁的小米平板 8 Pro（`piano`）。实测机型为 16 GB 内存、512 GB UFS、BOE 面板。其他容量和面板需要独立验证。
别的 SM8750 设备也不能直接装。代码把芯片通用的部分和每块板子的部分分开了，移植到别的设备要写这块板子的参数和驱动，见[架构](ARCHITECTURE.md)和[参与贡献](../CONTRIBUTING.md)。

## 为什么 Piano 的系统设置里没有触控 ID？

在 macOS 26C62 上，原生系统设置的 `device.touchID` 与 AKS、ACM 之间的接口约定尚未验证，也无法验证 Goodix QTEE 匹配结果的真实来源。因此原生触控 ID（Route C）保持停用。Piano 不会伪造系统设置，也不会为此改动 FileVault、查找（Find My）、ADP 或 SecureToken。

这里介绍的实验性 Route B 仅用于所有者在本机图形会话中执行的 `sudo`（例如在终端中），仍可回退到密码。驱动默认关闭（未指定 `piano-fp` 或设为 `piano-fp=0`）。如需试用，请编辑 `EFI/UniXNU/unixnu.toml` 中 `id = "macos"` 的启动项。在原有 `args` 引号内保留其他参数，确保只有一个 `piano-fp=1`。仅当没有该键时才添加 `args = "piano-fp=1"`。修改或移除该参数后需重启。

仅修改启动参数无法启用认证。还需[单独配置所有者环境](../userland/fingerprint/README.md)，包括安装代理服务、准备私有资源、选择 `sudo` 选项安装 PAM、录入指纹并由所有者启用 `sudo-on`。打开 PianoStatus 时会检查驱动 ABI 和代理服务连通性，不会扫描指纹。“代理服务可连接”仅表示这两项检查通过，无法确认录入情况、PAM 策略或指纹匹配结果。

请准备来自同一设备和固件的 16 个私有文件。如果已备好完整 TA（`firmware/gfpia.mdt`）和 `persist/data/fingerprint_version`，还需 14 个文件，包括 4 个 `init/payload-{1000,1001,1005,1014}.bin`、6 个 `init/payload-1113-{asp,palm}-{0,1,2}.bin` 和 4 个 `data/vendor_de/0/fpdata/{gf_calibration,gf_fdt_base,gf_module_info_0,gf_otp_info}.so`。运行 `perl userland/fingerprint/validate-assets.pl --report /path/to/assets` 可离线只读检查全部 16 个路径。

安装器仅接受 `none` 或 `sudo`，无法启用指纹解锁屏幕。每次录入、重命名、删除指纹或更改策略时，代理服务都会通过 OpenDirectory 验证本机所有者的密码。

## 会清空数据吗，能装回 Android 吗

主机 `tools/install install` 新装和重装只在 RAM 里预览，不重分区、不擦除、也不生成完整备份。平板 `installer.img` 在最终确认页长按 2 秒后能写盘，全新安装清空 Android 用户数据，重装清空 macOS 数据。恢复原厂同样擦除数据。先另存个人文件和可独立恢复的原厂 GPT、A 槽启动三件套，再按[准备](INSTALL.md#准备)及[平板安装](INSTALL.md#在平板上安装)核对设备和布局。实测仅在 BOE 样机启动 RAM 安装器、使用 THP 触控、同步 RTC、扫描 Wi-Fi 和采集固件，另更新 ESP 并启动无密钥 macOS。未在真机执行上述擦盘操作或在 FAT 重命名时断电。

恢复原厂布局前核对备份与当前 Android 版本。旧 GPT 与启动镜像无法恢复 OTA 改动的共享系统数据，详见[恢复 Android](INSTALL.md#恢复-android)。

## 需要自己编译吗

有配套正式版时，机主可核验安装器镜像和清单，在平板联网组装。也可在 Linux 主机核验[六文件公开目录](BUILD.md#option-a-公开组件)后私下组装，或从源码构建。公开件不含 Apple 资产、专有固件或私钥。链接后的内核集合、`BOOT.BIN`、系统盘与完整安装包不得分发。

- 仓库不提供 Apple 专有的恢复镜像、SDK、KDK 镜像或系统二进制文件。请按 Apple 许可自行获取。仓库包含开源 XNU 补丁和 12 份 IONetworkingFamily 头文件（APSL-1.1），来源与许可见 [NOTICE](../NOTICE)。
- 私有内核集合将 GPL-2.0-only 的 Linux 驱动与 APSL-2.0 的 XNU、Apple 自有内核扩展链接在一起。该组合不可再分发。具体文件见 [NOTICE](../NOTICE)。
- 安装包不包含单机身份（安装时按机生成），内存表在每次开机时从实时 ABL 设备树动态计算（见[目标平板的内存表](BUILD.md#目标平板的内存表)）。

内存表适配不代表私有安装包可跨磁盘布局复用。按机型和磁盘实况做[准备](INSTALL.md#准备)。[NOTICE](../NOTICE) 列出共享配置和维护模块等来源，发布候选件仍须逐项核查许可与源码义务。

## 能用 App Store 和 iCloud 吗

基础 Apple 账户登录可用（App Store 下载与 iCloud 同步仍待验），但以下依赖 SEP 的功能仍不受支持：**查找我的 Mac 开关**、激活锁（`mobileactivationd` 已停用）、FileVault 和 iCloud 高级数据保护（ADP）。小米平板 8 Pro 上在有效 `EFI/DARWIN/IDENTITY.BIN` 环境下已实测通过基础登录（登录确认本地密码时请勿在系统设置弹窗中途切换窗口，以免嵌套远程视图丢失键盘焦点）。请保留本地备份。本地密码由 `KeyStoreStandIn::fvVerify` 使用真正的 PBKDF2 校验。`piano` 没有 Apple 硬件 SEP，无法提供由 SEP 支持的 `LocalPolicy`、`UIK`/`UCRT` 或设备所有者凭据。macOS 原生 ACM 内核扩展在 `acm_fastsim` 软件模式下仅通过内核私有接口 `performCommandV3` 接受凭据上下文注入。项目明确不逆向 ACM 的私有内核凭据接口，也不注入凭据上下文。没有持久硬件 NVRAM 控制器，预留的 `macos_nvram` 也不提供此能力。`piano-persist.sh` 仅从 Data 回放部分变量。

应用可以从开发者的网站下载 arm64 版本安装，包括只有 ad-hoc 签名的应用。x86 应用不能运行。

## 可以直接连到自己的 Mac，用 Mac 的键盘和触控板控制平板吗？

可以。两端安装同一款开源工具 **Deskflow** 或 **Input Leap**（平板选 arm64 版），按提示授予辅助功能和输入监控权限。将 Mac 设为服务端，在屏幕布局中按平板的客户端名称添加屏幕，放在对应的一侧。平板设为客户端，连接 Mac 的 IP 地址。把指针移过这一侧的屏幕边缘，键盘和指针就会切换到平板。

- **局域网**：两端接入同一个可互访的 Wi-Fi 或有线网络，填写 Mac 的局域网地址。
- **USB-C 直连**：用支持数据传输的线连接两端。桌面版已通过 `sm8750-usb-net=1` 启用 USB 以太网（NCM），可绕开 Wi-Fi 干扰，降低延迟。可在两端的 USB 网络接口上手动设置同一空闲子网的 IPv4 地址，例如 Mac 用 `192.168.77.1`、平板用 `192.168.77.2`，子网掩码均为 `255.255.255.0`。此时客户端填写 `192.168.77.1`。

苹果的「通用控制」目前无法在 `piano` 上直接使用。根据 [Apple 的要求](https://support.apple.com/en-us/102459)，两台设备都必须是受支持的机型，使用同一个已启用双重认证的 Apple 账户登录，并开启蓝牙、Wi-Fi 和连续互通功能中的「接力」。

## 怎么检查和安装更新

Apple 系统更新不受支持。打开 PianoStatus 面板时通常每 86400 秒最多自动检查一次。若上次检查的时间戳晚于当前时间，可提前自动重试。也可手动检查。无论界面语言，均依次直接读取 main 的 `CHANGELOG.md` 和 `CHANGELOG.en.md`，拒绝重定向。先选最新合格版本更高的日志，再按是否覆盖已装版、条目数和语言偏好选择。单份可用时说明可能不完整。构建时从根目录 `VERSION` 读取 `2.2.0`，写入 `PianoStatus.app` 的 `CFBundleShortVersionString`。“关于”显示此版本，更新检查也用它与最新版本比较。有可用的更新启动项时，PianoStatus 可提示重启更新。发布页按钮只打开网页。双语日志最高合格版本为 `2.2.0` 时，`2.1.0`、`2.1.1` 和 `2.2.0-rc1` 均提示更新，`2.2.0` 显示已是最新版。

平板安装器另查 GitHub 发布资产。更新安装环境后重启，再进「安装与更新」。同一 macOS 构建且扫描、APFS 检查点、机主数据与引导兼容时可本机更新。缺扫描、需试启或跨构建时用[主机升级](INSTALL.md#升级)。跨构建由主机校验独立空间后用 `blkstream` 在原卷旁写入 System/Preboot，保留 Data。不得降级。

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
- **能扫描 Wi-Fi 却无法下载**　确认 DHCP、DNS 正常且 GitHub 无需门户跳转。原厂 RTC 可能停在 1970 年。安装器会[分两次校验 HTTPS 时间](ARCHITECTURE.md#ram-安装器)，第二次必须通过完整 TLS 检查。保留未确认标记并重试连接。实测样机已由 RTC 同步，未实测从 1970 年开始的 Wi-Fi 发布下载。
- **不知道停在哪**：在 fastboot 下运行只读的 `python3 tools/install inspect --serial "$SERIAL" --bundle "$OUT/bundle-android-macos" --work "$WORK"`，它打印当前分区表，不写盘，见[平板开不了机](INSTALL.md#平板开不了机)。可用独立核验的 `--installer-image` 替代 `--bundle`。
- **安装中断**：保存工作目录和日志，先看[恢复步骤](INSTALL.md#安装中途停下)。
- `/init` 保留 `umask 077` 保护私有的 `/run` 和 `/lib/firmware`。每个 APFS `volume_job` 使用 `umask 022`，覆盖包显式写入 `root:root 0755` 父目录。Data 用 `tar --no-overwrite-dir` 解包，保留模板已有目录的权限和属主。失败时保留日志和进度，勿递归执行 `chmod`。
- **进不了桌面或意外进入 Android**。先从 Fastboot 读取活动槽、启动成功位和剩余重试次数。UniXNU 的[启动守卫](ARCHITECTURE.md#启动守卫与回退)与 Android 槽位状态相互独立。先核对系统版本和备份，再判断如何恢复，切勿直接刷入旧版启动分区。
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

设备限制见[硬件状态](../README.md#硬件支持状态)。HardwareDiag 未找到外设时，先确认连接和驱动。默认启用内置摄像头与闪光灯（`sm8750-camera=5`、`sm8750-torch=2`）。此前已实测闪光灯，本版未实测内置摄像头采集。蓝牙 H4 注册已确认，配对和音频串流未验证。暂不支持红外发射和 Hexagon NPU。手写笔遥测不会创建设备。Metal 4 与 ICB 的实机验证仍在进行。

**实验性 USB-C DisplayPort** `sm8750-dp` 默认开启，供社区试用。未接显示器时已连续启动 3 次并验证 `pmset displaysleepnow` 后唤醒。外接显示器和整机睡眠唤醒（`pmset sleepnow`）仍待实测。若 USB-C 转接器或扩展坞影响启动，**先拔掉转接器或扩展坞**，恢复正常启动。随后从双启动 Ubuntu 或 RAM 安装器编辑 `macos_esp` 上的 `EFI/UniXNU/unixnu.toml`，或回退到 `v2.1.1`。在 `id = "macos"` 的 `[[entry]]` 中，若已有 `args`，**在原值的结束引号前追加 ` sm8750-dp=0`**。重复的 `args` 键可能导致加载器无法解析 TOML。仅在该键不存在时添加 `args = "sm8750-dp=0"`。无需重建 `BOOT.BIN` 即可停用 DP 的路径仅在加载器和驱动代码中核对过，尚未在实机上复测。

`PianoBacklight` 将零亮度请求限制在 `piano` 最低可见亮度。TurnipMetal 已同步至 360 项一致性测试套件，memoryless 缓冲池保留空闲缓冲区 15 秒，内存紧张时清空。显示唤醒后重新学习失效的矩阵基线，避免残留按压帧造成误触（#34）。手写笔 PR1 仅提供笔报告和解算基础，默认 `piano-touch-stylus=0`。BOE 实机平面转置和 HID Pen 接入仍待 PR2a/PR2b。

0.11.0 的 AirDrop 收发记录来自上游。已为 AirDrop 校验 `en0` 父节点、准备 AirLink TX 池，并默认设置 `PINPairingAirDrop = 0`。`piano` 端到端传输仍待实测。CSOT 和 Global 硬件需分别验证。

TurnipMetal 1.0.0 使用 GPU ABI 2，7 是提交方法编号。[独立测试](../userland/bench/README.md)须另行构建。

VideoToolbox 有 8K HEVC 实测和客户端低延迟码率控制路径，8 位编码每边至多 8192 像素，总块预算相当于 8192×4352，P010 测试上限 4096×2176。最多 16 路共享预算，不能推断 16 路全速或 8K60。支持 HEIC 瓦片解码，不支持瓦片编码。

## 能在平板上用 Docker 吗

当前移植不支持 Docker Desktop。[Row-hj 在 #44 中报告](https://github.com/counhopig/xiaomipad-8pro-macos-linux/issues/44)，在 2.0.0（`7dcc47c9e391`）和 macOS 27.3 上，Docker Desktop 4.103.0 查询 `kern.hv_support` 时遇到 `unknown oid`，后端在兼容性检查阶段退出。[原厂 Gunyah 运行在 EL2，XNU 运行在 EL1](ARCHITECTURE.md)。即使让查询返回 0，也无法提供硬件虚拟化加速。

也可以在 [Gunyah Alpine 虚拟机](GUNYAH.md)内运行 Docker。构建镜像时加 `--docker`，由客体管理员操作。此路径尚未在平板上验证。

如果只需运行轻量容器，报告者用 Colima 0.10.3 和 QEMU 11.2.0 的 TCG 软件模拟跑通了 `hello-world`。启动可能需要几分钟，运行也很慢。已安装 Docker CLI 的用户可用以下配置新建虚拟机。

```sh
brew install colima qemu
colima start --vm-type=qemu --cpu 2 --memory 4 --disk 20
docker --context colima run --rm hello-world
```

## 智能旁路供电与充电上限怎么工作

PianoStatus 登录时只读驱动状态，不自动写回。上限为 0（未设）或 55–100%，0 与 100 的显示等价。自定义值可能不选中任何预设。上限和手动旁路互相清除。只有驱动接受并回读确认后才保存。若有效的已存值不同、控件可写且无待处理请求，点「恢复已保存的设置 · 80%」（值随设置变化）再次请求。v2.1.0 已在 macOS 27.3 通过 5 组签名测试。机主在桌面确认菜单栏图标与数值紧邻，双语更新日志均返回 HTTP 200。取消或重启失败后重开面板，若「下次启动」仍有目标，点「取消」并确认已清除。

概览和供电同步显示 80%、85%、100% 和旁路。驱动确认标准预设后隐藏重复说明。不可用、自定义未选中、等待、错误或超时时保留左对齐详情。

菜单栏读数采用紧凑对称留白。「未限频 · 最高 1100 MHz」中的频率是 GPU 上限。面板隐藏仅有 `--` 的详情行和缺少接口的网络行，已有名称的接口即使流量为零也可显示。未知功率不等于零。

公开无密钥版保留 5 V、符合条件的 9/12 V PD、QC、9 V PPS、上限与旁路。桌面默认 `piano-power-policy=1`，泵默认关闭。显式启用 `piano-power-cp=1` 且通过检查时，标准 PPS 2:1 电源预算最高 5000 mA。仅小米 MiPPS 5 A → 6 A 扩展需本地 `mipps_keys_local.h`、兼容电源及成功认证，上限 6000 mA。 OS4 无密钥实测中 `PianoChargePolicy` 正常监管，`PianoChargePump` 显示 `Present=1`、`Enabled=1`、`Faults=0`、`HwFaultLatched=0`，无 `MiPpsKeys` 属性。这些状态不能证明已获得 6 A 合约。

仅在状态一致时显示 `9V PD` 或 `12V PD` 等徽章。区分泵启动、CC/CV 切换运行、停止、失联与故障，以及认证 MiPPS、标准 PPS 与 SC8541 回退。请求、上限保持、抑制、失败或未知均不能证明旁路生效。手动、上限、温控及满电须按已确认原因判断。优先看实测输入，泵 ADC 勿重复相加，协商功率与带符号的电池净功率另计。

`Sm8750ThermalHidService` 发布两个 CPU 簇与 GPU 温度（°C），缺样撤下。`PowerHidService` 发布电池温度（°C）、净电流（A，充入为正）和电压（V），不代表 USB 输入。采样失败或充电服务复位时撤下三项，直到恢复有效读数。

≤0 °C 或 ≥52 °C 时紧急撤回。0–15 °C（不含端点）或 45 至低于 52 °C 时可恢复热旁路。42–44.9 °C 将 FCC 限到 1500 mA 以内。恢复要求 17–43 °C 且降浮充条件解除。手动、CHLS 与满电保持另计。

单包 FV = (0x2007 原始值 + 3600)/2 mV。超过 FV +20 mV 或达到 4520 mV 拒绝。原始值 ≤4520 时，超过 FV −30 mV 可触发热旁路。9 V PPS、最高 1.5 A 的 12 V 固定 PD（泵不争用时）、9 V 固定 PD 和 QC 均按能力选择。界面标签不能证明实际电压。

睡眠交接尝试先确认旁路再升 ICL，PD 最高 3 A 或回退 1500 mA，SDP 500 mA，旁路最高 1500 mA。保留 `mcaHandoverUnconfirmed` 记录。HardwareDiag 的 `chargePolicy` 有条件出现，`inhibitedBy` 仅用于具名抑制。空闲 `floorSync` 检查 100 mA 基线，`grouped-list` 仅供诊断。

## 为什么浏览器测出来只有 60 Hz

启动默认 120 Hz，可选 144/120/90/60 Hz。先看实际面板模式，再区分应用提交与扫描。Safari 节流只是可能原因之一。

五档 HiDPI 的 2× 画布依次为 150% `4266x2848` · 175% `3658x2442` · 200% `3200x2136` · 225% `2844x1898` · 250% `2560x1708`。200% 从原点覆盖全屏时无需重采样。切换到 250% 用 `piano-bench modes 1280x854`，参数是逻辑尺寸。BOE `35-02-0b` 五档实测欠载、解码错误、SMMU 故障和锁存超时均为零。分别核对缩放就绪 `sm8750-dpu-scale-ready=Yes`、显示结果 `result=shown` 和复制计数 `frames-copied=0`。公开线性滤波与常规 LUT 构建应在相同模式和刷新率下比较。

## 装完和原生 macOS 有哪些设置不同

下表账户和语言为默认主机配方。平板的六种地区预设分别设置系统语言、区域和时区，与安装界面语言无关。

| 设置 | 这里 | 原因 |
| --- | --- | --- |
| 开机设置向导、键盘设置助理 | 跳过 | 装完开机就能直接用 |
| 界面语言、输入法 | 简体中文，另开简体拼音（默认仍是 ABC） | 跳过了本该选语言的设置助理，所以默认用中文；可在“系统设置 → 通用 → 语言与地区”和“键盘 → 输入法”里改 |
| 自动登录 `admin`，管理员 | 开 | 同上 |
| 账户的 SecureToken | 不启用 | 默认账户只用密码校验登录；在“用户与群组”里新建的账户使用纯软件的 SecureToken（没有安全芯片保护，见 [SECURITY](../SECURITY.md)） |
| 锁屏延时 | 多了一项系统配置 | 没有安全芯片时系统会一熄屏就锁屏；有了这一项，锁屏按原生的延时 |
| 后台服务：watchdogd、mobileactivationd、prngseedd、xprotectd、endpointsecurityd，以及下载 Apple 智能模型的 modelcatalogd 和 ModelCatalogAgent | 关闭 | 前五个在这台平板上跑起来有害：反复重启、让调用它们的程序一直等待，或者退出时让内核出错。macOS 把所有不是虚拟机的 Mac 都算作支持 Apple 智能，会给这里没有的神经网络引擎下载几 GB 的模型，所以不下载模型，Apple 智能的功能显示为模型不可用；Spotlight 和 Siri（`com.apple.campo`）以及 SMB、SSO、PerfPowerServices 照常可用。触控 ID、NFC、蜂窝等服务照常运行，自己发现没有硬件，和没有这些硬件的 Mac 一样。清单和每项的原因见 `image/disabled-jobs`。升级时也会在开机时关闭；新版本不再关闭的服务，升级后开机时重新打开 |
| 屏幕共享 | 关闭高性能连接 | 避免请求不兼容的模式 |
| AirPlay 镜像 | 偏好 H.264（`avc1`）与 4:2:0 | 避开 4:4:4，实际协商仍待复测 |

壁纸、屏幕保护程序、唤醒时要不要密码和 Spotlight 都和原生一样。安全方面的不同见[安全说明](../SECURITY.md)。

## 怎么看版本

- 终端运行 `ioreg -p IODeviceTree -n chosen -r -l`：`system-firmware-version` 是项目版本和 12 位提交号，`firmware-version` 是 DarwinBoot 和 UEFI 的钉住提交。
- `uname -v` 显示内核的构建信息。 `sw_vers -buildVersion` 单独确认 Apple 构建号（26C62）。再核对平板安装器的项目版本。
- `/Library/Application Support/xiaomipad-8pro-macos-linux/` 里的 `VERSION` 记着项目版本、提交号和 UTC 构建日期；同一目录还有项目和各组件的声明与许可（`NOTICE`、`LICENSE`、`LICENSES`、`components`）。这个目录和项目的应用、工具一样在 `BOOT.BIN` 里，随升级一起换；要确认当前载入的内核，看上面两条。

项目版本只有一个来源，是源码根目录的 `VERSION`；提交号是构建时仓库的 Git 提交，不包含本地没提交的改动。构建时可以用 `SOURCE_DATE_EPOCH` 固定构建日期。

`tools/installer-build` 将完整提交号的前 12 位十六进制写入 `/etc/installer-board`，`/init` 导出 `PROJECT_REVISION`。运行时先用非空环境值，再取 `ROOT.parent` 下 `release-identity.json` 的 `commit`（12–40 位十六进制，取前 12 位转小写），最后才调用 `git`。正确打包后平板无需 Git 仓库即可离线解析短提交号。项目 `VERSION`、短提交号、完整提交号和 Apple 构建号 `26C62` 分别核对。在线安装仍需下载发布资产和 Apple 文件。

## 怎么取日志

报告项目版本、提交、Apple 构建号、安装器版本、操作路径和布局，注明无密钥复现步骤、失败阶段及脱敏错误码。固件只报告这一代是否完整及核验状态。

- 仅在本机使用 `log show --last 10m --style compact`、`sudo dmesg` 或检查 `/Library/Logs/DiagnosticReports`、`~/Library/Logs/DiagnosticReports`。
- 只摘录故障附近必要几行，去掉序列号、SSID、地址、身份、账户、路径和凭据。完整日志、诊断归档、原厂文件、校准、Apple 资产、备份和含密钥产物留在本机。不得接触私有 MiPPS 头。
- 安全问题请走[安全说明](../SECURITY.md)中的私密渠道。

## 原厂固件从哪里来

平板从现有缓存或只读的 `super`、`modem_a`、`bluetooth_a` 取得 17 项，核验后发布到 `EFI/DARWIN/firmware/current/`。主机按[完整清单](HOW-TO-START.md)准备，含 `Bluetooth/gngbtfw20.mbn` 和 `Bluetooth/gngbtnv20.b2e`。`SecParti.cfg` 已移除，`--secpart` 已退役。

`OS3.0.303.0.WPYCNXM` 和 `OS4.0.6.0.XPYCN` 是已知参考。后续 OTA 文件须通过[分区、路径、格式与大小检查](BUILD.md#输入)。`COMPLETE` 记录本代长度和 SHA-256，不能证明来源。无线板文件由硬件地区决定，Global 的 `bd_p81gl.elf` 仅有主机合成测试。

已知 HyperOS 4.0.6.0 固件配置不能保证旧安装器能解析 `super` 的 LP 元数据。Virtual A/B 合并未确认完成时停止。合并后允许空 `cow` 组、零 extent 的 `*-cow` 占位，分区属性仅允许 `0x0`、`READONLY`（`0x1`）、`UPDATED`（`0x4`）或两者组合（`0x5`）。仍拒绝分配了 extent 的 COW 或快照成员（包括快照组内的普通名称）、槽位不符及非法标志（含禁用和槽位后缀标志）。切勿手改 `super`。

传感器包另用 `persist`、SoC 属性和 ROM。主机优先采集 `rom.tar`，仅在缺失时使用本地配置。OS3 参考清单的 66 条记录只覆盖 ODM 与 vendor。平板可使用绑定的缓存或校验过的实时归档，主机可在 `BOOT.BIN` 未变时[独立修复](INSTALL.md#升级)。OS4 真机从 ESP 加载了 318 项、338,483 字节的完整包，机主确认实时环境光、自动亮度、四向重力旋转和接上键盘盖后暂停旋转均正常。
