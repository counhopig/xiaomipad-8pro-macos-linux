<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 架构

[English](ARCHITECTURE.en.md)

```text
Linux 主机
│  输入：从 Apple 官方获取的 macOS 系统、SDK、KDK，以及本仓源码
│
├─▶ tools/build    构建安装包（仅供自用，不可分发）
└─▶ tools/install  通过 USB 预览布局、更新已有系统的引导组件或恢复原厂布局
                       │
                       ▼
小米平板 8 Pro 启动
│  原厂引导程序（XBL → ABL，已解锁，不作修改）；原厂 Gunyah 虚拟化层保留在 EL2
│
└─▶ boot_a 第 0 段（Stage 0）
     ├─▶ 原厂 Android 内核（仅含 Android 布局，按请求或充电/recovery 模式进入）
     └─▶ 板级 UEFI → macos_esp 上的 UniXNU 启动菜单（UniXNU.efi）
          ├─▶ Ubuntu：经 Ext4Dxe 从 linux_rootfs 读取内核并移植设备树
          └─▶ macOS：DarwinBoot 从 ESP 分区读取 BOOT.BIN
               └─▶ XNU 内核：Apple 开源内核与本项目补丁，运行于 EL1
                    └─▶ 原生驱动：显示、GPU、存储、触控、键盘、Wi-Fi、音频、传感器与电源
                         └─▶ macOS 桌面

存储分区：Android（16 GiB）│ Linux（可选）│ macOS：ESP · NVRAM · 系统盘
```

## 仓库布局与改动位置

原厂引导链（XBL / TZ / Gunyah → 已解锁的 ABL）保持不变；Gunyah 留在 EL2，因此本系统在 EL1 运行从公开源码构建的 4 KiB 页 XNU 内核。各层代码与改动的归属如下：

| 层 / 改动类型 | 位置 | 边界与说明 |
| --- | --- | --- |
| 板级 UEFI 与启动菜单 | `firmware/` | 板级 UEFI 补丁与 `UniXNU.efi` 启动管理器；原厂 XBL/TZ/Gunyah/ABL 不改动 |
| 引导与设备树 | `boot/` | Stage 0、DarwinBoot 与由板级参数生成 Apple 设备树的代码 |
| 板级参数 | `boards/<板>/board.toml` | 固定地址、GPIO、总线、电压、时序等板级事实的唯一出处，不写成共用代码里的常量 |
| XNU 内核（EL1，4 KiB 页） | `kernel/patches/<xnu 版本>/` | 每个改动放一个按主题命名的补丁，顺序只看 `series` |
| 芯片通用驱动与共用设施 | `drivers/soc/`、`drivers/common/` | `drivers/soc/` 只依赖 SM8750 芯片；跨驱动共用基础设施在 `drivers/common/` |
| 板级器件驱动 | `drivers/board/<板>/` | 只在单块板子上出现的器件驱动 |
| macOS 用户态与项目映像 | `userland/`、`image/` | 用户态工具、图形栈补丁与启动时只读叠加的项目映像 |
| 外部输入与主机工具 | `pins/`、`tools/` | 新增外部输入在 `pins/` 写明 URL、版本与 SHA-256；构建、安装与检查工具在 `tools/` |

硬件地址、时序与上电顺序以本机型的主线 Linux 驱动和设备树为可读说明，不继承厂商或 Android 的人为限制。

## 五平面模块化架构

整机内核、驱动与用户态集成划分为五个单向依赖、边界清晰的模块化架构平面：

