<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1 -->
# 小米平板 8 Pro（`piano`）原生 macOS 27.3 快速上手指南（How to Start）

[English](HOW-TO-START.en.md)

**先单独保存并核验个人文件和原厂恢复备份（GPT 与同版 A 槽启动三件套），放在平板外。** 平板全新安装清空 Android 用户数据，重装清空 macOS 数据。若 macOS 构建号不变、系统和启动钩子匹配且未强制替换 `System` 卷，[项目升级](INSTALL.md#升级)主要更新 EFI 系统分区（ESP）上的启动文件，**保留 Android 用户数据和 macOS 的 APFS `Data` 卷**，并保持 LUN0 分区布局不变。主机新装与重装只预览。BOE `p81 35-02-0b` 样机已实测 RAM 显示、THP、RTC、Wi-Fi 扫描和固件采集，并在独立的无密钥 Option A 更新后进入 macOS。全新擦盘安装、重装、恢复 Android 和从 1970 年时钟开始的联网下载未经真机验证。

[许可](../LICENSE) `PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1` 适用于 counhopig 指定原创与无其他许可的独立原创。组合分发须同时满足所有条件，限非商业使用，禁止捕获。项目排除 Anthropic 和 Claude 工具。上游逐文件 SPDX 与配套声明优先。

## 从平板开始

1. 仅限 `piano`。按[安装前检查](INSTALL.md#准备)核对解锁、型号、序列号 `SERIAL`、健康且可独立启动的原厂 Android A 和 OTA 合并状态。两颗电量计各 ≥30%，可用 RAM ≥3 GiB。既有 BOE 16 GB / 512 GB 样机经验不能替代其他容量、面板及校准验证。
2. 在 [piano 发布页](https://github.com/counhopig/xiaomipad-8pro-macos-linux/releases) 取已发布的配套 `installer.img` 和 `installer-manifest.json`，用可信发布记录分别核验 SHA-256，再核对清单中的机型、版本和镜像。缺件时请停止。用数据线连接装有 Fastboot 的电脑。进入引导程序 Fastboot，从下载目录临时启动，切勿刷入 `boot_a`。

```sh
fastboot -s "$SERIAL" boot installer.img
```

3. 等待中英文触控界面，复核版本和容量。选择 `android-macos` 或 `android-linux-macos`，后者只预留 Linux 空间。调整分区，独立选择系统地区及默认或自定义管理员。接入可访问 GitHub 发布服务和 Apple 恢复资源的开放或个人 PSK/SAE Wi-Fi。安装器只读采集本机原厂材料，确认后在本机组装系统。
4. 核对清除范围和保留项。机主**长按 2 秒**才开始写入，完成前保持供电。触控、网络或校验失败时，用主机 USB 检查。主机 ACM 会话优先。完成后分别验证 macOS 冷启动与 Android A。
5. 已装系统有「安装与更新」菜单时，可先更新安装环境，再重启进入同一菜单。只有同一 macOS 构建且扫描、APFS 检查点、引导及机主材料通过校验才可本机升级。旧布局、跨构建保留 Data 或需引导试启动时用主机。

**主机路线。** 需要预览、检查或升级时，按[操作手册](INSTALL-RUNBOOK.md) Phase 0–3 准备。可选同版预编译组件或源码。助手不得代为确认平板写入。

---

## 1. 默认账户与内置工具

平板自定义账户和默认账户都开启自动登录。首次登录立即修改默认密码，另行关闭自动登录。主机新建 Data 未另配时也采用下列默认值。

| 项目 | 默认值 | 说明 |
|---|---|---|
| 默认管理员账户 | **`admin`** | 属于 `admin` 管理员组，默认开启自动登录 |
| 默认密码 | **`admin`** | 首次进入系统后请在「系统设置 → 用户与群组」及时修改 |
| 设备名称 | `Xiaomi Pad 8 Pro (XXXX)` | LocalHostName 为 `Xiaomi-Pad-8-Pro-XXXX`。后缀取 Wi-Fi MAC 末四位，缺失时由 UUID 派生。 |
| 方向 | `sm8750-sensors=4 sm8750-rotate=3 piano-touch-flip=2 piano-touch-rotate=1` | BOE 的 Y 轴校正与随屏旋转触控坐标是两步。另查旋转锁、键盘盖与霍尔状态。 |
| 菜单栏状态工具 | **`PianoStatus.app`** | 显示 CPU/内存/网速/快充功率与协议/双电池功耗/温控，内置充电上限与旁路切换、[TurnipMetal 状态显示](METAL.md)（只读）、旋转锁定及重启到 Android/Fastboot |
| 外设与传感器检测 | **`HardwareDiag.app`** / `hardware-diag` | 图形界面提供光照、加速度计方向与霍尔读数，支持触控、按键、显示、音频回放、Wi-Fi 和 BLE 交互测试。命令行提供快照、Metal 自检和存储测速。 |

Apple 账户已可登录，但不支持「查找我的 Mac」、FileVault 或 iCloud 高级数据保护。软件密钥包和 SecureToken 无法提供 SEP 支持的 LocalPolicy 和设备所有者凭据。没有持久硬件 NVRAM 控制器，预留的 `macos_nvram` 也不提供此能力。`piano-persist.sh` 仅从 Data 回放部分变量。App Store 下载与 iCloud 同步待验。

PianoStatus 的 Liquid Glass 控制中心分为概览、供电和硬件三页。概览可配置启动切换，供电显示功率和双电池，硬件显示 GPU。三页共用「下次启动」提示，取消重启后请重开面板复核。

面板使用随外观切换的半透明衬底，短窗口可整页滚动。深色不透明度为 0.72，浅色为 0.80。

菜单栏读数采用紧凑对称留白。「未限频 · 最高 1100 MHz」中的频率是 GPU 上限。面板隐藏仅有 `--` 的详情行和缺少接口的网络行，已有名称的接口即使流量为零也可显示。未知功率不等于零。

验收时每次启动新进程，分别传 `-OpenTabAtLaunch overview`、`power` 或 `hardware`，覆盖中英文与明暗外观。`-OpenTab` 是别名，未指定页时 `-OpenExpandedAtLaunch YES` 选硬件。`-OpenMenuAtLaunch YES` 打开面板，`-OpenCustomizeAtLaunch YES` 打开自定界面，`-OpenAboutAtLaunch YES` 优先于上述选项。

> 主机 `desktop` 或源码 `bundle` 可用 `--recipe /path/to/recipe.toml` 自定义账户或文件。

---

## 2. 宿主机与平板准备

### 2.1 宿主机（x86_64 Linux）
需要 x86_64 Linux、可读写 KVM、Docker、Python 3.12+、file、adb 和 fastboot。建议 8 个 CPU，首次预留 75 GiB，已有磁盘镜像时 25 GiB，Docker 未缓存再加 8 GiB。

### 2.2 外部输入文件（本地提供 Apple 和小米固件）
主机在仓库外准备私有输入。选择 `--prebuilt` 时须另有 zstd/libzstd，仍需 Docker 和 KVM，跳过 SDK/KDK 检查。预编译模式使用全新空输出目录。

1. **Apple 工具链和系统**（见[构建说明](BUILD.md)）
   - 从源码编译需要 `KDK 26.5.2 (25F84)`、`iPhoneOS26.5.sdk` 和 `MacOSX26.1.sdk`。
   - macOS 27.3 (`26C62`) IPSW 及对应 SystemOS / AppOS Cryptex 镜像与 TrustCache
2. **小米平板 8 Pro（`piano`）原厂固件**（放至 `inputs/piano-firmware/`，具体要求见[构建输入](BUILD.md#输入)）：
   - 触控：`novatek_nt36532_piano_fw_boe.bin`、`novatek_nt36532_piano_fw_csot.bin`
   - 键盘盖：`MCU_Upgrade.bin`
   - 音频功放：`fs19xx.fsm`
   - 视频固件位于 `Sm8750Video/vpu35_4v.mbn`
   - GPU 固件位于 `Adreno830/{gen80000_aqe.fw,gen80000_gmu.bin,gen80000_sqe.fw,gen80000_zap.mbn}`
   - 无线：`WCN7860/{amss20.bin,aux_ucode20.elf,bdwlan.elf,phy_ucode20.elf,qdss_trace_config_v2.cfg,regdb.bin}`
   - 蓝牙：`Bluetooth/{gngbtfw20.mbn,gngbtnv20.b2e}`。`bundle --prebuilt` 和 `bundle --firmware-root` 都要备齐以上 17 项私有固件。单独运行 `wifi --firmware-root` 只读取其中 6 项 WCN7860 固件。源码桌面可按驱动需要提供子集。勿放入公开目录。
   - `OS3.0.303.0.WPYCNXM` 和 `OS4.0.6.0.XPYCN` 均有参考记录，后续 OTA 须通过结构校验。按硬件地区采集 CN 的 `bd_p81.elf` 或 Global 的 `bd_p81gl.elf`，统一保存为 `WCN7860/bdwlan.elf`。Global 仅在主机用合成样本验证。已有 `COMPLETE` 时须与本代文件一并保留。
3. **维护内核（动态内存表）**：
   - UEFI 与 DarwinLoader 在每次开机时从 ABL 实时设备树动态计算内存表，构建不再需要 `piano-memory.json` 或 `--memory-map`。
   - 构建时自动获取维护镜像。离线时将 `piano-ubuntu-v1.6.7-boot.zip` 或已提取的 `piano-ubuntu-v1.6.7-maintenance-boot.img` 放在 `inputs/`。
   - 离线构建安装器另须备齐同版 Linux 源码、模块包及固定的运行库、UI、THP 与 APFS 输入，见[构建依赖](BUILD.md#输入)。

### 2.3 平板状态检查
- Bootloader 已解锁（`unlocked: yes`）。
- **首次安装时活动槽位必须为 A（`current-slot: a`）**：
  - 如果当前是 B 槽，暂停安装。先核对机型、原厂版本与更新状态，并确认 A 槽能独立进入 Android。切换活动槽不会同步 OTA 后的系统数据。不要盲目执行 `fastboot --set-active=a`。
  - Android 启动后先用 `adb devices` 核对 ADB 序列号，必要时更新 `SERIAL`，再运行 `adb -s "$SERIAL" shell getprop ro.boot.slot_suffix` 和 `adb -s "$SERIAL" shell getprop sys.boot_completed`，应分别返回 `_a` 和 `1`。Fastboot 的成功位不能单独证明 Android 已启动。

---

主机优先从平板只读采集 `persist.tar`、SoC 属性和 `rom.tar`。缺少 ROM 归档才用 `firmware/vendor/piano/sensors/` 的本地别名（`sns_reg.conf`、`config/`、`odm-config/`）。OS3.0.303.0.WPYCNXM 固定清单含 ODM 与 vendor 共 66 条，支持复数 `/odm/etc/sensors/config/json.lst` 与 `sns_reg_config`。本机安装要求已绑定的缓存或经校验的实时归档。主机[独立修复](INSTALL.md#升级)不要求引导载荷变化。机主在 OS4 上已确认实时环境光、自动亮度及四向重力旋转，接上键盘盖后旋转暂停。

## 3. 纯 Linux 构建

使用[操作手册](INSTALL-RUNBOOK.md)的变量和设备核对步骤。容量不明时在打包前运行 RAM 安装器检查。下列命令需要核实过的扇区数和 Android GiB。bundle 自动注入 desktop 的持久化、ESP 和持续运行参数。默认从源码构建。用同版公开组件时，在 `&&` 之前追加 `--prebuilt "$DIST" --firmware-root "$OWNER_FW"`，分别指向核验过的六文件目录或 HTTPS 目录及完整私有固件。检查容量时另用输出目录。

```sh
python3 tools/build bundle --inputs "$INPUTS" --output "$OUT" --layout android-macos --disk-sectors "${DISK_SECTORS:?}" --android-gib "${ANDROID_GIB:?}" &&
python3 tools/build-support/release_manifest.py verify "$OUT/bundle-android-macos"
```

## 4. 选择操作

主机新装与重装只预览，不得逐条执行计划。已有系统按[升级](INSTALL.md#升级)单独确认。USB 重新枚举后核对序列号，WSL 需从 Windows 另查 usbipd。

## 5. 日常使用

- **切换系统**　在 UniXNU 倒计时内选 Android 只影响下一次启动。PianoStatus 确认后可请求 Android A 或 Fastboot。取消系统重启或重启报错后重开面板，若「下次启动」仍有目标，点「取消」并复核。即时失败时的回滚也可能失败。
- **检查更新**　PianoStatus 直接读取 main 的 `CHANGELOG.md` 和 `CHANGELOG.en.md`，只提示版本和显示说明。打开 PianoStatus 面板时通常每 86400 秒最多自动检查一次。若上次检查的时间戳晚于当前时间，可提前自动重试。也可手动检查。平板安装器另查发布资产，Apple 系统更新不受支持。v2.1.0 的 5 组签名 `arm64e` 测试已在 macOS 27.3 通过，包括中英文 1×/2× 界面。两份更新日志均返回 HTTP 200。
- **交互测试**　打开 `/Applications/HardwareDiag.app`。逐项测试触控和按键、显示、左右声道、麦克风录音回放及 Wi-Fi 和 BLE 扫描。手写笔霍尔值来自启动时的探测。蓝牙服务已注册只表示驱动可见，配对与连接还需实测。
- **命令行与报告**　`hardware-diag` 输出设备快照，`--json` 输出 JSON，`--bench` 加测 Metal 数据拷贝和 64 MiB 临时文件读写。桌面导出的快照不含录音、按键日志和附近设备清单，分享前仍请检查。 即使退出码为 0，也要检查 `hardware-diag --json --bench` 输出中的 `metal_test` 和 `storage_bench`。
- **Wi-Fi 省电**　默认 `sm8750-wifi-ps=1`。用 `sysctl machdep.sm8750_wifi_ps` 查看运行时设置。
- 按预览分别判定系统替换和引导重建。保留 LUN0 布局和 Data，单独检查 LUN4 A 槽成功标志。

---

### 充电读数

接上充电器，在 `HardwareDiag.app` 打开「电源、双电池与温控」，等几次刷新。先比较 **USB 输入** 和 **电池净功率**。例如，输入 8 W、净功率 +3 W 时，约 5 W 用于系统运行和转换损耗。净功率为负表示电池仍在放电。**协商档位**表示电源约定的电压和电流，实际输入会随负载变化。

PianoStatus 启动时显示驱动回读，登录不自动写回。设置不同、可写且无待处理请求时，可点「恢复已保存的设置 · 80%」（数值随设置变化）。驱动接受且回读确认后才保存。选上限会清手动旁路，反之亦然。自定义上限可能不选中任何预设。

概览和供电同步显示 80%、85%、100% 和旁路。驱动确认标准预设后隐藏重复说明。不可用、自定义未选中、等待、错误或超时时保留左对齐详情。

菜单优先显示实测输入，驱动在满足条件时才合并 Buck 与泵。泵 ADC 单列，勿重复相加。「电池 +3.0 W」表示净充入 3 W。开启「功率（输入或净值）」和「电池时显示功耗」可查看可用的估算负载。

- HardwareDiag 的「未测」「电源待确认」对应 PianoStatus 的「输入未测」「供电状态待确认」。未知不能当作零。
- `hardware-diag --json` 的 `power` 项在 `metrics` 中分别提供 `inputMw`、`batteryNetMw` 和 `estimatedLoadMw`，单位为毫瓦。未取得的值会省略，已知的电池净功率可以为零。

如果输入一直偏低，保持同一只充电器和线缆，静置约 30 秒，再对照以下几项。仅在取得有效 USB 输入和相应字段时显示。

- **固件输入限流（ICL）** 的单位是 mA。OS4 固件会合并多个控制方的请求。即使显示 100 mA，驱动也可能仍在撤回较高的请求。请看「控制状态」确认恢复进度。「USB 输入」括号里的安培数是实测电流。**自动限流状态（AICL 原始值）** 按十六进制显示，请保留原值。
- **USB 供电模式** 为 PD 时可看到 **PD 请求对象（RDO）**。只有「协商档位」能确认驱动核验出的电压和电流。即使有请求对象，协商档位也可能缺失。
- JSON 中对应的可选字段依次为 `inputLimitRequestMa`、`aiclStatusRaw`、`usbPowerOperationMode` 和 `activeRdo`。第一项沿用旧字段名，以兼容已有工具。

#### 全协议快充与电荷泵策略

桌面启用 `piano-power-policy=1`。`observe` 只提议，0 关闭。公开无密钥版保留 5 V、9 V PPS、无泵争用时最高 1.5 A 的 12 V 固定 PD、9 V 固定 PD、QC、上限和旁路。泵默认关闭。`piano-power-cp=1` 并满足电源和温控条件时，标准 PPS 2:1 电源预算上限 5000 mA。仅小米 MiPPS 5 A → 6 A 扩展需私有 `mipps_keys_local.h`、兼容电源及认证成功，上限 6000 mA。见[构建](BUILD.md)与[充电保护](FAQ.md)。

以下为 2026-12-27 在 16 GB / 512 GB `piano` 上以 `500a4b3a` 配套 TurnipMetal v0.17.0 桌面与启动镜像实测。

两款适配器均在私有构建显式开启 `piano-power-cp=1` 后进入 MiPPS 2:1。公开预编译版无密钥。协议电流、实测输入与电池净电流须分开看。

`Sessions = 2` · `Faults = 0` · `StartDetachFails = 0`

- 4.1 A 适配器协商 9.84 V / 4.10 A，双电芯 3096 + 3050 mA，最高 4398 mV，无 CV 误拒。
- 6 A 适配器单轮摘要耗时 65 ms（`mipps-done v=1`），协商 9.90 V / 6.00 A（`BusOcpMa = 6500`）。80% 电量时输入 34.2 W（9.303 V × 3.680 A），电池峰值 5.952 A，热拔后正常回到 500 mA SDP。

### 相机与闪光灯检查

`sm8750-camera=5` · `sm8750-torch=2` · `hardware-diag --json`

本版未在真机验证内置摄像头采集。请将闪光灯状态与取景结果分开记录。

- `piano-torch status`
- `piano-torch on MA SECONDS` (10–100 mA / 10 mA, 1–300 s)
- `piano-torch flash MA MS` (25–400 mA / 25 mA, 10–300 ms / 10 ms, 1 s cooldown)
- `piano-torch off`

### 芯片短时测试

在包含这些工具的新版系统中打开终端。逐条运行，保留温控，明显发热时暂停并等待降温。

```sh
/usr/local/bin/piano-bench cpu 5 8
/usr/local/bin/piano-bench stream 64 10 8
/opt/piano/libexec/piano-metal-probe fp32
```

CPU 命令先后测单线程和八线程，每段 5 秒。STREAM 报告有效内存带宽。FP32 命令校验输出后给出 GPU 执行时间 `gpu_ms` 和包含主机提交与等待的 `commit_wait_ms`。这些短测无法代表持续性能，也没有调用 NPU。 [独立测试](../userland/bench/README.md)需另行构建，公开用户态包和默认桌面不含这三个程序。

### 官方键盘盖的触控板手势

`piano-keyboard-backlight=50` (0–100) · `piano-keyboard-backlight-idle=30` (0–3600 s)。0 秒禁用超时，按键或触控恢复所选亮度。触控板最多三槽。

1. 暂时断开其他鼠标和触控板。接好键盘盖，在 `HardwareDiag.app` 的「键盘盖、触控板与按键」页移动一下指针。检查 `Trackpad driver` 和 `Last touch`。前者显示是否观察到系统驱动，后者记录最近触摸时主机是否已读取多点设备的几何信息或启用数据流。
2. 进入「触控与手势」，点「清空画布」。把指针移入画布，抬起全部手指。两指从触控板中部一起竖向滑向底边，再反向滑回。抬手后再试张开和捏合。另开一个长网页重复竖向滚动，观察底边附近页面是否停住、指针是否开始移动。
3. 分别观察「普通滚动」「精细滚动」和「缩放」。这些是应用收到的非零事件次数，一次手势可能触发多次。普通滚轮也能滚动。系统可能直接处理多指切换桌面。可再用「预览」打开一张图片，观察捏合时能否连续缩放。
4. 抬手后点「导出报告到桌面」。画布计数自上次清空起算。`MT attempts / errors` 统计开机以来的多点帧发送尝试和失败次数，在每组手势结束时更新，跨拔插保留。发送尝试不代表应用已收到事件。

在「系统设置 → 触控板 → 更多手势」中查看[手势设置](https://support.apple.com/guide/mac-help/mchlp1226/mac)。若已选三指轻扫，向上测试调度中心，向下测试 App Exposé。准备两个桌面或一个全屏窗口，再试左右切换。可暂时关闭调度中心手势，重复上滑，再恢复原设置对照。以屏幕上的实际动作为准。

`hardware-diag --json` 中 `key` 为 `keyboard` 的条目提供 `metrics`，包括 `mtEndpointSeen`、`trackpadDriverSeen`、`mtRequested`、`mtHostAtLastTouch`、`mtFrameAttempts` 和 `mtFrameErrors`。未采样的数字字段会省略。画布计数仅在图形应用及其桌面报告中提供。

对照测试可用启动参数 `piano-keyboard-mt=0`。此模式保留单指指针、双指滚轮和默认的三指滑动快捷键（`Control` 加方向键），不提供原生捏合。三指切换桌面也可能来自快捷键。

机主选用三指手势，复测时未再遇到漏识别。驱动记录到 614 帧三指接触，共提交 1,077 帧多点触控报告，错误数为 0。一次手势可产生多帧。此次未测四指。

### 指针与显示测试

这台 BOE 平板使用两个图层混合器，默认设置为 `native-gop-display-hw-cursor=0`。WindowServer 将软件指针合成到桌面，显示控制器仍可直接翻页。只有启用四混合器硬件光标路径，缩放后的指针才可能在桌面等待 GPU 时独立移动。可以在文字上快速左右移动指针，停手后观察是否留下第二个指针，再拖动窗口绕圈。机主复测时残影消失，拖动明显更流畅。指针可动不能证明桌面已翻转。比较同模式下公开预编译版线性 QSEED 与常规构建的缩放，分别记录 DPU 与 GPU 故障。

五档 HiDPI 的 2× 画布依次为 150% `4266x2848` · 175% `3658x2442` · 200% `3200x2136` · 225% `2844x1898` · 250% `2560x1708`。200% 从原点覆盖全屏时无需重采样。切换到 250% 用 `piano-bench modes 1280x854`，参数是逻辑尺寸。BOE `35-02-0b` 五档实测欠载、解码错误、SMMU 故障和锁存超时均为零。分别核对缩放就绪 `sm8750-dpu-scale-ready=Yes`、显示结果 `result=shown` 和复制计数 `frames-copied=0`。公开线性滤波与常规 LUT 构建应在相同模式和刷新率下比较。

MDSS 掉电后系数 RAM 丢失。冷唤醒时仅对活跃 CTL 的 pipe/fetch 掩码选中且启用缩放的 VIG 在 `CTL_FLUSH` 前重载 QSEED4 LUT。实机 CSOT `42-02-0a` 与缩放冷唤醒目视检查仍待验证。

快速对比时可运行 `piano-bench frames 10`，立即连续拖窗 10 秒。命令读取驱动的 `frames-shown` 计数。即使屏幕按 120 Hz 扫描，静止桌面每秒也可能只更新几帧。

12 月 17 日的 RAM 测试基于 [9664665](https://github.com/counhopig/xiaomipad-8pro-macos-linux/commit/9664665)，加入 `native-gop-display-hw-cursor=0`、`sm8750-dpu-cadence=5` 和可选的[小米上游帧时工具](https://github.com/lenzhang/UniXNU-xiaomipad8pro/tree/db63836ae7da5cd70731462f93905010d8fcd364/tooling/native/piano-frametime)。日用镜像不含此工具，默认关闭周期统计。动画参数为 `--main-display --fps 120 --seconds 60 --load 0`。

| 显示控制器统计项 | 实测结果 |
| --- | --- |
| 连续 11 个没有 100 毫秒及以上停顿的采样窗口 | 55.04 秒内翻页 6,600 次，平均每秒 119.91 次 |
| 不超过 9.5 毫秒的翻页间隔 | 6,595 / 6,600（99.92%） |
| 这些窗口内的最大间隔 | 16.67 毫秒 |

前后相邻窗口分别有 6 次和 1 次至少 100 毫秒的停顿。应用和驱动各自计时。以上结果仅反映这台设备在轻负载动画中的表现，不能据此计算应用完整 60 秒的平均帧率，也无法推断重载游戏帧率。另一个[局部漏画修复](https://github.com/counhopig/xiaomipad-8pro-macos-linux/commit/30d2878)在本次测试之后才加入。

### 重启后意外进入 Android

用 `fastboot -s "$SERIAL" getvar current-slot`、`fastboot -s "$SERIAL" getvar slot-successful:a`、`fastboot -s "$SERIAL" getvar slot-unbootable:a` 和 `fastboot -s "$SERIAL" getvar slot-retry-count:a` 核对状态。macOS 的启动健康检查与 Android 槽位成功标志相互独立。若 A 槽重试耗尽、B 槽正常，保留 B 槽。确认已安装的 macOS 完整后，可通过 `fastboot -s "$SERIAL" boot /path/to/bundle-android-macos/uefi-esp.img` 从匹配的本机安装包临时启动 UniXNU。此操作不改变默认启动槽。

双启动安装验证通过后，先确认 `slot-successful:a: yes` 再反复重启。如果 A 槽处于活动、可启动但未确认的状态，且原厂 Android A 完整，可让 Android A 完成一次启动，再回到 Fastboot 复查。若仍未确认或重试次数持续下降，请停止反复重启，备份主、备 GPT 并核验已安装的镜像。仅重新激活 A 槽无法标记启动成功。

## 6. 恢复原厂 Android

完整保留 `$WORK/backup`、版本和用户文件副本。回到已解锁 Fastboot A 槽，确认序列号，按[恢复](INSTALL.md#恢复)先预览。擦除需要另行授权。 平板本机恢复须有 ESP 上保存的备份，核对辅助启动分区后写回原厂 `boot_a`、恢复 GPT，清空 `metadata` 和 `userdata`。主机恢复则写回三件套。
