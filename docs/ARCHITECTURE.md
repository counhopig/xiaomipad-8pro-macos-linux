<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 架构

[English](ARCHITECTURE.en.md)

```text
公开构建 → 预编译组件与 RAM 安装器
           ├─▶ 平板 arm64 RAM → 核验本机资料及在线组件 → 机主确认写入
           └─▶ Linux 主机核验组装 ─┐
源码 + SDK/KDK → Linux 主机构建 ───┴─▶ 私有包 → tools/install
                                      ├─▶ 新装与重装只预览
                                      └─▶ 已装系统升级或恢复须另行授权

小米平板 8 Pro 启动
│  原厂引导程序（XBL → ABL，已解锁，不作修改）；原厂 Gunyah 虚拟化层保留在 EL2
│
└─▶ boot_a 第 0 段（Stage 0）
     ├─▶ 原厂 Android 内核（仅含 Android 布局，按请求或充电/recovery 模式进入）
     └─▶ 板级 UEFI → macos_esp 上的 UniXNU 启动菜单（UniXNU.efi）
          ├─▶ 安装与更新（若已配置）→ ESP 上已核验的 Linux 安装环境
          ├─▶ Ubuntu（另行安装后）→ Ext4Dxe 读取 linux_rootfs 内核并移植实时 FDT
          └─▶ macOS：DarwinBoot 从 ESP 分区读取 BOOT.BIN
               └─▶ XNU 内核：Apple 开源内核与本项目补丁，运行于 EL1
                    └─▶ 原生驱动：显示、GPU、存储、触控、键盘、Wi-Fi、音频、传感器与电源
                         └─▶ macOS 桌面

本机新装布局：Android 数据 ≥16 GiB │ Linux 可选预留 ≥68 GiB │ ESP · NVRAM · macOS ≥64 GiB
```

## 仓库布局与改动位置

原厂引导链（XBL / TZ / Gunyah → 已解锁的 ABL）保持不变；Gunyah 留在 EL2，因此本系统在 EL1 运行从公开源码构建的 4 KiB 页 XNU 内核。内核按 4 KiB 页处理缺页，64 位进程的地址映射、commpage 和虚拟内存统计统一使用 16 KiB 页。各层代码与改动的归属如下：

| 层 / 改动类型 | 位置 | 边界与说明 |
| --- | --- | --- |
| 板级 UEFI 与启动菜单 | `firmware/` | 板级 UEFI 补丁与 `UniXNU.efi` 启动管理器；原厂 XBL/TZ/Gunyah/ABL 不改动 |
| 引导与设备树 | `boot/` | Stage 0、DarwinBoot 与由板级参数生成 Apple 设备树的代码 |
| 板级参数 | `boards/<板>/board.toml` | 在板级配置中定义 GPIO、总线、电压和时序，避免硬编码到共用代码 |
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
| 平面 1：板级契约与引导交接（Board Contract & Boot Handoff） | `boards/<板>/board.toml`、`boot/`、`firmware/` | piano 的 `board.toml` 与 `piano.dts` 定义固定保留区，启动时从 ABL 的实时 FDT 动态获取内存布局。构建时校验板级 SDAM 分配，并结合 DTS 和 `pins/firmware.lock.toml` 交叉核对 CVP 布局。Stage 0、PMIC SDAM2 跨复位信箱、板级 UEFI / `UniXNU.efi` 与 `DarwinBoot` 生成 Apple 设备树并完成 EL1 交接，不修改原厂 XBL/TZ/Gunyah/ABL |
| 平面 2，内核与 ABI | `kernel/patches/<xnu 版本>/` | EL1 4 KiB 页 XNU 按 `series` 应用补丁，针对 macOS 27.3 的系统调用、描述符语义及 IOKit KPI 和虚表接口做适配。按 UID 或 entitlement 鉴权，禁止按进程名放行或全局豁免沙盒。 |
| 平面 3：SoC 互连、电源、温控与调度闭环平面（SoC Interconnect, Power, Thermal & Scheduler Closed-Loop Plane） | `drivers/common/`、`drivers/soc/{thermal,power,adsp}/`、`kernel/` | 统一 RPMh 活跃/睡眠 TCS 缓存、PDC 唤醒路由、LLCC 与 Stage-1 SMMU 隔离；基于就绪队列与 QoS 的 CPU/GMU 协同调频、结温/壳温闭环温控与系统热通知桥接、双电池电量计和 USB 输入功率采样及 `s2idle` 电源轨塌缩 |
| 平面 4，图形、显示与多媒体 | `drivers/soc/{gpu,display,dp,video,camera}/`、`userland/metal/` | TurnipMetal 1.1.0（GPU ABI 2，提交选择器 7）通过 `gpu_abi.h` 提交任务。内核管理驻留内存、连接内的句柄、队列和时间线。显示与视频通过 `GpuFrame.h` 等待各表面的写入完成。 |
| 平面 5，用户态集成 | `image/`、`userland/` | 默认 Apple System 卷保持只读，仅改卷组字段。`BOOT.BIN` 含只读 Project 覆盖层与信任缓存。私有 GPU、视频及 Wi-Fi 文件可进 Project，其他驱动另读 ESP 或原厂分区。 |

