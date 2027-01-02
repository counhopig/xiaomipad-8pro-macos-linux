<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 安装、升级与恢复

[English](INSTALL.en.md)

**先备份，再选择操作。** 先看[升级与擦除范围](#升级)。主机 `install` 新装、重装均止于预览。

仅适用小米平板 8 Pro（`piano`）和 macOS 27.3（`26C62`）。参考机为 16 GB / 512 GB BOE `p81 35-02-0b`。`OS4.0.6.0.XPYCN` 是固件配置名，记录的完整版本为 `OS4.0.6.0.XPYCNXM`。

**哪些步骤已在真机上做过**　RAM 启动未刷写 `boot_a`。显示、THP 触控、RTC、Wi-Fi 扫描、17 项本机固件采集均已通过。另用主机组装的无密钥 Option A 包更新 ESP，保留两套系统的用户数据并启动 macOS。全新擦盘安装、重装、恢复 Android、从初始时钟为 1970 年的原厂系统联网下载发布资产以及 FAT 重命名时断电均未实测。CSOT、Global ROM 和其他容量也需单独验证。

## 准备

先在主机运行 `python3 tools/install preflight`（可加 `--serial` 指定设备及 `--json`）。默认脱敏，只读，无需镜像，不启动设备。仍须完成下列检查。每次切换模式或重新连接都重新识别设备，按当前序列号设置 `SERIAL`。

先把 `WORK` 设为机外私有备份目录的父目录。先保存各系统个人文件。另须已有可信的本机原厂机外备份，来自改分区前，匹配当前 Android 版本。保留原始 `$WORK/backup/backup.json`、`gpt.bin`、`table.txt` 及 `android/{boot_a,init_boot_a,vendor_boot_a}.img`。计划只打印采集步骤，没有内置完整备份命令。不能自制记录或依赖稍后的 ESP 副本。

`python3 tools/piano-doctor.py --no-device --work-dir "$WORK"` 的 `OK-BACKUP-VERIFIED` 只核对 `gpt.bin` 的 SHA-256 和三镜像的大小、SHA-256。另将 `sha256sum "$WORK/backup/table.txt"` 与原记录 `table_sha256` 比对，核实序列号、磁盘 GUID、解析后的受保护分区前缀及 `android_source` 的原厂来源。缺项或不符就停。

确认 OTA 已完全合并，无待处理快照。遇到 `Unfinished LP snapshot` 时，`stock-probe` / `probe-stock` 会输出限长、只读且脱敏的 COW/OTA 诊断信息（`snapshot_diag=ok/err/oversize`）。即使诊断成功，安装仍会被拒绝。禁止手改 `super`。独立启动 Android A，按 `adb devices` 核实授权与序列号后执行下列检查。

```sh
adb -s "$SERIAL" shell getprop ro.boot.slot_suffix
adb -s "$SERIAL" shell getprop sys.boot_completed
adb -s "$SERIAL" shell getprop ro.build.version.incremental
```

前两项应分别是 `_a`、`1`。记录第三项版本号，按版本留存备份。双启动期间请关闭自动 OTA，避免覆盖入口或更换活动槽。第三项必须与备份版本一致。

再进入已解锁的引导加载程序 Fastboot，按实填入序列号。

```sh
fastboot devices
export SERIAL=YOUR_FASTBOOT_SERIAL
for key in product unlocked is-userspace current-slot slot-successful:a slot-unbootable:a slot-retry-count:a
do
  fastboot -s "$SERIAL" getvar "$key"
done
```

依次要求 `piano`、`yes`、`no`、`a`、`yes`、`no` 及有效重试数。遇到 `WARN-DEV-SLOT-UNCONFIRMED` 或任何异常立即停止，禁止强切 A 或回锁。

**禁止手刷** `installer.img`、`UniXNU.efi` 或项目镜像到 `boot_a`、`boot_b`，禁止向 UFS 裸写 `disk.img` 或临时镜像，禁止重放计划中的稀疏写入。`inspect` 会启动 RAM 代码，直接传 `--installer-image` 会跳过 bundle 摘要检查，须独立验证。

## 在平板上安装

1. 从 [piano 发布页](https://github.com/counhopig/xiaomipad-8pro-macos-linux/releases) 的同一完整正式版下载镜像和安装器清单。在下载目录运行 `sha256sum installer.img installer-manifest.json`（macOS 用 `shasum -a 256 installer.img installer-manifest.json`），分别与可信发布元数据中对应文件的 SHA-256 比对。再查清单格式 1、`board=piano`、版本、镜像大小（96 MiB）和摘要。`PREBUILT-SHA256SUMS` 不覆盖这两个文件。缺件或不符就停。
2. 在下载目录临时启动。**绝不能把这个 Android v2 镜像刷入 `boot_a`。**

```sh
fastboot -s "$SERIAL" boot installer.img
```

3. 等待「小米平板 8 Pro · macOS 安装」。Fastboot 返回成功不代表界面已运行。切换中文或英文，检查项目版本、型号、容量、现有系统及电量。安装器核验 `hwid.project=9`、序列号、解锁与 A 槽健康状态、合并状态、实时 FDT 和 GPT。两颗电量计均须 ≥30%，可用 RAM ≥3 GiB。原厂布局要求原始 Android v4 `boot_a`。若已挂接引导、界面只读、触控失效或 Wi-Fi 不可用，停止并用 USB 主机检查，备齐匹配的 Android 原件。主机 ACM 通道优先并与本机共用写锁。看到「电脑正在操作这台平板」就到电脑查看进度，别断电。
4. 仅在原厂布局上选择全新安装。只提供 `android-macos` 和 `android-linux-macos`，后者仅给 Linux 留空分区。界面标 GB，按 GiB 计算。Android 数据区至少 16 GiB，可选 Linux 至少 68 GiB（含固定 60 GiB 根分区），余量给 macOS（至少 64 GiB）。另留 ESP 1 GiB、NVRAM 8 MiB。要求 4096 字节扇区和 8 MiB 对齐。原厂启动备份大小加 560 MiB 必须严格小于新 ESP 容量。
5. 选择地区（`zh_CN`、`zh_TW`、`en_US`、`en_GB`、`ja_JP`、`ko_KR`），决定系统语言、区域和时区，与安装界面语言分开。默认管理员为 `admin`，密码 `admin`。自定义用户名须符合 `[a-z][a-z0-9_]{0,30}` 且非保留名，密码 1–128 个字符、不含 NUL，两次输入一致。两种账户均启用自动登录。首次登录立即改默认密码，另行关闭自动登录。
6. 连接可上网的开放或个人 PSK/SAE Wi-Fi。SSID 为 1–32 字节可打印字符，个人网络口令为 8–63 字节可打印字符。不要依赖门户认证或 802.1X。须能访问 Apple 恢复镜像成员及解密所需资料。如需 HTTP 代理，请在电脑上开启局域网共享，在 Wi-Fi 页面按 `host:port` 输入电脑的局域网地址和端口（如 `192.168.1.2:7890`）。留空即直连。不支持 SOCKS 或代理认证。以现场估算的下载量和耗时为准。

   **确认前请注意**，新建 Data 时会检查 `/run/owner/fingerprint`。仅当目录不存在时，才自动在本机只读访问当前槽 ROM 与 `persist` 提取可选 Goodix 文件。已有输入无效时跳过，不重新采集。输入不可用或无效会告警并继续安装，Data 写入失败仍可能中止安装。
7. 核对擦除项、保留项和容量。接好电源并保持供电。只有机主可长按 2 秒启动所选界面事务。助手止于预览。匹配的 EFI 启动可另行确认安装器并清理 ESP。

全新安装会改 GPT、格式化 ESP、保存恢复文件和进度、擦除数据，在 `macos` 暂存下载并直接组装 APFS，最后写存储头。可复用匹配的中断下载。安装器会核验 ESP，首次可为原厂 v4 `boot_a` 接入引导并写入、回读。安装后分开验证 macOS 冷启动、Android A 完整启动和槽位状态。

**可选的启动菜单安装器。** 全新安装时，内置组件校验通过后直接跳过菜单副本，不访问 GitHub。其他版本仍需从 GitHub 下载组件，仅在无法建立连接时跳过菜单副本。进度页会提示已跳过。中断后继续安装可能仍需访问 GitHub。macOS 继续安装，启动菜单中不会出现「安装与更新」。请在电脑上保留已核验的镜像，随时可用 `fastboot boot installer.img` 临时启动。能直连或通过代理访问 GitHub 后，可按下文用 `update-installer` 补装。HTTP 错误、传输中断或证书、清单、摘要校验失败均会中止安装。

失败时保存日志和进度，禁止递归 `chmod`。见[安装器架构](ARCHITECTURE.md#ram-安装器)。

**本机材料**　安装器校验缓存或只读采集 `super` 中的 `vendor_a`、`odm_a` 及 `modem_a`、`bluetooth_a` 的 17 项固件。已知固件配置包括 `OS3.0.303.0.WPYCNXM` 和 `OS4.0.6.0.XPYCN`。后续 OTA 须通过[路径、格式和大小检查](BUILD.md#输入)。无线板文件按设备硬件地区选择，与界面中的系统地区无关。校准使用 `persist`、SoC 属性和 ROM 配置。本机安装需要已绑定的传感器包或经校验的实时 ROM 归档，冲突时转主机。不要上传原厂数据。

**可选 Goodix 快照。** 仅四个平铺文件（`gfpia.mdt`、4 字节的 `fingerprint_version`、`cap-s-2.bin` 和 `mistouch.bin`）进入 `/private/var/piano/fingerprint`。该目录与 `/private/var/piano` 均属 root，权限 `0711`（其他人仅可穿过），文件属 root，权限 `0600`。这些文件独立于必需固件和传感器包，不进入 ESP、Project 或公开构建，不启用助手或录入指纹。升级保留 Data，不补装这些文件。

**时钟和下载**　安装器尝试只读同步 PMIC RTC。若系统时间早于 `CLOCK_FLOOR` 或上次校时尚未确认，联网后须先完成[两阶段 HTTPS 校时](ARCHITECTURE.md#ram-安装器)。校时优先访问 `www.apple.com.cn`。首次请求失败后，内置组件的镜像尝试 `www.apple.com`，其他镜像尝试 `github.com`。安装器在本地校验内置的六个预构建文件，缺失或损坏即停止安装。仅未内置整套文件的镜像会从 GitHub 下载这些文件。获取 ESP 安装器仍需访问 GitHub。不要绕过证书校验或手工删除 `/run/installer/clock-unconfirmed`。

## 主机预览

使用支持读写 KVM 的 x86_64 Linux，按[清单](INSTALL-RUNBOOK.md)选择布局并[构建私有 bundle](BUILD.md)。双系统用 `android-macos`，含 Linux 用 `android-linux-macos`。构建与安装预览均显式指定 `--android-gib`，三系统再指定 `--linux-gib`（Linux 总量，省略可能平分）。全程使用同一 `bundle-布局名` 目录。核对容量、受保护分区和 `userdata` 起点。已有布局必须完全匹配，边界不符即停。主机预览启动 RAM，不创建完整备份。

## 升级

| 操作 | Android 用户数据 | macOS Data | 写入范围 |
|---|---|---|---|
| 同构建兼容升级 | **保留** | **保留** | 两卷、根代码与引导匹配且未强制替换时主要更新 ESP。 |
| 跨构建升级 macOS（仅限主机 `tools/install update`） | **保留** | **保留** | 替换 APFS 的 `System` 和 `Preboot` 卷并更新 ESP，保留 `Data`、`VM` 和 LUN0 分区布局。 |
| 只重装 macOS | **保留**（如有 Linux 也保留） | **清空** | 在 `macos` 分区重新写入全新的 macOS。 |
| 本机全新安装 | **清空** | — | 仅从原厂布局开始，重新分区并擦除 `userdata` 和 `metadata`。中断任务只能按原事务恢复。 |
| 恢复原厂 Android | **清空** | **清空** | 恢复原厂 GPT，擦除 Android 的 `userdata` 和 `metadata`，移除已有的 macOS 和 Linux 分区及其数据。 |

### 为什么升级不会清空 macOS 数据

你安装的应用、个人文件、账户和设置都保存在 UFS 存储的 `macos` 分区内，位于 APFS 的 `Data` 卷。项目从另一个 FAT32 分区 `macos_esp` 启动。这里的 `EFI/DARWIN/BOOT.BIN` 包含内核集合和只读的 `Project` 内存盘，内存盘中有驱动、TurnipMetal 和 `PianoStatus`。

**每次升级前仍要把两套系统的数据备份到平板外。** 断电或意外错误可能让升级在文件替换途中中断。

### 选择升级路径

PianoStatus 从 main 的双语更新日志提示版本，有对应入口时可选择重启。安装器另查发布资产。禁止使用 Apple 系统更新或降级。新装和仅升级 ESP 后启动时，piano 在 `/Library/Preferences/com.apple.SoftwareUpdate.plist` 中关闭自动下载、macOS 升级、系统数据与关键安全更新及后台安全改进，并通过 `/Library/Managed Preferences/com.apple.SoftwareUpdate.plist` 设置 CFPreferences 强制策略，同时请求关闭检查。macOS 27.3（`26C62`）强制启用 `autoCheckForUpdates`，因此 `softwareupdate --schedule` 仍可能显示检查已开启。如需[退出](FAQ.md#怎么检查和安装更新)，运行 `sudo touch /var/db/piano-allow-macos-updates` 并重启，即可移除 piano 策略并停止重设默认值。

| 当前情况 | 路径 |
|---|---|
| UniXNU 已有「安装与更新」 | 进入该项检查新版本。更新安装环境后重启，再选该项确认新一代，随后单独选择系统更新。 |
| macOS 构建号相同，扫描、APFS 检查点、机主资料和引导均匹配 | 平板可按已装扫描记录下载匹配组件及 Apple 内核集合成员，更新项目并保留 Data。 |
| 旧版或主机安装（含 1.4.0）缺少匹配扫描，引导损坏、需重新挂接或试启动，或跨 macOS 构建 | 用主机检查或恢复。跨构建保 Data 要由主机核实新旧空间不重叠，在原系统旁写入新的 System/Preboot 再切换。 |
| 存在未完成的事务 | 保留所有暂存文件，只继续界面提供的原操作。无法验证就转主机。 |

国行 HyperOS `OS4.0.6.0.XPYCNXM` 上，若「安装与更新」报 `Volume Corrupt`，请通过[主机升级](#主机升级)同时更新 `macos_esp` 上的 `EFI/UniXNU/UniXNU.efi` 至 v2.4.7 或更高版本。仅刷新安装器镜像无法更新引导菜单的 bootconfig 解析器。

缺少「安装与更新」或需刷新时，要求已有 macOS 布局、A 槽健康、无未完成事务，并使用支持纯主机启动及触控前 EFI 确认的版本。在引导加载程序 Fastboot 下预览，主机会在线按同一标签核验两份文件，再启动临时 USB 专用副本，无需 bundle。

```sh
python3 tools/install update-installer --serial "$SERIAL" \
  --installer-image installer.img --installer-manifest installer-manifest.json
```

返回 Fastboot 后重新核对设备、代次和空间，单独授权后加 `--execute`，只在 `macos_esp` 发布原始组件。重启后从 EFI 再进该项确认。Android v4 可从已验证的 `bootconfig` 恢复序列号，身份重复或状态冲突即停。安装器 Wi-Fi 下载与[实验性 SSH OTA](WIFI-OTA-DESIGN.md)分开，后者 `write_provider=unsupported`、`trial=NULL`。

**安装环境。** 菜单切换到已校验的 `EFI/installer/<version>-<manifest-sha256>/{Image,initramfs.img,piano.dtb,cmdline,.installer-manifest.json}`。这四个启动部件来自镜像。从匹配的 EFI 入口启动后，安装器核验待确认记录并确认当前版本。若无法安全解析菜单中的任一 ESP 路径，安装器会保留 `confirmed-installer.json`，下次匹配启动时重试。若两种记录都已丢失，必须取得 GitHub 对应版本的发布摘要并核验运行中的安装器，才会清理旧版本。启动确认只使用本地记录。记录丢失时，仅在用户发起系统或安装环境更新后、检查可用空间前联网核验发布摘要。菜单引用、内容已改或无法识别的目录都会保留。即使未安装系统也可能写 ESP。直接 Fastboot 启动不能确认。该 Linux 类型入口不消耗已装系统尝试次数。macOS 暂停且入口可用时可停在该项等待选择，不承诺自动恢复。单有主机安装包不能保证此入口存在。

已有 ESP 的预检下限为更新安装器 128 MiB、重装 256 MiB、普通更新 320 MiB、恢复已暂存更新 4 MiB。发布新安装环境时可用空间还须严格大于四个部件总大小加 4 MiB。暂存实际文件和回退副本另有容量检查。

平板升级（含续作）另按顺序写入的分配峰值加 32 MiB 检查。峰值计入重命名前临时文件与旧文件共存、按条件轮换启动文件、保留固件和重写事务记录。保留恢复副本。余量仅对峰值加一次，固定门槛与主机工作区另算。

### 主机升级

原备份保持不动。按[主机操作清单](INSTALL-RUNBOOK.md)另建私有空目录预览。升级不会验证原始 `backup.json`。同一构建的 `BOOT.BIN` 与 `VERSION` 必须配套。主机会按需先发布完整的 17 文件固件，另查传感器包，采集失败保留原件。

即使引导载荷未变，执行升级也会检查 `EFI/UniXNU/piano-sensors.pack`。缺失或损坏时只读采集传感器注册表、SoC 属性和活动槽配置。主机采集失败时告警并保留 ESP 原文件。复数目录的配置默认与 `pins/stock-piano.toml` 中的 OS3 参考清单比对。仅对已校验的实时 `rom.tar`，遇到特定文件清单、长度或摘要差异时才自动报告并重试，仍检查路径、类型、大小和最终包。本地配置不会自动放宽。主机显式选项 `--allow-unpinned-rom-sensors` 只跳过参考清单匹配，正常采集 OS4 无需指定。

工作目录应放在仓库之外并限制访问。`resume` 在写入暂存包前会核对 `install-state.json` 中的 SHA-256，拒绝内容已变的文件和符号链接。安装器校验 ESP 上的两份临时文件后，先写入 SHA-256 校验文件，再替换包。修复时会把旧包保留为 `piano-sensors.pack.PREV`，直到回读校验通过。若写入中断，请保留现场文件供下次升级使用。没有校验文件且没有写入中断痕迹的旧包只能核对结构和必需路径。

**以当前预览为准。** 分别核对 APFS、引导和 ESP。System UUID、Preboot UUID 任一不同、`root_code_sha256` 不同或指定 `--reinstall-system` 都可触发两卷替换。中断后还须验证事务与现场检查点。即使只有 Preboot 变化，也须重新核对主机暂存空间和设备独立空间，重新取得授权。`PREPARED` 早于执行时空间检查。保留 Data、VM 和 LUN0 布局。元数据校验不覆盖所有数据页。

引导匹配（`boot_a: unchanged`）即跳过试启动和刷写，即使替换了 System。Stage 0 或 UEFI 改变时可能要求 `re-hook required`，须有匹配 Android v4 内核。无 Android 的现有布局仅支持引导匹配的更新。仍可能需要修复 ESP 和标记槽位。

重新挂接必须先通过 180 秒 RAM 试启和清单中的确认检查。升级完成请求标记 A 成功，可改写 LUN4 GPT 属性及 CRC。返回 Fastboot 复查。禁止强行重启越过 `/run/installer-hold`。

更新中断时保留同一安装包、原菜单、`$UPDATE_WORK/update-backup/<timestamp>/`、日志与 `EFI/DARWIN/UPDATE.TXN`。用相同包重新预览 update，遵循事务证据检查，禁止旧 resume 或手改状态。替换 System 后可能保留新 ESP，超时可留下试启动菜单。boot_a 回读不符会尝试验证恢复，撕裂镜像可能需完整 `--android-backup`。不保证自动回滚或返回 Fastboot。

### 只重装 macOS

本机重装需要有效备份和兼容引导，保留 Android 和已有 Linux，擦除 macOS 并删除两份 PREV 文件。主机仅预览，需匹配的原厂三镜像。保留 Linux 时按上述三系统布局传入原始大小，不符就停，绝不能去掉 `--keep-android-linux`。

## 恢复

### 备份放在哪

**平板 ESP。** 保留以下目录及校验文件。它们与主机工作目录不可互换。

- `EFI/DARWIN/{BOOT.BIN,VERSION,IDENTITY.BIN,UPDATE.TXN}` 是载荷、版本、身份和更新事务。`EFI/UniXNU/{UniXNU.efi,unixnu.toml,piano-sensors.pack}` 保存加载器、菜单和传感器包。
- 保存整个 `EFI/DARWIN/firmware/`，包括 `current/COMPLETE` 的 17 项长度和 SHA-256、`previous/` 及主机轮换中的 `update.new/`、`update.old/`。`previous/` 未必是上一代。让升级器处理中断，不混用文件。保留 `EFI/DARWIN/scan/`。
- `EFI/DARWIN/setup/{state.json,update/target.json,pending-installer.json}` 分别记录本机安装进度、已暂存的更新和待确认的安装器。`EFI/piano-installer/backup/` 保存本机恢复资料。

一并保留 `EFI/DARWIN/BOOT.PREV.BIN` 和 `EFI/DARWIN/BOOT.PREV.ID`。升级可跳过轮换或删除不兼容副本。仅当 64 位十六进制根哈希匹配且副本兼容时，主项两次未确认后才可尝试第 3、4 次，否则两次即暂停自动启动。退出引导服务前出错可能提前回退。Android 重试另计。不得清零计数修复或改名冒充旧载荷。下表相对 `WORK`，升级备份相对 `UPDATE_WORK`。

| 位置 | 内容 | 什么时候用 |
| --- | --- | --- |
| `backup/gpt.bin`、`backup/table.txt`、`backup/backup.json` | 安装前的分区表和它的记录 | 恢复 Android 时还原分区表 |
| `backup/current/` | 安装前 A 槽的 `boot_a.img`、`init_boot_a.img`、`vendor_boot_a.img` | 分区表还没改时回到原来的系统 |
| `backup/android/` | 原厂 Android 的这三个启动分区 | 恢复 Android；带 Android 形态在主机合成 `boot_a` |
| `install-state.json` | 安装做到了哪一步 | 安装中断后续跑 |
| `identity/IDENTITY.BIN` | 安装时为这台平板生成的 v2 身份（ECID、Wi‑Fi 地址/ROM、序列号和 MLB） | 记录；ESP 上的身份文件丢了时可以照它补回 |
| `update-backup/<时间>/` | 每次升级前的 `BOOT.BIN`、`VERSION`、`UniXNU.efi` 等 ESP 组件（以及发生变化时备份的旧 `boot_a.img`） | 升级以后出问题时对照、回退 |

### 平板开不了机

先做[准备](#准备)中的只读预检。确认设备、槽位及备份后才按清单用匹配的 bundle 启动 RAM 检查。

先记录槽位和分区表。启动菜单、macOS 健康检查和 Android A/B 标志是三个不同层次。若 Android 在 OTA 后黑屏，先核对 `vbmeta`、`vbmeta_system` 和 `super` 的版本。切换槽位、重刷 `boot_a` 或清空数据都无法单独修复系统分区与校验信息不一致的问题。

### 安装中途停下

平板只按已保存的模式、布局和地区继续。已暂存的本机更新须重新验证目标、文件、APFS 检查点和引导。缺件、需替换系统或检查失败时保留现场并转主机。

以下 resume 仅用于旧安装中断，须匹配设备、状态、包与 GPT，且 ESP、NVRAM 和系统传输前缀已验证完成。无法补做缺失的大文件传输。保留模式用 `--execute`，破坏性模式另需 `--erase-android`。严禁用于中断的更新。用清单中同一布局的 `BUNDLE`。

```sh
python3 tools/install resume --serial "$SERIAL" --bundle "$BUNDLE" \
  --work "$WORK"
```

### 恢复 Android

先按[准备](#准备)核验机外原厂备份、当前构建、OTA 完全合并和 A 槽健康。每次模式变化重新确认目标。任一失败即停，禁止强切 A 或回锁。只有机主可评估[手动恢复限制](RESTORE-ANDROID.md#手动恢复已知的自定义布局)。

**平板恢复会清空数据。** 须验证本机备份并完整比对现有 `init_boot_a` 和 `vendor_boot_a`，然后写回原厂 `boot_a`、恢复分区表并擦除 `metadata` 和 `userdata`。提前另存所有系统的个人文件。

主机先按清单预览，另行授权 `--erase-android` 后才恢复 GPT，依次擦除 `userdata`、`metadata`，恢复 A 槽原厂三镜像并重启。外部 Fastboot `-w` 的范围不能视作等同。禁止改 B、`super`、`vbmeta`、`dtbo` 或校准数据。

刷写会清除成功标记。完成原厂 Android 设置后重做 ADB 检查，要求 `_a`、`sys.boot_completed=1` 和匹配的增量版本。再次进入引导加载程序 Fastboot 核实序列号、A 槽可启动、成功及重试数后方可反复启动。

### 多系统切换

独立 `boot` 和 `desktop` 默认 300 秒复位。`--reset-after 0` 启用带 180 秒 WindowServer 保护的持续运行，bundle 内部使用此设置。仅经授权才在 macOS 用 `boot-switch next android --no-reboot` 请求一次启动。macOS 可查 `--ota-status`，Linux 有 `list` 和 `default`。在 macOS 上可用 PianoStatus 或 `sudo boot-switch next fastboot` 重启进入 Fastboot。加上 `--no-reboot` 只设置下次启动目标。

PianoStatus 经确认可请求一次启动。取消系统重启或重启报错后重开面板，若「下次启动」仍显示目标，点「取消」清除并复核。该操作不修改默认系统。UniXNU 默认进入 macOS。在倒计时内选 Android 会请求一次 Android 启动，活动槽位不变。Android 桌面可用后用 ADB 验证。