| 平面 | 职责边界 | 核心契约与不变量 |
| --- | --- | --- |
| 平面 1：板级契约与引导交接（Board Contract & Boot Handoff） | `boards/<板>/board.toml`、`boot/`、`firmware/` | `board.toml` 是物理地址、GPIO、总线、电压与时序的唯一真源；Stage 0、PMIC SDAM2 跨复位信箱、板级 UEFI / `UniXNU.efi` 与 `DarwinBoot` 生成 Apple 设备树并完成 EL1 交接，不修改原厂 XBL/TZ/Gunyah/ABL |
| 平面 2：内核核心与 Darwin 26 ABI 边界（Kernel Core & Darwin 26 ABI Boundary） | `kernel/patches/<xnu 版本>/` | EL1 4 KiB 页 XNU 内核补丁序列（严格与 `series` 一一对应）；对齐 Darwin 26 / macOS 27.3 系统调用、描述符语义与 IOKit KPI/vtable 边界；调用者鉴权只走 UID 或 entitlement，绝不按进程名或全局沙盒豁免放行 |
| 平面 3：SoC 互连、电源、温控与调度闭环平面（SoC Interconnect, Power, Thermal & Scheduler Closed-Loop Plane） | `drivers/common/`、`drivers/soc/{thermal,power,adsp}/`、`kernel/` | 统一 RPMh 活跃/睡眠 TCS 缓存、PDC 唤醒路由、LLCC 与 Stage-1 SMMU 隔离；基于就绪队列与 QoS 的 CPU/GMU 协同调频、结温/壳温闭环温控与系统热通知桥接、双电池电量计和 USB 输入功率采样及 `s2idle` 电源轨塌缩 |
| 平面 4：统一图形、显示与多媒体管线（Unified Graphics, Display & Media Pipeline） | `drivers/soc/{gpu,display,dp,video,camera}/`、`userland/{metal-v2,turnip,metal}/` | 围绕四项显式原语协同工作：`FenceTimeline`（单调 64 位栅栏序列、只读共享 memstore 与硬件中断唤醒，禁止驱动无超时 `assert_wait`）、`SwapChain`（硬件 VSync、多管线 DPU 扫描与 HiDPI 缩放）、`GpuVm`（一致性 Stage-1 SMMU 虚拟地址空间与确定性容量回收）、`ZeroCopySurface`（跨 Adreno 830 / 原生 Metal V2 & Turnip V1、DPU 与 Iris VPU 3.5 VideoToolbox 的零拷贝 `IOSurface` 共享） |
| 平面 5：原版用户态集成与零修改策略（Stock Userland Integration & Zero-Modification Policy） | `image/`、`userland/` | `macos` 分区上系统盘里的 Apple 系统卷保持原样只读（只写入卷组字段）；本项目所有框架、守护进程、固件与签名工具统一装入 `BOOT.BIN` 的只读项目映像与信任缓存叠加挂载，通过标准 macOS 服务与属性契约接入原版桌面栈 |

### 去补丁栈化规则

`drivers/` 下全部驱动均为仓内直管 C/C++ 源码，不再以 `.patch` 补丁栈挂载外部驱动仓库；内核集合链接器脚本也已内置于 `tools/build-support/kc/`。保留的少量上游整树导入目录（共 9 处：`drivers/board/piano/ir/upstream/`、`drivers/common/crypto/`、`drivers/soc/camera/piano/`、`drivers/soc/dp/piano/`、`drivers/soc/power/PianoCharging/`、`image/apfs-tools/`、`userland/metal-v2/`、`userland/metal/NativeMetal/` 与 `userland/metal/macOS-DroidVM/`）在树根通过 `ORIGIN.toml` 写明来源提交，后续直接在源码树内迭代并用 `tools/upstream-diff` 核对上游变动。大型第三方项目 `metal2vulkan` 与 `Mesa` 不收进仓内，本项目对它们的改动分别以 `userland/metal/patches/`（按 `series` 顺序）与 `userland/turnip/patches/`（按文件名序）下的补丁序列维护。所有新增状态机、协议解析、硬件控制与策略逻辑，必须写成 `drivers/` 下独立的 C/C++ 头文件或编译单元，并配备 `tests/host-tests.toml` 中开启 `-Wall -Wextra -Werror` 与 `ASan+UBSan` 的宿主机单元测试。

## 启动方式

| 方式 | 入口 | 用途 |
| --- | --- | --- |
| 临时启动 | 电脑执行 `fastboot boot` | 开发和测试，不写启动分区 |
| 单系统（`macos`） | `boot_a` 写入 `tools/boot-hook.py --no-android` 生成的 Stage 0 + UEFI 入口 | 默认启动 macOS，开机按住音量键打开 UniXNU 菜单 |
| 多系统（`android-macos`、`linux-macos`、`android-linux-macos`） | `boot_a` 写入 `tools/boot-hook.py` 合成的 Stage 0 入口，ESP 运行 `UniXNU.efi` | 统一菜单按默认项、`boot-switch next` 或按键在已装系统间切换 |

需要已解锁 Bootloader、专用 macOS 分区及本地构建的载荷。[构建说明](BUILD.md)包含完整依赖和系统卷入口。[安装与恢复](INSTALL.md)列出全新安装只能预览的原因及已有系统的更新条件。

### 临时启动

平板进入 fastboot 后，在电脑执行：