平台、相机和其他 kext 均用 `-Werror -Wframe-larger-than=2048` 检查单个栈帧。整条调用链栈深须单独核查，此规则不覆盖所有用户程序。

### 去补丁栈化规则

驱动源码在 `drivers/`，内核集合链接脚本在 `tools/build-support/kc/`。导入子树用 `ORIGIN.toml` 记录版本和来源路径，可通过 `tools/upstream-diff drivers/soc/gpu`、`tools/upstream-diff userland/metal` 和 `tools/upstream-diff tests/metal` 比较上游改动。图形后端与编译器共用 `pins/mesa.lock.toml` 固定的外部 Mesa 源码，补丁按 `userland/metal/mesa/series` 顺序应用。在 `tests/host-tests.toml` 注册硬件策略的主机测试，并开启编译警告、ASan 和 UBSan。

## 启动方式

| 方式 | 入口 | 用途 |
| --- | --- | --- |
| 临时启动 | `fastboot boot` | 本次加载本身不刷引导分区。后续持久化桌面或 RAM 安装器可写 UFS。 |
| macos / linux-macos | `--no-android` v2 | 只支持规划与构建，不能持久刷写。已有安装仅支持引导匹配的更新。 |
| android-macos / android-linux-macos | Android v4 + UniXNU.efi | 主机新装与重装只预览。平板首次可挂接原厂 v4 引导并回读，Linux 空间仅预留。 |

