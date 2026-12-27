<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1 -->
# 小米平板 8 Pro（`piano`）Fail-Closed Agent 安装运行手册

[English](INSTALL-RUNBOOK.en.md)

`PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1` 限指定原创和无其他许可的独立原创，组合发布须同时满足非商业、禁止捕获和全部其他适用条款。上游逐文件 SPDX 和配套声明优先。仅使用获准工具，如 DeepSeek、Codex 或 Gemini。排除 Anthropic 和 Claude。

## 范围与不变量

- 仅对明确授权的设备、操作和数据范围执行。每次切换模式重新核对序列号，不得修改代码、绕开校验或自行切槽。
- x86_64 Linux · Python 3.12+ · Docker · KVM (rw) · file · adb · fastboot · 75 GiB (25 GiB cached disk) + 8 GiB (uncached Docker).
- **当前安装器边界**：`tools/install install` 与 `--keep-android-linux` 重装为**只读预览**（小米 ABL 曾在大体积稀疏刷写时断连）；`tools/install update --execute` 支持 ESP 更新与已装系统的 `blkstream` 在线升级（保留 `Data` 卷，受 `UPDATE.TXN` 事务保护）；`tools/install restore-android --erase-android` 用于恢复原厂 Android。

## 硬停止条件（Hard Stops）

以下任意一条被触发时，Agent **必须立即停止**，不得尝试变通方案：

1. **禁止修改仓库源码或补丁脚本**：安装或排查过程中不得编辑 `tools/`、`drivers/`、`kernel/` 或 `boards/`。
2. 仅用无密钥输入。不得打开、复制、散列、收集或上传 MiPPS 头文件及私有产物。
3. 任何失败或不一致都须停止。保留失败的 JSON 和日志。另生成诊断包，分享前人工脱敏。
4. 使用仓库外绝对路径和新文件名。Phase 4 前用 `WORK`，更新期间用 `UPDATE_WORK`。

```sh
python3 tools/piano-doctor.py --inputs "$INPUTS" --output "$OUT" --work-dir "$WORK" --collect-logs "$OUT/doctor-$(date -u +%Y%m%dT%H%M%SZ).zip"
```

## 容量与参数速查表

数据来自 `tools/installer/layout.py` 与 `boards/piano/board.toml`（4096 字节逻辑扇区，`--layout android-macos`）：

| 机型规格 | 构建参数 | 总扇区数 | 推荐 Android 分配 | `macos_esp` / `macos_nvram` | `macos` 分区约值 |
| --- | --- | --- | --- | --- | --- |
| 256 GB UFS | `--disk-gib 256` | `60817408` | `--android-gib 16` | `1 GiB` / `8 MiB` | `201.13 GiB` |
| 512 GB UFS | `--disk-gib 512` | `124552192` | `--android-gib 16` | `1 GiB` / `8 MiB` | `444.26 GiB` |

ADB 容量档位仅供估计。冲突或未知时按 Phase 2 实测。

## 状态机流程（Phase 0 → Phase 6）

### Phase 0：宿主机、输入与设备预检

- **前置条件**：已检出干净的 1.4.0 源码，输入目录不含密钥，外部 `--inputs`、`--output` 与 `--work` 均在仓库目录之外。 首次构建必须备齐 `piano-firmware/` 下的 Adreno830 和 WCN7860 固件。请用 `tools/piano-doctor.py` 检查，JSON 中的 `feat/turnipmetal` 是图形构建流程标识。
- **执行命令**：
  ```sh
  export SERIAL=YOUR_FASTBOOT_SERIAL
  export INPUTS=/path/to/inputs
  export OUT=/path/to/out-piano
  export WORK=/path/to/install-piano
  python3 tools/piano-doctor.py --inputs "$INPUTS" --output "$OUT" --work-dir "$WORK" --json
  ```
只接一台设备。doctor 自动探测，不接受 `--serial`。先用 `fastboot devices` 单独核对序列号。确认 product=piano、unlocked=yes、is-userspace=no、current-slot=a，检查成功、可启动及重试标志。核实必需 GPU 和 Wi-Fi 固件。退出 0 仍可含 WARN-DEV-NONE、WARN-WSL-USB、WARN-BACKUP-MISSING 或 WARN-DEV-STORAGE，对应条件未核实不得通过。

**WSL2。** 在 Linux 主目录下的 ext4 文件系统构建，源码、输入和输出均不要放在 `/mnt/c`。保持 WSL 运行，在 Windows 管理员 PowerShell 中运行 `usbipd list`，确认平板后依次执行 `usbipd bind --busid <BUSID>` 和 `usbipd attach --wsl --busid <BUSID>`。每次重启进入 Fastboot、ADB 或 RAM 安装器后重新列出设备，若已取消共享则重新绑定，若已断开则用当前总线 ID 重新挂接。在 WSL 内按模式用 `fastboot devices` 或 `adb devices` 复核序列号，身份不符立即停止。

