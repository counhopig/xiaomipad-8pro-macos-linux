<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 安装、升级与恢复

[English](INSTALL.en.md)

**先备份。** 在平板上全新安装会清空 Android 用户数据，重装会清空 macOS 数据，恢复原厂也会擦除数据。若 macOS 构建号不变、系统和启动钩子匹配且未强制替换 `System` 卷，项目升级主要更新 EFI 系统分区（ESP）上的启动文件，**保留 Android 用户数据和 macOS 的 APFS `Data` 卷**，并保持 LUN0 分区布局不变。把个人文件与可单独恢复的原厂 GPT、同版 A 槽启动三件套分别保存在平板外并核验。ESP 上的副本无法替代独立备份。主机 `tools/install install` 新装和重装只预览。

本指南仅适用于小米平板 8 Pro（`piano`）和 macOS 27.3（`26C62`）。实测机为 16 GB RAM、512 GB UFS、BOE `p81 35-02-0b`、HyperOS `OS4.0.6.0.XPYCN`。请只使用已发布且核验过的同版资产。

**哪些步骤已在真机上做过**　RAM 启动未刷写 `boot_a`。显示、THP 触控、RTC、Wi-Fi 扫描、17 项本机固件采集均已通过。另用主机组装的无密钥 Option A 包更新 ESP，保留两套系统的用户数据并启动 macOS。全新擦盘安装、重装、恢复 Android、从初始时钟为 1970 年的原厂系统联网下载发布资产以及 FAT 重命名时断电均未实测。CSOT、Global ROM 和其他容量也需单独验证。

**安装器回归（v2.1.1，#27）**　在 `test_install.py` 和 `test_transport.py` 之外，用 `tests/image/test_system_disk.py` 检查目录权限，用 `tests/installer/test_stock.py` 模拟合并后占位和非空快照拒绝，用 `tests/installer/test_installer_image.py` 检查无 Git 解析。另验打包镜像的身份文件和导出值。HyperOS 4.0.6.0 真机只读 RAM 和 ARM64 tmpfs 验证通过。主机新装仅预览，真机擦盘新装须机主确认，仍待验。

## 准备

先按[快速上手](HOW-TO-START.md)确认 Android A 能独立启动，OTA 已结束且未在合并快照，启动加载器已解锁。开机验证后回到引导程序 Fastboot。将下例的序列号换成本机值，每次 USB 重连都要复核。`WORK` 仅供主机操作使用。

```sh
fastboot devices
export SERIAL=YOUR_FASTBOOT_SERIAL
export WORK="$HOME/piano-macos/install-piano"
for key in product unlocked is-userspace current-slot slot-successful:a slot-unbootable:a slot-retry-count:a
do
  fastboot -s "$SERIAL" getvar "$key"
done
```

期望值依次为 `piano`、`yes`、`no`、`a`、`yes`、`no`，最后一项是剩余重试次数。若状态异常，先停下排查。即使 A 槽已标记成功，也要在安装前验证 Android A 能完成启动。

## 在平板上安装

