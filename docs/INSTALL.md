<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 安装、升级与恢复

[English](INSTALL.en.md)

本指南适用于小米平板 8 Pro（`piano`）。实测样机为 16 GB RAM、512 GB UFS、BOE 面板，使用 `android-macos` 布局。当前命令行仅支持预览全新安装和重装。已有系统可检查升级条件、中断记录和原厂恢复备份。

## 准备

按[快速上手](HOW-TO-START.md)准备主机和固件，按[构建说明](BUILD.md)生成安装包。USB 权限规则为 `tools/installer/70-piano-macos-installer.rules`。进入引导程序 Fastboot 后，把示例路径和序列号替换成本机实际值。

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

## 安装

下面的命令会连接 Fastboot 中的平板，临时启动 RAM 维护环境并预览布局。它不写分区，也不生成完整备份。请先保存工作。

```sh
python3 tools/install install --serial "$SERIAL" --bundle /path/to/bundle-android-macos \
  --work "$WORK" --layout android-macos --android-gib 16
```

检查本机磁盘容量、原厂保护分区、`userdata` 起点及分配方案。示例中 16 GiB 是 Android 数据区大小。**预览后停止，不要照抄计划中的擦除或刷写命令。**

样机的引导程序在传输约 21 GiB 稀疏系统盘时断连，旧流程在传输前已擦除数据。RAM 维护环境的 `blkstream` 流式写入当前仅接入 `tools/install update`（在已有 APFS 容器内替换 System 与 Preboot 卷），尚未接入全新安装与重装路径。安装器始终通过 Fastboot 在 RAM 中启动 v2 维护镜像。将其写入 `boot_a` 曾导致引导程序切槽。独立 v2 Stage 0 镜像的格式和回滚索引与原厂 v4 镜像不同，未在本机验证持久启动。

## 升级

保留原始 `WORK`，将 `UPDATE_WORK` 指向新空目录，`OUT` 为对应构建输出。预览后单独授权才可追加 `--execute`。更新不读取原始 backup.json，手动核实备份。

升级兼容的 `26C62` 系统时，`EFI/DARWIN/BOOT.BIN` 和 `EFI/DARWIN/VERSION` 必须来自同一次构建。安装器将内嵌 Project 的摘要记入 `project_sha256`。下次启动时，只读 `/System/Library/Extensions` 覆盖层提供 TurnipMetal。`piano-project-links` 迁移已知且未修改的旧启动脚本，保留用户定制文件。此路径保留 Data。授权写入前先确认预览是否涉及 System、Preboot 或 `boot_a`。

```sh
python3 tools/install update --serial "$SERIAL" --bundle /path/to/bundle-android-macos \
  --work "$UPDATE_WORK"
```

执行升级时，即使引导载荷未变，安装器也会检查 `EFI/UniXNU/piano-sensors.pack`。包缺失或损坏时，只读采集本机传感器注册表、SoC 属性和活动槽配置。采集失败时保留 ESP 原文件。`rom.tar` 和本地复数目录 `sensors` 的 ODM 配置都须匹配 `pins/stock-piano.toml` 中的 OS3.0.303.0.WPYCNXM 清单。对 OS4 等未验证的 ROM，显式指定 `--allow-unpinned-rom-sensors` 可跳过参考文件摘要和长度匹配，仍检查路径、大小上限和文件类型。

工作目录应放在仓库之外并限制访问。`resume` 在写入暂存包前会核对 `install-state.json` 中的 SHA-256，拒绝内容已变的文件和符号链接。安装器校验 ESP 上的两份临时文件后，先写入 SHA-256 校验文件，再替换包。修复时会把旧包保留为 `piano-sensors.pack.PREV`，直到回读校验通过。若写入中断，请保留现场文件供下次升级使用。没有校验文件且没有写入中断痕迹的旧包只能核对结构和必需路径。

RAM 环境的 `installer-device stock-probe` 报告槽位、逻辑分区映射、文件系统、无线分区和面板文件是否存在。`collect-sensors` 只在内存中暂存允许的校准输入。独立的 `collect-stock` 按 A 槽参考清单校验 17 项固件后暂存于内存，不选择尚未验证的国际版无线配置。这些辅助命令不写入闪存，也不构成操作设备的授权。

新事务分别判断两项。System UUID 或 `root_code_sha256` 不同，或选择 `--reinstall-system`，才通过 RAM Linux blkstream 替换 System/Preboot。提交前检查元数据和位图，提交后核对超级块和块 0，不能据此宣称完整回读所有数据页。保留 Data、VM 和 LUN0 布局。不得降级。

