<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1 -->
# 小米平板 8 Pro（`piano`）原生 macOS 27.3 快速上手指南（How to Start）

[English](HOW-TO-START.en.md)

**先把各系统个人文件及本机同版本原厂恢复集备份到机外。** 没有独立核验的备份就停下。新装清空 Android 数据，重装清空 macOS，恢复原厂清空所有系统数据。

[许可](../LICENSE) `PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1` 适用于 counhopig 指定原创与无其他许可的独立原创。组合分发须同时满足所有条件，限非商业使用，禁止捕获。项目排除 Anthropic 和 Claude 工具。上游逐文件 SPDX 与配套声明优先。

## 从平板开始

1. 在主机先运行只读 `python3 tools/install preflight`，再完成[准备](INSTALL.md#准备)。`OK-BACKUP-VERIFIED` 只核对 `gpt.bin` 摘要和 A 槽三镜像大小及摘要。另核对原始 `table.txt` 的 SHA-256 和来源。没有一键备份命令，不能指望稍后写入 ESP 的副本。
2. 禁止手刷 `installer.img`、`UniXNU.efi` 或项目镜像到 `boot_a`、`boot_b`，禁止向 UFS 裸写 `disk.img` 或临时镜像，禁止重放计划中的稀疏写入。按[平板安装](INSTALL.md#在平板上安装)核验发布文件后才可从 RAM 启动。只有机主能长按 2 秒批准所选界面事务，EFI 确认可另写 ESP。主机下载后，内置六文件校验通过的[平板全新安装](INSTALL.md#在平板上安装)即使联网也跳过 GitHub 和菜单安装器，仍需联网获取 Apple 恢复文件和解密材料。保留已核验镜像，用于 `fastboot boot installer.img` 或稍后在主机执行 `update-installer`。续装和升级可能需要 GitHub。
3. 已安装时按[升级](INSTALL.md#升级)选择路径。缺菜单项可用主机 `update-installer`。主机新装和重装只预览，见[操作清单](INSTALL-RUNBOOK.md)。保留 Linux 必须使用 `android-linux-macos`、原 `--android-gib` 和 `--linux-gib`、对应 bundle 及重装参数 `--keep-android-linux`。边界不符就停，不能去掉保留参数。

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

在 PianoStatus 中开关内置的 `PianoTouchKeyboard`，可选停靠或分体。桌面悬浮模式可拖动底部手柄，记住相对位置，旋转后保持在屏内。受保护会话不要依赖悬浮模式。

> 主机 `desktop` 或源码 `bundle` 可用 `--recipe /path/to/recipe.toml` 自定义账户或文件。

---

## 2. 宿主机与平板准备

### 2.1 宿主机（x86_64 Linux）
以下要求适用于常规主机组装（含预构建组件）。[实验性 `aarch64` Linux 离线组装](BUILD.md#apfs-系统卷)请先用 `tools/prepare-arm64-kit` 准备 `inputs/kit/`。Mac 能运行 Fastboot 不代表支持 Apple Silicon 构建。需要 x86_64 Linux、可读写 KVM、Docker、Python 3.12+、file、adb 和 fastboot。建议 8 个 CPU，首次预留 75 GiB，已有磁盘镜像时 25 GiB，Docker 未缓存再加 8 GiB。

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

主机优先从平板只读采集 `persist.tar`、SoC 属性和 `rom.tar`。缺少 ROM 归档才用用户自建的本地别名目录 `firmware/vendor/piano/sensors/`（不在仓内跟踪；含 `sns_reg.conf`、`config/`、`odm-config/`）。OS3.0.303.0.WPYCNXM 固定清单含 ODM 与 vendor 共 66 条，支持复数 `/odm/etc/sensors/config/json.lst` 与 `sns_reg_config`。本机安装要求已绑定的缓存或经校验的实时归档。主机[独立修复](INSTALL.md#升级)不要求引导载荷变化。机主在 OS4 上已确认实时环境光、自动亮度及四向重力旋转，接上键盘盖后旋转暂停。

## 3. 日常使用

- **切换系统**　在 UniXNU 倒计时内选 Android 只影响下一次启动。PianoStatus 确认后可请求 Android A 或 Fastboot。取消系统重启或重启报错后重开面板，若「下次启动」仍有目标，点「取消」并复核。即时失败时的回滚也可能失败。
- 独立 `boot` 和 `desktop` 默认 300 秒复位。bundle 内部用 `--reset-after 0`，仍有 180 秒 WindowServer 保护。
- PianoStatus 可提示新版本，有更新入口时可选择重启。安装器另行核验发布文件。
- **交互测试**　打开 `/Applications/HardwareDiag.app`。逐项测试触控和按键、显示、左右声道、麦克风录音回放及 Wi-Fi 和 BLE 扫描。HardwareDiag 启动时请求蓝牙权限。手写笔霍尔值来自启动时的探测。蓝牙服务已注册只表示驱动可见，配对与连接还需实测。SC96231 硬件仅探测。供电仲裁与故障关断仅在主机建模。启动时的霍尔读数和笔输入均不能证明无线充电可用，也没有充电开关。
- **命令行与报告**　`hardware-diag` 输出设备快照，`--json` 输出 JSON，`--bench` 加测 Metal 数据拷贝和 64 MiB 临时文件读写。桌面导出的快照不含录音、按键日志和附近设备清单，分享前仍请检查。 即使退出码为 0，也要检查 `hardware-diag --json --bench` 输出中的 `metal_test` 和 `storage_bench`。
- **Wi-Fi 省电与 TX 诊断**　默认 `sm8750-wifi-ps=1`，用 `sysctl machdep.sm8750_wifi_ps` 查看运行时设置。用只读 `sysctl machdep.sm8750_wifi_txstats` 查看控制预留与队列拥塞；`sm8750-wifi-peerflush=1`（默认 `0`）供拆链 A/B 测试。
- **键盘盖离线认证**　当 `/chosen/piano-cover-auth` 缺失时 `PianoKeyboard` 默认启用 `piano-keyboard-auth=1`（仓内无文件设 `0`），可显式传 `piano-keyboard-auth=0` 或设设备树属性关闭。会话生命周期目前仅覆盖合成主机测试，不含实时提供方后端。

### 充电读数
接上充电器，在 `HardwareDiag.app` 打开「电源、双电池与温控」，等几次刷新。先比较 **USB 输入** 和 **电池净功率**。例如，输入 8 W、净功率 +3 W 时，约 5 W 用于系统运行和转换损耗。净功率为负表示电池仍在放电。**协商档位**表示电源约定的电压和电流，实际输入会随负载变化。

菜单优先显示实测输入，驱动在满足条件时才合并 Buck 与泵。泵 ADC 单列，勿重复相加。「电池 +3.0 W」表示净充入 3 W。开启「功率（输入或净值）」和「电池时显示功耗」可查看可用的估算负载。

- HardwareDiag 的「未测」「电源待确认」对应 PianoStatus 的「输入未测」「供电状态待确认」。未知不能当作零。
- `hardware-diag --json` 的 `power` 项在 `metrics` 中分别提供 `inputMw`、`batteryNetMw` 和 `estimatedLoadMw`，单位为毫瓦。未取得的值会省略，已知的电池净功率可以为零。

如果输入一直偏低，保持同一只充电器和线缆，静置约 30 秒，再对照以下几项。仅在取得有效 USB 输入和相应字段时显示。

- **固件输入限流（ICL）** 的单位是 mA。OS4 固件会合并多个控制方的请求。即使显示 100 mA，驱动也可能仍在撤回较高的请求。请看「控制状态」确认恢复进度。「USB 输入」括号里的安培数是实测电流。**自动限流状态（AICL 原始值）** 按十六进制显示，请保留原值。
- **USB 供电模式** 为 PD 时可看到 **PD 请求对象（RDO）**。只有「协商档位」能确认驱动核验出的电压和电流。即使有请求对象，协商档位也可能缺失。
- JSON 中对应的可选字段依次为 `inputLimitRequestMa`、`aiclStatusRaw`、`usbPowerOperationMode` 和 `activeRdo`。第一项沿用旧字段名，以兼容已有工具。

公开版默认关闭充电泵。未列入白名单的 ADSP 固件在两轮一致且无错误的 `os4-candidate` 探测后动态提升为 `probe-os4`（矛盾时撤回锁定）。充电监督可阻止空闲睡眠，67 W 新策略仍待实测。见[旁路与上限](FAQ.md#智能旁路供电与充电上限怎么工作)。

### 相机与闪光灯检查

`sm8750-camera=5` · `sm8750-torch=2` · `hardware-diag --json`

用 Photo Booth 分别检查前后摄实时画面。JSON 快照只检查就绪状态，不会点亮闪光灯。请将闪光灯状态与取景结果分开记录。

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

桌面随附 `piano-bench` 和 `piano-metal-probe`。前两条命令调用同一个程序。

### 官方键盘盖的触控板手势

`piano-keyboard-backlight=50` (0–100) · `piano-keyboard-backlight-idle=30` (0–3600 s)。0 秒禁用超时，按键或触控恢复所选亮度。触控板最多三槽。

1. 暂时断开其他鼠标和触控板。接好键盘盖，在 `HardwareDiag.app` 的「键盘盖、触控板与按键」页移动一下指针。检查 `Trackpad driver` 和 `Last touch`。前者显示是否观察到系统驱动，后者记录最近触摸时主机是否已读取多点设备的几何信息或启用数据流。
2. 进入「触控与手势」，点「清空画布」。把指针移入画布，抬起全部手指。两指从触控板中部一起竖向滑向底边，再反向滑回。抬手后再试张开和捏合。另开一个长网页重复竖向滚动，观察底边附近页面是否停住、指针是否开始移动。
3. 分别观察「普通滚动」「精细滚动」和「缩放」。这些是应用收到的非零事件次数，一次手势可能触发多次。普通滚轮也能滚动。系统可能直接处理多指切换桌面。可再用「预览」打开一张图片，观察捏合时能否连续缩放。
4. 抬手后点「导出报告到桌面」。画布计数自上次清空起算。`MT attempts / errors` 统计开机以来的多点帧发送尝试和失败次数，在每组手势结束时更新，跨拔插保留。发送尝试不代表应用已收到事件。

在「系统设置 → 触控板 → 更多手势」中查看[手势设置](https://support.apple.com/guide/mac-help/mchlp1226/mac)。若已选三指轻扫，向上测试调度中心，向下测试 App Exposé。准备两个桌面或一个全屏窗口，再试左右切换。可暂时关闭调度中心手势，重复上滑，再恢复原设置对照。以屏幕上的实际动作为准。

`hardware-diag --json` 中 `key` 为 `keyboard` 的条目提供 `metrics`，包括 `mtEndpointSeen`、`trackpadDriverSeen`、`mtRequested`、`mtHostAtLastTouch`、`mtFrameAttempts` 和 `mtFrameErrors`。未采样的数字字段会省略。画布计数仅在图形应用及其桌面报告中提供。

启用原生多点触控后，驱动在单指轻点抬起后等待 80 ms。此时开始双指滚动会取消待发的点击，避免误点。实体按压没有这段延迟。

对照测试可用启动参数 `piano-keyboard-mt=0`。此模式保留单指指针、双指滚轮和默认的三指滑动快捷键（`Control` 加方向键），不提供原生捏合。三指切换桌面也可能来自快捷键。

### 重启后意外进入 Android

若意外进入 Android，先查 A 槽成功标记和重试数。按[恢复指南](INSTALL.md#恢复)保留 `EFI/DARWIN/BOOT.PREV.BIN`、`EFI/DARWIN/BOOT.PREV.ID` 和整个固件目录（含 `previous/`、`update.new/`、`update.old/`）。轮换有条件，64 位十六进制根哈希匹配的兼容副本才允许第 3、4 次尝试，否则两次未确认即暂停。切勿清零尝试次数来修复。