### Phase 1：原厂备份与双重 SHA-256 核验

启动 Android A，复核 ADB 序列号和授权。确认 `_a`、`1` 与原厂版本。此阶段只验证已有备份，doctor、inspect 和预览不会创建完整备份。
- **执行命令**：
  ```sh
  adb -s "$SERIAL" shell getprop ro.boot.slot_suffix
  adb -s "$SERIAL" shell getprop sys.boot_completed
  adb -s "$SERIAL" shell getprop ro.build.version.incremental
  python3 tools/piano-doctor.py --work-dir "$WORK" --no-device
  ```
完整保存原始 `$WORK/backup`，含 `backup.json`、`table.txt`、`gpt.bin` 和 `android/{boot_a,init_boot_a,vendor_boot_a}.img`。doctor 使用其父目录。备份不含个人文件，须另存。摘要无法证明序列号、磁盘 GUID、受保护前缀、分区表或 Android 来源一致。

必须看到 `OK-BACKUP-VERIFIED`。返回已解锁的 Fastboot A 槽并复核序列号。

### Phase 2：TurnipMetal 构建与安装包打包校验

- **前置条件**：Phase 0–1 通过。若 Fastboot 已识别容量，将 `DISK_SECTORS` 设为 Phase 0 对应的 `detected.disk_sectors`。
- **容量未知时**。Fastboot 仅在 `userdata` 字节长度精确匹配原厂值 `0x36893fb000` 或 `0x73517fb000` 时识别 256 GB 或 512 GB。512 GB 设备分给 Android 192 GiB 时报告 `0x3000000000`。遇到 `WARN-DEV-STORAGE` 时保留空值，先用 `--installer-image` 在 RAM 中读取整盘扇区数再打包。ADB 按整盘大小识别。 请核对序列号，切回已解锁的 A 槽引导程序 Fastboot，执行以下只读检查。
  ```sh
  python3 tools/installer-build --inputs "$INPUTS" --output "$OUT/ram-installer" &&
    python3 tools/install inspect --serial "$SERIAL" \
      --installer-image "$OUT/ram-installer/installer.img" --work "$WORK"
  ```
  确认检查成功并返回 Fastboot。将 `DISK_SECTORS` 设为输出 `Disk: N sectors` 中的正整数 `N`（每扇区 4096 字节）。若缺少扇区数、与已知容量不符或 GPT、实时 FDT 校验失败，立即停止。严禁按缩小后的 `userdata` 推断整盘容量。
- **Android 空间**。在同一终端设置 `ANDROID_GIB`。新布局按已确认的方案分配，最少 16 GiB。已有双系统必须按实测 GPT 中 Android `userdata` 的实际 GiB 数填写，无法确定时停止。验证和安装沿用同一数值。
- **按已核实的扇区数构建**：
  ```sh
  (
    set -e
    case "$ANDROID_GIB" in ''|*[!0-9]*|0*) exit 1 ;; esac
    test "$ANDROID_GIB" -ge 16
    case "$DISK_SECTORS" in ''|*[!0-9]*|0*) exit 1 ;; esac
    python3 tools/build bundle --dry-run \
      --inputs "$INPUTS" --output "$OUT" \
      --layout android-macos --disk-sectors "$DISK_SECTORS" --android-gib "$ANDROID_GIB"
    python3 tools/build bundle \
      --inputs "$INPUTS" --output "$OUT" \
      --layout android-macos --disk-sectors "$DISK_SECTORS" --android-gib "$ANDROID_GIB"
    test -d "$OUT/graphics/TurnipMetal.bundle"
    test -s "$OUT/graphics/TurnipMetal.bundle/Contents/MacOS/TurnipMetal"
    test -s "$OUT/graphics/TurnipMetal.bundle/Contents/Resources/libAdrenoCompiler.dylib"
    python3 tools/build-support/release_manifest.py verify "$OUT/bundle-android-macos"
  )
  ```
bundle 内部为 desktop 设置 `--esp --persistent-data --reset-after 0`，不要直接传入这些参数或 `--boot-arg`。检查 REVISION、JSON VERSION、BUILD-MANIFEST.json 及独立的格式 2 install.json。verify 仅核对所列文件，不证明来源或额外文件。SHA256SUMS 需选配。

### Phase 3：分区布局预览与操作员确认

先检查身份、GPT、实时 FDT 和磁盘扇区数。现有系统升级直接进入 Phase 4。

```sh
python3 tools/install inspect --serial "$SERIAL" --bundle "$OUT/bundle-android-macos" --work "$WORK"
```

仅按意图选择下列一种预览。重装还需核对保留分区、身份与菜单。预览后停止，不得执行计划片段。

新装

