<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 架构

[English](ARCHITECTURE.en.md)

```text
Linux 主机
│  输入：从 Apple 官方获取的 macOS 系统、SDK、KDK，以及本仓源码
│
├─▶ tools/build    构建安装包（仅供自用，不可分发）
└─▶ tools/install  preview · conditional System/Preboot and boot_a update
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

原厂引导链（XBL / TZ / Gunyah → 已解锁的 ABL）保持不变；Gunyah 留在 EL2，因此本系统在 EL1 运行从公开源码构建的 4 KiB 页 XNU 内核。内核按 4 KiB 页处理缺页，64 位进程的地址映射、commpage 和虚拟内存统计统一使用 16 KiB 页。各层代码与改动的归属如下：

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
| 平面 4，图形、显示与多媒体 | `drivers/soc/{gpu,display,dp,video,camera}/`、`userland/metal/` | TurnipMetal 通过 `gpu_abi.h` 提交任务。内核管理驻留内存、连接内的句柄、队列和时间线。显示与视频通过 `GpuFrame.h` 等待各表面的写入完成。 |
| 平面 5：原版用户态集成与零修改策略（Stock Userland Integration & Zero-Modification Policy） | `image/`、`userland/` | `macos` 分区上系统盘里的 Apple 系统卷保持原样只读（只写入卷组字段）；本项目所有框架、守护进程、固件与签名工具统一装入 `BOOT.BIN` 的只读项目映像与信任缓存叠加挂载，通过标准 macOS 服务与属性契约接入原版桌面栈 |

### 去补丁栈化规则

驱动源码在 `drivers/`，内核集合链接脚本在 `tools/build-support/kc/`。导入子树用 `ORIGIN.toml` 记录版本和来源路径，可通过 `tools/upstream-diff drivers/soc/gpu`、`tools/upstream-diff userland/metal` 和 `tools/upstream-diff tests/metal` 比较上游改动。图形后端与编译器共用 `pins/mesa.lock.toml` 固定的外部 Mesa 源码，补丁按 `userland/metal/mesa/series` 顺序应用。在 `tests/host-tests.toml` 注册硬件策略的主机测试，并开启编译警告、ASan 和 UBSan。

## 启动方式

| 方式 | 入口 | 用途 |
| --- | --- | --- |
| 临时启动 | 电脑执行 `fastboot boot` | 开发和测试，不写启动分区 |
| macos / linux-macos | `--no-android` v2 | 只支持规划与构建，不能持久刷写。已有安装仅支持引导匹配的更新。 |
| android-macos / android-linux-macos | Android v4 + UniXNU.efi | 新装或重装仅预览。 |

需要已解锁 Bootloader、专用 macOS 分区及本地构建的载荷。[构建说明](BUILD.md)包含完整依赖和系统卷入口。[安装与恢复](INSTALL.md)列出全新安装只能预览的原因及已有系统的更新条件。

### 临时启动

平板进入 fastboot 后，在电脑执行：

```sh
fastboot -s DEVICE_SERIAL boot /path/to/macos-boot.img
```

默认开发配置五分钟后自动复位，回到已装的系统。`--persistent-data` 从 `macos` 分区上的存储读写整块系统盘。`--esp` 配置从 `macos_esp` 的 `EFI/DARWIN/BOOT.BIN` 读取载荷。

### Stage 0 与统一启动菜单

更新按 System UUID 与根代码判断是否替换 System/Preboot。另按 Stage 0 和 UEFI 判断是否需要试启动、ACK 与 boot_a 重建。LUN4 A 槽标记另验。

开机时 ABL 进入 Stage 0（`boot/stage0/`）：充电和 recovery 模式在含 Android 时直接跳回原厂内核，其余情况检查 PMIC SDAM2 里跨复位保留的一次性请求（`0x50..0x57`）与 SPMI 音量键，默认进入内置 UEFI 和 `macos_esp` 上的 `EFI/UniXNU/UniXNU.efi`。`UniXNU.efi` 读取 `EFI/UniXNU/unixnu.toml`：macOS 由 `EFI/DARWIN/BOOT.BIN` 启动，Linux 由 `Ext4Dxe.efi` 读取 `linux_rootfs` 的 `/boot/piano/` 并从 ABL 实时设备树移植校准与授权内存，Android 由 Stage 0 在下次复位时直进原厂内核。在系统内通过 `boot-switch next` 设置一次性启动目标，在 Ubuntu 内还可用 `boot-switch list` 与 `boot-switch default` 查看和修改默认项（macOS 内 `macos_esp` 只读，只提供 `next` 与 `clear-attempts`）。

### 启动守卫与回退

启动器计数与 `UniXNU.prev.efi` 独立于 macOS 回退。两次失败后仅当 `BOOT.PREV.ID` 与根代码兼容才在第 3–4 次使用 `BOOT.PREV.BIN`，否则暂停。最终可能在无 VBUS 时关机或返回 Fastboot。内核守卫检查 WindowServer 执行，不能证明桌面可用或定时 RAM 试启动通过。

## 存储

内部存储使用专门建立的三个分区：

| 分区 | 类型 | 内容 |
| --- | --- | --- |
| `macos_esp` | EFI System，FAT32，1 GiB | `EFI/DARWIN/BOOT.BIN`、`VERSION`，以及其他固件和本机校准文件 |
| `macos_nvram` | 项目自定固定 GUID，8 MiB | 预留 NVRAM 分区；安装时清零，当前运行时尚无读写方 |
| `macos` | Apple APFS | ≥64 GiB · System, Data, Preboot, VM · `disk.sparse` + `disk-header.sparse` (format only) |

`BOOT.BIN` 包含内核集合、Apple 设备树、系统盘的空种子、项目映像和信任缓存。项目映像装着项目自己的组件，启动时只读叠在项目专属的目录上，所以升级换 `BOOT.BIN` 时它们一起更换，见[构建](BUILD.md#完整桌面构建)。UEFI 按 GPT 类型和 `macos_esp` 名称识别只读窗口，从中读取 `BOOT.BIN`。

见[四种布局](BUILD.md#独立安装器与安装包)和[安装与恢复](INSTALL.md)。

## 各子系统的实现

| 子系统 | 参照 | 实现 | 代码所在 |
| --- | --- | --- | --- |
| CPU、内存与温度 | macOS: XNU、`IOPlatformExpert`；Linux: `scmi-cpufreq`、`tsens-v2`、`qcom-spmi-adc5-gen3` | 八个 CPU 核心启用；开机时由 UEFI/DarwinLoader 从 ABL 实时设备树动态计算内存表，16 GB 机型约 14.8 GiB 可用；Sm8750Thermal 采用对称 cpufreq 限速并在抢占间保留 `UTIL_EST`，按负载经 `Sm8750BandwidthVotes` 汇总 split-BCM DDR 投票（8 ms 升频防抖、64 ms 降频回滞，支持 `WAKE_UNSAFE` 延迟执行），保留温度保护 | `kernel/`、`boot/darwin/`、`drivers/soc/thermal/` |
| 系统根卷 | macOS: `IOBlockStorageDevice`；Linux: `ufs-qcom` | 从内部 UFS 读取 macOS 系统；`HostLifecycle.h` 状态机安全回滚部分 `hostBringUp()` 失败状态，并校验 GPT 条目几何与隔离存活 DMA 阶段 | `drivers/soc/ufs/`、`drivers/common/ramblock/` |
| 显示与图形 | [TurnipMetal](METAL.md) | Adreno 830 四个硬件环（WindowServer 独占环 0，应用使用环 1–3）、桌面预留 1536 MiB、进程外 `MTLCompiler`、按帧调频的 `A830Governor`、触摸预唤醒和逐表面扫描同步。 | `drivers/soc/gpu/`、`drivers/soc/display/`、`userland/metal/` |
| 应用 | macOS: XNU、AppKit | arm64 命令行程序与 AppKit 图形应用，包括 ad-hoc 签名应用；`KeyStoreStandIn` 支持 26C62 selector 142/150/`device.uuid` 查询及 selector 43 软件 NIST P-256/P-384 与 Kyber/ML-KEM 引用密钥 | `kernel/`、`image/`、`drivers/common/platform/` |
| 触屏 | macOS: `IOHIDDevice`；Linux: `nt36532` | 控制器初始化、固件通信、默认纯原生多点直触（`piano-touch-mt=0`，1–10 指直通 `PianoTouchScreen`、`piano-touch-mt=1` 显式开启）、默认 `19.2 MHz` GENI SPI（`piano-touch-khz=19200`、`9600` 回退）、预分配 HID 缓冲复用（`fScreenReportBuf`）、`handleReport()` 前 GPU 预唤醒及 `piano-osk` 自动屏幕键盘。单个电极的信号低于连通区域阈值的四倍时，不能开始或确认新触点。触点结束且丢帧后确认触屏已松开，基线才可继续更新。弱单点轻触可能漏报，电极持续偏高可能让丢帧后的输入一直无法恢复。 | `drivers/board/piano/touch/`、`userland/osk/` |
| 主动笔 | NT36532 | 默认关闭笔扫描，调试模式仅记录笔数据。尚未向 macOS 发布独立的 HID 笔设备。 | `drivers/board/piano/touch/` |
| WN8030 | [PianoKeyboard](../drivers/board/piano/keyboard/README.md) | 三槽触控板，确认写入后重放，输入排空后刷新定时器。 `piano-keyboard-backlight=50` (0–100), `piano-keyboard-backlight-idle=30` (0–3600 s, 0 关闭超时) | `drivers/board/piano/keyboard/` |
| Wi‑Fi | macOS: CoreWLAN；Linux: `ath12k` | Sm8750Wifi、WCN7860 固件、supplicant、桌面开关和 CoreWLAN 入网程序；收发环由根端口 iMSI-RX（GIC SPI 141）中断驱动，仅在收到对端帧后开启 AWDL RX 选择（`reo_rx`）；5 GHz WPA2/WPA3、系统接口关联、DHCP、DNS 与 HTTPS 访问 | `drivers/soc/wifi/`、`userland/wifi-services/` |
| 蓝牙 | macOS: `IOBluetooth`；Linux: `hci_qca` | WCN7860 固件从原厂 `bluetooth_a` 分区加载，经内核 POSIX H4 串口兼容垫片接入原版 `BlueTool` 与 `bluetoothd`（经典蓝牙与 BLE 发现、配对及 A2DP 音频传输） | `drivers/soc/bluetooth/`、`userland/bt-probe/` |
| 声音 | CoreAudio、ADSP | 四路 FS19xx 功放（`SpeakerRoute.h` 随屏幕旋转映射声道）与 VA DMIC 输入路径（启动稳定 300 ms 后恢复 150 Hz HPF） | `drivers/board/piano/audio/`、`drivers/soc/audio/` |
| PianoPower | BQ27Z561 × 2 + SC8541 | 9 V PPS, 12/9 V PD, QC · `piano-power-cp=1` opt-in · CV, thermal bypass, floorSync, grouped-list · [FAQ](FAQ.md) | `drivers/soc/power/` |
| 背光 | Linux: `ktz8866` | 系统亮度调节、两颗 KTZ8866 双背光同步与显示熄屏/唤醒 | `drivers/board/piano/backlight/` |
| 环境光与屏幕旋转 | `IOHIDEventService`、`sm8750-rotated` | 传感器以 lux 上报照度，供 CoreBrightness 使用。自动亮度调节仍待实测。`Sm8750Sensors` 亮屏下按流截止时间等待（消除 4 Hz 轮询）。加速度计支持四向旋屏，桌面构建默认启用 `piano-touch-rotate=1` 使触控坐标跟随旋转，并保留面板校正参数 `piano-touch-flip=2`。 | `drivers/soc/sensors/`、`drivers/board/piano/touch/`、`drivers/soc/adsp/` |
| 硬件监控 | macOS HID 传感器服务 | 应用可查询两个 CPU 簇、GPU 和电池的温度，以及电池净电流和电压。电量计采样失败或充电服务重启时，三项电池读数同时撤下，直至下次有效采样。 | `drivers/common/hid/`、`drivers/soc/thermal/`、`drivers/soc/power/` |
| 睡眠与唤醒 | macOS: `IOPMrootDomain`；Linux: `pm8941-pwrkey` | `s2idle` 系统深度睡眠（核心电源域断电），电源键（`PianoButtons` 等待 PMIC SPMI 中断）唤醒、合盖霍尔传感器（`piano` GPIO 80 / PDC 122 / INTID 665，经 `Sm8750TlmmIrq` v2 共享 `wakeSlot`）熄屏、唤醒后 Wi‑Fi 自动重连；系统安排的定时唤醒暂不生效 | `kernel/`、`drivers/board/piano/input/`、`drivers/soc/power/` |
| USB-C | PianoPower UCSI + DWC3 | SPI 133 不可用时，或启用 wall-idle 且处于空闲、未配置或链路休眠状态时，角色轮询间隔上限为 250 ms。空端口或符合条件的充电器通常防抖 500 ms，未配置的 PD 可直接进入 wall-idle。非 PD 退出需 1000 ms。参见 [DWC3](../drivers/soc/usb/Sm8750Dwc3/README.md)。 | `drivers/soc/usb/` |
| 视频 | Iris | `piano` 默认启用 `Sm8750Video`（`sm8750-video=6 sm8750-video-vt=1`，加载 `vpu35_4v.mbn`），支持 16 路并发会话预算、多编码会话、HEIC 网格瓦片与经 `VTDecoderXPCService` 的沙盒硬解，已实机验证零拷贝 VideoToolbox 1080p H.264/HEVC 硬件编解码与休眠唤醒。 | `drivers/soc/video/`、`userland/video-service/` |
| 外接显示器 | Linux: `drm/msm/dp`、`phy-qcom-qmp-combo` | `Sm8750Dp` 将端口 0 最近一次有效通知发布到 `LastPortEvent`。通道数反映引脚分配。尚无 DP 链路训练和外屏输出。 | `drivers/soc/dp/` |
| 红外 | GPIO29 上的 SPI15 MOSI | 默认关闭。仅一个 `piano-ir=1` 时在 `PianoIR/BootIRSurvey` 发布一次采样，记录 GPIO 输出、引脚和锁存均低的条件、GCC 分支原值及 CLK_SEL 0 配置。不发射，不测实时频率。 | [红外采样](../drivers/board/piano/ir/PianoIR.cpp) |
| 相机与闪光灯 | GCC、TLMM 与 PM8550 | `piano` 默认启用 `sm8750-camera=5`（CoreMediaIO ABI v2 实时流，前后摄 1080p30 + Spectra TFE 980 + GT9764 AF）与 `sm8750-torch=2`（PM8550 常亮与 400 mA / ≤300 ms 硬件定时脉冲）；无对应启动参数时驱动仍跳过探测。 | [相机](../drivers/soc/camera/INTEGRATION.md)、[闪光灯](../drivers/soc/torch/README.md) |
| NPU | Hexagon | 尚无推理驱动。CDSP 的 25 MiB 保留区已有 8 MiB 分给传感器 FastRPC，另有 16 MiB 预留给音频。启动 CDSP 前须消除冲突。 | [DSP 内存分配](../drivers/common/include/Sm8750DspMemory.h) |

## 名字的来历

`piano` 是小米平板 8 Pro 板名。保留已有 ABI，新增路径遵循[命名规则](../CONTRIBUTING.md#分层命名规范)。