```sh
fastboot -s DEVICE_SERIAL boot /path/to/macos-boot.img
```

默认开发配置五分钟后自动复位，回到已装的系统。`--persistent-data` 从 `macos` 分区上的存储读写整块系统盘。`--esp` 配置从 `macos_esp` 的 `EFI/DARWIN/BOOT.BIN` 读取载荷。

### Stage 0 与统一启动菜单

含 Android 的布局通过 `tools/boot-hook.py` 保留原厂 v4 内核与回滚索引。更新必须重写 `boot_a` 时，安装器先从 RAM 试启动 `uefi-esp.img`，检查 SDAM2 健康记录，再写入 v4 镜像并校验完整回读。新镜像的冷启动和 Android 入口需另行验证。日常切换使用一次性请求。

开机时 ABL 进入 Stage 0（`boot/stage0/`）：充电和 recovery 模式在含 Android 时直接跳回原厂内核，其余情况检查 PMIC SDAM2 里跨复位保留的一次性请求（`0x50..0x57`）与 SPMI 音量键，默认进入内置 UEFI 和 `macos_esp` 上的 `EFI/UniXNU/UniXNU.efi`。`UniXNU.efi` 读取 `EFI/UniXNU/unixnu.toml`：macOS 由 `EFI/DARWIN/BOOT.BIN` 启动，Linux 由 `Ext4Dxe.efi` 读取 `linux_rootfs` 的 `/boot/piano/` 并从 ABL 实时设备树移植校准与授权内存，Android 由 Stage 0 在下次复位时直进原厂内核。在系统内通过 `boot-switch next` 设置一次性启动目标，在 Ubuntu 内还可用 `boot-switch list` 与 `boot-switch default` 查看和修改默认项（macOS 内 `macos_esp` 只读，只提供 `next` 与 `clear-attempts`）。

### 启动守卫与回退

常驻系统用 `--reset-after 0` 构建，由内核启动守卫与 Stage 0 计数共同看护：开机 180 秒内 WindowServer 未执行则复位；桌面就绪后 `org.piano.boot-healthy` 调用 `boot-switch clear-attempts` 清零尝试计数。`stage0_sdam_guard_read()` 采用三态返回（非法参数/偏移或 I/O 读取失败返回 `-1` 且不改动输出值，避免误覆盖持久化 SDAM2 计数）。连续失败时 `UniXNU.efi` 经共享的 `boot/darwin/DarwinPrevCompat.h` 校验 `BOOT.PREV.BIN` 与当前系统的兼容性后自动优先尝试 `BOOT.PREV.BIN` 与 `UniXNU.prev.efi`，并在菜单停住等待选择。不带 `--reset-after 0` 的构建默认 300 秒后复位。

## 存储

内部存储使用专门建立的三个分区：

| 分区 | 类型 | 内容 |
| --- | --- | --- |
| `macos_esp` | EFI System，FAT32，1 GiB | `EFI/DARWIN/BOOT.BIN`、`VERSION`，以及其他固件和本机校准文件 |
| `macos_nvram` | 项目自定固定 GUID，8 MiB | 预留 NVRAM 分区；安装时清零，当前运行时尚无读写方 |
| `macos` | Apple APFS 类型 | 系统盘的存储，至少 64 GiB（`boards/piano/board.toml` 的 `macos_gib`）。系统盘按 Apple 的布局：GPT 里一个 ISC 容器（xART、Hardware），一个主容器（System、Data、Preboot、VM，System 和 Data 同在一个卷组）。安装器分两次写入：先写头块清零后的存储（位图和有数据的页），最后单独写头块，中途停下的安装不留下有效的存储；`BOOT.BIN` 只带同样大小的空种子 |

