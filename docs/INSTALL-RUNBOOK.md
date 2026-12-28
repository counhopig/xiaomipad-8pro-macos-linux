<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1 -->
# 小米平板 8 Pro（`piano`）Fail-Closed Agent 安装运行手册

[English](INSTALL-RUNBOOK.en.md)

`PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1` 限指定原创和无其他许可的独立原创，组合发布须同时满足非商业、禁止捕获和全部其他适用条款。上游逐文件 SPDX 和配套声明优先。仅使用获准工具，如 DeepSeek、Codex 或 Gemini。排除 Anthropic 和 Claude。

## 范围与不变量

- 仅对明确授权的设备、操作和数据范围执行。每次切换模式重新核对序列号，不得修改代码、绕开校验或自行切槽。
- x86_64 Linux · Python 3.12+ · Docker · KVM (rw) · file · adb · fastboot · 75 GiB (25 GiB cached disk) + 8 GiB (uncached Docker).
- **主机边界**　`tools/install install` 及 `--keep-android-linux` 重装只读预览。旧主机大镜像传输曾断连。已有系统可单独授权 `tools/install update --execute` 更新 ESP、保留 Data 替换 System/Preboot，必要时试启并重建引导。恢复 Android 另行授权。
- **机主边界**　正式版 `installer.img` 可在 RAM 启动后交互写盘。全新安装清空 Android 用户数据，重装清空 macOS 数据。新装与重装时助手始终止于预览，不代按、不引导绕过确认。BOE `p81 35-02-0b` 与 `OS4.0.6.0.XPYCN` 已实测 RAM 显示、THP、RTC、Wi-Fi 扫描和本机采集，另以无密钥 Option A 更新 ESP 并启动 macOS。未在真机执行擦盘新装、重装、恢复 Android 或从 1970 年时钟经 Wi-Fi 下载 GitHub 发布资产。出现主机接管提示时仅跟踪主机。

**安装器回归（v2.1.1，#27）**　在 `test_install.py` 和 `test_transport.py` 之外，用 `tests/image/test_system_disk.py` 检查目录权限，用 `tests/installer/test_stock.py` 模拟合并后占位和非空快照拒绝，用 `tests/installer/test_installer_image.py` 检查无 Git 解析。另验打包镜像的身份文件和导出值。HyperOS 4.0.6.0 真机只读 RAM 和 ARM64 tmpfs 验证通过。主机新装仅预览，真机擦盘新装须机主确认，仍待验。

`/init` 保留 `umask 077` 保护私有的 `/run` 和 `/lib/firmware`。每个 APFS `volume_job` 使用 `umask 022`，覆盖包显式写入 `root:root 0755` 父目录。Data 用 `tar --no-overwrite-dir` 解包，保留模板已有目录的权限和属主。失败时保留日志和进度，勿递归执行 `chmod`。

## 硬停止条件（Hard Stops）

以下任意一条被触发时，Agent **必须立即停止**，不得尝试变通方案：

1. **禁止修改仓库源码或补丁脚本**：安装或排查过程中不得编辑 `tools/`、`drivers/`、`kernel/` 或 `boards/`。
2. 仅用无密钥输入。不得打开、复制、散列、收集或上传 MiPPS 头文件及私有产物。
3. 任何失败或不一致都须停止。保留失败的 JSON 和日志。另生成本地诊断包，分享摘录前人工脱敏。
4. 使用仓库外的绝对路径。Phase 4 前用已有原厂备份的 `WORK`，更新时另建空的 `UPDATE_WORK`。
5. 经授权可在本地核验机主备份和本代固件摘要。诊断归档只留本机，仅摘录必要的脱敏行。移除序列号、身份、SSID、地址、路径、账户、固件、备份和含密钥产物。下例仅用于源码构建排查。

```sh
python3 tools/piano-doctor.py --inputs "$INPUTS" --output "$OUT" --work-dir "$WORK" --collect-logs "$OUT/doctor-$(date -u +%Y%m%dT%H%M%SZ).zip"
```

## 容量与参数速查表

数据来自 `tools/installer/layout.py` 与 `boards/piano/board.toml`（4096 字节逻辑扇区，`--layout android-macos`）：

