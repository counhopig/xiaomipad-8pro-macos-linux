<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1 -->
# 小米平板 8 Pro（`piano`）Fail-Closed Agent 安装运行手册

[English](INSTALL-RUNBOOK.en.md)

`PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1` 限指定原创和无其他许可的独立原创，组合发布须同时满足非商业、禁止捕获和全部其他适用条款。上游逐文件 SPDX 和配套声明优先。仅使用获准工具，如 DeepSeek、Codex 或 Gemini。排除 Anthropic 和 Claude。

## 范围与不变量

- 仅对明确授权的设备、操作和数据范围执行。每次切换模式重新核对序列号，不得修改代码、绕开校验或自行切槽。
- 常规 macOS bundle 组装（含预构建组件）需要下列主机。另见[实验性 aarch64 Linux 离线组装](BUILD.md#apfs-系统卷)。Gunyah 客体镜像另用临时 arm64 Linux。
- x86_64 Linux · Python 3.12+ · Docker · KVM (rw) · file · adb · fastboot · 75 GiB (25 GiB cached disk) + 8 GiB (uncached Docker).
- 先运行只读 `python3 tools/install preflight`，再完成[准备](INSTALL.md#准备)。`inspect` 会启动 RAM，直接使用 `--installer-image` 须独立核验摘要。禁止手刷 `installer.img`、`UniXNU.efi` 或项目镜像到 `boot_a`、`boot_b`，禁止向 UFS 裸写 `disk.img` 或临时镜像，禁止重放打印的稀疏操作。
- 确认前核对[可选 Goodix 采集](INSTALL.md#在平板上安装)。新建 Data 优先使用已有的平铺四文件快照，仅缺目录时才读取本机 ROM 与 `persist`。输入无效则告警跳过。核对两级私有目录均为 root `0711`，文件为 root `0600`。不得写入 ESP、Project 或公开产物。
- 主机新装与重装只预览。本机新装仅从原厂布局开始，中断事务按原计划续作。仅机主可长按 2 秒确认所选界面事务，EFI 确认可另写 ESP。助手不得代操作。主机接管时仅看主机进度。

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
- OTA 未完全合并即停。遇到 `Unfinished LP snapshot` 时，`stock-probe` / `probe-stock` 会输出限长、只读且脱敏的 COW/OTA 诊断信息（`snapshot_diag=ok/err/oversize`）。即使诊断成功，安装仍会被拒绝。禁止手改 `super` 或递归 `chmod`。见[安装器架构](ARCHITECTURE.md)。
- 下例为源码路线。预编译路线的 doctor 命令省略 `--inputs "$INPUTS"`，避免执行源码 SDK/KDK 检查。另用对应的构建预检与组装核验实际输入。
- **执行命令**：
  ```sh
  export SERIAL=YOUR_FASTBOOT_SERIAL
  export INPUTS=/path/to/inputs
  export OUT=/path/to/out-piano
  export WORK=/path/to/install-piano
  python3 tools/piano-doctor.py --inputs "$INPUTS" --output "$OUT" --work-dir "$WORK" --json
  ```
仅连接一台设备。Doctor 自动检测，不接受 `--serial`。另用 `fastboot devices` 核实序列号。要求 `product=piano`、`unlocked=yes`、`is-userspace=no`、`current-slot=a`、`slot-successful:a=yes`、`slot-unbootable:a=no` 和有效重试数。退出码 0 也可能有警告，遇 `WARN-DEV-SLOT-UNCONFIRMED` 即停，逐项解决警告。另核验全部 17 个文件。

**WSL2。** 在 Linux 主目录下的 ext4 文件系统构建，源码、输入和输出均不要放在 `/mnt/c`。保持 WSL 运行，在 Windows 管理员 PowerShell 中运行 `usbipd list`，确认平板后依次执行 `usbipd bind --busid <BUSID>` 和 `usbipd attach --wsl --busid <BUSID>`。每次重启进入 Fastboot、ADB 或 RAM 安装器后重新列出设备，若已取消共享则重新绑定，若已断开则用当前总线 ID 重新挂接。在 WSL 内按模式用 `fastboot devices` 或 `adb devices` 复核序列号，身份不符立即停止。

### Phase 1：原厂备份与双重 SHA-256 核验

按[准备](INSTALL.md#准备)核实 Android A 的 `_a`、`1` 和增量版本。独立保存个人数据及本机改分区前同版本原厂恢复集。无内置完整备份命令，不能合成 `backup.json` 或依赖后续 ESP 副本。

```sh
python3 tools/piano-doctor.py --work-dir "$WORK" --no-device
sha256sum "$WORK/backup/table.txt"
```

`OK-BACKUP-VERIFIED` 仅核对 `gpt.bin` 摘要和三镜像大小及摘要。另比对 `table_sha256`、序列号、磁盘 GUID、解析后的保护前缀及 `android_source`。缺项即停。返回引导加载程序 Fastboot 后复查目标和槽位。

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
- **先选布局**。在同一 Bash 会话中按批准方案设置 `LAYOUT`、`ANDROID_GIB`，含 Linux 时另设 `LINUX_GIB`（根和数据合计，省略可能平分）。已有系统必须严格使用现场 GPT 的实际大小。边界或 Linux 存在性不符即停，绝不移除 `--keep-android-linux` 绕过拒绝。
  ```bash
  case "${LAYOUT:?}" in
    android-macos) linux_args=() ;;
    android-linux-macos) linux_args=(--linux-gib "${LINUX_GIB:?}") ;;
    *) exit 1 ;;
  esac
  BUNDLE="${OUT:?}/bundle-$LAYOUT"
  ```
- **预编译路线**　从[机主组装](BUILD.md#机主在主机组装)取得 `DIST` 和 `OWNER_FW`。`OUT` 必须为空，不能存放容量检查、日志或其他构建的产物。执行此段后跳至清单核对，不再执行下方源码段。
  ```bash
  python3 tools/build bundle --inputs "$INPUTS" --output "$OUT" \
    --layout "$LAYOUT" "${linux_args[@]}" --disk-sectors "$DISK_SECTORS" --android-gib "$ANDROID_GIB" \
    --prebuilt "$DIST" --firmware-root "$OWNER_FW" &&
    python3 tools/build-support/release_manifest.py verify "$BUNDLE"
  ```
- **源码路线**　按已核实的扇区数构建。
  ```bash
  (
    set -e
    case "$ANDROID_GIB" in ''|*[!0-9]*|0*) exit 1 ;; esac
    test "$ANDROID_GIB" -ge 16
    case "$DISK_SECTORS" in ''|*[!0-9]*|0*) exit 1 ;; esac
    python3 tools/build bundle --dry-run \
      --inputs "$INPUTS" --output "$OUT" \
      --layout "$LAYOUT" "${linux_args[@]}" --disk-sectors "$DISK_SECTORS" --android-gib "$ANDROID_GIB"
    python3 tools/build bundle \
      --inputs "$INPUTS" --output "$OUT" \
      --layout "$LAYOUT" "${linux_args[@]}" --disk-sectors "$DISK_SECTORS" --android-gib "$ANDROID_GIB"
    test -d "$OUT/graphics/TurnipMetal.bundle"
    test -s "$OUT/graphics/TurnipMetal.bundle/Contents/MacOS/TurnipMetal"
    test -s "$OUT/graphics/TurnipMetal.bundle/Contents/Resources/libAdrenoCompiler.dylib"
    python3 tools/build-support/release_manifest.py verify "$BUNDLE"
  )
  ```
bundle 内部为 desktop 设置 `--esp --persistent-data --reset-after 0`，不要直接传入这些参数或 `--boot-arg`。检查 REVISION、JSON VERSION、BUILD-MANIFEST.json 及独立的格式 2 install.json。verify 仅核对所列文件，不证明来源或额外文件。SHA256SUMS 需选配。 独立 `boot`、`desktop` 默认 300 秒复位，`--reset-after 0` 使用 180 秒 WindowServer 保护。

### Phase 3：分区布局预览与操作员确认

先检查身份、GPT、实时 FDT 和磁盘扇区数。现有系统升级直接进入 Phase 4。

RAM 界面异常时先核对 ACM 是否已接管。`/run/installer-setup.log` 只供本机诊断。扫描到接入点只说明无线电可用。网络就绪还需 DHCP、DNS 和[时钟验证](ARCHITECTURE.md#ram-安装器)。保留 `/run/installer/clock-unconfirmed`，勿关闭 TLS 检查。

如需 HTTP 代理，请在电脑上开启局域网共享，在 Wi-Fi 页面按 `host:port` 输入电脑的局域网地址和端口（如 `192.168.1.2:7890`）。留空即直连。不支持 SOCKS 或代理认证。校时优先访问 `www.apple.com.cn`。首次请求失败后，内置组件的镜像尝试 `www.apple.com`，其他镜像尝试 `github.com`。安装器在本地校验内置的六个预构建文件，缺失或损坏即停止安装。仅未内置整套文件的镜像会从 GitHub 下载这些文件。

**仅限平板。** 全新安装时，内置组件校验通过或可选下载无法建立连接时会跳过菜单安装器。中断后继续安装可能仍需访问 GitHub。若平板提示已跳过，继续核验 macOS 和 Android A。此时菜单中没有「安装与更新」。机主可在电脑上用 `fastboot boot installer.img` 临时启动已核验的镜像，或待 GitHub 可达后用 `update-installer` 补装。遇到 HTTP 错误、传输中断或证书、清单、SHA-256 校验错误必须停止。

```sh
python3 tools/install inspect --serial "$SERIAL" --bundle "$BUNDLE" --work "$WORK"
```

仅按意图选择下列一种预览。重装还需核对保留分区、身份与菜单。预览后停止，不得执行计划片段。

新装

```bash
python3 tools/install install --serial "$SERIAL" --bundle "$BUNDLE" --work "$WORK" --layout "$LAYOUT" "${linux_args[@]}" --android-gib "$ANDROID_GIB"
```

保留 Android/Linux 重装

```bash
python3 tools/install install --serial "$SERIAL" --bundle "$BUNDLE" --work "$WORK" --layout "$LAYOUT" "${linux_args[@]}" --android-gib "$ANDROID_GIB" --keep-android-linux --android-backup "$WORK/backup/android"
```

### Phase 4 · 已有系统更新

先按[升级](INSTALL.md#升级)选路。缺入口可单独预览 `update-installer`，不要混同系统升级。原始备份另存，升级不会验证它。以下新建私有空目录，创建失败即停。

```sh
export UPDATE_WORK=/path/to/new-update-work
mkdir -m 700 -- "$UPDATE_WORK" &&
python3 tools/install update --serial "$SERIAL" --bundle "$BUNDLE" --work "$UPDATE_WORK"
```

分别审阅 APFS、引导和 ESP。System UUID、Preboot UUID 任一不同、`root_code_sha256` 不同或 `--reinstall-system` 均可触发双卷替换。中断后另核验现场检查点和事务证明。以当前预览为准，任一卷变化都须复查设备独立空间和主机空间并重新授权。禁止降级。

**批准 `tools/install update --execute` 前检查空间。** 若预览要求替换 System，在主机执行 `df -B1 "$UPDATE_WORK"`，再对所选安装包执行 `stat -c %s "$BUNDLE/disk.sparse"`。`$UPDATE_WORK` 所在文件系统的可用字节数必须**严格大于 `disk.sparse` 的逻辑大小加上暂存、备份及文件系统元数据开销**。无法确认余量就停止。安装器先写入 `PREPARED` 才检查空间。

`boot_a: unchanged` 跳过试启和刷写。重新挂接需匹配 Android v4。另核对传感器包和 `firmware/current/COMPLETE` 的 17 个长度及摘要，保留 `previous/`、`update.new/`、`update.old/`。保留 `EFI/DARWIN/BOOT.PREV.BIN` 与 `EFI/DARWIN/BOOT.PREV.ID`。轮换有条件，仅兼容且 64 位十六进制根哈希匹配才允许第 3、4 次尝试，否则两次未确认即暂停。切勿清零修复。

平板升级（含续作）另按顺序写入的分配峰值加 32 MiB 检查。峰值计入重命名前临时文件与旧文件共存、按条件轮换启动文件、保留固件和重写事务记录。保留恢复副本。余量仅对峰值加一次，固定门槛与主机工作区另算。

**停止并单独取得执行授权。** 核对预览、备份、供电与操作范围。保持 USB 供电，首次启动可能需 5–6 分钟。

```sh
python3 tools/install update --serial "$SERIAL" --bundle "$BUNDLE" --work "$UPDATE_WORK" --execute
```

### Phase 5 · 同一次执行中的条件试启动

仅重建引导时，安装器在 RAM 试启 `uefi-esp.img`，180 秒定时返回引导程序。须由安装器确认六个 SDAM2 守卫字节清零，且互补双字节 ACK 置位 bit 7 并匹配本轮 1–127 随机数。之后才允许写 `boot_a` 并完整回读。`inspect`、USB 枚举或守卫清零本身均不能证明成功。

每次更新完成均请求 A 槽成功标记，可能修改 LUN4 `/dev/sde` GPT 属性和 CRC。检查警告和下次 Fastboot 槽位状态。出现 `/run/installer-hold` 严禁强制重启。另验最终冷启动。

中断后保留原 bundle、菜单、工作目录、ESP 事务和日志。按[恢复](INSTALL.md#恢复)检查，升级不可用旧版 resume。

只在本地采集此次更新的工作目录。原故障资料另存。下例适用于两种路线。仅排查源码构建输入时加 `--inputs "$INPUTS"`。

```sh
python3 tools/piano-doctor.py --output "$OUT" --work-dir "$UPDATE_WORK" --collect-logs "$OUT/doctor-update-$(date -u +%Y%m%dT%H%M%SZ).zip"
```

### Phase 6 · 冷启动与可选恢复

核实 macOS 桌面、触控、Wi-Fi 和蓝牙。新 Data 无自定义配方默认 admin/admin 自动登录，平板自定义账户也默认自动登录。首次登录改密，另行关闭自动登录。启动更新保留账户。另选 Android，重复 Phase 1 的 ADB 检查。 分开记录蓝牙 H4 注册、配对和音频串流。此前实测仅覆盖注册。新装和仅升级 ESP 后启动时，piano 在 `/Library/Preferences/com.apple.SoftwareUpdate.plist` 中关闭自动下载、macOS 升级、系统数据与关键安全更新及后台安全改进，并通过 `/Library/Managed Preferences/com.apple.SoftwareUpdate.plist` 设置 CFPreferences 强制策略，同时请求关闭检查。macOS 27.3（`26C62`）强制启用 `autoCheckForUpdates`，因此 `softwareupdate --schedule` 仍可能显示检查已开启。如需[退出](FAQ.md#怎么检查和安装更新)，运行 `sudo touch /var/db/piano-allow-macos-updates` 并重启，即可移除 piano 策略并停止重设默认值。

恢复前复查机外原厂备份、版本匹配、OTA 完全合并及 Android A 启动。每次模式变化重新确认设备、序列号和槽位。回到已解锁的引导加载程序 Fastboot，复查成功、可启动和重试数后只读预览。

```sh
python3 tools/install restore-android --serial "$SERIAL" --bundle "$BUNDLE" --backup "$WORK/backup"
```

另行授权后才加 `--erase-android` 恢复 GPT、显式擦除 `userdata` 和 `metadata` 并恢复原厂 A 槽三镜像。外部 `-w` 范围可能不同。不得强切 A 或回锁。完成原厂设置，重查 `_a`、`sys.boot_completed=1` 和增量版本匹配。反复启动前返回 Fastboot 复查 A 成功、可启动与重试数。

[快速上手](HOW-TO-START.md) · [安装参考](INSTALL.md)