`BOOT.BIN` 包含内核集合、Apple 设备树、系统盘的空种子、项目映像和信任缓存。项目映像装着项目自己的组件，启动时只读叠在项目专属的目录上，所以升级换 `BOOT.BIN` 时它们一起更换，见[构建](BUILD.md#完整桌面构建)。UEFI 按 GPT 类型和 `macos_esp` 名称识别只读窗口，从中读取 `BOOT.BIN`。

写盘安全边界见[参与贡献：来源、数据与存储](../CONTRIBUTING.md#来源数据与存储)，四布局分区分配与不动分区的完整清单见[安装说明](INSTALL.md#准备)。构建产物包含本地取得的 Apple 和原厂组件，不随源码分发。

## 各子系统的实现

| 子系统 | 参照 | 实现 | 代码所在 |
| --- | --- | --- | --- |
| CPU、内存与温度 | macOS: XNU、`IOPlatformExpert`；Linux: `scmi-cpufreq`、`tsens-v2`、`qcom-spmi-adc5-gen3` | 八个 CPU 核心启用；开机时由 UEFI/DarwinLoader 从 ABL 实时设备树动态计算内存表，16 GB 机型约 14.8 GiB 可用；Sm8750Thermal 采用对称 cpufreq 限速并在抢占间保留 `UTIL_EST`，按负载经 `Sm8750BandwidthVotes` 汇总 split-BCM DDR 投票（8 ms 升频防抖、64 ms 降频回滞，支持 `WAKE_UNSAFE` 延迟执行），保留温度保护 | `kernel/`、`boot/darwin/`、`drivers/soc/thermal/` |
| 系统根卷 | macOS: `IOBlockStorageDevice`；Linux: `ufs-qcom` | 从内部 UFS 读取 macOS 系统；`HostLifecycle.h` 状态机安全回滚部分 `hostBringUp()` 失败状态，并校验 GPT 条目几何与隔离存活 DMA 阶段 | `drivers/soc/ufs/`、`drivers/common/ramblock/` |
| 显示与图形 | 原生 Metal V2、Turnip V1 | Adreno 830 原生零转译渲染（保留 Turnip V1 回退；默认启用 `sm8750-gpu-boost=1` 输入提频与 slumber 预唤醒、`sm8750-gpu-boost=0` 可关闭；Wave-3/4 支持 PSO/AIR 内存 LRU 缓存、`/tmp/nm_prof_trigger_<pid>` 按 pass GPU 时间戳剖析，以及 `NMV2_A830_LEGACY_GMEM_SYNC`、`NMV2_A830_DISABLE_SCISSOR_CROP` 回滚开关；经 `gpu-abi-contract` 91 项跨翻译单元校验 ABI v2 与 `nmv2_transport.h`），DPU 输出 3200×2136 画面，见 [HiDPI](hidpi.md) | `drivers/soc/gpu/`、`drivers/soc/display/`、`userland/metal-v2/` |
| 应用 | macOS: XNU、AppKit | arm64 命令行程序与 AppKit 图形应用，包括 ad-hoc 签名应用；`KeyStoreStandIn` 支持 26C62 selector 142/150/`device.uuid` 查询及 selector 43 软件 NIST P-256/P-384 与 Kyber/ML-KEM 引用密钥 | `kernel/`、`image/`、`drivers/common/platform/` |
| 触屏 | macOS: `IOHIDDevice`；Linux: `nt36532` | 控制器初始化、固件通信、默认纯原生多点直触（`piano-touch-mt=0`，1–10 指直通 `PianoTouchScreen`、`piano-touch-mt=1` 显式开启）、默认 `19.2 MHz` GENI SPI（`piano-touch-khz=19200`、`9600` 回退）、预分配 HID 缓冲复用（`fScreenReportBuf`）、`handleReport()` 前 GPU 预唤醒及 `piano-osk` 自动屏幕键盘。单个电极的信号低于连通区域阈值的四倍时，不能开始或确认新触点。触点结束且丢帧后确认触屏已松开，基线才可继续更新。弱单点轻触可能漏报，电极持续偏高可能让丢帧后的输入一直无法恢复。 | `drivers/board/piano/touch/`、`userland/osk/` |
| 主动笔 | NT36532 | 默认关闭笔扫描，调试模式仅记录笔数据。尚未向 macOS 发布独立的 HID 笔设备。 | `drivers/board/piano/touch/` |
| 键盘盖 | Nanosic WN8030 | I2C6 连接实体键盘盖。单指移动和点按使用指针设备。虚拟多点设备 `PianoKeyboardMT` 使用系统的 USB TopCase 613 配置，通过 `AppleMultitouchTrackpadHIDEventDriver` 提交多指输入。键盘盖保持 GPIO97 高电平时，可单独试用 `piano-keyboard-irq-quiet=2000`。同一次正常连接收到边沿后，若两秒未再收到边沿，会缩短读取间隔。额外轮询可能增加功耗，默认关闭。 | `drivers/board/piano/keyboard/`、`tools/build-support/collection.py` |
| Wi‑Fi | macOS: CoreWLAN；Linux: `ath12k` | Sm8750Wifi、WCN7860 固件、supplicant、桌面开关和 CoreWLAN 入网程序；收发环由根端口 iMSI-RX（GIC SPI 141）中断驱动，仅在收到对端帧后开启 AWDL RX 选择（`reo_rx`）；5 GHz WPA2/WPA3、系统接口关联、DHCP、DNS 与 HTTPS 访问 | `drivers/soc/wifi/`、`userland/wifi-services/` |
| 蓝牙 | macOS: `IOBluetooth`；Linux: `hci_qca` | WCN7860 固件从原厂 `bluetooth_a` 分区加载，经内核 POSIX H4 串口兼容垫片接入原版 `BlueTool` 与 `bluetoothd`（经典蓝牙与 BLE 发现、配对及 A2DP 音频传输） | `drivers/soc/bluetooth/`、`userland/bt-probe/` |
| 声音 | CoreAudio、ADSP | 四路 FS19xx 功放（`SpeakerRoute.h` 随屏幕旋转映射声道）与 VA DMIC 输入路径（启动稳定 300 ms 后恢复 150 Hz HPF） | `drivers/board/piano/audio/`、`drivers/soc/audio/` |
| 电池与充电 | 双 BQ27Z561、小米 MCA、SC8541 | 从电量计计算电池净功率。UCSI 确认本机受电后，配对读取 USB 电压和电流。`piano` 默认启用主动策略 `piano-power-policy=1`（9 V PPS / Fixed PD Buck 与 OS4 `0x2003` 智能旁路供电）；系统设置的充电上限经 `PianoPower` 内的 AppleSMC 端点（只服务 `CHLS` 键，支持 `AppleSMCClient` type 0/1 与 `0xb8` 空枚举）生效并在限充保持时上报 `NotChargingReason` bit 24；`McaBoardConfig` 独立完成 OS4 板级初始化，SC8541 2:1 电荷泵通过 `piano-power-cp=1` 按需开启。MiPPS 认证通过可选本地未跟踪 `mipps_keys_local.h` 加载（`piano-power-mipps=0` 可关闭），对 `cmd 4/5` 写后等待 500 ms，认证后保留 `pdVerified_` 跨越 ADSP `ActiveRDO` 刷新；`StartDetachGuard` 过滤未认证私有 3.6 V 与 5–20 V >5 A APDO 并于 2 次异常后退避回落 9 V/3 A。2:1 泵与并行 Buck 包含刚性充电器 `SET_START` 实测 VBUS 裕量收敛 + 2 A 软启动（`SET_START`/`ENABLING`/`OPENING`）、泵优先爬坡与并行 Buck VBUS 裕量门控退让、高电流线损 PPS 租约确认窗口（5 V 回落仍严格 1200 mV fail-closed）、`CHLS` 80% 与手动旁路接入 `health_hold`、大功率热拔线 `isDetachSignature`（允许 `{IBUS_UCP_FALL, VBUS_ERRORLO}` 任意非空子集且要求全离线、`VBUS < 2 V` 与零真实故障位）、常规 `PBM_OWNER` 通知无刷代号刷新（15 s 分组未映射 TTL）及 2 次封顶 `retryHold()`。系统休眠通过 `McaSleepHandover` 停泵恢复 `WD_TIMER`、退回固定 5 V 并交接自主安全 5 V Buck（PD/PPS 最高 3 A，SDP 500 mA，服从 `CHLS`/旁路/温控 veto，唤醒后无缝恢复）。新增只读诊断属性 `McaUcsiTrace`、`McaMippsTrace`、`McaSleepHandover`。Observe 模式仅计算建议，无法匹配的供电列表不越权提流；模型可限制或否决提流，限流写入仍由原有控制器独立核验并在条件失效时回退。 | `drivers/soc/power/` |
| 背光 | Linux: `ktz8866` | 系统亮度调节、两颗 KTZ8866 双背光同步与显示熄屏/唤醒 | `drivers/board/piano/backlight/` |
| 环境光与屏幕旋转 | `IOHIDEventService`、`sm8750-rotated` | 传感器以 lux 上报照度，供 CoreBrightness 使用。自动亮度调节仍待实测。`Sm8750Sensors` 亮屏下按流截止时间等待（消除 4 Hz 轮询）。加速度计支持四向旋屏，触控坐标跟随旋转需启用 `piano-touch-rotate=1`（默认关闭）。 | `drivers/soc/sensors/`、`drivers/board/piano/touch/`、`drivers/soc/adsp/` |
| 睡眠与唤醒 | macOS: `IOPMrootDomain`；Linux: `pm8941-pwrkey` | `s2idle` 系统深度睡眠（核心电源域断电），电源键（`PianoButtons` 等待 PMIC SPMI 中断）唤醒、合盖霍尔传感器（`piano` GPIO 80 / PDC 122 / INTID 665，经 `Sm8750TlmmIrq` v2 共享 `wakeSlot`）熄屏、唤醒后 Wi‑Fi 自动重连；系统安排的定时唤醒暂不生效 | `kernel/`、`drivers/board/piano/input/`、`drivers/soc/power/` |
| USB-C | macOS: `IOUSBHostFamily`；Linux: `ucsi_glink`、`dwc3` | Type-C UCSI 角色感知与 xHCI 主机控制器借还切换（保留 `Sm8750UsbSpiMux` SPI 133 复用，xHCI 排空等时完成并保留 5 个 Apple USB kext 与 `AppleAudioClock::Utility::getUSBAudioAlignment()` 桩）；`Sm8750Dwc3` 接入 `console_pstore_follow` 与截止时间等待，`wall-idle` 接入 `0x2000c` `McaReadings.type`（`SDP/CDP` 0 ms 秒连 COM7、墙充保持 `DCTL.RUN_STOP=0`、`kRoleNonPdSink` 1000 ms 防抖、墙充唤醒保持 `wall-idle` 且保持 SPI 133 unmasked、`sm8750-dwc3-wall-idle=0` 可回滚，发布只读属性 `sm8750-dwc3-wall-idle*`）；默认含 CDC-NCM 网络与内核日志，USB 调试 shell、输入注入与 `piano-bt-probe` 仅 `--development` 启用，见[安全说明](../SECURITY.md) | `drivers/soc/usb/`、`drivers/soc/power/`、`userland/usb-shell/` |
| 视频 | Iris | `piano` 默认启用 `Sm8750Video`（`sm8750-video=6 sm8750-video-vt=1`，加载 `vpu35_4v.mbn`），支持 16 路并发会话预算、多编码会话、HEIC 网格瓦片与经 `VTDecoderXPCService` 的沙盒硬解，已实机验证零拷贝 VideoToolbox 1080p H.264/HEVC 硬件编解码与休眠唤醒。 | `drivers/soc/video/`、`userland/video-service/` |
| 外接显示器 | Linux: `drm/msm/dp`、`phy-qcom-qmp-combo` | `Sm8750Dp` 将端口 0 最近一次有效通知发布到 `LastPortEvent`。通道数反映引脚分配。尚无 DP 链路训练和外屏输出。 | `drivers/soc/dp/` |
| 红外 | GPIO29 上的 SPI15 MOSI | 默认关闭。仅一个 `piano-ir=1` 时在 `PianoIR/BootIRSurvey` 发布一次采样，记录 GPIO 输出、引脚和锁存均低的条件、GCC 分支原值及 CLK_SEL 0 配置。不发射，不测实时频率。 | [红外采样](../drivers/board/piano/ir/PianoIR.cpp) |
| 相机与闪光灯 | GCC、TLMM 与 PM8550 | `piano` 默认启用 `sm8750-camera=5`（CoreMediaIO ABI v2 实时流，前后摄 1080p30 + Spectra TFE 980 + GT9764 AF）与 `sm8750-torch=2`（PM8550 常亮与 400 mA / ≤300 ms 硬件定时脉冲）；无对应启动参数时驱动仍跳过探测。 | [相机](../drivers/soc/camera/INTEGRATION.md)、[闪光灯](../drivers/soc/torch/README.md) |
| NPU | Hexagon | 尚无推理驱动。CDSP 的 25 MiB 保留区已有 8 MiB 分给传感器 FastRPC，另有 16 MiB 预留给音频。启动 CDSP 前须消除冲突。 | [DSP 内存分配](../drivers/common/include/Sm8750DspMemory.h) |

## 名字的来历

`piano` 是小米平板 8 Pro 的板型名。新增板级模块使用 `Piano`，共享芯片驱动使用 `Sm8750`。部分现有内核类名、服务、启动参数和挂载路径保留上游 `sheng` / `erhai` 标识（例如 `sheng-smp=1`、`sm8750-wifi-sheng=0x7b`），改动时需同步核对内核补丁、用户态和已安装卷。