| 机型规格 | 构建参数 | 总扇区数 | 推荐 Android 分配 | `macos_esp` / `macos_nvram` | `macos` 分区约值 |
| --- | --- | --- | --- | --- | --- |
| 256 GB UFS | `--disk-gib 256` | `60817408` | `--android-gib 16` | `1 GiB` / `8 MiB` | `201.13 GiB` |
| 512 GB UFS | `--disk-gib 512` | `124552192` | `--android-gib 16` | `1 GiB` / `8 MiB` | `444.26 GiB` |

ADB 容量档位仅供估计。冲突或未知时按 Phase 2 实测。 实测样机为 16 GB / 512 GB BOE。其他内存由实时 FDT 校验，磁盘包须匹配实际布局。8 MiB 对齐，Android 至少 16 GiB，Linux 如选则至少 68 GiB（含固定 60 GiB 根分区），macOS 至少 64 GiB。

## 状态机流程（Phase 0 → Phase 6）

### Phase 0：宿主机、输入与设备预检

- 检出与发布标签和清单完整提交相符的干净源码。核对 `VERSION`、`git rev-parse HEAD` 和 Apple 构建号 26C62。输入无密钥，输入、空输出及工作目录位于仓外且互不嵌套。初始化时仅 `OUT` 须为空。`WORK` 应已有原厂备份，包括 `$WORK/backup/backup.json`。更新时另建空的 `UPDATE_WORK`。
- 源码路线准备 KDK 26.5.2 (25F84)、`iPhoneOS26.5.sdk`、`MacOSX26.1.sdk` 及本机固件。`--prebuilt` 路线另需 zstd/libzstd、完整 17 项私有固件和同版六文件目录或 HTTPS URL。两者均需 Apple 恢复成员及 RAM 安装器依赖，离线清单见[构建指南](BUILD.md#输入)。
- 核对[固件规则](BUILD.md#输入)。OS3 和 OS4 有参考记录。后续 OTA 仍须符合分区、路径、格式和大小限制。按设备 `androidboot.hwc` 核对无线板文件，勿按界面地区替换。Global 和 CSOT 缺真机验证。
- 已知 HyperOS 4.0.6.0 固件配置不能保证旧安装器能解析 `super` 的 LP 元数据。Virtual A/B 合并未确认完成时停止。合并后允许空 `cow` 组、零 extent 的 `*-cow` 占位，分区属性仅允许 `0x0`、`READONLY`（`0x1`）、`UPDATED`（`0x4`）或两者组合（`0x5`）。仍拒绝分配了 extent 的 COW 或快照成员（包括快照组内的普通名称）、槽位不符及非法标志（含禁用和槽位后缀标志）。切勿手改 `super`。
- `tools/installer-build` 将完整提交号的前 12 位十六进制写入 `/etc/installer-board`，`/init` 导出 `PROJECT_REVISION`。运行时先用非空环境值，再取 `ROOT.parent` 下 `release-identity.json` 的 `commit`（12–40 位十六进制，取前 12 位转小写），最后才调用 `git`。正确打包后平板无需 Git 仓库即可离线解析短提交号。项目 `VERSION`、短提交号、完整提交号和 Apple 构建号 `26C62` 分别核对。在线安装仍需下载发布资产和 Apple 文件。
- 下例为源码路线。预编译路线的 doctor 命令省略 `--inputs "$INPUTS"`，避免执行源码 SDK/KDK 检查。另用对应的构建预检与组装核验实际输入。
- **执行命令**：
  ```sh
  export SERIAL=YOUR_FASTBOOT_SERIAL
  export INPUTS=/path/to/inputs
  export OUT=/path/to/out-piano
  export WORK=/path/to/install-piano
  python3 tools/piano-doctor.py --inputs "$INPUTS" --output "$OUT" --work-dir "$WORK" --json
  ```
只接一台设备。doctor 自动探测，不接受 `--serial`。先用 `fastboot devices` 单独核对序列号。确认 product=piano、unlocked=yes、is-userspace=no、current-slot=a，检查成功、可启动及重试标志。核实必需 GPU 和 Wi-Fi 固件。退出 0 仍可含 WARN-DEV-NONE、WARN-WSL-USB、WARN-BACKUP-MISSING 或 WARN-DEV-STORAGE，对应条件未核实不得通过。`feat/turnipmetal` 仅是检查配置名。doctor 检查视频、GPU、Wi-Fi 和部分可选文件是否存在，不能核定完整的 17 项或备份归属。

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
完整保存原始 `$WORK/backup`，含 `backup.json`、`table.txt`、`gpt.bin` 和 `android/{boot_a,init_boot_a,vendor_boot_a}.img`。doctor 使用其父目录。备份不含个人文件，须另存。摘要无法证明序列号、磁盘 GUID、受保护前缀、分区表或 Android 来源一致。 平板的 `EFI/piano-installer/backup/` 另存，不能替代独立副本。原厂布局若已有挂接的 `boot_a`，停止并核验原厂 A 槽三件套。

必须看到 `OK-BACKUP-VERIFIED`。返回已解锁的 Fastboot A 槽并复核序列号。

### Phase 2：TurnipMetal 构建与安装包打包校验

- **前置条件**：Phase 0–1 通过。若 Fastboot 已识别容量，将 `DISK_SECTORS` 设为 Phase 0 对应的 `detected.disk_sectors`。
- **容量未知时**。Fastboot 仅在 `userdata` 字节长度精确匹配原厂值 `0x36893fb000` 或 `0x73517fb000` 时识别 256 GB 或 512 GB。512 GB 设备分给 Android 192 GiB 时报告 `0x3000000000`。遇到 `WARN-DEV-STORAGE` 时保留空值，先用 `--installer-image` 在 RAM 中读取整盘扇区数再打包。ADB 按整盘大小识别。请核对序列号，切回已解锁的 A 槽引导程序 Fastboot，执行以下只读检查。
  ```sh
  export INSPECT_OUT=/path/to/separate-inspection-output
  python3 tools/installer-build --inputs "$INPUTS" --output "$INSPECT_OUT" &&
    python3 tools/install inspect --serial "$SERIAL" \
      --installer-image "$INSPECT_OUT/installer.img" --work "$WORK"
  ```
  确认检查成功并返回 Fastboot。将 `DISK_SECTORS` 设为输出 `Disk: N sectors` 中的正整数 `N`（每扇区 4096 字节）。若缺少扇区数、与已知容量不符或 GPT、实时 FDT 校验失败，立即停止。严禁按缩小后的 `userdata` 推断整盘容量。
- **Android 空间**。在同一终端设置 `ANDROID_GIB`。新布局按已确认的方案分配，最少 16 GiB。已有双系统必须按实测 GPT 中 Android `userdata` 的实际 GiB 数填写，无法确定时停止。验证和安装沿用同一数值。
- **预编译路线**　从[机主组装](BUILD.md#机主在主机组装)取得 `DIST` 和 `OWNER_FW`。`OUT` 必须为空，不能存放容量检查、日志或其他构建的产物。执行此段后跳至清单核对，不再执行下方源码段。
  ```sh
  python3 tools/build bundle --inputs "$INPUTS" --output "$OUT" \
    --layout android-macos --disk-sectors "$DISK_SECTORS" --android-gib "$ANDROID_GIB" \
    --prebuilt "$DIST" --firmware-root "$OWNER_FW" &&
    python3 tools/build-support/release_manifest.py verify "$OUT/bundle-android-macos"
  ```
- **源码路线**　按已核实的扇区数构建。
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

RAM 界面异常时先核对 ACM 是否已接管。`/run/installer-setup.log` 只供本机诊断。扫描到接入点只说明无线电可用。网络就绪还需 DHCP、DNS 和[时钟验证](ARCHITECTURE.md#ram-安装器)。保留 `/run/installer/clock-unconfirmed`，勿关闭 TLS 检查。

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

用全新空目录预览，独立保留原备份。update 不验证原始 backup.json。 只有同一 macOS 构建、扫描及实时 APFS 检查点一致、引导与机主资料兼容时，机主才可选本机更新。缺扫描、跨构建保 Data、引导变化或需要试启动均交主机。平板更新安装环境后须重启再进「安装与更新」确认，与系统升级分开。

```sh
export UPDATE_WORK=/path/to/new-update-work
python3 tools/install update --serial "$SERIAL" --bundle "$OUT/bundle-android-macos" --work "$UPDATE_WORK"
```

分别核对 System/Preboot、引导和 ESP。跨构建须核实可在已装卷旁使用不重叠的工作区。System UUID 或 `root_code_sha256` 不同，或选择 `--reinstall-system`，才通过 RAM Linux blkstream 替换 System/Preboot。提交前检查元数据和位图，提交后核对超级块和块 0，不能据此宣称完整回读所有数据页。保留 Data、VM 和 LUN0 布局。不得降级。

**批准 `tools/install update --execute` 前检查空间。** 若预览要求替换 System，在主机执行 `df -B1 "$UPDATE_WORK"`，再对所选安装包执行 `stat -c %s "$OUT/bundle-android-macos/disk.sparse"`（按实际布局调整路径）。`$UPDATE_WORK` 所在文件系统的可用字节数必须**严格大于 `disk.sparse` 的逻辑大小加上暂存、备份及文件系统元数据开销**。无法确认余量就停止。安装器先写入 `PREPARED` 才检查空间。

引导匹配（`boot_a: unchanged`）即跳过试启动和刷写，即使替换了 System。Stage 0 或 UEFI 改变时可能要求 `re-hook required`，须有匹配 Android v4 内核。无 Android 的现有布局仅支持引导匹配的更新。另查整套固件，必要时先发布再换 `BOOT.BIN`。载荷不变也会在执行时检查并独立修复 `EFI/UniXNU/piano-sensors.pack`。采集失败会告警并保留旧包。 核对 `EFI/DARWIN/firmware/current/COMPLETE` 的 17 项长度和 SHA-256，保留有效 `previous/`。FAT 重命名中途真实断电未经实测。

**停止并单独取得执行授权。** 核对预览、备份、供电与操作范围。保持 USB 供电，首次启动可能需 5–6 分钟。

```sh
python3 tools/install update --serial "$SERIAL" --bundle "$OUT/bundle-android-macos" --work "$UPDATE_WORK" --execute
```

### Phase 5 · 同一次执行中的条件试启动

仅重建引导时，安装器在 RAM 试启 `uefi-esp.img`，180 秒定时返回引导程序。须由安装器确认六个 SDAM2 守卫字节清零，且互补双字节 ACK 置位 bit 7 并匹配本轮 1–127 随机数。之后才允许写 `boot_a` 并完整回读。`inspect`、USB 枚举或守卫清零本身均不能证明成功。

每次更新完成均请求 A 槽成功标记，可能修改 LUN4 `/dev/sde` GPT 属性和 CRC。检查警告和下次 Fastboot 槽位状态。出现 `/run/installer-hold` 严禁强制重启。另验最终冷启动。

更新中断时保留同一安装包、原菜单、`$UPDATE_WORK/update-backup/<timestamp>/`、日志与 `EFI/DARWIN/UPDATE.TXN`。用相同包重新预览 update，遵循事务证据检查，禁止旧 resume 或手改状态。替换 System 后可能保留新 ESP，超时可留下试启动菜单。boot_a 回读不符会尝试验证恢复，撕裂镜像可能需完整 `--android-backup`。不保证自动回滚或返回 Fastboot。 平板 `EFI/DARWIN/setup/` 内的安装进度、暂存更新与待确认安装器各自独立。保留原代和备份，只允许继续匹配的原模式、布局和地区。

只在本地采集此次更新的工作目录。原故障资料另存。下例适用于两种路线。仅排查源码构建输入时加 `--inputs "$INPUTS"`。

```sh
python3 tools/piano-doctor.py --output "$OUT" --work-dir "$UPDATE_WORK" --collect-logs "$OUT/doctor-update-$(date -u +%Y%m%dT%H%M%SZ).zip"
```

### Phase 6 · 冷启动与可选恢复

核实 macOS 桌面、触控、Wi-Fi 和蓝牙。新 Data 无自定义配方默认 admin/admin 自动登录，平板自定义账户也默认自动登录。首次登录改密，另行关闭自动登录。启动更新保留账户。另选 Android，重复 Phase 1 的 ADB 检查。 分开记录蓝牙 H4 注册、配对和音频串流。本版实测仅覆盖注册。

确认 Android A 后单独返回已解锁的引导程序 Fastboot 并再核序列号。以下只读预览不会擦除数据。直接用 `--installer-image` 会跳过安装包摘要校验，须独立验证该镜像。

```sh
python3 tools/install restore-android --serial "$SERIAL" --bundle "$OUT/bundle-android-macos" --backup "$WORK/backup"
```

核对原厂版本与完整备份后，另行授权并追加 `--erase-android` 才会清空 userdata 与 metadata，恢复原厂 GPT 和 A 槽三个镜像。不得改写 B 槽、super、vbmeta、dtbo、校准数据或重新锁定引导程序。 平板恢复流程则比对辅助镜像，只写回原厂 `boot_a`、恢复 GPT 并擦除 metadata 和 userdata。助手不得代替机主操作平板。

[快速上手](HOW-TO-START.md) · [安装参考](INSTALL.md)
