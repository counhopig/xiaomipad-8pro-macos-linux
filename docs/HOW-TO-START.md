<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 小米平板 8 Pro（`piano`）原生 macOS 27.3 快速上手指南（How to Start）

[English](HOW-TO-START.en.md)

本指南介绍如何在 **x86_64 Linux + Docker** 上构建小米平板 8 Pro（`piano`）的 macOS 27.3 镜像、预览分区布局，以及在已安装的平板上切换系统和测试外设。

> **全新安装和重装目前仅支持预览。** 预览会临时启动 RAM 维护环境，不写入分区，也不会生成可用于恢复的完整备份。恢复原厂布局会清空数据，请另存个人文件和同一 Android 版本的原厂分区备份。

---

## 1. 默认账户与内置工具

本仓库默认构建的 macOS 27.3 桌面镜像包含以下默认配置：

| 项目 | 默认值 | 说明 |
|---|---|---|
| 默认管理员账户 | **`admin`** | 属于 `admin` 管理员组，默认开启自动登录 |
| 默认密码 | **`admin`** | 首次进入系统后请在「系统设置 → 用户与群组」及时修改 |
| 默认本机名 | `Xiaomi Pad 8 Pro (XXXX)` | 首次启动自动按 Wi-Fi MAC 后四位生成，可在「关于本机」修改 |
| 触屏方向参数 | `piano-touch-flip=2` | 已内置于 `piano` 的 `BOOT.BIN`，适配 BOE 面板（`gpio100=1`） |
| 菜单栏状态工具 | **`PianoStatus.app`** | 显示 CPU/内存/网速/快充功率与协议/双电池功耗/温控，内置充电上限与旁路切换、[TurnipMetal 状态显示](METAL.md)（只读）、旋转锁定及重启到 Android/Fastboot |
| 外设与传感器检测 | **`HardwareDiag.app`** / `hardware-diag` | 图形界面提供光照、加速度计方向与霍尔读数，支持触控、按键、显示、音频回放、Wi-Fi 和 BLE 交互测试。命令行提供快照、Metal 自检和存储测速。 |

> 如需在构建阶段自定义账号、密码或预装文件，可通过 `--recipe /path/to/recipe.toml` 覆盖默认值。

---

## 2. 宿主机与平板准备

### 2.1 宿主机（x86_64 Linux）
- **CPU / 内存 / 磁盘**：建议 ≥ 8 核、≥ 16 GB RAM、至少 80 GB 可用空间，已开启 `/dev/kvm`。
- **必备软件**：`git`、`docker`（当前用户在 `docker` 组）、`python3`、`fastboot`、`adb`、`liblzfse`、`qemu-system-x86`、`mtools`。
- 将 `tools/installer/70-piano-macos-installer.rules` 安装到 `/etc/udev/rules.d/`，重载 udev 并重新连接 USB。没有 `plugdev` 时改为当前用户所属的专用设备组。

### 2.2 外部输入文件（本地提供 Apple 和小米固件）
在宿主机仓库外部准备输入目录（例如 `~/piano-macos/inputs/`）：
1. **Apple 开发组件与系统镜像**（详见 [docs/BUILD.md](BUILD.md)）：
   - `KDK 26.5.2 (25F84)`、`iPhoneOS26.5.sdk`、`MacOSX26.1.sdk`
   - macOS 27.3 (`26C62`) IPSW 及对应 SystemOS / AppOS Cryptex 镜像与 TrustCache
