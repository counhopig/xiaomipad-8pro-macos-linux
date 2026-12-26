<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 小米平板 8 Pro（`piano`）Fail-Closed Agent 安装运行手册

[English](INSTALL-RUNBOOK.en.md)

本手册面向 AI Agent（DeepSeek、Codex、Claude Code 等），用于在 **`main` 稳定发行路径（Native Metal V2，`--persistent-data --esp --reset-after 0`）** 下安全引导新手完成预检、备份核验、构建打包、布局预览、升级与恢复。所有命令与阈值以当前仓库代码（`v1.3.3`）为准。

## 范围与不变量

- **唯一允许路径**：`main` 稳定版，默认启用 Native Metal V2（`sm8750-metal-v2=1 piano-metal-v2-ws=1`），由 `tools/build bundle` 固定传入 `--esp --persistent-data --reset-after 0`。
- **主机要求**：`x86_64` Linux（或 Windows 11 + WSL2 + `usbipd`）、Python 3.12+、Docker、`/dev/kvm`、输出目录独立于仓库且剩余空间 `>= 75 GiB`（已有 `desktop/volumes/disk.img` 复用重建需 `>= 25 GiB`）。
- **当前安装器边界（`v1.3.3`）**：`tools/install install` 与 `--keep-android-linux` 重装为**只读预览**（小米 ABL 曾在大体积稀疏刷写时断连）；`tools/install update --execute` 支持 ESP 更新与已装系统的 `blkstream` 在线升级（保留 `Data` 卷，受 `UPDATE.TXN` 事务保护）；`tools/install restore-android --erase-android` 用于恢复原厂 Android。

## 硬停止条件（Hard Stops）

以下任意一条被触发时，Agent **必须立即停止**，不得尝试变通方案：

1. **禁止修改仓库源码或补丁脚本**：安装或排查过程中不得编辑 `tools/`、`drivers/`、`kernel/` 或 `boards/`。
2. **禁止跳过校验与试启动**：不得绕过备份、SHA-256 校验、GPT 检查、实时 FDT 内存图校验或 RAM UEFI 试启动健康检查（PMIC SDAM2 六字节清零）。
3. **禁止在未满足双条件前刷写 `boot_a`**：只有 RAM 试启动健康检查通过 **且** 原厂双备份（`backup/gpt.bin` 与 `backup/android/{boot_a,init_boot_a,vendor_boot_a}.img`）均匹配 `backup.json` SHA-256 时，才允许进入持久写入阶段。
4. **禁止参数错配**：不得在 256 GB 机型传入 `--disk-gib 512`；不得在日常构建中省略 `--reset-after 0`（`tools/build bundle` 自动设置）；不得读取、打印或打包 `mipps_keys_local.h` 及任何密钥文件。
5. **失败即停并导出脱敏诊断包**：任意命令非零退出或不变量不匹配时，立即执行 `python3 tools/piano-doctor.py --collect-logs piano-doctor-logs.zip --work-dir "$WORK"` 并向用户汇报，停止猜测性重试。

## 容量与参数速查表

数据来自 `tools/installer/layout.py` 与 `boards/piano/board.toml`（4096 字节逻辑扇区，`--layout android-macos`）：

| 机型规格 | 构建参数 | 总扇区数 | 推荐 Android 分配 | `macos_esp` / `macos_nvram` | `macos` 分区约值 |
| --- | --- | --- | --- | --- | --- |
| 256 GB UFS | `--disk-gib 256` | `60817408` | `--android-gib 16` | `1 GiB` / `8 MiB` | `201.13 GiB` |
| 512 GB UFS | `--disk-gib 512` | `124552192` | `--android-gib 16` | `1 GiB` / `8 MiB` | `444.26 GiB` |

> 若目标设备实际扇区数不同，使用 `--disk-sectors <N>` 覆盖 `--disk-gib`。`tools/install` 以目标 GPT 实时扇区数为准。

## 状态机流程（Phase 0 → Phase 6）

### Phase 0：宿主机、输入与设备预检

- **前置条件**：已克隆仓库 `main` 分支，外部 `--inputs`、`--output` 与 `--work` 均在仓库目录之外。
- **执行命令**：
  ```sh
  export SERIAL=YOUR_FASTBOOT_SERIAL
  export INPUTS=/path/to/inputs
  export OUT=/path/to/out-piano
  export WORK=/path/to/install-piano
  python3 tools/piano-doctor.py --inputs "$INPUTS" --output "$OUT" --work-dir "$WORK" --json
  ```