```sh
python3 tools/install install --serial "$SERIAL" --bundle "$OUT/bundle-android-macos" --work "$WORK" --layout android-macos --android-gib "$ANDROID_GIB"
```

保留 Android/Linux 重装

```sh
python3 tools/install install --serial "$SERIAL" --bundle "$OUT/bundle-android-macos" --work "$WORK" --layout android-macos --android-gib "$ANDROID_GIB" --keep-android-linux --android-backup "$WORK/backup/android"
```

### Phase 4 · 已有系统更新

用全新空目录预览，独立保留原备份。update 不验证原始 backup.json。

```sh
export UPDATE_WORK=/path/to/new-update-work
python3 tools/install update --serial "$SERIAL" --bundle "$OUT/bundle-android-macos" --work "$UPDATE_WORK"
```

新事务分别判断两项。System UUID 或 `root_code_sha256` 不同，或选择 `--reinstall-system`，才通过 RAM Linux blkstream 替换 System/Preboot。提交前检查元数据和位图，提交后核对超级块和块 0，不能据此宣称完整回读所有数据页。保留 Data、VM 和 LUN0 布局。不得降级。

**批准 `tools/install update --execute` 前检查空间。** 若预览要求替换 System，在主机执行 `df -B1 "$UPDATE_WORK"`，再对所选安装包执行 `stat -c %s "$OUT/bundle-android-macos/disk.sparse"`（按实际布局调整路径）。`$UPDATE_WORK` 所在文件系统的可用字节数必须**严格大于 `disk.sparse` 的逻辑大小加上暂存、备份及文件系统元数据开销**。无法确认余量就停止。安装器先写入 `PREPARED` 才检查空间。

引导匹配（`boot_a: unchanged`）即跳过试启动和刷写，即使替换了 System。Stage 0 或 UEFI 改变时可能要求 `re-hook required`，须有匹配 Android v4 内核。无 Android 的现有布局仅支持引导匹配的更新。两项均不变时仅换 ESP 载荷，仍须检查槽位标记。

**停止并单独取得执行授权。** 核对预览、备份、供电与操作范围。保持 USB 供电，首次启动可能需 5–6 分钟。

```sh
python3 tools/install update --serial "$SERIAL" --bundle "$OUT/bundle-android-macos" --work "$UPDATE_WORK" --execute
```

### Phase 5 · 同一次执行中的条件试启动

仅重建引导时，安装器在 RAM 试启 `uefi-esp.img`，180 秒定时返回引导程序。须由安装器确认六个 SDAM2 守卫字节清零，且互补双字节 ACK 置位 bit 7 并匹配本轮 1–127 随机数。之后才允许写 boot_a 并完整回读。`inspect`、USB 枚举或守卫清零本身均不能证明成功。

每次更新完成均请求 A 槽成功标记，可能修改 LUN4 `/dev/sde` GPT 属性和 CRC。检查警告和下次 Fastboot 槽位状态。出现 `/run/installer-hold` 严禁强制重启。另验最终冷启动。

更新中断时保留同一安装包、原菜单、`$UPDATE_WORK/update-backup/<timestamp>/`、日志与 `EFI/DARWIN/UPDATE.TXN`。用相同包重新预览 update，遵循事务证据检查，禁止旧 resume 或手改状态。替换 System 后可能保留新 ESP，超时可留下试启动菜单。boot_a 回读不符会尝试验证恢复，撕裂镜像可能需完整 `--android-backup`。不保证自动回滚或返回 Fastboot。

更新失败时只收集本次工作目录，另保留失败记录并审核脱敏。

```sh
python3 tools/piano-doctor.py --inputs "$INPUTS" --output "$OUT" --work-dir "$UPDATE_WORK" --collect-logs "$OUT/doctor-update-$(date -u +%Y%m%dT%H%M%SZ).zip"
```

### Phase 6 · 冷启动与可选恢复

核实 macOS 桌面、触控、Wi-Fi 和蓝牙。新 Data 无自定义配方默认 admin/admin 自动登录，首次登录改密并检查自动登录。启动更新保留账户。另选 Android，重复 Phase 1 的 ADB 检查。

确认 Android A 后单独返回已解锁的引导程序 Fastboot 并再核序列号。以下只读预览不会擦除数据。直接用 `--installer-image` 会跳过安装包摘要校验，须独立验证该镜像。

```sh
python3 tools/install restore-android --serial "$SERIAL" --bundle "$OUT/bundle-android-macos" --backup "$WORK/backup"
```

核对原厂版本与完整备份后，另行授权并追加 `--erase-android` 才会清空 userdata 与 metadata，恢复原厂 GPT 和 A 槽三个镜像。不得改写 B 槽、super、vbmeta、dtbo、校准数据或重新锁定引导程序。

[快速上手](HOW-TO-START.md) · [安装参考](INSTALL.md)