1. 从 [piano 发布页](https://github.com/counhopig/xiaomipad-8pro-macos-linux/releases) 的同一完整正式版下载镜像和安装器清单。在下载目录运行 `sha256sum installer.img installer-manifest.json`（macOS 用 `shasum -a 256 installer.img installer-manifest.json`），分别与可信发布元数据中对应文件的 SHA-256 比对。再查清单格式 1、`board=piano`、版本、镜像大小（96 MiB）和摘要。`PREBUILT-SHA256SUMS` 不覆盖这两个文件。缺件或不符就停。
2. 在下载目录临时启动。**绝不能把这个 Android v2 镜像刷入 `boot_a`。**

```sh
fastboot -s "$SERIAL" boot installer.img
```

3. 等待「小米平板 8 Pro · macOS 安装」。Fastboot 返回成功不代表界面已运行。切换中文或英文，检查项目版本、型号、容量、现有系统及电量。安装器核验 `hwid.project=9`、序列号、解锁与 A 槽健康状态、合并状态、实时 FDT 和 GPT。两颗电量计均须 ≥30%，可用 RAM ≥3 GiB。原厂布局要求原始 Android v4 `boot_a`。若已挂接引导、界面只读、触控失效或 Wi-Fi 不可用，停止并用 USB 主机检查，备齐匹配的 Android 原件。主机 ACM 通道优先并与本机共用写锁。看到「电脑正在操作这台平板」就到电脑查看进度，别断电。
4. 在可选操作中选全新安装。只提供 `android-macos` 和 `android-linux-macos`，后者仅给 Linux 留空分区。界面标 GB，按 GiB 计算。Android 数据区至少 16 GiB，可选 Linux 至少 68 GiB（含固定 60 GiB 根分区），余量给 macOS（至少 64 GiB）。另留 ESP 1 GiB、NVRAM 8 MiB。要求 4096 字节扇区和 8 MiB 对齐。原厂启动备份大小加 560 MiB 必须严格小于新 ESP 容量。
5. 选择地区（`zh_CN`、`zh_TW`、`en_US`、`en_GB`、`ja_JP`、`ko_KR`），决定系统语言、区域和时区，与安装界面语言分开。默认管理员为 `admin`，密码 `admin`。自定义用户名须符合 `[a-z][a-z0-9_]{0,30}` 且非保留名，密码 1–128 个字符、不含 NUL，两次输入一致。两种账户均启用自动登录。首次登录立即改默认密码，另行关闭自动登录。
6. 连接可上网的开放或个人 PSK/SAE Wi-Fi。SSID 为 1–32 字节可打印字符，个人网络口令 8–63 字节。不要依赖门户认证或 802.1X。须能访问 GitHub Releases/API、Apple 恢复镜像成员及解密所需资料。以现场估算的下载量和耗时为准。
7. 逐项核对「将清空」「保留」和「分配」。**仅机主确认无误后长按 2 秒才开始事务。** 接好电源，完成前不要关机。助手须停在预览，不能代为确认。

全新安装会改 GPT、格式化 ESP、保存恢复文件和进度、擦除数据，在 `macos` 暂存下载并直接组装 APFS，最后写存储头。可复用匹配的中断下载。安装器会核验 ESP，首次可为原厂 v4 `boot_a` 接入引导并写入、回读。安装后分开验证 macOS 冷启动、Android A 完整启动和槽位状态。

`/init` 保留 `umask 077` 保护私有的 `/run` 和 `/lib/firmware`。每个 APFS `volume_job` 使用 `umask 022`，覆盖包显式写入 `root:root 0755` 父目录。Data 用 `tar --no-overwrite-dir` 解包，保留模板已有目录的权限和属主。失败时保留日志和进度，勿递归执行 `chmod`。

`tools/installer-build` 将完整提交号的前 12 位十六进制写入 `/etc/installer-board`，`/init` 导出 `PROJECT_REVISION`。运行时先用非空环境值，再取 `ROOT.parent` 下 `release-identity.json` 的 `commit`（12–40 位十六进制，取前 12 位转小写），最后才调用 `git`。正确打包后平板无需 Git 仓库即可离线解析短提交号。项目 `VERSION`、短提交号、完整提交号和 Apple 构建号 `26C62` 分别核对。在线安装仍需下载发布资产和 Apple 文件。

**本机材料**　安装器校验缓存或只读采集 `super` 中的 `vendor_a`、`odm_a` 及 `modem_a`、`bluetooth_a` 的 17 项固件。已知版本包括 `OS3.0.303.0.WPYCNXM` 和 `OS4.0.6.0.XPYCN`。后续 OTA 须通过[路径、格式和大小检查](BUILD.md#输入)。无线板文件按设备硬件地区选择，与界面中的系统地区无关。校准使用 `persist`、SoC 属性和 ROM 配置。本机安装需要已绑定的传感器包或经校验的实时 ROM 归档，冲突时转主机。不要上传原厂数据。

已知 HyperOS 4.0.6.0 固件配置不能保证旧安装器能解析 `super` 的 LP 元数据。Virtual A/B 合并未确认完成时停止。合并后允许空 `cow` 组、零 extent 的 `*-cow` 占位，分区属性仅允许 `0x0`、`READONLY`（`0x1`）、`UPDATED`（`0x4`）或两者组合（`0x5`）。仍拒绝分配了 extent 的 COW 或快照成员（包括快照组内的普通名称）、槽位不符及非法标志（含禁用和槽位后缀标志）。切勿手改 `super`。

**时钟和下载**　安装器尝试只读同步 PMIC RTC。若系统时间早于 `CLOCK_FLOOR` 或上次校时尚未确认，联网后须先完成[两阶段 HTTPS 校时](ARCHITECTURE.md#ram-安装器)。若失败，请检查网络能否直接访问 GitHub。不要绕过证书校验或手工删除 `/run/installer/clock-unconfirmed`。

## 主机预览

按[构建说明](BUILD.md)在 Linux 上用同版公开组件或从源码生成匹配磁盘的私有安装包。USB 权限规则为 `tools/installer/70-piano-macos-installer.rules`。保存工作后，以下命令从 Fastboot 临时启动 RAM 环境，只预览布局，不写分区也不生成完整备份。

```sh
python3 tools/install install --serial "$SERIAL" --bundle /path/to/bundle-android-macos \
  --work "$WORK" --layout android-macos --android-gib 16
```

检查本机磁盘容量、原厂保护分区、`userdata` 起点及分配方案。示例中 16 GiB 是 Android 数据区大小。**预览后停止，不要照抄计划中的擦除或刷写命令。**

旧主机流程曾在擦除后传输约 21 GiB 稀疏镜像时断连。主机仅在升级中用 RAM Linux `blkstream` 替换 System 和 Preboot。曾把 v2 维护镜像写入 `boot_a` 导致切槽，独立 v2 Stage 0 与原厂 v4 的格式和回滚索引不同，未验证持久启动。

## 升级

| 操作 | Android 用户数据 | macOS Data | 写入范围 |
|---|---|---|---|
| 同一构建下的兼容项目升级（如在 `26C62` 上从 `2.1.1`、`2.1.0`、`2.0.0` 或 `1.4.0` 升至 `2.2.0`） | **保留** | **保留** | 主要更新 FAT32 ESP 上的 `BOOT.BIN`、`UniXNU.efi`、`VERSION` 和固件清单，保持 LUN0 分区布局不变。 |
| 跨构建升级 macOS（仅限主机 `tools/install update`） | **保留** | **保留** | 替换 APFS 的 `System` 和 `Preboot` 卷并更新 ESP，保留 `Data`、`VM` 和 LUN0 分区布局。 |
| 只重装 macOS | **保留**（如有 Linux 也保留） | **清空** | 在 `macos` 分区重新写入全新的 macOS。 |
| 全新安装 | **清空** | **清空** | 重新分区，擦除 Android 的 `userdata` 和 `metadata`，移除已有的 macOS 和 Linux 分区及其数据。 |
| 恢复原厂 Android | **清空** | **清空** | 恢复原厂 GPT，擦除 Android 的 `userdata` 和 `metadata`，移除已有的 macOS 和 Linux 分区及其数据。 |

分别核对 System/Preboot、引导钩子和 ESP。同一构建下，系统与钩子匹配且未强制替换 System 时，安装器更新 ESP，保留 System、Preboot、LUN0 分区布局和两套系统的用户数据。若需标记启动槽位，还可能更新 LUN4 主备 GPT 的启动槽位属性和 CRC。

### 为什么升级不会清空 macOS 数据

你安装的应用、个人文件、账户和设置都保存在 UFS 存储的 `macos` 分区内，位于 APFS 的 `Data` 卷。项目从另一个 FAT32 分区 `macos_esp` 启动。这里的 `EFI/DARWIN/BOOT.BIN` 包含内核集合和只读的 `Project` 内存盘，内存盘中有驱动、TurnipMetal 和 `PianoStatus`。

在同一 Apple 构建（如 `26C62`）下，若系统和启动钩子匹配且未强制替换 `System` 卷，安装器不会格式化或重写 `macos` 分区。它会暂存 ESP 文件，再通过原子重命名逐个替换，保留 `BOOT.PREV.BIN` 等回滚副本。

主机还可补齐或修复 ESP 上的 `piano-sensors.pack`，或在需要更换启动钩子时重新写入 `boot_a`。即使钩子匹配，安装器也可能更新 LUN4 的槽位属性和 GPT 校验值。这些启动相关的写入会保留 LUN0 分区布局和两套系统的用户数据。

**每次升级前仍要把两套系统的数据备份到平板外。** 断电或意外错误可能让升级在文件替换途中中断。

### 选择升级路径

PianoStatus 从 main 直接读 `CHANGELOG.md` 和 `CHANGELOG.en.md`，仅提示项目版本和说明。安装器另查 GitHub 发布资产。不要使用 Apple 系统更新，也不要降级。

| 当前情况 | 路径 |
|---|---|
| UniXNU 已有「安装与更新」 | 进入该项检查新版本。更新安装环境后重启，再选该项确认新一代，随后单独选择系统更新。 |
| macOS 构建号相同，扫描、APFS 检查点、机主资料和引导均匹配 | 平板可按已装扫描记录下载匹配组件及 Apple 内核集合成员，更新项目并保留 Data。 |
| 旧版或主机安装（含 1.4.0）缺少匹配扫描，引导损坏、需重新挂接或试启动，或跨 macOS 构建 | 用主机检查或恢复。跨构建保 Data 要由主机核实新旧空间不重叠，在原系统旁写入新的 System/Preboot 再切换。 |
| 存在未完成的事务 | 保留所有暂存文件，只继续界面提供的原操作。无法验证就转主机。 |

**安装环境。** 菜单切换到已校验的 `EFI/installer/<version>-<manifest-sha256>/{Image,initramfs.img,piano.dtb,cmdline,.installer-manifest.json}`。这四个启动部件来自镜像。下一次匹配的 EFI 启动才核验待确认记录、确认并清理旧代，期间即使未安装系统也可能写 ESP。直接 Fastboot 启动不能确认。该 Linux 类型入口不消耗已装系统尝试次数。macOS 暂停且入口可用时可停在该项等待选择，不承诺自动恢复。单有主机安装包不能保证此入口存在。

已有 ESP 的预检下限为更新安装器 128 MiB、重装 256 MiB、普通更新 320 MiB、恢复已暂存更新 4 MiB。发布新安装环境时可用空间还须严格大于四个部件总大小加 4 MiB。暂存实际文件和回退副本另有容量检查。

### 主机升级

保留原始 `WORK`，将 `UPDATE_WORK` 指向新空目录，`OUT` 为对应构建输出。预览后单独授权才可追加 `--execute`。更新不读取原始 backup.json，手动核实备份。

升级兼容的 `26C62` 系统时，`EFI/DARWIN/BOOT.BIN` 和 `EFI/DARWIN/VERSION` 必须来自同一次构建。安装器将内嵌 Project 的摘要记入 `project_sha256`。下次启动时，只读 `/System/Library/Extensions` 覆盖层提供 TurnipMetal。`piano-project-links` 迁移已知且未修改的旧启动脚本，保留用户定制文件。此路径保留 Data。授权写入前先确认预览是否涉及 System、Preboot 或 `boot_a`。

```sh
python3 tools/install update --serial "$SERIAL" --bundle /path/to/bundle-android-macos \
  --work "$UPDATE_WORK"
```

主机单独判断 System/Preboot、引导和 ESP 更新。需要时先发布完整的 17 项私有固件再替换 `BOOT.BIN`。传感器修复独立进行。主机优先只读采集 `persist.tar`、SoC 属性和 `rom.tar`，无 ROM 归档才回退到 `firmware/vendor/piano/sensors/`。固定清单共 66 条 ODM 与 vendor 记录，复数 `/odm/etc/sensors/config/json.lst`、`sns_reg_config` 与旧版单数 `/odm/etc/sensor/config/json_list` 有别。

即使引导载荷未变，执行升级也会检查 `EFI/UniXNU/piano-sensors.pack`。缺失或损坏时只读采集传感器注册表、SoC 属性和活动槽配置。主机采集失败时告警并保留 ESP 原文件。复数目录的配置默认与 `pins/stock-piano.toml` 中的 OS3 参考清单比对。仅对已校验的实时 `rom.tar`，遇到特定文件清单、长度或摘要差异时才自动报告并重试，仍检查路径、类型、大小和最终包。本地配置不会自动放宽。主机显式选项 `--allow-unpinned-rom-sensors` 只跳过参考清单匹配，正常采集 OS4 无需指定。

工作目录应放在仓库之外并限制访问。`resume` 在写入暂存包前会核对 `install-state.json` 中的 SHA-256，拒绝内容已变的文件和符号链接。安装器校验 ESP 上的两份临时文件后，先写入 SHA-256 校验文件，再替换包。修复时会把旧包保留为 `piano-sensors.pack.PREV`，直到回读校验通过。若写入中断，请保留现场文件供下次升级使用。没有校验文件且没有写入中断痕迹的旧包只能核对结构和必需路径。

RAM 环境的 `installer-device stock-probe` 报告槽位、逻辑分区映射、文件系统、无线分区和面板文件是否存在。`collect-sensors` 仅暂存允许的校准输入。`collect-stock` 在内存中暂存 17 项固件和 `COMPLETE`，`collect-owner` 另采集触控校准。明确的 CN 地区只读 `bd_p81.elf`，明确的非 CN 地区只读 `bd_p81gl.elf`。Global 选择逻辑只在主机用合成样本验证，未在 Global 设备实测。这些辅助命令不写闪存，也不构成设备操作授权。

System UUID 或 `root_code_sha256` 不同，或选择 `--reinstall-system`，才通过 RAM Linux blkstream 替换 System/Preboot。提交前检查元数据和位图，提交后核对超级块和块 0，不能据此宣称完整回读所有数据页。保留 Data、VM 和 LUN0 布局。不得降级。

**批准 `tools/install update --execute` 前检查空间。** 若预览要求替换 System，在主机执行 `df -B1 "$UPDATE_WORK"`，再对所选安装包执行 `stat -c %s "$OUT/bundle-android-macos/disk.sparse"`（按实际布局调整路径）。`$UPDATE_WORK` 所在文件系统的可用字节数必须**严格大于 `disk.sparse` 的逻辑大小加上暂存、备份及文件系统元数据开销**。无法确认余量就停止。安装器先写入 `PREPARED` 才检查空间。

引导匹配（`boot_a: unchanged`）即跳过试启动和刷写，即使替换了 System。Stage 0 或 UEFI 改变时可能要求 `re-hook required`，须有匹配 Android v4 内核。无 Android 的现有布局仅支持引导匹配的更新。仍可能需要修复 ESP 和标记槽位。

仅重建引导时，安装器在 RAM 试启 `uefi-esp.img`，180 秒定时返回引导程序。须由安装器确认六个 SDAM2 守卫字节清零，且互补双字节 ACK 置位 bit 7 并匹配本轮 1–127 随机数。之后才允许写 `boot_a` 并完整回读。`inspect`、USB 枚举或守卫清零本身均不能证明成功。

每次更新完成均请求 A 槽成功标记，可能修改 LUN4 `/dev/sde` GPT 属性和 CRC。检查警告和下次 Fastboot 槽位状态。出现 `/run/installer-hold` 严禁强制重启。另验最终冷启动。

更新中断时保留同一安装包、原菜单、`$UPDATE_WORK/update-backup/<timestamp>/`、日志与 `EFI/DARWIN/UPDATE.TXN`。用相同包重新预览 update，遵循事务证据检查，禁止旧 resume 或手改状态。替换 System 后可能保留新 ESP，超时可留下试启动菜单。boot_a 回读不符会尝试验证恢复，撕裂镜像可能需完整 `--android-backup`。不保证自动回滚或返回 Fastboot。

### 只重装 macOS

平板重装须有已保存的有效备份和兼容引导。确认后保留 Android/Linux，清空 macOS，旧载荷及其回退副本失效。主机则使用 `install --keep-android-linux`、原布局及匹配的原厂启动镜像，**只预览**。

```sh
python3 tools/install install --serial "$SERIAL" --bundle /path/to/bundle-android-macos \
  --work "$WORK" --layout android-macos --android-gib "$ANDROID_GIB" --keep-android-linux \
  --android-backup /path/to/matching-stock-triplet
```

## 恢复

### 备份放在哪

**平板 ESP。** 保留以下目录及校验文件。它们与主机工作目录不可互换。

- `EFI/DARWIN/{BOOT.BIN,VERSION,IDENTITY.BIN,UPDATE.TXN}` 是载荷、版本、身份和更新事务。`EFI/UniXNU/{UniXNU.efi,unixnu.toml,piano-sensors.pack}` 保存加载器、菜单和传感器包。
- `EFI/DARWIN/firmware/current/COMPLETE` 记录本代 17 项固件的实收长度与 SHA-256。保留整个目录和可用的 `previous/`，切勿混合两代文件或手改清单。`EFI/DARWIN/scan/{root-inventory.json,apple.trustcache,disk.json,recipe.toml}` 供同构建更新核验。
- `EFI/DARWIN/setup/{state.json,update/target.json,pending-installer.json}` 分别记录本机安装进度、已暂存的更新和待确认的安装器。`EFI/piano-installer/backup/` 保存本机恢复资料。

**主机。** 完整保存原始 `$WORK/backup`，含 `backup.json`、`table.txt`、`gpt.bin` 和 `android/{boot_a,init_boot_a,vendor_boot_a}.img`。doctor 使用其父目录。备份不含个人文件，须另存。摘要无法证明序列号、磁盘 GUID、受保护前缀、分区表或 Android 来源一致。 下表中安装文件相对 `$WORK`，升级备份相对 `$UPDATE_WORK`。

| 位置 | 内容 | 什么时候用 |
| --- | --- | --- |
| `backup/gpt.bin`、`backup/table.txt`、`backup/backup.json` | 安装前的分区表和它的记录 | 恢复 Android 时还原分区表 |
| `backup/current/` | 安装前 A 槽的 `boot_a.img`、`init_boot_a.img`、`vendor_boot_a.img` | 分区表还没改时回到原来的系统 |
| `backup/android/` | 原厂 Android 的这三个启动分区 | 恢复 Android；带 Android 形态在主机合成 `boot_a` |
| `install-state.json` | 安装做到了哪一步 | 安装中断后续跑 |
| `identity/IDENTITY.BIN` | 安装时为这台平板生成的 v2 身份（ECID、Wi‑Fi 地址/ROM、序列号和 MLB） | 记录；ESP 上的身份文件丢了时可以照它补回 |
| `update-backup/<时间>/` | 每次升级前的 `BOOT.BIN`、`VERSION`、`UniXNU.efi` 等 ESP 组件（以及发生变化时备份的旧 `boot_a.img`） | 升级以后出问题时对照、回退 |

### 平板开不了机

```sh
python3 tools/install inspect --serial "$SERIAL" --bundle /path/to/bundle-android-macos \
  --work "$WORK"
```

先记录槽位和分区表。启动菜单、macOS 健康检查和 Android A/B 标志是三个不同层次。若 Android 在 OTA 后黑屏，先核对 `vbmeta`、`vbmeta_system` 和 `super` 的版本。切换槽位、重刷 `boot_a` 或清空数据都无法单独修复系统分区与校验信息不一致的问题。

### 安装中途停下

平板只按已保存的模式、布局和地区继续。已暂存的本机更新须重新验证目标、文件、APFS 检查点和引导。缺件、需替换系统或检查失败时保留现场并转主机。

以下 resume 仅用于旧安装中断，须匹配设备、状态、包与 GPT，且 ESP、NVRAM 和系统传输前缀已验证完成。无法补做缺失的大文件传输。保留模式用 `--execute`，破坏性模式另需 `--erase-android`。严禁用于中断的更新。

```sh
python3 tools/install resume --serial "$SERIAL" --bundle /path/to/bundle-android-macos \
  --work "$WORK"
```

### 恢复 Android

请先阅读[恢复指南](RESTORE-ANDROID.md)，确认适用条件和手动恢复的限制。

**平板恢复会清空数据。** 须验证本机备份并完整比对现有 `init_boot_a` 和 `vendor_boot_a`，然后写回原厂 `boot_a`、恢复分区表并擦除 `metadata` 和 `userdata`。提前另存所有系统的个人文件。

**主机恢复。** 确认 Android A 后单独返回已解锁的引导程序 Fastboot 并再核序列号。以下只读预览不会擦除数据。直接用 `--installer-image` 会跳过安装包摘要校验，须独立验证该镜像。

```sh
python3 tools/install restore-android --serial "$SERIAL" --bundle "$OUT/bundle-android-macos" --backup "$WORK/backup"
```

核对原厂版本与完整备份后，另行授权并追加 `--erase-android` 才会清空 userdata 与 metadata，恢复原厂 GPT 和 A 槽三个镜像。不得改写 B 槽、super、vbmeta、dtbo、校准数据或重新锁定引导程序。

### 多系统切换

PianoStatus 的 Liquid Glass 控制中心分为概览、供电和硬件三页。概览可配置启动切换，供电显示功率和双电池，硬件显示 GPU。三页共用「下次启动」提示。

PianoStatus 经确认可请求一次启动。取消系统重启或重启报错后重开面板，若「下次启动」仍显示目标，点「取消」清除并复核。该操作不修改默认系统。UniXNU 默认进入 macOS。在倒计时内选 Android 会请求一次 Android 启动，活动槽位不变。Android 桌面可用后用 ADB 验证。

```sh
adb -s "$SERIAL" shell getprop ro.boot.slot_suffix
adb -s "$SERIAL" shell getprop sys.boot_completed
adb -s "$SERIAL" shell getprop ro.build.version.incremental
```

前两项应分别是 `_a`、`1`。记录第三项版本号，按版本留存备份。双启动期间请关闭自动 OTA，避免覆盖入口或更换活动槽。