- **人工操作**：将平板进入引导程序 Fastboot（或开机 Android 并打开 USB 调试）。WSL2 用户须先在 Windows 管理员 PowerShell 通过 `usbipd` 挂载 USB 设备。
- **后置条件**：退出码为 `0`；**Fastboot 模式**（Phase 3–5 必需）下须满足 `detected.product == "piano"`、`detected.unlocked == true`、`detected.slot == "a"` 并记下 `detected.disk_gib`（`256` 或 `512`）；**ADB 模式**（仅用于 Phase 1 确认 Android A 已启动）下 `detected.product == "piano"`、`detected.slot == "a"`，此时 `detected.unlocked == null` 属正常（解锁状态仅在引导程序 Fastboot 读取）。
- **失败处理**：退出码非 `0` 时停止，执行 `python3 tools/piano-doctor.py --collect-logs piano-doctor-logs.zip --work-dir "$WORK"` 并汇报全部 `[ERR-...]` 错误码与 `action`。

### Phase 1：原厂备份与双重 SHA-256 核验

- **前置条件**：Phase 0 通过；Android A 槽已验证可完整启动（`ro.boot.slot_suffix=_a`、`sys.boot_completed=1`），记录 `ro.build.version.incremental`。
- **执行命令**：
  ```sh
  adb -s "$SERIAL" shell getprop ro.boot.slot_suffix
  adb -s "$SERIAL" shell getprop sys.boot_completed
  adb -s "$SERIAL" shell getprop ro.build.version.incremental
  python3 tools/piano-doctor.py --work-dir "$WORK" --no-device
  ```
- **人工操作**：确认 `$WORK/backup/` 下保存有与当前 Android 版本匹配的原厂 `gpt.bin`、`table.txt`、`backup.json` 以及 `backup/android/{boot_a,init_boot_a,vendor_boot_a}.img`（个人文件请另行备份）。全新安装预览不会自动生成全盘备份。
- **后置条件**：`piano-doctor.py` 输出 `[OK-BACKUP-VERIFIED]`（`backup.json`、`gpt.bin` 与三件套镜像 SHA-256 全部一致）；升级场景下另行确认原安装目录未被覆盖。
- **失败处理**：缺少或校验失败时停止，严禁进入任何持久写入步骤；采集脱敏诊断包并等待用户补齐原厂备份。

### Phase 2：稳定构建与安装包打包校验

- **前置条件**：Phase 0–1 通过；`DISK_GIB` 已精确设定为 `256` 或 `512`（严禁混用）。
- **执行命令**：
  ```sh
  export DISK_GIB=512   # 256 GB 机型必须改为 256
  python3 tools/build bundle --dry-run \
    --inputs "$INPUTS" --output "$OUT" \
    --layout android-macos --disk-gib "$DISK_GIB" --android-gib 16
  python3 tools/build bundle \
    --inputs "$INPUTS" --output "$OUT" \
    --layout android-macos --disk-gib "$DISK_GIB" --android-gib 16
  ```
- **人工操作**：无（全程不连接平板）。构建默认固定传入 `--esp --persistent-data --reset-after 0` 并启用 Native Metal V2。
- **后置条件**：生成 `$OUT/bundle-android-macos/install.json`、`VERSION`、`BOOT.BIN`、`esp.fat`、`disk.sparse`、`disk-header.sparse`、`stage0.bin` 与 `uefi-esp.img`。
- **失败处理**：检查 `preflight.py` 报告的缺失依赖/空间/Apple 输入摘要；若失败立即收集日志停止，不得修改构建脚本绕过校验。

### Phase 3：分区布局预览与操作员确认

- **前置条件**：Phase 2 安装包已生成；平板处于引导程序 Fastboot（`is-userspace: no`、`current-slot: a`）。
- **执行命令**：
  ```sh
  python3 tools/install inspect --serial "$SERIAL" \
    --bundle "$OUT/bundle-android-macos" --work "$WORK"
  python3 tools/install install --serial "$SERIAL" \
    --bundle "$OUT/bundle-android-macos" --work "$WORK" \
    --layout android-macos --android-gib 16
  ```
- **人工操作**：向用户展示预览中的分区表（前 33 个原厂保护分区不变，`userdata` 起点与大小、`macos_esp`、`macos_nvram`、`macos` 容量），确认设备序列号与数据影响。
- **后置条件**：预览安全返回 Fastboot 且未执行任何存储写入。**全新安装与 `--keep-android-linux` 重装在此停止**，不得照抄预览输出中的 `erase`/`flash` 单条命令。
- **失败处理**：出现 `GPT`、`FDT` 或容量不匹配时停止，导出诊断包并核对 `--disk-gib` / `--disk-sectors`。