**批准 `tools/install update --execute` 前检查空间。** 若预览要求替换 System，在主机执行 `df -B1 "$UPDATE_WORK"`，再对所选安装包执行 `stat -c %s "$OUT/bundle-android-macos/disk.sparse"`（按实际布局调整路径）。`$UPDATE_WORK` 所在文件系统的可用字节数必须**严格大于 `disk.sparse` 的逻辑大小加上暂存、备份及文件系统元数据开销**。无法确认余量就停止。安装器先写入 `PREPARED` 才检查空间。

引导匹配（`boot_a: unchanged`）即跳过试启动和刷写，即使替换了 System。Stage 0 或 UEFI 改变时可能要求 `re-hook required`，须有匹配 Android v4 内核。无 Android 的现有布局仅支持引导匹配的更新。两项均不变时仅换 ESP 载荷，仍须检查槽位标记。

仅重建引导时，安装器在 RAM 试启 `uefi-esp.img`，180 秒定时返回引导程序。须由安装器确认六个 SDAM2 守卫字节清零，且互补双字节 ACK 置位 bit 7 并匹配本轮 1–127 随机数。之后才允许写 boot_a 并完整回读。`inspect`、USB 枚举或守卫清零本身均不能证明成功。

每次更新完成均请求 A 槽成功标记，可能修改 LUN4 `/dev/sde` GPT 属性和 CRC。检查警告和下次 Fastboot 槽位状态。出现 `/run/installer-hold` 严禁强制重启。另验最终冷启动。

更新中断时保留同一安装包、原菜单、`$UPDATE_WORK/update-backup/<timestamp>/`、日志与 `EFI/DARWIN/UPDATE.TXN`。用相同包重新预览 update，遵循事务证据检查，禁止旧 resume 或手改状态。替换 System 后可能保留新 ESP，超时可留下试启动菜单。boot_a 回读不符会尝试验证恢复，撕裂镜像可能需完整 `--android-backup`。不保证自动回滚或返回 Fastboot。

### 只重装 macOS

使用 `install --keep-android-linux`、原布局和同版本原厂启动镜像目录预览。此路径同样需要传输系统盘，当前只提供预览。

```sh
python3 tools/install install --serial "$SERIAL" --bundle /path/to/bundle-android-macos \
  --work "$WORK" --layout android-macos --android-gib "$ANDROID_GIB" --keep-android-linux \
  --android-backup /path/to/matching-stock-triplet
```

## 恢复

### 备份放在哪

完整保存原始 `$WORK/backup`，含 `backup.json`、`table.txt`、`gpt.bin` 和 `android/{boot_a,init_boot_a,vendor_boot_a}.img`。doctor 使用其父目录。备份不含个人文件，须另存。摘要无法证明序列号、磁盘 GUID、受保护前缀、分区表或 Android 来源一致。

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

以下 resume 仅用于旧安装中断，须匹配设备、状态、包与 GPT，且 ESP、NVRAM 和系统传输前缀已验证完成。无法补做缺失的大文件传输。保留模式用 `--execute`，破坏性模式另需 `--erase-android`。严禁用于中断的更新。

```sh
python3 tools/install resume --serial "$SERIAL" --bundle /path/to/bundle-android-macos \
  --work "$WORK"
```

### 恢复 Android

确认 Android A 后单独返回已解锁的引导程序 Fastboot 并再核序列号。以下只读预览不会擦除数据。直接用 `--installer-image` 会跳过安装包摘要校验，须独立验证该镜像。

```sh
python3 tools/install restore-android --serial "$SERIAL" --bundle "$OUT/bundle-android-macos" --backup "$WORK/backup"
```

核对原厂版本与完整备份后，另行授权并追加 `--erase-android` 才会清空 userdata 与 metadata，恢复原厂 GPT 和 A 槽三个镜像。不得改写 B 槽、super、vbmeta、dtbo、校准数据或重新锁定引导程序。

### 多系统切换

UniXNU 默认进入 macOS。在倒计时内选 Android 会请求一次 Android 启动，活动槽位不变。Android 桌面可用后用 ADB 验证。

```sh
adb -s "$SERIAL" shell getprop ro.boot.slot_suffix
adb -s "$SERIAL" shell getprop sys.boot_completed
adb -s "$SERIAL" shell getprop ro.build.version.incremental
```

前两项应分别是 `_a`、`1`。记录第三项版本号，按版本留存备份。双启动期间请关闭自动 OTA，避免覆盖入口或更换活动槽。