[构建说明](BUILD.md#option-a-公开组件)列出发布文件，并区分公开组件、私有主机包与本机组装。公开件排除 Apple 资产、专有固件与密钥，UEFI 不含 `SecParti.cfg`，`--secpart` 已退役。按[安装与恢复](INSTALL.md)核验机主备份、解锁与原厂 A 槽。平板需可用的 THP 触控，主机 ACM 优先，共用独占写锁。机主长按 2 秒确认后，全新安装清空 Android 用户数据，重装清空 macOS 数据。BOE 已实测 THP，完整擦盘新装、重装和恢复 Android 未在真机验证。

### RAM 安装器

请按[安装器模块清单](../pins/README.md)在最终 `installer.img` 上重新统计路径，核验依赖与符号导入。`init` 配置 USB ACM 后在后台探测 RTC 和显示，私有日志写入 `/run/installer-setup.log`。

[安装器提交号](BUILD.md#版本标识)可离线解析。主机取得镜像后，内置六文件校验通过的[全新安装](INSTALL.md#在平板上安装)即使联网也跳过 GitHub 和菜单安装器，仍需联网获取 Apple 恢复文件及解密材料。内置包无效即停，未内置则下载发布组件。续装、升级与补装菜单可能访问 GitHub。

`/init` 保留 `umask 077` 保护私有的 `/run` 和 `/lib/firmware`。每个 APFS `volume_job` 使用 `umask 022`，覆盖包显式写入 `root:root 0755` 父目录。Data 用 `tar --no-overwrite-dir` 解包，保留模板已有目录的权限和属主。失败时保留日志和进度，勿递归执行 `chmod`。

平板新建 Data 时仅在 `/run/owner/fingerprint` 不存在时内部调用 `stock_device.py collect-fingerprint DEST`（非 `tools/install` 参数）。该离线程序只读访问当前槽 ROM 与 `persist`，写入 RAM 中不存在或为空的私有目录（`0700`，文件 `0600`），报告状态、槽位和字节数。快照不可用或无效则告警跳过，不替换已有的错误输入。独立 `Data-fingerprint` 作业采用 `umask 077`，校验[四个文件](INSTALL.md#在平板上安装)。最终 `/private/var/piano` 与下级 `fingerprint` 目录均为 root `0711`，文件为 root `0600`。写入错误仍可中止组装。文件不进入配方、Project、ESP 或公开发行包，升级也不补装。

- **显示和触控**　保持时钟、电源域和稳压器开启，先加载 ADC、PDR 和 GLINK 等依赖，使 MSM 能绑定 DP 桥并接管内屏。`init` 最多等待 50 × 100 ms。若 `/dev/fb0` 在交接时短暂消失，`installer-ui` 仅对 `ENOENT`、`ENODEV` 或 `ENXIO` 再试最多 50 次，每次间隔 100 ms。面板启用后，`thp-touch` 向 UI 提供触点。
- **无线**　校验机主固件后，`installer-net` 依次加载 `phy-qcom-qmp-pcie`、PCIe 供电及其余依赖，再启动 `ath12k` 和 `ath12k_wifi7`。BOE 样机已完成扫描。
- **时钟**　`nvmem_qcom-spmi-sdam.ko` 为重启模式和 `rtc-pm8xxx.ko` 共用。最多等待 2 秒后只读 `/sys/class/rtc/rtc0/since_epoch`。仅将 `CLOCK_FLOOR` 至 2100 年元旦 UTC 之前的值同步到 RAM 系统时钟，不写 RTC。下限取提交时间与 2026-01-01 UTC 的较晚者。
- **联网校时**　DHCP 和 DNS 就绪后优先向 `https://www.apple.com.cn/` 发送 HEAD，首次请求失败后，内置组件的镜像尝试 `https://www.apple.com/`，其他镜像尝试 `https://github.com/`。复核使用提供临时时间的同一主机。每次请求均以 `NoRedirectHandler` 拒绝跳转，要求带时区的 `Date` ≥ 下限，`Age` 在 0–3600 秒内且校正后早于 2100 年。时钟已达下限且无待确认标记时只用默认 TLS，偏差超过一天则拒绝，超过 60 秒且在一天内才校正。
- **初始时间为 1970 年或上次未确认**　仅当时钟低于下限或存在 `/run/installer/clock-unconfirmed` 时，第一阶段用 `X509_V_FLAG_NO_CHECK_TIME` 暂缓证书有效期检查，仍验证 CA 链和主机名。临时设时前写标记，第二阶段用全新的默认 TLS 上下文复核，误差不超过 60 秒才清标记并允许网络就绪。失败时保留标记，按单调时钟补偿原时间，目标仍低于下限才尝试回滚。BOE 真机由 RTC 同步，1970 年起步的在线下载只在主机和虚拟环境中测试。

### 临时启动

平板进入 fastboot 后，在电脑执行：

```sh
fastboot -s DEVICE_SERIAL boot /path/to/macos-boot.img
```

默认开发配置五分钟后自动复位，回到已装的系统。`--persistent-data` 从 `macos` 分区上的存储读写整块系统盘。`--esp` 配置从 `macos_esp` 的 `EFI/DARWIN/BOOT.BIN` 读取载荷。

### Stage 0 与统一启动菜单

平板更新仅支持同一 macOS 构建。机主数据和引导须匹配，ESP 扫描须与实时 APFS 的 System、Preboot UUID 及事务检查点一致。缺扫描、损坏或变更引导、跨构建保 Data 均交主机。主机按 System UUID 和根代码决定是否在不重叠空间旁装 System/Preboot。Stage 0 或 UEFI 需重建时，另试启、验证 ACK 后才写 `boot_a` 并完整回读。独立检查 ESP 固件代、传感器修复和 LUN4 槽位标记。

一次性目标（`0x50`）、阶段（`0x4b`）、试启动 ACK（`0x45`）和 Fastboot（`0x48`）分开处理。PianoStatus 取消重启后重开面板检查「下次启动」，必要时点「取消」。PianoStatus 直接读 main 的双语更新日志，仅显示版本和说明。安装器另查发布资产。默认启动时通过 `uchg` 保护的受管 plist 与更新任务抑制阻止 macOS 自动更新及红点（`26C62` 仍强制开启 `autoCheckForUpdates`），退出方式（`sudo touch /private/var/db/piano-allow-macos-updates` 并重启）见[常见问题](FAQ.md#怎么检查和安装更新)。

[Wi-Fi OTA 设计](WIFI-OTA-DESIGN.md)仅供只读诊断，不授权写入待更新包或试启动。

开机时 ABL 进入 Stage 0（`boot/stage0/`）：充电和 recovery 模式在含 Android 时直接跳回原厂内核，其余情况检查 PMIC SDAM2 里跨复位保留的一次性请求（`0x50..0x57`）与 SPMI 音量键，默认进入内置 UEFI 和 `macos_esp` 上的 `EFI/UniXNU/UniXNU.efi`。`UniXNU.efi` 读取 `EFI/UniXNU/unixnu.toml`：macOS 由 `EFI/DARWIN/BOOT.BIN` 启动，Linux 由 `Ext4Dxe.efi` 读取 `linux_rootfs` 的 `/boot/piano/` 并从 ABL 实时设备树移植校准与授权内存，Android 由 Stage 0 在下次复位时直进原厂内核。在系统内通过 `boot-switch next` 设置一次性启动目标，在 Ubuntu 内还可用 `boot-switch list` 与 `boot-switch default` 查看和修改默认项（macOS 内 `macos_esp` 只读，只提供 `next` 与 `clear-attempts`）。

UniXNU 从 Android v4 bootconfig 恢复身份时，`lfdt_records()` 按 Linux 的值边界解析未加引号的值，允许内嵌等号、空格、引号及同行逗号分隔的数组，遇到 `;`、`{` 或 `}` 即止。序列号、解锁状态与槽位涉及的六个键仍只接受标量。

### 启动守卫与回退

「安装与更新」是 Linux 类型菜单项，不占已装系统尝试次数。macOS 暂停且该项可用时可停在该项，等待选择。更新安装环境时先验证 `EFI/installer/<version>-<manifest-sha256>/{Image,initramfs.img,piano.dtb,cmdline,.installer-manifest.json}` 再切换菜单。从匹配的 EFI 入口启动后，安装器确认当前版本，并在持有写锁和菜单锁时清理通过校验且未被引用的其他版本。三系统布局下，菜单路径解析仅对 `scope=("entry",)`、`type=="linux"`、`volume==LINUX_ROOTFS_NAME` 且操作数为合法可打印 ASCII 绝对路径的条目豁免 ESP 查验，畸形路径仍失败关闭。ESP 路径无法解析时延后清理并保留 `confirmed-installer.json`。两种记录都缺失时，仅清理较旧版本，且当前清单必须通过 GitHub 发布元数据的独立校验。直接 Fastboot 启动不能确认。系统更新另行选择，主机包本身不保证创建该入口。

平板升级（含续作）另按顺序写入的分配峰值加 32 MiB 检查。峰值计入重命名前临时文件与旧文件共存、按条件轮换启动文件、保留固件和重写事务记录。保留恢复副本。余量仅对峰值加一次，固定门槛与主机工作区另算。

启动器计数与 `UniXNU.prev.efi` 独立于 macOS 回退。两次失败后仅当 `BOOT.PREV.ID` 与根代码兼容才在第 3–4 次使用 `BOOT.PREV.BIN`，否则暂停。最终可能在无 VBUS 时关机或返回 Fastboot。内核守卫检查 WindowServer 执行，不能证明桌面可用或定时 RAM 试启动通过。

## 存储

内部存储使用专门建立的三个分区：

| 分区 | 类型 | 内容 |
| --- | --- | --- |
| `macos_esp` | EFI System，FAT32，1 GiB | `EFI/DARWIN/BOOT.BIN`、`VERSION`，以及其他固件和本机校准文件 |
| `macos_nvram` | 项目自定固定 GUID，8 MiB | 预留 NVRAM 分区；安装时清零，当前运行时尚无读写方 |
| `macos` | Apple APFS | ≥64 GiB · System, Data, Preboot, VM · `disk.sparse` + `disk-header.sparse` (format only) |

`BOOT.BIN` 包含内核集合、Apple 设备树、系统盘的空种子、项目映像和信任缓存。项目映像装着项目自己的组件，启动时只读叠在项目专属的目录上，所以升级换 `BOOT.BIN` 时它们一起更换，见[构建](BUILD.md#完整桌面构建)。UEFI 按 GPT 类型和 `macos_esp` 名称识别只读窗口，从中读取 `BOOT.BIN`。

1 GiB iSC 有 xART、Hardware、iSCPreboot 三个卷、四个槽。`1988ee6a` 的 `apfsprogs-volume-limit.patch` 让检查器接受该布局，仍检查容量下限及 100 槽上限。

| ESP 目录 | 状态和用途 |
|---|---|
| `EFI/DARWIN/` | `BOOT.BIN`、`VERSION`、`IDENTITY.BIN`、`UPDATE.TXN` |
| `EFI/DARWIN/firmware/` | 只读采集 `super`、`modem_a` 和 `bluetooth_a` 的 17 项。`current/COMPLETE` 记录本代实收长度与 SHA-256，保留有效的 `previous/`。触控、WN8030、FS19xx 和 Wi-Fi 可核对原始固定值或当前清单，旧路径仍要求固定值。 |
| `EFI/UniXNU/` | `UniXNU.efi`、`unixnu.toml`、`piano-sensors.pack`。传感器包结合 `persist`、SoC 属性与 ROM。OS3.0.303.0.WPYCNXM 提供 66 条 ODM/vendor 参考记录，OS4.0.6.0.XPYCN 样机加载的完整包有 318 项。 |
| `EFI/DARWIN/scan/` | `root-inventory.json`、`apple.trustcache`、`disk.json`、`recipe.toml` |
| `EFI/DARWIN/setup/` | `state.json` 记录本机安装，`update/target.json` 绑定暂存更新，`pending-installer.json` 标记待确认安装器，`confirmed-installer.json` 记录待重试的清理。 |
| `EFI/piano-installer/backup/` | 本机恢复文件。主机另存旧安装 `install-state.json` 与升级 `update-backup/`，均不替代独立备份。 |

未确认 Virtual A/B 合并完成时必须停止。切勿手改 `super`。继续前请核对 [LP 元数据规则](../pins/README.md)。

见[四种布局](BUILD.md#独立安装器与安装包)和[安装与恢复](INSTALL.md)。

## 各子系统的实现

| 子系统 | 参照 | 实现 | 代码所在 |
| --- | --- | --- | --- |
| CPU、内存与温度 | macOS: XNU、`IOPlatformExpert`；Linux: `scmi-cpufreq`、`tsens-v2`、`qcom-spmi-adc5-gen3` | 八个 CPU 核心启用；开机时由 UEFI/DarwinLoader 从 ABL 实时设备树动态计算内存表，16 GB 机型约 14.8 GiB 可用；Sm8750Thermal 采用对称 cpufreq 限速并在抢占间保留 `UTIL_EST`，按负载经 `Sm8750BandwidthVotes` 汇总 split-BCM DDR 投票（8 ms 升频防抖、64 ms 降频回滞，支持 `WAKE_UNSAFE` 延迟执行），保留温度保护 | `kernel/`、`boot/darwin/`、`drivers/soc/thermal/` |
| 系统根卷 | macOS: `IOBlockStorageDevice`；Linux: `ufs-qcom` | 从内部 UFS 读取 macOS 系统；`HostLifecycle.h` 状态机安全回滚部分 `hostBringUp()` 失败状态，并校验 GPT 条目几何与隔离存活 DMA 阶段；`UfsRpmbSession.h` 新增默认关闭（`native-ufs-rpmb-ro=0`）的只读 RPMB（W-LUN `0xC4`）会话边界与槽位托管（排除槽 31，隐藏私有符号，纯状态主机测试） | `drivers/soc/ufs/`、`drivers/common/ramblock/` |
| 显示与图形 | [TurnipMetal](METAL.md) | Adreno 830 四个硬件环（WindowServer 独占环 0，应用使用环 1–3）、桌面预留 1536 MiB、进程外 `MTLCompiler`、按帧调频的 `A830Governor`、触摸预唤醒和逐表面扫描同步。双混合器 BOE 面板默认 `native-gop-display-hw-cursor=0`，由 WindowServer 合成软件指针。只有启用四混合器硬件光标路径，缩放后的指针才可能在等待 GPU 时独立移动。桌面翻转须另验。公开预编译版用线性 QSEED。见[测试](../userland/bench/README.md)。 | `drivers/soc/gpu/`、`drivers/soc/display/`、`userland/metal/` |
| 应用 | macOS: XNU、AppKit | arm64 命令行程序与 AppKit 图形应用，包括 ad-hoc 签名应用；`KeyStoreStandIn` 支持 26C62 selector 142/150/`device.uuid` 查询、selector 42 纯密码校验（16 槽真实 UID 退避隔离，原生模式下满足条件时刷新 `fEnrollDeadline`）及 selector 43 软件 NIST P-256/P-384 与 Kyber/ML-KEM 引用密钥 | `kernel/`、`image/`、`drivers/common/platform/` |
| 触屏 | macOS: `IOHIDDevice`；Linux: `nt36532` | 控制器初始化、固件通信、默认纯原生多点直触（`piano-touch-mt=0`，1–10 指直通 `PianoTouchScreen`、`piano-touch-mt=1` 显式开启）、默认 `19.2 MHz` GENI SPI（`piano-touch-khz=19200`、`9600` 回退）、预分配 HID 缓冲复用（`fScreenReportBuf`）、`handleReport()` 前 GPU 预唤醒。单个电极的信号低于连通区域阈值的四倍时，不能开始或确认新触点。触点结束且丢帧后确认触屏已松开，基线才可继续更新。弱单点轻触可能漏报，电极持续偏高可能让丢帧后的输入一直无法恢复。 | `drivers/board/piano/touch/` |
| 屏幕键盘 | macOS | `piano-osk` 按会话控制 `PianoTouchKeyboard`。桌面默认由 PianoStatus 手动显示或隐藏。开启自动显示后，未接实体键盘时可用手指或笔轻点文本框唤起，鼠标点击不唤起。登录和锁屏时无实体键盘则直接显示。等待 5 秒仍无可用键盘时回退到辅助功能键盘。横屏长按隐藏键可切换分体布局，双击修饰键发送两次按键。 | `userland/osk/`、`userland/menubar/` |
| 主动笔 | NT36532 | 默认关闭笔扫描，调试模式仅记录笔数据。尚未向 macOS 发布独立的 HID 笔设备。SC96231 硬件仅探测。供电仲裁与故障关断仅在主机建模。启动时的霍尔读数和笔输入均不能证明无线充电可用，也没有充电开关。 | `drivers/board/piano/touch/`, `drivers/board/piano/pen-charger/` |
| WN8030 | [PianoKeyboard](../drivers/board/piano/keyboard/README.md) | 三槽触控板，确认写入后重放，输入排空后刷新定时器。`piano-keyboard-backlight=50` (0–100)、`piano-keyboard-backlight-idle=30` (0–3600 s, 0 关闭超时)；`CoverAuth.h` 离线认证会话生命周期（4 槽信箱、5000 ms 超时，主机测试，无实时后端）在 `/chosen/piano-cover-auth` 缺失时默认启用（`1`），可用 `piano-keyboard-auth=0` 或设备树属性关闭 | `drivers/board/piano/keyboard/` |
| Wi‑Fi | macOS CoreWLAN，Linux `ath12k` | 特权加载器分块提交 `/Library/Firmware/WCN7860/` 六项私有文件，Sm8750Wifi 完整核验后启动工作线程。用户空间提供 supplicant、桌面开关和 CoreWLAN 入网程序。根端口 iMSI-RX（GIC SPI 141）中断驱动收发环，收到对端帧后才开启 AWDL RX 选择（`reo_rx`）。预留 16 个控制 TX cookie 和 4 个 TCL 槽位（`gCtrlTxQueue` 优先排空，500 ms `dpTeardownDrain()`），暴露只读 `machdep.sm8750_wifi_txstats` 与默认关闭的 `sm8750-wifi-peerflush=0`。覆盖 5 GHz WPA2/WPA3、系统接口关联、DHCP、DNS 和 HTTPS 访问。 | `drivers/soc/wifi/`、`userland/wifi-services/` |
| 蓝牙 | macOS: `IOBluetooth`；Linux: `hci_qca` | WCN7860 驱动从原厂 `bluetooth_a` 加载固件（FAT 读取器可回退到 B，发布采集只用 A）。NVM 上限 16,384 字节。内核通过 POSIX H4 UART 接入 `BlueTool` 与 `bluetoothd`。已在 OS4 真机注册 H4，配对及音频串流未实测。 | `drivers/soc/bluetooth/`、`userland/bt-probe/` |
| 声音 | CoreAudio、ADSP | 四路 FS19xx 功放（`SpeakerRoute.h` 随屏幕旋转映射声道）与 VA DMIC 输入路径（启动稳定 300 ms 后恢复 150 Hz HPF） | `drivers/board/piano/audio/`、`drivers/soc/audio/` |
| PianoPower | BQ27Z561 × 2 + SC8541 | 公开无密钥版保留 5/9/12 V PD、QC、9 V PPS、上限、旁路与 `piano-power-policy=1`。未列入白名单的 ADSP 固件可通过两轮一致且无错误的 `os4-candidate` 探测动态提升为 `probe-os4`（矛盾时撤回锁定）。电荷泵默认关闭，`piano-power-cp=1` 且准入后标准 PPS 2:1 预算 5000 mA。仅私有 MiPPS 认证成功可扩至 6000 mA。CV、热旁路、floorSync 和 grouped-list 见 [FAQ](FAQ.md)。 | `drivers/soc/power/` |
| 背光 | Linux: `ktz8866` | 系统亮度调节、两颗 KTZ8866 双背光同步与显示熄屏/唤醒 | `drivers/board/piano/backlight/` |
| 环境光与旋转 | `IOHIDEventService`、`sm8750-rotated` | 桌面 `sm8750-sensors=4 sm8750-rotate=3 piano-touch-flip=2 piano-touch-rotate=1`。面板校正与随屏变换分开。亮屏按流截止时间等待，结合加速度计、键盘盖与霍尔状态和旋转锁。机主确认 `Sm8750AlsService` 实时光照驱动自动亮度，四向重力旋转正常，接键盘盖时暂停。 | `drivers/soc/sensors/`、`drivers/board/piano/touch/`、`drivers/soc/adsp/` |
| 六路 HID 监测 | `Sm8750ThermalHidService`、`PowerHidService` | 前者报告两个 CPU 簇与 GPU 温度（°C），缺样即撤下。后者报告电池温度（°C）、净电流（A，充入为正）、电压（V），与 USB 输入分开。电量计失败或充电服务复位后撤下三项，等有效采样恢复。 | `drivers/common/hid/`、`drivers/soc/thermal/`、`drivers/soc/power/` |
| 睡眠与唤醒 | macOS: `IOPMrootDomain`；Linux: `pm8941-pwrkey` | `s2idle` 系统深度睡眠（核心电源域断电），电源键（`PianoButtons` 等待 PMIC SPMI 中断）唤醒、合盖霍尔传感器（`piano` GPIO 80 / PDC 122 / INTID 665，经 `Sm8750TlmmIrq` v2 共享 `wakeSlot`）熄屏、唤醒后 Wi‑Fi 自动重连；系统安排的定时唤醒暂不生效。[实验性指纹唤醒](FAQ.md#为什么-piano-的系统设置里没有触控-id)将 GPIO85 上升沿经 PDC 124 路由至 SPI 667，单独统计指纹唤醒次数。 | `kernel/`、`drivers/board/piano/input/`、`drivers/soc/power/` |
| USB-C | PianoPower UCSI + DWC3 | SPI 133 不可用时，或启用 wall-idle 且处于空闲、未配置或链路休眠状态时，角色轮询间隔上限为 250 ms。空端口或符合条件的充电器通常防抖 500 ms，未配置的 PD 可直接进入 wall-idle。非 PD 退出需 1000 ms。参见 [DWC3](../drivers/soc/usb/Sm8750Dwc3/README.md)。 | `drivers/soc/usb/` |
| 视频 | Iris VPU 3.5 | `sm8750-video=6 sm8750-video-vt=1`，`vpu35_4v.mbn`。VideoToolbox 零拷贝 1080p H.264 与 4K HEVC、休眠唤醒与 8K HEVC 有既往实测。沙盒 `VTDecoderXPCService` 硬解，HEIC 瓦片仅解码。8 位编码每边 ≤8192，块预算 8192×4352，P010 测试限 4096×2176。低延迟码率由客户端控制，按负载选级。最多 16 路共享每帧与等效 8K60 吞吐预算，非实测速率。销毁前唤醒并等待工作线程，传递关闭错误，释放表面。 | `drivers/soc/video/`、`userland/video-service/` |
| 外接显示器 | Linux: `drm/msm/dp`、`phy-qcom-qmp-combo` | `piano` 上的 `Sm8750Dp` 默认启用热插拔，须有客户端接入才会上电。驱动已实现链路训练和扫描输出，外接显示器兼容性仍需实测。 | `drivers/soc/dp/` |
| 红外 | GPIO29 上的 SPI15 MOSI | 默认关闭。仅一个 `piano-ir=1` 时在 `PianoIR/BootIRSurvey` 发布一次采样，记录 GPIO 输出、引脚和锁存均低的条件、GCC 分支原值及 CLK_SEL 0 配置。不发射，不测实时频率。 | [红外采样](../drivers/board/piano/ir/PianoIR.cpp) |
| 相机与闪光灯 | GCC、TLMM 与 PM8550 | `piano` 默认启用 `sm8750-camera=5`（CoreMediaIO ABI v2 实时流，前后摄 1080p30 + Spectra TFE 980 + GT9764 AF）与 `sm8750-torch=2`（PM8550 常亮与 400 mA / ≤300 ms 硬件定时脉冲）；无对应启动参数时驱动仍跳过探测。 | [相机](../drivers/soc/camera/INTEGRATION.md)、[闪光灯](../drivers/soc/torch/README.md) |
| NPU | Hexagon | 尚无推理驱动。CDSP 的 25 MiB 保留区已有 8 MiB 分给传感器 FastRPC，另有 16 MiB 预留给音频。启动 CDSP 前须消除冲突。 | [DSP 内存分配](../drivers/common/include/Sm8750DspMemory.h) |

QSEED4 几何条件、光标要求和冷唤醒检查见[功耗和扫描输出](METAL.md#功耗和扫描输出)。

Apple 账户已可登录，但不支持「查找我的 Mac」、FileVault 或 iCloud 高级数据保护。软件密钥包和 SecureToken 无法提供 SEP 支持的 LocalPolicy 和设备所有者凭据。没有持久硬件 NVRAM 控制器，预留的 `macos_nvram` 也不提供此能力。`piano-persist.sh` 仅从 Data 回放部分变量。App Store 下载与 iCloud 同步待验。

[Route C](../SECURITY.md) 仅在 `piano-fp=1 piano-fp-native=1` 下发布 `/arm-io/mesa`（含 `gIONameKey` `"mesa"`、`0x52` 及 `0x50`/`0x54`/`0x2e`/`0x41`/`0x38`/`0x3a` 诚实零录入只读查询）、纳入 7 段低 32 位内存（1306.461 MiB）与 XNU radix 页查找（最多跳过 32 个未预留空隙描述符），并通过选择器 10 显式提交一次性 AKS 收据。`KeyStoreStandIn` 选择器 42 在满足条件时刷新 `fEnrollDeadline`；合成 `cmd 1014` 统一为 `GF_GROUP = 0` 且 `cmd 1113` 按固定 `1111` 请求装帧。Data 可回放用 `InstallationSecret` 认证的 `sm8750-keystore-fp-bindings`。重启后首次解锁必须输入密码，无 ACM 或登录桥接，也不会自动解除图形锁屏；系统设置端到端录入与解锁仍待实机验证。

睡眠策略最多接受 2048 字节，含预留终止符共分配 2049 字节。挂起前用户取消时，对未完成的 `WillSleep` 只配对处理一次，接电或重复按键也一样。取消不能证明睡眠成功。

0.11.0 的 AirDrop 收发记录来自上游。AWDL 代码、Wi-Fi 链路和蓝牙 H4 注册均不能证明传输成功。`piano` 的端到端 AirDrop、蓝牙配对与音频仍待实测，CSOT 和 Global 硬件需分别验证。

## 名字的来历

`piano` 是小米平板 8 Pro 板名。保留已有 ABI，新增路径遵循[命名规则](../CONTRIBUTING.md#分层命名规范)。

## Gunyah 客体

DarwinLoader 将运行时资源管理器的队列能力和中断描述写入 `/chosen/gunyah-resource-manager`（16 + 24 字节）。EL1 驱动核对 EL2 API 并请求宿主 VMID，成功后才发布服务。休眠期间屏蔽队列和 vCPU 中断，唤醒时恢复使用中的中断线。

`piano-virt` 提供 arm64 Linux Image、客体 FDT 和 virtio 控制台、存储及网络设备。每个 vCPU 在一个宿主线程中运行。示例客体可在 arm64 Docker 环境用 `bash userland/virt/guest/build.sh OUT` 单独构建。piano 实机运行仍待验证。

随包的 `piano-virt` 使用 vmnet，支持只读[探测 `--probe`](BUILD.md#输入)。[Alpine 指南](GUNYAH.md)使用独立的 `gh-linux` 与 `gh-nat`。
