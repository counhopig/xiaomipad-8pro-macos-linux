<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 在 Linux 上构建

[English](BUILD.en.md)

安装、升级和恢复见[安装说明](INSTALL.md)。SDK 的 `settings_sha256` 仅校验 `SDKSettings.json`，不校验整个 SDK；获取来源为锁文件所列 Apple Developer Downloads。

## 选择路径

| 目的 | 输入与结果 |
|---|---|
| 机主在平板上安装 | 核验已发布的同版 `installer.img` 和 `installer-manifest.json`，临时启动。arm64 RAM 环境联网组装并在机主长按确认后写盘。新装清空 Android 用户数据，重装清空 macOS 数据。先独立备份。BOE 已实测 RAM 界面、触控和 Wi-Fi 扫描，完整下载与擦盘流程仍缺真机验证。 |
| 机主在主机组装 | `tools/build bundle --prebuilt` 核验公开组件，再本地链接 Apple 组件并加入机主固件。产物为私有安装包。 |
| 从源码构建 | `tools/build bundle` 默认从源码构建，也可显式用 `--from-source`。下文常规缓存和工具链说明适用于此路径。 |
| 维护者制作公开候选件 | `tools/build prebuilt` 与 `tools/installer-build` 分开运行。只审查发布下列八项，严禁重打包私有目录。 |

## Option A 公开组件

公开件不含 Apple 资产、专有固件、校准或私钥。`DIST` 目录必须恰好六个文件。发布页同版另放两项，混入该目录会校验失败。

| 位置 | 文件 | 内容 |
|---|---|---|
| `DIST` | `piano-prebuilt-boot.tar.zst` | Stage 0、板级 UEFI、UniXNU 与启动部件 |
| `DIST` | `piano-prebuilt-host-tools.tar.zst` | 辅助虚拟机的 APFS 工具和模块 |
| `DIST` | `piano-prebuilt-kernel.tar.zst` | 自编译 XNU 和驱动对象，尚未与 Apple 成员链接 |
| `DIST` | `piano-prebuilt-userland.tar.zst` | 图形、工具、无线和旋转服务 |
| `DIST` | `prebuilt-manifest.json` | 格式、项目、机型、配置、版本、完整提交、组件、归档及成员元数据 |
| `DIST` | `PREBUILT-SHA256SUMS` | 四个归档和预编译清单，共五条。按文件名排序，摘要和文件名之间两个空格，每行以 LF 结束 |
| 单独 | `installer.img` | 96 MiB Android v2 RAM 镜像，填充并加 AVB SHA-256 页脚，算法 NONE |
| 单独 | `installer-manifest.json` | 格式 1，记录镜像和从中提取的 `Image`、`initramfs.img`、`piano.dtb`、`cmdline` 的大小与 SHA-256 |

### 机主在主机组装

检出与发行清单完全一致的提交。常规组装仍须 x86_64 Linux、Python 3.12+、可用 Docker、可读写的 KVM、QEMU、静态 busybox、mtools、zstd/libzstd 及其他预检工具。跳过 SDK/KDK 检查，仍需本地处理 Apple 恢复成员，另行构建 RAM 安装器。`DIST` 指向可信六文件目录或 `https://github.com/counhopig/xiaomipad-8pro-macos-linux/releases/download/v<VERSION>`（把 `<VERSION>` 换成版本号）。其他 HTTPS 镜像须附可信校验文件摘要 `#sha256=<64 位小写十六进制>`。下载使用临时目录。拒绝明文 HTTP。只接受目录或 URL。

在仓外设置独立的 `PRIVATE_INPUTS`、空的 `HOST_OUT`、本地发行目录和完整的 17 项 `OWNER_FW`。容量检查另用目录。以下双启动示例用实测的扇区数与已确认的 Android GiB，升级必须与已装布局一致。勿同时传 `--development` 或 `--from-source`。

```sh
export PYTHONDONTWRITEBYTECODE=1
tools/build bundle --inputs "$PRIVATE_INPUTS" --output "$HOST_OUT" \
  --layout android-macos --disk-sectors "$DISK_SECTORS" --android-gib "$ANDROID_GIB" \
  --prebuilt "$DIST" --firmware-root "$OWNER_FW" &&
python3 tools/build-support/release_manifest.py verify "$HOST_OUT/bundle-android-macos"
```

私有包的 `BUILD-MANIFEST.json`、可选 `SHA256SUMS` 与公开清单分开。保密保存 Apple 成员、链接后的内核集合、信任缓存、`BOOT.BIN`、APFS 卷、完整安装包、私有 ESP、密钥相关产物及缓存、身份、账户、传感器包、备份与日志。

**无密钥实测**　独立环境运行 `tools/build prebuilt` 得到六文件 `DIST`，未内嵌厂商固件或私有密钥。主机用上述流程加入 `OS4.0.6.0.XPYCN` 的 17 项本机固件，私有清单覆盖 28 个文件。BOE `p81 35-02-0b` 首次即启动 macOS 27.3（`26C62`）。该测试使用既有安装和 ESP 更新，保留了两套系统的用户数据。

### 维护者构建与核验

在干净的已跟踪源码上，另备固定构建依赖和不含机主资料的安装器输入。仓库、输入、输出和本地 `DIST` 互不嵌套，输出和发行目录全新空白。不得混入本地密钥头、固件、共享产品或驱动缓存，清除包括 `PIANO_BUILD_CACHE` 在内的外部覆盖。构建器导出固定 Git 树，独立重编并比对无密钥电源对象，核对组件身份与目录内容。

```sh
export PYTHONDONTWRITEBYTECODE=1
tools/build prebuilt --inputs "$PUBLIC_INPUTS" --output "$PUBLIC_OUT" --dist "$DIST" &&
python3 tools/installer-build --inputs "$INSTALLER_INPUTS" --output "$INSTALLER_OUT" \
  --prebuilt-sums "$DIST/PREBUILT-SHA256SUMS"
```

第二步亦可用 `tools/build installer` 转交 `--prebuilt-sums`。仅直接调用时可设正数 `--session-seconds`（默认 900，主机恢复时限）。校验固定内核和 DTB、v2 结构、AVB 填充、initrd 摘要、XZ 与嵌套归档清单。内容校验不能证明来源或分发权。审核每项声明、许可和提供对应源码的义务。

