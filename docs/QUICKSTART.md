<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 小米平板 8 Pro（`piano`）新手 3 分钟快速入门

[English](QUICKSTART.en.md)

本页只介绍 **`main` 稳定发行路径（Native Metal V2，`--persistent-data --esp --reset-after 0`）**，帮助你快速了解安全流程、准备条件、常见预期与 1 分钟恢复方法。完整命令与原理见[构建说明](BUILD.md)、[安装与恢复](INSTALL.md)和[Agent 安装运行手册](INSTALL-RUNBOOK.md)。

## 安全安装流程图

```mermaid
flowchart LR
  S1["1. 解锁 BL"] --> S2["2. 原厂双备份"]
  S2 --> S3["3. 分区规划"]
  S3 --> S4["4. 构建与校验"]
  S4 --> S5["5. 内存试启动"]
  S5 --> S6["6. 永久双系统"]
  S5 -. "未通过检查：原厂 boot_a 未改" .-> R1["安全回退 Fastboot"]
```

> **重要说明（`v1.3.3`）**：当前 `tools/install install` 与重装命令为**只读预览模式**（小米 ABL 曾在大体积刷写时断连）；已有系统的升级使用 `tools/install update --execute`（内置 `blkstream` 在线升级并保留 Data 卷）。

## 前置条件与容量速查表

- **主机**：`x86_64` Linux（或 Windows 11 + WSL2）、建议 8 核以上 CPU / 16 GiB 以上内存、外部构建目录剩余空间 **>= 75 GiB**（已有系统盘复用重建 >= 25 GiB）、Docker、`/dev/kvm`、`fastboot` 与 `adb`。
- **平板**：小米平板 8 Pro（`piano`），Bootloader 已解锁，活动槽位为 **A 槽**且 Android A 可正常启动。
- **一键预检**：运行 `python3 tools/piano-doctor.py --inputs /path/to/inputs --output /path/to/out-piano --work-dir /path/to/install-piano`。

| 机型规格 | 构建参数 | 总扇区数（4096 B） | 推荐 Android 分配 | `macos_esp` / `macos_nvram` | `macos` 分区约值 |
| --- | --- | --- | --- | --- | --- |
| 256 GB UFS | `--disk-gib 256` | `60817408` | `--android-gib 16` | `1 GiB` / `8 MiB` | `201.13 GiB` |
| 512 GB UFS | `--disk-gib 512` | `124552192` | `--android-gib 16` | `1 GiB` / `8 MiB` | `444.26 GiB` |

## Windows 11 + WSL2 实用清单

1. **Docker 与磁盘**：在 WSL2 内启用 Docker 并把当前用户加入 `docker` 组；把 `--output` 放在 WSL2 ext4 磁盘（不要放在 `/mnt/c` 或 `/tmp`），预留至少 75 GiB 空间。
2. **USB 直通（`usbipd`）**：在 Windows 管理员 PowerShell 中运行 `usbipd list`、`usbipd bind --busid <BUSID>`、`usbipd attach --wsl --busid <BUSID>`。
3. **重启后重新挂载**：每次进入 Fastboot 或 RAM 维护环境导致 USB 重枚举后，如 WSL2 内看不到设备，请重新执行 `usbipd attach --wsl --busid <BUSID>`。

## 实机常见预期

- **首次启动较慢**：首次进入 macOS 桌面可能需要 **5–6 分钟**，期间请勿强行断电或长按重启。
- **触控笔限制**：当前版本**不支持手写笔**，其余触控、官方悬浮键盘盖（最多 3 指手势）、Wi-Fi、蓝牙、四扬声器与 120 Hz 显示均已实测可用。
- **偶发冷启看门狗复位**：电池冷启动时偶发一次看门狗复位属于正常保护行为，设备会自动重新引导。
- **默认账户**：全新系统盘默认管理员账号与密码均为 `admin`（自动登录），首次进入桌面后请立即在「系统设置 → 用户与群组」修改密码。

## 1 分钟恢复原厂 Android

如果不再使用双系统，或需要恢复到原厂分区布局（**会清空 `userdata` 与 `metadata`**，请先确认备份与当前 Android OTA 版本一致）：

```sh
# 1. 先执行只读预览，核对序列号、GPT 与原厂三件套路径
python3 tools/install restore-android --serial YOUR_FASTBOOT_SERIAL \
  --installer-image /path/to/out-piano/ram-installer/installer.img \
  --backup /path/to/original-work/backup

# 2. 确认无误后再追加 --erase-android 执行恢复
python3 tools/install restore-android --serial YOUR_FASTBOOT_SERIAL \
  --installer-image /path/to/out-piano/ram-installer/installer.img \
  --backup /path/to/original-work/backup --erase-android
```

## 延伸阅读

- [Agent Fail-Closed 安装运行手册](INSTALL-RUNBOOK.md)
- [完整快速上手指南（How to Start）](HOW-TO-START.md)
- [构建说明](BUILD.md)
- [安装、升级与恢复](INSTALL.md)
