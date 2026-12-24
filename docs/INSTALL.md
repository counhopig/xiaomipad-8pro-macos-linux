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

保留原安装目录，另设新的 `WORK`。用相同布局构建新包，先预览。

```sh
python3 tools/install update --serial "$SERIAL" --bundle /path/to/bundle-android-macos \
  --work "$WORK"
```

预览会读取平板上当前的 APFS 容器，比对 System 卷 UUID 和程序标识（`root_code_sha256`），并确认是否需要替换系统卷或重写 `boot_a`。若系统卷一致，追加 `--execute` 仅更新 ESP 启动文件；若升级到新版本 macOS（例如 `26C5035r -> 26C62`，或主动指定 `--reinstall-system` 修复系统），安装器会在 RAM 维护环境内通过 `blkstream` 将新 System 和 Preboot 卷写入空闲块、清页缓存回读校验后再提交新 APFS checkpoint，并完整保留 Data、VM、原有账号、分区表和启动菜单配置（`BOOT.PREV.BIN` 因对应旧系统会被移除）。升级全程由 `UPDATE.TXN` 事务状态机跟踪，记录并校验 `original_esp` 摘要与 APFS 检查点 `xid`/描述符块/超级块 SHA-256（提交后回读通过才记为 `SYSTEM_COMMITTED`）；遇到中断或试启动失败时按事务回滚 ESP（并在涉及重写 `boot_a` 时完成闭环回读校验）后才清除 `UPDATE.TXN`。注意不要跨版本降级到更早的 macOS，因为新版 macOS 使用过的 Data 卷未必兼容旧系统。

如果 Stage 0 或板级 UEFI 变化，更新还会备份并重新合成含 Android 内核的 v4 `boot_a`。若检测到断电导致的撕裂 `boot_a`，预览会明确报告并仅在提供完整 `--android-backup` 时允许 `--execute` 恢复。没有 Android 的布局只能在无需重写 `boot_a` 时更新 ESP。试启动临时运行包中的 `uefi-esp.img`，检查 PMIC SDAM2 的六个计数字节是否全部清零。写入后会对整个 `boot_a` 回读校验，并经 `boot_slot.py` 在 `/dev/sde` GPT 中安全标记 A 槽成功（远端扇区经 `umask 077` 暂存在 `/run` 并校验长度与 SHA-256，若回滚无法确认则写入 `/run/installer-hold` 阻止 RAM 安装器重启）。RAM 试启动和哈希相符都不能单独证明最终镜像能冷启动。请分别验证 macOS、Android 和 A 槽状态。

### 只重装 macOS

使用 `install --keep-android-linux`、原布局和同版本原厂启动镜像目录预览。此路径同样需要传输系统盘，当前只提供预览。

```sh
python3 tools/install install --serial "$SERIAL" --bundle /path/to/bundle-android-macos \
  --work "$WORK" --layout android-macos --keep-android-linux \
  --android-backup /path/to/matching-stock-triplet
```

## 恢复

### 备份放在哪

下表说明旧安装工作目录及升级备份的用途。预览不会生成这些备份。请将整个工作目录保存在电脑上，避免将设备身份文件或镜像公开。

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

保留原安装包、`WORK` 和日志。先预览 `resume`，确认分区表、设备和安装包与保存的计划一致。安装器拒绝重放未完成的大镜像传输，也会拒绝写入独立 v2 `boot_a`。只有保存的进度表明系统盘传输已完成时，才可核对后续步骤。原来的全新安装沿用 `--erase-android`，保留 Android 的重装沿用 `--execute`。不要手动修改进度文件。

```sh
python3 tools/install resume --serial "$SERIAL" --bundle /path/to/bundle-android-macos \
  --work "$WORK"
```

### 恢复 Android

下面预览恢复操作。恢复会清空 `userdata` 和 `metadata`、恢复 GPT 并写回原厂启动三件套（若备份的 GPT 已含 macOS 分区，则由 `layout.stock()` 重建原厂分区表以归还完整 `userdata` 容量并保留十六进制分区属性标志）。只有确认序列号、磁盘 GUID、原厂 GPT、启动三件套及当前系统版本均匹配后，才可追加 `--erase-android`。校验长度和摘要无法确认备份与当前 OTA 版本兼容。恢复不会还原 `super`、`vbmeta`、`vbmeta_system` 或 `dtbo`。

```sh
python3 tools/install restore-android --serial "$SERIAL" \
  --installer-image /path/to/installer.img --backup /path/to/original-work/backup
```

### 多系统切换

UniXNU 默认进入 macOS。在倒计时内选 Android 会请求一次 Android 启动，活动槽位不变。Android 桌面可用后用 ADB 验证。

```sh
adb -s "$SERIAL" shell getprop ro.boot.slot_suffix
adb -s "$SERIAL" shell getprop sys.boot_completed
adb -s "$SERIAL" shell getprop ro.build.version.incremental
```

前两项应分别是 `_a`、`1`。记录第三项版本号，按版本留存备份。双启动期间请关闭自动 OTA，避免覆盖入口或更换活动槽。