2. **小米平板 8 Pro（`piano`）原厂固件**（放至 `inputs/piano-firmware/`，具体要求见[构建输入](BUILD.md#输入)）：
   - 触控：`novatek_nt36532_piano_fw_boe.bin`、`novatek_nt36532_piano_fw_csot.bin`
   - 键盘盖：`MCU_Upgrade.bin`
   - 音频功放：`fs19xx.fsm`
   - 视频固件位于 `Sm8750Video/vpu35_4v.mbn`
   - GPU 固件位于 `Adreno830/{gen80000_aqe.fw,gen80000_gmu.bin,gen80000_sqe.fw,gen80000_zap.mbn}`
   - 无线：`WCN7860/{amss20.bin,aux_ucode20.elf,bdwlan.elf,phy_ucode20.elf,qdss_trace_config_v2.cfg,regdb.bin}`
3. **维护内核（动态内存表）**：
   - UEFI 与 DarwinLoader 在每次开机时从 ABL 实时设备树动态计算内存表，构建不再需要 `piano-memory.json` 或 `--memory-map`。
   - 构建时自动获取维护镜像。离线时将 `piano-ubuntu-v1.6.7-boot.zip` 或已提取的 `piano-ubuntu-v1.6.7-maintenance-boot.img` 放在 `inputs/`。

### 2.3 平板状态检查
- Bootloader 已解锁（`unlocked: yes`）。
- **首次安装时活动槽位必须为 A（`current-slot: a`）**：
  - 如果当前是 B 槽，暂停安装。先核对机型、原厂版本与更新状态，并确认 A 槽能独立进入 Android。切换活动槽不会同步 OTA 后的系统数据。不要盲目执行 `fastboot --set-active=a`。
  - 在 Android 开机后运行 `adb shell getprop ro.boot.slot_suffix` 和 `adb shell getprop sys.boot_completed`，应分别返回 `_a` 和 `1`。Fastboot 的成功位不能单独证明 Android 已启动。

---

传感器配置为可选输入。可在本地 `firmware/vendor/piano/sensors/` 下提供小米的 `sns_reg.conf`、`config/` 和 `odm-config/`。缺失时安装器跳过传感器包生成，自动亮度和旋转可能不可用。

## 3. 纯 Linux 构建

下例使用实测 512 GB 机型的 124552192 个 4096 字节扇区，为 Android 留出 16 GiB。请按本机 GPT 设置扇区数，构建和安装使用相同布局。诊断镜像启用开发调试接口，仅用于受控环境。

```bash
export SERIAL=YOUR_FASTBOOT_SERIAL  # 替换为 fastboot devices 显示的序列号
export LD_LIBRARY_PATH=$HOME/.local/lib   # 若 liblzfse 装在 ~/.local/lib

# 1) 仅构建零写入诊断镜像（RAM boot.img，不改分区）
python3 tools/build collection --inputs ~/piano-macos/inputs --output ~/piano-macos/out-piano
python3 tools/build boot --inputs ~/piano-macos/inputs --output ~/piano-macos/out-piano \
  --development --reset-after 60 --boot-arg piano-reset-to=bootloader

# 2) 构建完整 android-macos 持久化安装包（约 22 GiB）
python3 tools/build bundle \
  --inputs ~/piano-macos/inputs \
  --output ~/piano-macos/out-piano \
  --layout android-macos \
  --disk-sectors 124552192 \
  --android-gib 16
```

产物位于 `~/piano-macos/out-piano/bundle-android-macos/`。

---

## 4. 预览 Android 与 macOS 双启动布局

### 4.1 连接平板并预览
将平板重启至 Fastboot（`fastboot devices` 确认序列号 `"${SERIAL:?Set SERIAL first}"` 与 `current-slot: a`），先运行只读预览：

```bash
python3 tools/install \
  --serial "${SERIAL:?Set SERIAL first}" \
  --bundle ~/piano-macos/out-piano/bundle-android-macos \
  --layout android-macos \
  --android-gib 16 \
  --work ~/piano-macos/install-piano
```

在这台 512 GB 样机的预览中，LUN0 前 33 个分区保持不变。第 34 个分区 `userdata` 预留 16 GiB，后续为 `macos_esp`（1 GiB）、`macos_nvram`（8 MiB）和 `macos`（约 444 GiB）。请以本机实际布局为准。

### 4.2 预览后停止

小米引导程序曾在通过 Fastboot 传输约 21 GiB 的 `disk.sparse` 时断连，旧流程此前已清空数据。目前 `blkstream` 流式传输已集成至 `tools/install update`（用于已装系统在线替换 System 与 Preboot 卷并保留 Data），而全新安装和 `--keep-android-linux` 重装仍止于预览。不要逐条执行预览中的擦除或写入命令。

安装器始终通过 Fastboot 在 RAM 中启动 v2 维护镜像。样机持久启动使用保留原厂内核和回滚索引的 v4 `boot_a`。RAM 中的 UEFI 试启动只能验证 UEFI 到 macOS 的路径。最终镜像的回读校验与断电冷启动需分别验证。

---

## 5. 日常使用与快速热更新

- **切换系统**　在 UniXNU 的 5 秒倒计时内选 `Android`，只影响下一次启动，默认系统仍为 macOS。也可以从 PianoStatus 请求下一次启动的系统。通过 `PianoStatus.app` 与 `PianoBootMailbox`（PMIC `PPID 0x071:0x48`）切换至 Android（A 槽）与 `Fastboot` 均已实机验证通过。
- **交互测试**　从「应用程序」打开 `HardwareDiag.app`。逐项测试触控和按键、显示、左右声道、麦克风录音回放及 Wi-Fi 和 BLE 扫描。手写笔霍尔值来自启动时的探测。蓝牙服务已注册只表示驱动可见，配对与连接还需实测。
- **命令行与报告**　`hardware-diag` 输出设备快照，`--json` 输出 JSON，`--bench` 加测 Metal 数据拷贝和 64 MiB 临时文件读写。桌面导出的快照不含录音、按键日志和附近设备清单，分享前仍请检查。
- **更新**　使用相同布局重建安装包，按[升级说明](INSTALL.md#升级)预览并执行 `tools/install update`。系统卷一致时仅更新 ESP；跨版本升级时自动经 `blkstream` 替换 System 与 Preboot 并保留 Data 卷（禁止降级）。

---

### 充电读数

接上充电器，在 `HardwareDiag.app` 打开「电源、双电池与温控」，等几次刷新。先比较 **USB 输入** 和 **电池净功率**。例如，输入 8 W、净功率 +3 W 时，约 5 W 用于系统运行和转换损耗。净功率为负表示电池仍在放电。**协商档位**表示电源约定的电压和电流，实际输入会随负载变化。

新版 PianoStatus 在外接供电且有输入读数时显示 USB 输入。显示「电池 +3.0 W」时，3 W 指电池净充入功率。仅靠电池供电时，菜单栏默认隐藏功率。在「输入或电池净功率」已开启的情况下，再开启「电池时显示功耗」即可优先查看估算负载。旧版可能把电池功率或适配器额定值显示成输入。

- 「未测」表示没有有效的输入读数，不能按 0 W 计算。「电源待确认」表示当前还无法判断是否接入电源。
- `hardware-diag --json` 的 `power` 项在 `metrics` 中分别提供 `inputMw`、`batteryNetMw` 和 `estimatedLoadMw`，单位为毫瓦。未取得的值会省略，已知的电池净功率可以为零。

如果输入一直偏低，保持同一只充电器和线缆，静置约 30 秒，再对照以下几项。仅在取得有效 USB 输入和相应字段时显示。

- **固件输入限流（ICL）** 的单位是 mA。OS4 固件会合并多个控制方的请求。即使显示 100 mA，驱动也可能仍在撤回较高的请求。请看「控制状态」确认恢复进度。「USB 输入」括号里的安培数是实测电流。**自动限流状态（AICL 原始值）** 按十六进制显示，请保留原值。
- **USB 供电模式** 为 PD 时可看到 **PD 请求对象（RDO）**。只有「协商档位」能确认驱动核验出的电压和电流。即使有请求对象，协商档位也可能缺失。
- JSON 中对应的可选字段依次为 `inputLimitRequestMa`、`aiclStatusRaw`、`usbPowerOperationMode` 和 `activeRdo`。第一项沿用旧字段名，以兼容已有工具。

#### 全协议快充与电荷泵策略

**`piano` 日用构建默认启用主动充电控制**（`piano-power-policy=1`，9 V PPS / Fixed PD Buck 与 OS4 `0x2003` 智能旁路供电），并将 SC8541 2:1 电荷泵（`piano-power-cp=1`）保留为 opt-in 以避免第三方 PPS 充电器掉压循环。原厂 OS4 板级初始化写入（`0x201c=1`、`0x201a=OTG_CFG`、`0x201b=0x708`）已通过 `McaBoardConfig` 从 `cpBootOn` 解耦，`piano-power-policy=1` 下即可完成初始化（`PianoChargePolicy.BoardCfgDone=7`）。在断连、休眠、关机及温控/液检/双电芯告警触发时驱动自动回退并撤回提流请求。若需排查问题，可临时改用 `piano-power-policy=observe`（只读观察）或 `piano-power-policy=0`（关闭主动控制）。

- **实机验证档位**：
  - 电脑 USB-C（5 V Buck）：`4.61 V × 1.49 A ≈ 6.85 W`；
  - 非 PD 5 V DCP 充电器：`4.60 V × 1.99 A ≈ 9.14 W`；
  - 9 V Fixed PD（`0x21019`）：`9.01 V × 1.59 A ≈ 14.30 W`；
  - 9 V PPS Buck（`0x21018`，3.5 s 续期）：`8.47 V × 2.49 A ≈ 21.07 W`；
  - SC8541 2:1 电荷泵 + 并联 Buck（opt-in `piano-power-cp=1`，45 W 3 A PPS 充电器）：`9.28 V × 3.0 A`，合计输入约 `27–30 W`，双电芯净电流由 `-3,634 mA` 翻正至 `+3,598 mA`；
  - HyperOS 4 MiPPS 67 W 认证引擎已集成（`0x2100f`/`0x21011`/`0x21013`，私钥文件 `mipps_keys_local.h` 严格保存在仓库外的构建目录，不会随代码分发；搭配原厂 5 针小米 A-to-C 线可协商至 67 W 档位）。
- **状态与诊断**：SC8541 开启期间，`PowerTelemetryData` 与 `PianoStatus.app` 会合并上报 Buck 与电荷泵的合计输入功率，并在菜单栏弹窗中展示当前快充协议徽章（`MiPPS 2:1` / `PPS 2:1` / `PPS 9V` / `PD 9V` / `QC 9V`）、SC8541 芯片温度和双电芯电压。
- `hardware-diag --json` 的 `power` 项在 `metrics.chargePolicy` 中提供 `mode`、`reason`、`ceilingMa`、`state`、`expectedMa`、`targetMa`、`inhibitedBy` 等字段，`metrics.mcaHandoverUnconfirmed` 记录本次启动是否出现过未确认交接。

### 相机与闪光灯检查

`piano` 日用构建现已默认启用 `sm8750-torch=2` 与 `sm8750-camera=5`。闪光灯支持 `piano-torch on|off|flash <mA> <ms>`（常亮限 100 mA，硬件定时脉冲最高 400 mA）；相机已通过 `L1 → L2 → L3 → L5` 逐级实机验证（前后摄芯片 ID、RAW10 有界抓帧、1080p @ 30 fps Spectra TFE 980 硬件 ISP 0 丢帧、GT9764 自动对焦及退出后 4 GPIO 全 `No`），并由 `org.piano.camera.extension` 向 AVFoundation 暴露前后摄像头。在 `HardwareDiag.app` 或 `hardware-diag --json` 中可查看设备枚举与只读检查结果。

### 芯片短时测试

在包含这些工具的新版系统中打开终端。逐条运行，保留温控，明显发热时暂停并等待降温。

```sh
/usr/local/bin/piano-bench cpu 5 8
/usr/local/bin/piano-bench stream 64 10 8
/opt/piano/libexec/piano-metal-probe fp32
```

CPU 命令先后测单线程和八线程，每段 5 秒。STREAM 报告有效内存带宽。FP32 命令校验输出后给出 GPU 执行时间 `gpu_ms` 和包含主机提交与等待的 `commit_wait_ms`。这些短测无法代表持续性能，也没有调用 NPU。

### 官方键盘盖的触控板手势

1. 暂时断开其他鼠标和触控板。接好键盘盖，在 `HardwareDiag.app` 的「键盘盖、触控板与按键」页移动一下指针。检查 `Trackpad driver` 和 `Last touch`。前者显示是否观察到系统驱动，后者记录最近触摸时主机是否已读取多点设备的几何信息或启用数据流。
2. 进入「触控与手势」，点「清空画布」。把指针移入画布，抬起全部手指。两指从触控板中部一起竖向滑向底边，再反向滑回。抬手后再试张开和捏合。另开一个长网页重复竖向滚动，观察底边附近页面是否停住、指针是否开始移动。
3. 分别观察「普通滚动」「精细滚动」和「缩放」。这些是应用收到的非零事件次数，一次手势可能触发多次。普通滚轮也能滚动。系统可能直接处理多指切换桌面。可再用「预览」打开一张图片，观察捏合时能否连续缩放。
4. 抬手后点「导出报告到桌面」。画布计数自上次清空起算。`MT attempts / errors` 统计开机以来的多点帧发送尝试和失败次数，在每组手势结束时更新，跨拔插保留。发送尝试不代表应用已收到事件。

在「系统设置 → 触控板 → 更多手势」中查看[手势设置](https://support.apple.com/guide/mac-help/mchlp1226/mac)。若已选三指轻扫，向上测试调度中心，向下测试 App Exposé。准备两个桌面或一个全屏窗口，再试左右切换。可暂时关闭调度中心手势，重复上滑，再恢复原设置对照。以屏幕上的实际动作为准。

`hardware-diag --json` 中 `key` 为 `keyboard` 的条目提供 `metrics`，包括 `mtEndpointSeen`、`trackpadDriverSeen`、`mtRequested`、`mtHostAtLastTouch`、`mtFrameAttempts` 和 `mtFrameErrors`。未采样的数字字段会省略。画布计数仅在图形应用及其桌面报告中提供。

对照测试可用启动参数 `piano-keyboard-mt=0`。此模式保留单指指针、双指滚轮和默认的三指滑动快捷键（`Control` 加方向键），不提供原生捏合。三指切换桌面也可能来自快捷键。

机主选用三指手势，复测时未再遇到漏识别。驱动记录到 614 帧三指接触，共提交 1,077 帧多点触控报告，错误数为 0。一次手势可产生多帧。此次未测四指。

### 指针与显示测试

这台 BOE 平板用了两个图层混合器，现有的独立光标路径要求四个。新版默认由 WindowServer 把指针合成到桌面，再直接翻页。可以在文字上快速左右移动指针，停手后观察是否留下第二个指针，再拖动窗口绕圈。机主复测时残影消失，拖动明显更流畅。

快速对比时可运行 `piano-bench frames 10`，立即连续拖窗 10 秒。命令读取驱动的 `frames-shown` 计数。即使屏幕按 120 Hz 扫描，静止桌面每秒也可能只更新几帧。

12 月 17 日的 RAM 测试基于 [9664665](https://github.com/counhopig/xiaomipad-8pro-macos-linux/commit/9664665)，加入 `native-gop-display-hw-cursor=0`、`sm8750-dpu-cadence=5` 和可选的[小米上游帧时工具](https://github.com/lenzhang/UniXNU-xiaomipad8pro/tree/db63836ae7da5cd70731462f93905010d8fcd364/tooling/native/piano-frametime)。日用镜像不含此工具，默认关闭周期统计。动画参数为 `--main-display --fps 120 --seconds 60 --load 0`。

| 显示控制器统计项 | 实测结果 |
| --- | --- |
| 连续 11 个没有 100 毫秒及以上停顿的采样窗口 | 55.04 秒内翻页 6,600 次，平均每秒 119.91 次 |
| 不超过 9.5 毫秒的翻页间隔 | 6,595 / 6,600（99.92%） |
| 这些窗口内的最大间隔 | 16.67 毫秒 |

前后相邻窗口分别有 6 次和 1 次至少 100 毫秒的停顿。应用和驱动各自计时。以上结果仅反映这台设备在轻负载动画中的表现，不能据此计算应用完整 60 秒的平均帧率，也无法推断重载游戏帧率。另一个[局部漏画修复](https://github.com/counhopig/xiaomipad-8pro-macos-linux/commit/30d2878)在本次测试之后才加入。

### 重启后意外进入 Android

用 `fastboot getvar current-slot`、`fastboot getvar slot-successful:a`、`fastboot getvar slot-unbootable:a` 和 `fastboot getvar slot-retry-count:a` 核对状态。macOS 的启动健康检查与 Android 槽位成功标志相互独立。若 A 槽重试耗尽、B 槽正常，保留 B 槽。确认已安装的 macOS 完整后，可通过 `fastboot boot /path/to/bundle-android-macos/uefi-esp.img` 从匹配的本机安装包临时启动 UniXNU。此操作不改变默认启动槽。

双启动安装验证通过后，先确认 `slot-successful:a: yes` 再反复重启。如果 A 槽处于活动、可启动但未确认的状态，且原厂 Android A 完整，可让 Android A 完成一次启动，再回到 Fastboot 复查。若仍未确认或重试次数持续下降，请停止反复重启，备份主、备 GPT 并核验已安装的镜像。仅重新激活 A 槽无法标记启动成功。

## 6. 恢复原厂 Android

保留安装工作目录内的 `backup/gpt.bin` 和 `backup/android/{boot_a,init_boot_a,vendor_boot_a}.img`。先核对这些备份与当前 Android 版本，再进入 Fastboot 预览恢复计划。

```bash
python3 tools/install restore-android \
  --serial "${SERIAL:?Set SERIAL first}" \
  --bundle ~/piano-macos/out-piano/bundle-android-macos \
  --backup ~/piano-macos/install-piano/backup
```

上面的命令仅预览。执行恢复需追加 `--erase-android`，将销毁现有数据与 macOS 布局。恢复 GPT 和启动分区无法撤销 OTA 对 `super` 的更改。请先核对原厂系统版本与备份是否匹配。