### Phase 4：已有系统升级写入与 RAM 试启动

- **前置条件**：**仅适用于已安装 macOS 的设备升级（`tools/install update`）**；Phase 0–3 全部通过，`$UPDATE_WORK` 须为**新建的独立空目录**（与 Phase 1 存放原厂备份的 `$WORK` 目录分离），且**不得跨版本降级**。
- **执行命令**：
  ```sh
  export UPDATE_WORK=/path/to/update-piano
  # 1) 先执行只读升级预览，核对 System/Preboot/boot_a 变化
  python3 tools/install update --serial "$SERIAL" \
    --bundle "$OUT/bundle-android-macos" --work "$UPDATE_WORK"
  # 2) 获用户明确确认后，再执行升级（内部自动执行 blkstream 与 RAM UEFI 试启动）
  python3 tools/install update --serial "$SERIAL" \
    --bundle "$OUT/bundle-android-macos" --work "$UPDATE_WORK" --execute
  ```
- **人工操作**：升级过程中请保持 USB 连接不断电。WSL2 下每次维护重启后若 USB 断开，需立即在 Windows 管理员 PowerShell 重新 `usbipd attach`。**首次启动进入 macOS 可能需要 5–6 分钟，切勿强行断电或长按重启。**
- **后置条件**：若涉及 System/Preboot 替换，`blkstream` 写入后已完成清页缓存 SHA-256 回读并记录 `SYSTEM_COMMITTED`；若涉及 Stage 0 / UEFI 变更，RAM UEFI 试启动已自动运行并等待用户设备回传。
- **失败处理**：立即停止；保留 `$UPDATE_WORK`、`update-backup/` 与 ESP 上的 `UPDATE.TXN`，执行 `--collect-logs` 导出诊断包。若中断在已装系统，先用 `tools/install inspect` 核对状态，严禁手动编辑 `UPDATE.TXN` 或 `install-state.json`。

### Phase 5：健康检查与持久 `boot_a` 写入

- **前置条件**：Phase 4 中 RAM UEFI 试启动已确认 PMIC SDAM2 六字节保护计数全部清零，且 `backup/backup.json` 校验通过。
- **执行命令**：该步骤由 `tools/install update --execute` 自动门控执行（无独立跳过开关）。若需复核升级中断状态：
  ```sh
  python3 tools/install inspect --serial "$SERIAL" \
    --bundle "$OUT/bundle-android-macos" --work "$WORK"
  ```
- **人工操作**：确认终端报告 `boot_a` 全量 SHA-256 回读一致且已标记 A 槽成功（或确认 `boot_a` 未变化且仅更新了 ESP）。
- **后置条件**：`UPDATE.TXN` 已清除，平板已从内置存储自动重启进入 macOS；保留 `$UPDATE_WORK/update-backup/` 与原厂备份。
- **失败处理**：若 `boot_a` 回读不一致，安装器自动尝试回滚原 `boot_a` 并在失败时停在 Fastboot；按终端提示的备份路径执行核查，严禁盲目重启或覆盖备份。

### Phase 6：双系统冷启验证与原厂恢复参考

- **前置条件**：Phase 5 完成并已冷启动。
- **执行命令**：
  ```sh
  # 在 macOS 终端或通过 ADB（进入 Android 后）逐项验证
  adb -s "$SERIAL" shell getprop ro.boot.slot_suffix
  adb -s "$SERIAL" shell getprop sys.boot_completed
  # 需要恢复原厂 Android 时，先运行只读预览（会清空 userdata 与 metadata）：
  python3 tools/install restore-android --serial "$SERIAL" \
    --installer-image "$OUT/ram-installer/installer.img" \
    --backup /path/to/original-work/backup
  ```
- **人工操作**：确认 macOS 冷启直达桌面且触控、Wi-Fi、蓝牙正常（首次登录后立即修改默认密码 `admin`）；重启在 UniXNU 菜单选择一次 Android，确认正常进入桌面且 `ro.boot.slot_suffix=_a`、`sys.boot_completed=1`。
- **后置条件**：macOS 与 Android A 双系统均完成独立冷启验证；完整备份已离线妥善保存。
- **失败处理**：若 Android 无法启动或系统异常，保留当前备份与日志，先参考[安装与恢复](INSTALL.md)执行 `inspect` 与版本核对；确认原厂备份匹配当前 OTA 版本后再追加 `--erase-android` 执行恢复。

## 相关文档

- [新手快速入门](QUICKSTART.md)
- [构建说明](BUILD.md)
- [安装、升级与恢复](INSTALL.md)
- [安装检查表](AGENT-INSTALL.md)