发布构建校验 `DIST` 中的六个文件并以只读方式嵌入 `/opt/installer/prebuilt/`。平板使用前按 `/opt/installer/prebuilt.sha256` 和发布身份重新校验。常规 `bundle` 构建安装器不传该参数。缺省时平板按精确版本获取发布记录并核对 API 提供的校验文件摘要。两条路径都核验清单和归档身份。内置组件无效即停止。主机取得镜像后，[内置校验通过的全新安装](INSTALL.md#在平板上安装)即使联网也跳过 GitHub 和 ESP 安装器，仍需联网获取 Apple 恢复文件与解密材料。续装和升级可能需要 GitHub。下载菜单安装器仍需 GitHub 元数据、规范三段版本标签、匹配 URL 以及镜像和安装清单各自的 API 摘要，不能假定离线可用。

合并改变提交时须基于最终提交重建八项。核对标签、版本、完整提交、唯一文件名、URL、摘要及四个启动部件，再复测全新私有组装和正式发布后的平板路径。安装器自动发现仅列出稳定版。PianoStatus 直接读取主分支的双语更新日志，发布时须协调资产与版本公告。

验收时每次启动新进程，分别传 `-OpenTabAtLaunch overview`、`power` 或 `hardware`，覆盖中英文与明暗外观。`-OpenTab` 是别名，未指定页时 `-OpenExpandedAtLaunch YES` 选硬件。`-OpenMenuAtLaunch YES` 打开面板，`-OpenCustomizeAtLaunch YES` 打开自定界面，`-OpenAboutAtLaunch YES` 优先于上述选项。

## 从源码构建的主机要求

在 x86_64 Linux 上于本仓目录运行 `tools/build`。主机需要 Python 3.12 以上、Git、GNU patch、GNU tar、cpio、dpkg-deb、make、C 编译器和 gcc-13、静态 busybox、x86_64 QEMU 及可读写的 `/dev/kvm`、mtools、libelf 运行库，以及本用户可用的 Docker 守护进程（单一无特权原生 `ld64-957.1` 容器，不再需要 Darling、SYS_ADMIN/SYS_PTRACE 或 Apple CLTools）。Ubuntu 24.04 上：`sudo apt install git patch tar cpio dpkg make gcc gcc-13 busybox-static qemu-system-x86 mtools libelf1t64 python3-cryptography liblzfse1 docker.io zstd libzstd1 fastboot`。`tools/build bundle` 检查指定的主机工具、磁盘空间、部分 Apple 输入及 SDK 设置。已有编译好的内核时跳过 iOS SDK 和 KDK 检查。固件和设备工具需另行核实。图形主机测试另需的依赖见 [Metal 主机检查](METAL.md#主机检查)。输入和输出目录均放在仓外。内核、驱动、图形库、用户态与板级固件全部在固定 Ubuntu 快照的本地 x86_64 容器里编译（若锁文件配置了 `registry`，设置 `PIANO_PULL_IMAGE=1` 可拉取预构建镜像；当前锁文件未配置 `registry`，默认本地构建）。复用上游源码缓存时，构建启动镜像预留约 8 GiB 工作空间。系统盘另外需要 Apple 输入和系统盘映像的空间。下载 IPSW 成员需要 Python cryptography 包，解密 AEA 成员还需要 liblzfse。构建产物（内核、驱动、内核集合、系统盘、空种子、项目映像、信任缓存等）按内容哈希缓存在输入目录的 `products/` 下，各输出目录共用，每类保留最近两份；更换源码或锁文件后使用新的输出目录，没有变化的部分直接从缓存取回。
另需 file、adb、fastboot。建议 8 CPU，`PIANO_BUILD_JOBS` 不超过主机容量。首次 75 GiB，已有镜像 25 GiB，Docker 未缓存加 8 GiB。
使用只读输入集时，设置 `PIANO_BUILD_CACHE` 指向单独的可写目录。构建会把 `products/` 和 `compile-cache/` 放在那里，下载的归档只留在输出目录。默认仍在输入目录中缓存。

## Apple Silicon 构建主机

Apple Silicon 建议使用远程 x86_64 Linux 与可读写 KVM。在支持的 macOS 主机上可预览或更新匹配的已有安装。

## 目标平板的内存表

UEFI SEC（`BuildDynamicMemoryMap`）与 `DarwinLoader` 每次开机都会直接解析 ABL 传入的实时设备树（FDT），动态生成 UEFI 内存图与 ADT `/chosen` 内存属性，并叠加 `boards/piano/piano.dts` 与 `boards/piano/board.toml` 中声明的板级固定保留区（显示、CVP 邮箱/控制台、ADSP、Video 等）。因此构建时不再需要提前提取 `piano-memory.json` 或传入 `--memory-map`，可适配 8/12/16 GB 内存配置。私有安装包仍须匹配磁盘布局，既有实测为 16 GB / 512 GB BOE。安装器在 `inspect`、安装与升级写入前仍会用同一套规则校验平板的实时设备树，遇无法处理的 FDT 时直接拒绝。

如需离线检查某台设备的 FDT 布局，可手动运行提取器：

```sh
ssh user@tablet 'sudo -n cat /sys/firmware/fdt' | \
  python3 tools/piano-memory.py --fdt /dev/stdin --output /tmp/piano-memory.json
```

## 完整桌面构建

要生成安装包，直接运行[`tools/build bundle`](#独立安装器与安装包)，它包含这一步。按下表准备输入后，在本仓运行一条命令。使用新的输出目录和支持稀疏文件的本地文件系统。源码、工具链、固件、图形库、APFS 系统卷和启动镜像全部在本地构建。除输入归档和 Docker 镜像外，建议预留约 75 GiB 工作空间。

```sh
tools/build desktop --inputs /path/to/inputs --output /path/to/build --persistent-data --reset-after 0
```

产物为 `boot-persistent.img`、系统盘 `desktop/volumes/disk.img`（以存储的形式装在 `macos` 分区）、它的空种子 `desktop/volumes/scratch-disk.img` 和项目映像 `desktop/volumes/scratch-project.img`。启动镜像带着空种子（只说明系统盘的大小，内容全在存储里）、项目映像（项目自己的组件，启动时只读叠在项目专属的目录上）及其对应的 `graphics.trustcache`。驱动只接受 Apple APFS 类型、名为 `macos` 的分区，空种子只配它自己大小的系统盘存储，从不新建或重置存储。桌面只有这一种持久配置。

默认配方自动登录默认账户（见 [FAQ](FAQ.md#默认账户和密码是什么)）并跳过系统设置助理，开机直接进入桌面。指定自己的账户设置或其他文件可传入 `--recipe /path/to/private.toml`。输出含账户数据，以及本地组装的 Apple 和原厂组件，请保存在本地。构建仅生成主机文件，不操作平板。

仅 `piano` 个人版 `tools/build desktop` 可加 `--fingerprint-helpers`，选装 `piano-fp-cli` 等用户态工具。公开模式、`bundle` 和其他目标均拒绝该选项。此选项不控制 `PianoFingerprint` 内核扩展或 MiPPS 密钥选择。暂存不启用认证。[手动安装所需的 16 个文件](FAQ.md#为什么-piano-的系统设置里没有触控-id)不能用私有 Data 四文件快照替代。

## 从 ESP 加载桌面

boot 和 desktop 默认 300 秒复位。`--reset-after 0` 关闭定时复位，仍保留 [180 秒启动守卫](ARCHITECTURE.md#启动守卫与回退)。若 WindowServer 未及时执行，设备会复位至 `normal`。执行后可持续运行。bundle 内部为 desktop 注入 `--esp --persistent-data --reset-after 0`，禁止把这些选项或 `--boot-arg` 直接传给 bundle。

下例适用于 512 GB 双启动机型，Android 分配 16 GiB。升级前请核对原有布局和分配大小。

```sh
tools/build desktop --inputs /path/to/inputs --output /path/to/build --esp --persistent-data --reset-after 0 --layout android-macos --disk-gib 512 --android-gib 16
```

此次构建生成 `boot-esp-persistent.img` 和独立的 `BOOT.BIN`。前者包含 shim、板级 UEFI 和 ABL 设备树，后者包含 KC、Apple 设备树、系统盘的空种子、项目映像和信任缓存。`tools/build boot` 同样接受 `--esp`，可传入已有的空种子、项目映像与信任缓存。

每次成功构建均在输出目录下生成成对的 `boot-esp-persistent.img` 与 `BOOT.BIN`；使用新的输出目录可保留上一代产物。

ESP 固件单独构建到 `firmware-esp/`，产物为 `piano-esp.fd`。已有输出目录中的内核、匹配的内核集合、图形和系统盘可继续使用。UFS 读盘源码随仓在 `firmware/ufs-loader/`。UEFI 按 GPT 类型及 `macos_esp` 名称识别只读窗口，从 FAT32 文件 `EFI/DARWIN/BOOT.BIN` 读取载荷。 UEFI 已移除 `SecParti.cfg`，`--secpart` 已退役。排除清单中的 RAW 记录仅用于防止打包。

需要生成本地 FAT32 分区镜像时，安装 mtools，从目标设备现有 GPT 取 ESP 的首块及块数（均为 4096 字节块），代入以下命令。工具从生成的镜像读回载荷并校验 SHA-256。

```sh
tools/esp-image /path/to/build/BOOT.BIN /path/to/build/esp.fat \
  --first-lba "$esp_first_lba" --blocks "$esp_blocks"
```

## 输入

构建默认使用 `piano`。请按[快速上手](HOW-TO-START.md)将本机固件放在 `--inputs` 下的 `piano-firmware/`。`bundle --prebuilt` 和 `bundle --firmware-root` 都需要为 ESP 备齐 17 项固件。单独运行 `wifi --firmware-root` 只从指定目录读取 6 项 WCN7860 固件。默认固件目录为 `$INPUTS/piano-firmware`。只读采集由 `super` 的 `vendor_a`、`odm_a` 提供 4 项 GPU、2 项触控、键盘、音频和 Iris，`modem_a` 提供 6 项 WCN7860，`bluetooth_a` 提供 `Bluetooth/gngbtfw20.mbn` 和 `Bluetooth/gngbtnv20.b2e`。

[固件清单](../pins/stock-piano.toml)同时记录 `OS3.0.303.0.WPYCNXM` 和 `OS4.0.6.0.XPYCN` 的已知长度与 SHA-256。后续 HyperOS OTA 的机主文件须符合允许的分区、路径、格式和大小范围。SQE 至少 32 KiB，AQE 至少 8 KiB，均须按 4 字节对齐且版本字非零。ZAP 和 VPU35 的 ELF/MDT 内联哈希段不得与头部或加载段重叠，仍须通过 PAS 鉴权。蓝牙 NVM 上限为 16,384 字节。结构校验通过不能保证新 ROM 可启动。

未确认 Virtual A/B 合并完成时必须停止。切勿手改 `super`。继续前请核对 [LP 元数据规则](../pins/README.md)。

Android OTA 后，先核对当前槽位和已安装的 HyperOS 版本，再尝试[恢复 Android](INSTALL.md#恢复-android)。当前为 B 槽或受保护的 A/B 分区元数据发生变化时，安装器会停止恢复。即使仍为 A 槽，也要确认备份与当前版本一致。切勿强切槽位或修改备份来绕过检查。

采集器按 `androidboot.hwc` 选择 `modem_a:image/peach/` 下的无线板文件。CN 只取 `bd_p81.elf`，明确的非 CN 地区只取 `bd_p81gl.elf`，仅在缺失或未知时才允许前者缺失后尝试后者。输出均为 `WCN7860/bdwlan.elf`。Global 只在主机上用合成样本验证。`EFI/DARWIN/firmware/current/COMPLETE` 记录实收的长度与 SHA-256，打包、桌面组装和 ESP 更新复核同一代文件。`persist`、SoC、ROM 传感器与面板校准另行绑定。

构建根据 [kc-modules.txt](../boards/piano/kc-modules.txt) 选择驱动组，按清单顺序链接内核集合。默认包含 `Sm8750Camera`、`Sm8750Torch` 与 `Sm8750Video`（Iris VPU 3.5）；`tools/build` 在 `piano` 上默认附加 `sm8750-video=6 sm8750-video-vt=1 sm8750-torch=2 sm8750-camera=5`（无启动参数时各驱动仍回退跳过探测）。`piano` 上的 `Sm8750Dp` 默认启用热插拔，须有客户端接入才会上电。驱动已实现链路训练和扫描输出，外接显示器兼容性仍需实测。构建桌面时需在输入目录下提供本机固件 `piano-firmware/Sm8750Video/vpu35_4v.mbn`。`pins/vendor-firmware.lock.toml` 记录两个已知版本的长度和摘要。其他机主版本仍须通过上述校验。

`tools/build virt` 编译 `Sm8750Gunyah`，`tools/build utilities` 生成 `/usr/local/bin/piano-virt`。桌面内核集合为 vmnet 保留 `IOUserEthernet`。安装匹配版本后，`piano-virt --probe` 从 IORegistry 只读查询启动时的 HYP_IDENTIFY 和 RM VMID，不打开虚拟机或磁盘。服务缺失时探测失败，应先检查引导交接和驱动日志。独立的 `gh-linux` 和 `gh-nat` 启动流程见 [Gunyah 客体指南](GUNYAH.md)。

本地输入放在 `--inputs` 指定的目录。构建按需下载其余固定依赖。版本、URL、文件名和 SHA-256 见 `pins/kernel-build.lock.toml`、`pins/apple.lock.toml` 和 `pins/firmware.lock.toml`。

| 输入目录内的路径 | 来源和用途 |
|---|---|
| `iPhoneOS26.5.sdk/` | Xcode 26.5 的 iPhoneOS SDK，位于 `Contents/Developer/Platforms/iPhoneOS.platform/Developer/SDKs/`，供 XNU 使用。在 Linux 上用 `tools/apple-sdk` 从 `.xip` 取出（见[下文](#在-linux-上取得-apple-sdk)）。 |
| `MacOSX26.1.sdk/` | Xcode 26.1 的 macOS SDK，位于 `Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/`，供内核扩展和桌面程序使用。在 Linux 上用 `tools/apple-sdk` 取出；从 Mac 复制时复制 SDK 目录内容并保留内部符号链接。 |
| `Kernel_Debug_Kit_26.5.2_build_25F84.dmg` | Apple Developer Downloads 的同版 KDK（需要登录）。`.dmg` 原样放在此处：构建在 Linux 上直接读取它并核对 SHA-256。 |
| `apple/<构建号>/<文件名>` | 可选，从 Apple 锁文件指定的同版 IPSW 提取的成员。内核集合与显示 ABI 直接使用 `26C62/kernelcache.release.mac17j`。系统卷的 Apple URL 失效时，提供 `26C62` 的三个系统镜像（明文名见锁文件）、静态信任缓存以及 System 和 App 信任缓存。 |
| `piano-ubuntu-v1.6.7-boot.zip` | 构建脚本自动下载，核对 ZIP 的 SHA-256，提取 `boot/boot-ram-maintenance.img` 后核验镜像、内核和 DTB。离线时可预放 ZIP 或已提取的 `piano-ubuntu-v1.6.7-maintenance-boot.img`。见[内核构建锁](../pins/kernel-build.lock.toml)。 |

离线准备固定输入，允许时以已验证的提取成员代替完整 IPSW。需完整的 `git/uefi` 子树、`git/UniXNU`、`git/ext4`（Android 的 ESP 也用）、固定提交的 `git/mesa`、`llvm-21.1.8.src.tar.xz`、`cmake-21.1.8.src.tar.xz`、`third-party-21.1.8.src.tar.xz`。预检只查所选 Apple 输入和 SDK 设置，已有内核时跳过 iOS SDK 与 KDK。仍须另核固件与设备工具。

离线构建 RAM 安装器还要准备 `linux-sm8750-e8702034.tar.gz`、`7.4.0-rc2-piano113` 对应的完整 arm64 内核包、`pins/installer.lock.toml` 的运行和构建包、内核构建工具和 THP 源码，`pins/installer-ui.lock.toml` 的 LVGL、cJSON、Noto 字体、许可文件和开发包，以及下文 APFS 两套源码及固定补丁。模块包和所取成员都要核验。

请按[安装器模块清单](../pins/README.md)在最终 `installer.img` 上重新统计路径，核验依赖与符号导入。

`tools/installer-build` 将提交时间和 2026-01-01 UTC 中较晚者写为 `/etc/installer-board` 的 `CLOCK_FLOOR`。无提交时间时取后者。镜像用 `clk_ignore_unused pd_ignore_unused regulator_ignore_unused` 保持显示交接期间的时钟、电源域和供电。启动与时钟校验见[架构](ARCHITECTURE.md#ram-安装器)。

### 在 Linux 上取得 Apple SDK

从 Apple Developer Downloads 下载 Xcode 26.5 和 Xcode 26.1 的 `.xip`（链接见 `pins/kernel-build.lock.toml`，需要登录），用一条命令取出：

```sh
tools/apple-sdk --inputs /path/to/inputs Xcode_26.5_Apple_silicon.xip Xcode_26.1_Apple_silicon.xip
```

`.xip` 是 xar 归档，其 `Content` 成员是 cpio 归档的 pbzx 流。工具并行解压这个流，直接读取 odc cpio 并解析跨目录硬链接，只留下 `iPhoneOS*.sdk` 和 `MacOSX*.sdk` 目录，再按 `SDKSettings.json` 的 SHA-256 与锁文件一致才装入输入目录。其他版本的 SDK 报告后丢弃，已就位的 SDK 跳过，只保留 SDK 目录。之后不再需要 Xcode 归档。Command Line Tools 的 `.pkg` 是同样的 xar、pbzx、cpio 层次，也能这样读取；其中的 macOS SDK 同样只有与锁文件一致才采用。

### 复用 Apple 加密镜像

把锁文件指定的 `.dmg.aea` 放在 `inputs/apple/<构建号>/`。已有对应的 Apple FCS PEM 时，放进 `inputs/apple/<构建号>/keys/<完整 .aea 文件名>.fcs.pem`。构建器核对密文和密钥摘要，在输出目录解密；没有本地密钥时从 Apple 获取。已解密的镜像也可以按锁文件的明文名放在同一构建号目录。[Apple 成员及摘要](../pins/apple.lock.toml)

## 内核、固件和启动镜像

```sh
tools/build boot --inputs /path/to/inputs --output /path/to/build
```

入口构建打过补丁的 arm64e XNU，链接 ArmCpu、ArmDTPlatform，编译原生驱动，经仓内 `tools/build-support/kc/` 链接器脚本生成 mac17j 内核集合，再编入带 DarwinBoot 的板级 UEFI。产物 `boot.img` 为临时启动用的 Android v2 镜像。不提供 Data 种子时执行诊断内核启动。仅构建一个组件可将目标改为 `kernel`、`collection` 或 `firmware`，对应产物为 `builder/out/k27/kernel.macho`、`kernelcollection.bin` 和 `piano.fd`。

打包已配好的桌面时，加 `--persistent-data --data-seed /path/to/scratch-disk.img --project-image /path/to/scratch-project.img --trust-cache /path/to/graphics.trustcache --root-image /path/to/disk.img`。空种子、项目映像和信任缓存须与准备好的系统盘匹配。`desktop` 会自动生成相互匹配的输入。
保留 disk.img 相邻的 `disk.json`、对应根卷 UUID 与配套产物。
桌面构建先完成 bundle 元数据、签名和所有文件覆盖，再组装系统盘，最后只读扫描系统盘的 System、Preboot、Data 卷和项目映像中的 Mach-O，按 XNU 的 CodeDirectory 算法选择生成信任缓存。打包器读取实际生成的启动载荷，检查其中的空种子与扫描时一致，并逐项核对嵌入的信任缓存；缺项会列出路径并使构建失败，已有产物不会被覆盖。`inventory.json` 保存清单；`non-user-executable.json` 单列没有用户态 CodeDirectory 的 GPU 着色器、启动内核及未被选择的无签名 x86 FAT 切片（对应 ARM64 切片仍检查）。任何无签名 ARM64 用户程序都会失败。直接调用 `tools/boot-build-kc.py` 打包空种子时也必须提供 `--root-image /path/to/disk.img --root-volume-uuid "$ROOT_UUID" --trust-inventory /path/to/inventory.json`。将 `ROOT_UUID` 设为同目录 `disk.json` 的 `main.volumes` 中 System 条目（`role == 1`）的 `uuid`，清单使用最终扫描结果。系统盘装好后如另行替换程序，必须按替换后的内容重新生成信任缓存。

`/init` 保留 `umask 077` 保护私有的 `/run` 和 `/lib/firmware`。每个 APFS `volume_job` 使用 `umask 022`，覆盖包显式写入 `root:root 0755` 父目录。Data 用 `tar --no-overwrite-dir` 解包，保留模板已有目录的权限和属主。失败时保留日志和进度，勿递归执行 `chmod`。

## APFS 系统卷

Linux 构建主机需要 x86_64 QEMU、可访问的 `/dev/kvm`、busybox-static、GNU tar、cpio、make、gcc-13、dpkg-deb，以及内核工具使用的 libelf 运行库。`desktop` 和 `volumes` 从固定 Ubuntu 快照取得辅助虚拟机的内核镜像、通用头文件及 amd64 generic 头文件，将三份包（约 31.5 MiB）解到输出目录，再编译 APFS 模块。构建主机可以继续使用自己的内核。离线构建时，将 `pins/image-tools.lock.toml` 中三项 `guest.debs` 的文件按原名放在 `--inputs` 目录。APFS 读写在一次性 Linux 辅助虚拟机内对本地镜像执行。

在合成镜像测试中，可显式选用 `image/apfs_vm.py` 的 `Arm64Tools`（单盘）或 `Arm64VolumeTools`（多卷，最多三块盘，仅一块可写）运行 QEMU TCG ARM64 Linux 客体。调用方须始终提供可信的只读离线工具包，初始化时按 [ARM64 固定清单](../pins/arm64-apfs.lock.toml) 校验。常规主机构建仍用 x86_64 KVM，平板 Local 与安装器入口不变。

实验性 [ARM64 组装器](../tools/build-support/arm64_bundle.py) 在 `/work/bundle` 生成私有 `android-macos` 包。调用方须隔离进程并提供可信只读输入。`assemble` 使用已校验的系统盘，`assemble_from_apple` 从七项固定的 Apple 成员生成系统盘。两者都需要匹配的发布产物和固件。

在 `aarch64` Linux 上，非 root 用户可用 Python 3.12+ 和 Bubblewrap（`bwrap`）在隔离环境中实验性离线组装预构建包。先在 Ubuntu 26.04 arm64（GCC 15、binutils、`/usr/bin/bwrap`、`dpkg-deb`、`build-essential`、`libelf-dev`、`zstd`、`tar`、`patch` 及在线模式的 `git`）下运行 `tools/prepare-arm64-kit --output "$INPUTS/kit"`（默认联网获取 11 个固定 Ubuntu 包与 2 个固定 Git 提交，也可用 `--offline DIR` 传入预备的 `.debs` 与源码包）生成 14 个文件的离线工具包（目录 `0700`、文件 `0500`/`0400`），宿主机 QEMU 运行时库须另行提供。原生执行仍待验证。

```sh
tools/build bundle --board piano --prebuilt "$DIST" --arm64-release "$RELEASE" \
  --inputs "$INPUTS" --output "$OUT" --layout android-macos \
  --disk-sectors "$SECTORS" --android-gib "$ANDROID_GIB" \
  --sums-sha256 "$SUMS_SHA256" --manifest-sha256 "$MANIFEST_SHA256"
```

`DIST` 必须是本地目录，`RELEASE` 是干净的发行版 Git 检出目录，`OUT` 为新目录或空目录。两个容量参数均为正整数，分别指定目标 GPT 的精确扇区数（每扇区 4096 字节）和 Android userdata 的 GiB 数。两个摘要须从独立可信来源取得，依次对应 `PREBUILT-SHA256SUMS` 和 `installer-manifest.json`（各 64 位小写十六进制）。`INPUTS` 下须有 `kit/`、`apple/26C62/`、`installer.img`、`installer-manifest.json` 和 `piano-firmware/`，也可用 `--firmware-root` 另指定固件目录。

常规主机组装和扫描使用 x86_64 Linux，见 [Apple Silicon 构建主机](#apple-silicon-构建主机)。平板安装器则在 arm64 RAM 环境用本机 APFS 工具直接组装。1 GiB iSC 容器有 xART、Hardware、iSCPreboot 三个卷和四个槽。`1988ee6a` 固定 `apfsprogs-volume-limit.patch`，使 `apfsck` 接受四槽，同时保留按容量计算的下限与 100 的上限。遇到旧工具报 `bad maximum volume number` 时先按当前锁重建。

```sh
tools/build volumes --inputs /path/to/inputs --output /path/to/build
```

产物为 `volumes/disk.img`（系统盘：iSC 容器装 xART、Hardware 和 iSCPreboot；主容器是 Apple 的 OS 容器扩容而成，装 System、Data、Preboot、VM，System 与 Data 同组）、`volumes/disk.json`（两个容器的位置和各卷）、`volumes/scratch-disk.img`（同样大小的空种子）、`volumes/scratch-project.img`（压紧的项目映像，配方里有 `volume = "Project"` 的文件时生成）和 `volumes/apple.trustcache`（Apple 模块）。Apple 的 System 卷只写入卷组字段；OS 和 App cryptex 放进 Preboot 的 `Cryptexes/`，System 卷的 `/System/Cryptexes` 链接正指向那里。`--cryptex-in-system` 改为把 OS cryptex 铺进 System 卷（会改动该卷，默认关闭）。系统盘大小由 `--layout` 算出，也可用 `--disk-size-mib` 指定。账户设置和本地文件覆盖通过私有 `--recipe /path/to/desktop.toml` 提供。卷内写入文件只经过 `image/apfs_vm.py` 的 `volume_job`；容器的布局、扩容、加卷和入组由 `image/system_disk.py` 直接改映像文件。APFS 工具可从锁定的 Git 提交构建，也可在输入目录放入对应的 `apfsprogs-1bd1c1c2.tar.gz` 和 `linux-apfs-rw-03187127.tar.gz`。

## 图形用户态源码

```sh
tools/build graphics --inputs /path/to/inputs --output /path/to/build
```

`graphics` 构建 [TurnipMetal](METAL.md)、进程外 `MTLCompiler` 插件、诊断探针和固件加载器。已签名的驱动包放在 `graphics/TurnipMetal.bundle`。完整 `desktop` 构建会把它安装到 `/System/Library/Extensions`，并将可执行文件和插件纳入信任清单。 当前为 TurnipMetal 1.1.0，GPU ABI 2（7 是提交方法编号）。[独立测试](../userland/bench/README.md)另在容器内编译。平台、相机及其他 kext 均启用 `-Wframe-larger-than=2048` 和 `-Werror`，只限制单帧，不证明总栈深安全。

私有源码桌面需要视频、Adreno830 和 WCN7860 文件。`tools/piano-doctor.py` 的 `feat/turnipmetal` 是流程名。它检查这些文件和部分可选项是否存在，不能认证完整私有代。

常规源码构建优先自动选择源码本地覆盖，其次是可选的 `$INPUTS/mipps_keys_local.h`（仓外 0600，只有电源编译只读挂载）。无密钥复现要确保两者均不存在。严禁查看、复制、散列或收集私有头。含密钥对象、缓存及内核集合保持私有（0600），启动载荷仅机主读取（0400）。启动时禁认证不能净化产物。

隔离公开构建内部设置 `PIANO_PUBLIC_PREBUILT=1`、`PIANO_MIPPS_KEYS_MODE=none` 和 `PIANO_DISABLE_LOCAL_MIPPS_KEYS=1`。公开版保留 5 V、符合条件的 9/12 V PD、QC、9 V PPS、上限及旁路。桌面默认 `piano-power-policy=1`，电荷泵默认关闭。显式 `piano-power-cp=1` 且准入后标准 PPS 2:1 电源预算最高 5000 mA。仅小米 5 A → 6 A MiPPS 扩展需本地密钥、兼容适配器和认证成功（最高 6000 mA）。`piano-power-mipps=0` 可禁认证。

首次构建会获取 [mesa.lock.toml](../pins/mesa.lock.toml) 固定的 Git 对象和 [metal-compiler.lock.toml](../pins/metal-compiler.lock.toml) 固定的三个 LLVM 21.1.8 源码包，在工作副本上依次应用 [Mesa 补丁](../userland/metal/mesa/series)。保留 `metal-backend/store` 供主机测试使用，将 `PIANO_BUILD_CACHE` 指向共享输入目录之外的可写路径。编译器与驱动共用同一个 Mesa 版本和着色器 ABI。仅有旧版 Mesa 检出目录时仍需获取新提交。

## 内核源码

补丁顺序、同步和导出见[内核指南](../kernel/README.md)。

追加仅修改实现的 XNU 补丁后，在派生树干净时运行 `tools/build kernel-update --inputs /path/to/inputs --output /path/to/build`，快进并增量编译改动的内核对象。再运行 `boot` 或 `desktop` 重链集合。更换工具链、内核头文件、图形源码或账户及卷配方时，使用新的输出目录。

## 在现有 Data 卷上增加 Wi-Fi（开发调试）

新建 `desktop` 已包含 Sm8750Wifi、Sm8750WifiEthernet、WCN7860 固件、固件加载器、supplicant、桌面开关、CoreWLAN 入网程序和 launchd 服务；常规更新请用 `tools/install update` 更换 `BOOT.BIN`（只读项目映像），见[升级](INSTALL.md#升级)。下面的独立 `wifi` 目标仅用于开发调试已有持久 Data 时单独构建内核集合与 Wi-Fi 文件，需传入当前使用的信任缓存：

```sh
tools/build wifi --persistent-data --inputs /path/to/inputs --output /path/to/build \
  --trust-cache /path/to/current.trustcache
```

仅开发 Data 环境可用 16 项归档（4 个 Mach-O、1 个脚本、6 个固件、5 个 plist）。正常桌面已通过 Project 映射只读 `/Library/Firmware/WCN7860` 和 LaunchDaemons。不得覆盖或重复注册。优先重建配套 desktop/KC/Project。仅无覆盖及重复任务的独立开发环境才可部署归档，回退时恢复原文件且只删除新文件。 特权加载器从此目录分块提交，驱动核验完整集合后才启动工作线程。

## 通过 USB NCM 传输安装包

桌面启动参数 `sm8750-usb-net=1` 启用 USB 以太网。在 Linux 构建主机上连接平板，为 NCM 接口添加临时 IPv6 链路本地地址，并在该接口提供安装包。

```sh
ncm=$(ip -o link | awk '/link\/ether 02:50:49:41:4e:03 / {gsub(/:$/, "", $2); print $2; exit}')
test -n "$ncm" || exit 1
managed=$(LC_ALL=C nmcli -g GENERAL.NM-MANAGED device show "$ncm" 2>/dev/null) || managed=no
if [ "$managed" = yes ]; then sudo nmcli device set "$ncm" managed no || exit 1; fi
sudo ip link set "$ncm" up && sudo ip -6 addr add fe80::1/64 dev "$ncm" nodad || exit 1
python3 -m http.server 8765 --bind "fe80::1%$ncm" --directory /path/to/build/wifi
```

macOS 会自动配置链路本地地址。按设备端 MAC 找到 NCM 接口，用该接口下载文件。

```sh
ncm=$(/sbin/ifconfig -a | awk '/^[^[:space:]]/ {n=$1; sub(/:$/, "", n)} /ether 02:50:49:41:4e:02/ {print n; exit}')
test -n "$ncm" || exit 1
/usr/bin/curl --noproxy '*' --interface "$ncm" -fS "http://[fe80::1%25${ncm}]:8765/install.tar" -o /private/tmp/wifi-install.tar
```

传输结束后，在 Linux 主机按 Ctrl-C 停止服务，在同一终端删除临时地址并恢复原有的 NetworkManager 管理状态。

```sh
sudo ip -6 addr del fe80::1/64 dev "$ncm"
if [ "$managed" = yes ]; then sudo nmcli device set "$ncm" managed yes; fi
```

### 内置扬声器与 ADSP 固件

`PianoAdsp` 读取原厂 modem 分区。常规源码构建提供 `piano-firmware/fs19xx.fsm` 时才由 [FS19xx 生成器](../drivers/board/piano/audio/fs19xx-preset.py) 处理。公开驱动不嵌入功放、触控或键盘固件，运行时可从 `EFI/DARWIN/firmware/current/` 读取核验过的机主文件。`EFI/UniXNU/firmware/` 仅兼容旧路径。GPU、视频和 Wi-Fi 仍可由私有 Project 提供。

## 蓝牙与待机（WCN7860 / `s2idle`）

桌面包含 `Sm8750Bluetooth`、`Sm8750Policy` 和 `s2idle`。驱动从原厂 `bluetooth_a` 加载 WCN7860 固件，在内核中为系统 `BlueTool` 和 `bluetoothd` 提供 H4 UART 接口。OS4 真机已注册 H4，未实测配对和音频串流。日用持久安装更新蓝牙时，重建同配置的 `bundle`，或运行 `tools/build collection --persistent-data --inputs "$INPUTS" --output "$OUT"` 后重新打包匹配的持久启动文件。`--development` 会加入 `/usr/local/bin/piano-bt-probe`，请先阅读[安全说明](../SECURITY.md)。

## 显示与外设

[板级配置](../boards/piano/board.toml) 定义 NT36532 面板、双 KTZ8866 背光与键盘引脚。[驱动清单](../boards/piano/kc-modules.txt) 决定当前内核集合包含哪些模块。

键盘固件使用 `piano-firmware/MCU_Upgrade.bin`。 公开预编译版排除 OnePlus `DpuScaleLut.h`，生成可分离线性 QSEED 滤波。与常规构建比较时注明构建类型并使用同一显示模式。

内置面板分辨率为 3200 × 2136。下表列出构建时写入显示配置的档位。系统设置 → 显示器中实际列出的档位可能较少。

| 缩放 | 逻辑桌面 | 2× 渲染缓冲区 |
|---:|---:|---:|
| 150% | 2133 × 1424 | 4266 × 2848 |
| 175% | 1829 × 1221 | 3658 × 2442 |
| 200% | 1600 × 1068 | 3200 × 2136 |
| 225% | 1422 × 949 | 2844 × 1898 |
| 250% | 1280 × 854 | 2560 × 1708 |

200% 档位的渲染缓冲区与面板分辨率一致。[desktop.py](../tools/build-support/desktop.py) 根据 [board.toml](../boards/piano/board.toml) 中的面板尺寸和档位生成配置。反馈裁切或拼接缝时，请附上当前档位、面板类型、截图和屏幕实拍照片。
- 桌面默认 `sm8750-sensors=4 sm8750-rotate=3 piano-touch-flip=2 piano-touch-rotate=1`。用 HardwareDiag 分别检查光照、背光实际响应、方向和触控对齐。机主已在 BOE 样机上确认环境光自动亮度和四向重力旋转，接上键盘盖后旋转暂停。

## 版本标识

版本来自根目录 `VERSION` 和构建时的 Git 提交。见[查看版本](FAQ.md#怎么看版本)。另用 `sw_vers -buildVersion` 核对 Apple 构建号（26C62）。正式版请核对 `CFBundleVersion`、`CFBundleShortVersionString`、项目模块兼容版本和项目内依赖版本均与当前检出的根目录 `VERSION` 文件一致。只有预发布版需要映射为 XNU 阶段后缀。

`tools/installer-build` 将完整提交号的前 12 位十六进制写入 `/etc/installer-board`，`/init` 导出 `PROJECT_REVISION`。运行时先用非空环境值，再取 `ROOT.parent` 下 `release-identity.json` 的 `commit`（12–40 位十六进制，取前 12 位转小写），最后才调用 `git`。正确打包后平板无需 Git 仓库即可离线解析短提交号。

`boot-products/current` → `boot-products/<build-id>/`. REVISION, JSON VERSION, BUILD-MANIFEST.json, format-2 install.json. SHA256SUMS 可选。验证只覆盖列出的文件，不证明 install.json 自身、额外文件或来源。

项目 bundle 的版权来自各驱动 JSON 描述文件的必填 `copyright` 字段；外部描述文件仍从钉住源码取得时，本地同名 JSON 只声明 bundle 元数据。纯原创组件显式写空字符串，构建追加项目版权；缺字段或字段非字符串会失败。

## 独立安装器与安装包

主机 `tools/install install` 新装和重装均止于预览。机主可从[平板安装](INSTALL.md#在平板上安装)流程确认写入。以下为双启动源码构建。

```sh
tools/build bundle --inputs /path/to/inputs --output /path/to/build \
  --layout android-macos --disk-sectors "$DISK_SECTORS" --android-gib "$ANDROID_GIB" &&
python3 tools/build-support/release_manifest.py verify /path/to/build/bundle-android-macos
```

构建和规划布局 · macos, linux-macos, android-macos, android-linux-macos. 不支持持久写入独立 v2。无 Android 的现有安装要求引导组件匹配。先按[操作手册](INSTALL-RUNBOOK.md)核实容量。 平板新装仅提供两种含 Android 的布局。

以下复用仅指源码构建。在已经跑过 `desktop` 的输出目录上，内核、驱动、固件、图形库和系统盘按各自的输入核对后复用，系统盘大小与布局不符时重建，随后重打 BOOT.BIN。`tools/installer-build` 只复用同一输出目录内通过核验的 `installer.img`（`bundle` 使用 `$OUT/ram-installer/`）。镜像、`.installer-version` 或 `ram-inventory.json` 缺失，或标记与当前构建标识及清单摘要不匹配时，工具会重新构建。标记匹配后若镜像或导出文件核验失败，工具会报错并停止。同一输出目录先后打两种布局时，系统盘和 BOOT.BIN 按后一种重建。先打好的安装包自带 BOOT.BIN 和系统盘存储，不受影响。`--dry-run` 预览命令，仅按大小估算系统盘能否复用，大小相同不代表缓存有效。

`--esp-files /path/to/esp-files` 按 ESP 相对路径加入共享文件。勿放入身份和传感器包。`--recipe` 与 `desktop` 相同。未指定 `--firmware-root` 的源码包仅在 6 个 WCN7860 文件均匹配原始参考时可省略完整 ESP 固件代。指定完整代时，格式 2 包包含 `esp-firmware-00.bin` 至 `esp-firmware-16.bin` 和 `esp-firmware.json`，以 `esp_firmware_sha256` 绑定。仅 FAT 镜像内有固件的早期包须重建，不能当作旧式内嵌包。主机升级按需在替换 `BOOT.BIN` 前发布完整代，传感器包可独立修复。

[Wi-Fi OTA 设计](WIFI-OTA-DESIGN.md)仅供只读诊断，不授权写入待更新包或试启动。

运行 macOS 时，USB 调试设备的产品名是 `piano macOS debug`，固定调试序列号为 `PIANODBG`。升级后，以序列号命名的串口路径可能变化。RAM 安装器使用平板本身的序列号，选择安装目标时不要填 `PIANODBG`。

桌面、安装包和带种子启动默认启用 NCM 和控制台，裸启动不同。开发模式开放无认证 USB shell 与远程 HID，仅桌面和安装包加入 piano-bt-probe 和 piano-abi-probe。只连接隔离可信主机。见[安全说明](../SECURITY.md)。

开发构建的 `boot` 与 `desktop` 还接受 `--boot-arg NAME[=VALUE]`（可重复）：追加一个内核启动参数，与默认参数同名时替换默认值。常用实验参数包括默认关闭的 `sm8750-wifi-peerflush=0`（拆链前冲刷 TID）与 `native-ufs-rpmb-ro=0`（只读 RPMB LU `0xC4` 会话边界），以及当 `/chosen/piano-cover-auth` 缺失时默认启用（`1`）、可传 `piano-keyboard-auth=0` 关闭的 WN8030 离线认证会话状态机。

安装包可能很大，且含 Apple 文件和本机输入，始终留在本地。使用方法见[安装](INSTALL.md#主机预览)。离线回归不触碰设备：

```sh
python3 tests/installer/test_install.py --logs /path/to/private-test-logs -v
python3 tests/installer/test_transport.py -v
```

第一条还可用 `--recorded-gpt /path/to/private-gpt-capture.txt` 输入同机 `sgdisk --print`、`--info` 和 `lsblk` 读数；源码夹具仅保留通用几何，真实设备 GUID 留在本地日志。

**安装器回归测试**　在 `test_install.py` 和 `test_transport.py` 之外，用 `tests/image/test_system_disk.py` 检查目录权限，用 `tests/installer/test_stock.py` 模拟合并后占位和非空快照拒绝，用 `tests/installer/test_installer_image.py` 检查无 Git 解析。另验打包镜像的身份文件和导出值。HyperOS 4.0.6.0 真机只读 RAM 和 ARM64 tmpfs 验证通过。主机新装仅预览，真机擦盘新装须机主确认，仍待验。

### 分步构建（开发者）

源码 `bundle` · kernel → RAM installer → desktop → Stage 0 → installer-pack. `boot-esp-persistent.img` → `uefi-esp.img`.

```sh
python3 tools/installer-build --inputs /path/to/inputs --output /path/to/ram-installer
```

仅 `installer.img` 和 `installer-manifest.json` 是安装器发布候选件。`esp/`、`build.json`、`initramfs.list`、`ram-inventory.json`、`.installer-version` 与 UI 中间产物留在构建目录。直接使用镜像须先独立核验，再运行 inspect 验证 GPT 和实时 FDT。

```sh
python3 tools/install inspect --serial DEVICE_SERIAL \
  --installer-image /path/to/ram-installer/installer.img
```

`tools/boot-hook.py --android` 保留原厂 v4 内核和回滚索引。`--no-android` 的独立 v2 输出不能用于本机持久化写入。安装器试启动的是 RAM 中的 `uefi-esp.img`，最终 `boot_a` 的冷启动需要单独验证。可单独构建 Stage 0。

```sh
tools/build stage0 --inputs /path/to/inputs --output /path/to/build
```

在已安装的平板上临时开发启动，可把 `BOOT.BIN` 和 `UniXNU.efi` 组成仅供 `fastboot boot` 的未封装 AVB 镜像（最大 240 MiB）。仍读取 ESP 身份和菜单，驱动也可能读取 ESP 固件。持久化系统即使从 RAM 启动仍可写 UFS。

```sh
python3 tools/boot-hook.py --no-android --stage0 /path/to/build/stage0.bin --uefi /path/to/build/boot-esp-persistent.img \
  --bundle /path/to/build/BOOT.BIN --boot-manager /path/to/build/UniXNU.efi -o /path/to/ram.img
```

系统盘大小须与目标布局一致。`tools/build desktop --persistent-data --layout linux-macos`（或 `macos`、`android-macos`、`android-linux-macos`）按布局给 `macos` 分区的大小算出系统盘大小，大小不符的已有系统盘会重建。可先查询：

```sh
python3 tools/installer-pack --print-disk-size-mib --layout android-macos
```

```sh
python3 tools/installer-pack --inputs /path/to/inputs \
  --installer-image /path/to/ram-installer/installer.img \
  --disk /path/to/build/desktop/volumes/disk.img --payload /path/to/build/BOOT.BIN \
  --stage0 /path/to/build/stage0.bin --uefi-esp /path/to/build/boot-esp-persistent.img \
  --esp-files /path/to/esp-files \
  --layout android-macos --version "$(cat VERSION)" --output /path/to/bundle
```

查询和打包时使用相同的 `--layout` 和容量参数。打包器会核对 `disk.img` 和 BOOT.BIN 里的空白磁盘种子，两者都要与查询结果等大。用 `--esp-files /path/to/esp-files` 传入 `EFI/UniXNU/` 及其他共用文件，保留它们在 ESP 中的相对路径。每台设备的传感器数据和身份文件单独生成，不放入安装包。

主机新装与重装只预览。私有格式为 `disk.sparse`（块 0 清零）与 `disk-header.sparse`（块 0）。

安装包还包含 `installer.img`、1 GiB 的 `esp.fat`、`BOOT.BIN`、`VERSION`、`stage0.bin`、`uefi-esp.img`、`UniXNU.efi`、`unixnu.toml` 和格式版本 2 的 `install.json`。Linux 布局另含 `Ext4Dxe.efi`。安装器按计算的 ESP LBA 修正 FAT 的隐藏扇区字段，再将 ESP 转换为稀疏镜像。`VERSION` 记录版本、系统盘大小和程序标识（`root_code_sha256`）；升级时 `tools/install update` 会读取平板上的实际 APFS 容器并比对 System 卷 UUID 与 `root_code_sha256`，判断是否需要替换 System 与 Preboot。跨 macOS 构建时主机须核实不重叠工作区，在旧卷旁写入新卷并保留 Data。引导是否重建及试启另行判断。同构建平板更新要求匹配的扫描、实时检查点、引导和本机资料。

用 `tools/install` 预览本机的分区几何。安装器保留 LUN0 的前 33 个分区，实际空间以本机预览为准。
