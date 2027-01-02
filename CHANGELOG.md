<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 更新记录

[English](CHANGELOG.en.md)

> 本仓采用独立版本号（自 **`1.0.0`** 起），记录 `counhopig/xiaomipad-8pro-macos-linux` 在小米平板 8 Pro（`piano`）上的演进；下方 `0.11.0` 及更早版本为上游 [yzddmr6/onepluspad-2pro-macos](https://github.com/yzddmr6/onepluspad-2pro-macos) 的历史记录（原样保留）。小米平板 8 Pro 的实际支持情况以[本仓硬件状态](README.md#硬件支持状态)为准。

## 2.5.0

2027-01-02 · 小米平板 8 Pro（`piano`）· macOS 27.3（`26C62`）

- **离线内置安装器与零 GitHub 新装**　`installer.img` 内置并按 SHA-256 校验全部 6 个无密钥公开预构建产物，联网校时优先访问 `www.apple.com.cn`；内置校验通过的全新安装即使联网也跳过 GitHub 和菜单安装器（仍需联网获取 Apple 恢复文件和解密材料），并补充双语 HTTP 代理说明。（#318、#326）
- **ESP 多代清理与顺序峰值核算**　按簇精度逐次核算更新轮换的峰值空间。三系统布局下仅对合法的 `linux_rootfs` 菜单路径豁免 ESP 查验，畸形路径仍失败关闭。延迟清理时保留 `confirmed-installer.json` 清理重试记录，在 320 MiB 更新门限前按精确标签摘要恢复丢失确认记录并安全回收未引用的旧安装器代次，触控启动保持离线。（#324、#341，修复 #342）
- **自动停用 macOS 系统更新**　全新 Data 盘与仅升级 ESP 后启动时关闭自动下载、macOS 升级、系统数据、关键安全更新及后台安全改进（`SplatEnabled`），在 `/Library/Managed Preferences/com.apple.SoftwareUpdate.plist` 部署标准 XML1 并通过 `UF_IMMUTABLE`（`uchg`）保护与加锁后描述符复核应对 `ManagedClient` 刷新（跨重启与 `ManagedClient` 验证通过，无 `cfprefsd` plist 报错），支持通过 `/var/db/piano-allow-macos-updates` 显式退出。（#325、#339、#344）
- **挂起前取消睡眠的唤醒修复**　修复电源键触发 `Software Sleep` 后在挂起前取消并回退至 `ON_STATE` 时漏发 `WillNotSleep` 的问题，避免约 49 秒后的 `powerd` `emergency sleep` 息屏锁死。（#328，修复 #321）另将睡眠策略 sysctl 读取缓冲扩至匹配 2048 字节格式化器，避免 733 字节响应触发 `ENOMEM` 而禁用睡眠策略。（#313）
- **Touch ID / Goodix 显式启用基础与 16 GiB QTEE 启动**　新增按需离线采集 4 个私有 Goodix 资产（处理高通 ELF `PT_DYNAMIC`/`PT_GNU_RELRO` 别名段），在新 Data 上以父目录 `0711`、文件 `0600` 私有暂存，公开产物零厂商字节。无旧包时于内存合成 10 个初始化包并保留旧包兼容回退。启动早期预分配 QTEE TA 与 `0x7e000` 载荷缓冲（复用前全量清零），消除 16 GiB 实机上的 `QTEE -12 (-ENOMEM)` 并完成 `gfpia.mdt` 加载与 `GoodixCall` 往返；但合成 `cmd 1000` 当前返回 TA 拒绝 `-1`，完整录入与解锁仍保持默认关闭的实验状态待后续跟进。同时合入默认关闭的 `/arm-io/mesa`、GPIO85 唤醒（`sm8750-sleep-wake=0x23`，PDC 124 / SPI 667）、串行删除抢占与代数锚点防回滚、`InstallationSecret` 认证的 NVRAM 绑定、`KeyStoreStandIn` BioUnlock、用户态选择器 10 以及双语 `SECURITY` 边界说明。（#314、#315、#320、#322、#327、#329、#332、#334、#336、#338、#343）
- **触控笔充电仲裁逻辑、macOS CI 与脚本加固**　新增触控笔充电仲裁纯逻辑主机模型（板级驱动保持 `Charging=false` 仅探测），上线只读 `macos-15` Apple Silicon CI（14 个套件），在安装器与指纹脚本入口启用 `set -e`（`errexit`），并完成全套双语文档同步。（#323、#333、#335、#337）

**待实机验证范围**　完整 Goodix 录入与原生解锁（待解决合成 `cmd 1000` 的 TA 拒绝 `-1`）、GPIO85 熄屏唤醒、重复按电源键取消睡眠回归，以及丢失确认记录的实机恢复仍待后续确认。

## 2.4.9

2027-01-02 · 小米平板 8 Pro（`piano`）· macOS 27.3（`26C62`）

- **触控板与键盘**　键盘驱动将待确认的单指轻点延迟 80 ms。期间若识别到双指手势，就取消轻点，避免滚动前误发 `leftMouseDown`。（#298，修复 #295）
- **Adreno GPU 与 Metal 第二轮优化**　`machdep.sm8750_gpu_memory` 按来源和跨度区间统计 SMMU TLBI 切分，并记录失效操作耗时。Metal 用两个槽位合并上传底层私有存储不同的纹理。回收命令缓冲区时只取一次池锁，解锁后按先进先出顺序关闭缓冲对象。（#299、#300、#301）
- **充电**　SC8541 的 PPS 电压请求为卸载回弹预留 200 mV 余量。确认线损过高后，独立锁存保守电压上限。故障快照跨会话保留 `FaultMs` 和 `FaultIbusMa`，硬件 `VBUS_ERRORHI` 保护继续生效。（#302）
- **电源诊断**　新增只读的 `AdspMetadataSha256` 和四槽 `McaUsbCProbe`。队列繁忙时，每个未发送的槽位可在空闲时再提交最多两次。USB 连接状态或供电合约代次变化后自动重新探测。充电策略和哈希校验保持不变。（#303、#310）
- **启动与 Fastboot**　`boot-switch next fastboot [--no-reboot]` 设置下次进入 Fastboot，默认由 macOS 正常重启。私有 KPI `_sm8750_prepare_fastboot()` 的强符号定义也恢复了非 root Aqua 会话中 `PianoStatus` 的 Fastboot 功能。（#304）
- **Gunyah 虚拟化第 17 阶段**　`--docker-ssh-pubkey` 启用受限的 `docker-ssh` 账户，供 `DOCKER_HOST=ssh://` 使用。启用 `--strict-blk-serial` 后，`init-switchroot` 按序列号识别 virtio-blk 磁盘。可选的 `--data-disk` 在 OpenRC 和 Docker 启动前挂载槽位 5 的持久化 ext4 数据盘。六设备配置仍待 SM8750 RM 实机验证。（#305、#306、#308）
- **安装器**　遇到 `Unfinished LP snapshot` 时，`stock-probe` 和 `probe-stock` 只读检查 `/metadata/ota` 和 `-cow` 头部，输出脱敏的 `snapshot_diag` 结果。安装仍会被阻止。（#307、#283 第一阶段）
- **主机构建**　@RikkaCode 新增实验性支持，允许普通用户在 `aarch64` Linux 上离线组装预构建包。仍待原生 ARM64 主机运行验证。（#292、#240）
- **文档**　REQ-022 更新了 17 个 Markdown 文件，包括 7 对中英文指南（14 个文件）和 3 份英文子系统 README（`boot-mailbox`、`adreno830`、`power`）。（#309）

**RC4（`baa7760a`）在 `f51fb109` 上的实测结果**

- `boot-switch next fastboot` 正常重启至 Fastboot，全程 13.06 秒，未出现黑屏。
- `hardware-diag` 结果为 `12/12 PASS`，第 180 秒时 `guard_healthy=true`。内核崩溃、真实 SMMU 故障和 GPU 恢复均为 0 次。
- GPU 第二波优化的 TLBI 遥测已生效，锁定内存回落至 79 MiB。
- `PianoKeyboard` 显示 `mt=1`，轻点已启用，错误数为 0。主机回放验证了 80 ms 的轻点延迟，双指滚动手感仍待触控板交互实测。
- `PianoChargePump` 显示 `MiPpsKeys=10`、`HwFaultLatched=0`。主机在 40–250 mΩ 范围内扫描验证了 200 mV 裕量，高压降下从 95% 充至 100% 的压力测试仍待接入充电器完成。
- `McaUsbCProbe` 两轮共 8 次探测均返回 `ok/0/280`（8/8），`send/ffffffff` 出现 0 次，`Supervised=1`、`UCSIError=0`。

## 2.4.8

2027-01-01 · 小米平板 8 Pro（`piano`）· macOS 27.3（`26C62`）

- **ARM64 离线组装**　实验性组装器可使用已校验的系统盘，也可从七项固定的 Apple 输入生成系统盘，组装私有包。感谢 @RikkaCode 完成 RFC #240 第三、四阶段。（#279、#285）
- **USB 3.0 主机**　UCSI 刷新期间，PortSession 保留已确认的方向和 VBUS。方向变化待确认时重新采样 GPIO61，USB 3 与 DP 共用时按所选通道设置 PHY 方向。感谢 @SKI-NIGHT。（#282）
- **充电**　驱动记录首次总线故障并立即撤回请求。符合条件的瞬时故障在回退后允许一次受监督的 500 mA 降压重试。严重或重复故障在休眠和停机交接期间保持锁定，直至确认拔线。（#286，修复 #284）
- **Adreno 830**　新增各环 PM4 封装和争用计数、标准包对照测试、表面到达各阶段耗时及 SMMU TLBI 计数。桌面持续争用时，申请切换到应用环的等待时间从 100 ms 缩短至 6 ms，受保护的时间片仍为 2 ms。（#287、#288、#290）
- **TurnipMetal**　同步纹理传输确认完成后才复用暂存区，最多保留一个 4 MiB 共享缓冲区。分段提交遭拒时隔离完成状态不明的工作。无需反馈的 Metal 4 提交跳过末尾隐式 WFI 时间戳采样，保留经典路径时间戳和所有分段屏障。（#289、#291）

在 `f51fb109` 上运行 dev RC1 `da2fe936e375`，6 GiB 拷贝达到 52.35 GB/s，读到了 #287 和 #290 的计数器，从争用到请求切换最长 7.06 ms。暂存传输 100/100 逐字节一致，未引起额外的 TLB 失效或页面固定操作。测试期间无内核崩溃或 SMMU 故障。实验性组装器与故障恢复目前仅经主机测试，原生 ARM64 组装、真实适配器瞬时故障触发及交互式 3D 游戏性能分析仍待验证。

## 2.4.7

2027-01-01 · 小米平板 8 Pro（`piano`）· macOS 27.3（`26C62`）

- **空密码账户**　KeyStoreStandIn 现按 ShadowHash 校验空密码并解锁设备与会话密钥包，恢复桌面小组件对 Class C 数据的访问，解决只显示占位符的问题。（#271）
- **管理员密码验证**　LocalAuthentication 和「隐私与安全性 → 仍要打开」现可使用经验证的软件 ACM 凭据。新安装的初始管理员可获得软件 SecureToken。升级保留 Data 卷时可能沿用旧的禁用标记，处理方法见[常见问题](docs/FAQ.md#如何通过-gatekeeper-的仍要打开批准第三方-arm64-应用)。（#272）
- **安装与更新**　UniXNU 现可解析 bootconfig 未加引号的值中的 `=`，修复国行 HyperOS `OS4.0.6.0.XPYCNXM` 上的 `Volume Corrupt` 报错。请同时[升级](docs/INSTALL.md#升级) ESP 上的 `UniXNU.efi`。（#273）
- **APFS 工具**　RikkaCode 新增可选的 QEMU TCG ARM64 Linux 客体，用合成的 System、Data 和 Project 镜像测试单盘与多卷流程。默认 x86_64 KVM、平板 Local 和安装器流程不变。（#254、#277）

## 2.4.6

2027-01-01 · 小米平板 8 Pro（`piano`）· macOS 27.3（`26C62`）

- **相机与硬件 ISP**　停流时复查已关闭的电源轨，避免 `ldoi1` 瞬时读数误锁存故障。复用经核验的 MCLK PLL0 待机配置并检查输出就绪状态。只有实际尝试启动 PIX 后才允许回退到 RAW。（#264、#267）
- **硬件诊断**　HardwareDiag 识别 `NativeUfsRoot`、`Sm8750Bluetooth` 和 `PianoCameraExtension`，启动时请求蓝牙权限。修正原厂 `LpdEnableRaw=0` 误报，保留 `Serious` 温控警告和原有命令行计数。检查 `Sm8750Torch` 就绪状态时不点灯，手动控制使用 `/opt/piano/bin/piano-torch`。（#265、#266）
- **应用签名**　完整签署 HardwareDiag.app 和 PianoStatus.app，签名覆盖 `Info.plist`。预构建包保留两份 `CodeResources` 和 PianoStatus 繁体中文资源，并增加打包还原测试。（#268）
- **分支与 CI**　常规改动进入 `dev`，`main` 用于已验证的发布和紧急修复。CI 检查两个分支，发布前须完成集成检查、真机验证与文档审查。（#262）
- **文档**　全面审查安装、升级、Android 恢复、Gunyah、驱动和用户工具指南，重写双语 README，区分主机测试与真机结果。（#258、#259、#260、#261、#263）

**实测范围**　BOE 16 GB / 512 GB 的 RC2（`ea008a79`）通过 12/12 项 JSON 诊断，两款应用及两个命令行工具均通过严格签名验证。后摄 S5KJN1 连续 8/8 轮 Photo Booth 取景正常停流，前摄 OV32D40 的 153 帧记录来自 v2.4.5，均为 1080p 30 fps NV12、`clean=1`。锁屏期间未复测前后摄交互切换或蓝牙授权弹窗。CSOT、其他容量、国际版硬件和 Global ROM 仍需单独验证。

## 2.4.5

2027-01-01 · **正式版** · 小米平板 8 Pro（`piano`）· macOS 27.3（`26C62`）

### Gunyah 硬件虚拟化（独立工具，默认不打包）

- Stage 16 的 `gh-linux --share-ro <host_dir>` 通过 `9P2000.L` 实时只读共享宿主机目录（槽位 4，门铃 14），已在 `f51fb109` 实机验证。用 `PIANO_SHARE_RO=1` 运行 `alpine-vm.sh` 构建镜像后，`init-switchroot` 在 `/chosen/piano,share-ro` 为 `1` 时将共享目录只读挂载到 `/mnt/share`。见 [Gunyah 指南](docs/GUNYAH.md)。（#246、#250）
- arm64 OCI 7.4 客户机内核内置 VirtIO 9P 和 9P POSIX ACL 支持。宿主机的 `fs_walk.h` 从固定的根目录逐级只读查找，拒绝路径越界、符号链接和跨设备访问。（#242、#243）
- `p9_wire.h` 编解码 `9P2000.L` 帧并识别写操作，`p9_fid.h` 限制 fid 数量并管理其生命周期。`p9_ops.h` 只读分派请求，写操作返回 `EROFS`，`Tremove` 同时释放有效 fid，遇到未知 fid 则返回 `EBADF`。（#244、#245、#247）
- `p9_dev.h` 将 9P 接入 MMIO 分离式队列，`diagnostic.h` 提供共用的非阻塞 `stderr` 诊断输出。（#249）

### 电源与充电（问题 #248，小米 67 W MiPPS）

- 初始请求为 5 V / 3 A（`rdo=0x1304b12c`）时，若同一代的最新能力中有经校验的 5 V 和 9 V 固定 PDO（100–5000 mA），允许一次受限的 MiPPS 认证探测。（#253）
- 快速 PPS 从恒流转入恒压（`cc->cv`）降流前，分阶段卸载并联降压支路，在满足保护条件时每步下调 PPS 电压 20 mV。OS4 上要求 ICL/FCC 的 `0/500` 写入均获确认，写后回读 `ICL == 0` 并核验新的 `0x20004` 电流样本，跳过不支持的 FCC（`0x2005`）回读。热保护、故障、断连、睡眠和强制降流仍立即处理，未改动 SC8541 寄存器设置。（#256）

两项充电改动均通过宿主机测试，待用小米 67 W 充电器实机复测。

### Wi-Fi / SSH ESP OTA 只读检查

- `tools/piano-wifi-update` 和 `plan.py` 通过固定主机密钥的 SSH 在本地检查前后采集并比对只读实时快照，仍返回 `can_stage: false`。（#241）
- `test_boot_trial.c` 和 `loader.py` 模拟恢复整份介质镜像以及选择器应答丢失后的重启。（#251）
- 中英文[设计规范](docs/WIFI-OTA-DESIGN.md)明确各层信任边界。`write_provider` 仍为 `unsupported`，`DarwinLoader.c` 保持 `trial = NULL`，NEXT 试启动仍禁用。（#252）
- 仅在宿主机端，`EspNextLayout.h` 统一 UUID 的规范表示，核对磁盘和 ESP 身份并检查 A/B 两个预留记录扇区。测试跟踪读取范围以核验边界。（#255）

## 2.4.4

2026-12-31 · **正式版** · 小米平板 8 Pro（`piano`）· macOS 27.3（`26C62`）

### Gunyah 硬件虚拟化（独立工具，默认不打包）

- `virtio-blk` 按设备封装请求状态，按磁盘槽位路由 MMIO 和门铃，并通过 `VIRTIO_BLK_T_GET_ID` 返回各槽位固定的磁盘序列号。（#231、#233）
- `gh-linux` 可搭配 `--disk-rw` 使用 `--seed-ro <path>` 挂接只读项目盘（槽位 3，门铃 13），拒绝两个路径指向同一文件。宿主机设置 `/chosen/piano,seed-ro` 后，`alpine-vm.sh` 构建的双盘镜像中的 `init-switchroot` 核对两块盘的固定序列号和读写模式，再将项目盘只读挂载到 `/mnt/project`。见 [Gunyah 指南](docs/GUNYAH.md)。（#235、#236）
- Gunyah `Create` 返回 `kIOReturnNoMemory`（`0xe00002bd`）时，`gh-linux` 在标准错误中提示等宿主机内存压力下降后重试，或调低 `--mem-mb`。（#237）
- `--raw-console` 用 POSIX 自管道、`sigaction(SIGWINCH)` 和 `poll()` 替代 `sigwait(SIGWINCH)`，启动时在锁内重新读取终端尺寸，修复 macOS/XNU 上实时调整终端尺寸和客户机关机时监听线程退出的问题。（#238）

### Wi-Fi / SSH ESP OTA 只读检查

- 宿主机差分测试用同一组合成磁盘镜像对比 C++ 的 `EspNextLayout.h` 和 Python 的 `next_layout.py`，标出尚未解决的载荷与容器长度不匹配问题。NEXT 试启动仍禁用，`write_provider` 仍为 `unsupported`。（#234）

## 2.4.3

2026-12-31 · **正式版** · 小米平板 8 Pro（`piano`）· macOS 27.3（`26C62`）

### Gunyah 硬件虚拟化（独立工具，默认不打包）

- 无需特权的用户态 `gh-nat` 提供 DHCP、UDP 转发、DNS 代理和 TCP 转发。`--forward` 仅在 `127.0.0.1` 监听 TCP。
- `gh-linux` 支持 `--cpus 1|2|4` 和 `--mem-mb`（512 至 2048 MiB 的偶数值），通过 `/chosen/rng-seed` 和 `/chosen/piano,utc-seconds` 向客户机传递随机种子和 UTC 时间。
- `kernel-oci.py` 和 `oci-7.4.fragment` 提供可复现的 arm64 OCI 客户机内核构建流程。`alpine-vm.sh` 离线构建 Alpine Linux 镜像，用 `switch_root` 切换到 ext4 根文件系统，SSH 仅接受密钥认证。可用 `--docker` 加入以 root 运行的 Docker。见 [Gunyah 指南](docs/GUNYAH.md)。
- `virtio_blk` 流式处理大型多段请求，并公布 `VIRTIO_BLK_F_SIZE_MAX` 和 `VIRTIO_BLK_F_SEG_MAX` 限制。（#225）
- 可选的 `--raw-console` 通过 `VIRTIO_CONSOLE_F_SIZE` 提供初始终端尺寸，收到 `SIGWINCH` 后实时更新。（#224、#228、#230）

### 启动管理器与 Android 启动头 v4

- `UniXNU.efi` 可从经校验的 v4 `bootconfig` 补回安装器缺失的序列号。先校验 ABL 与 `bootconfig` 中的解锁和槽位状态，拒绝重复的状态键。仅在需要补充参数时更新一次设备树属性 `piano,abl-bootargs`。解锁要求不变。（问题 #189，#208、#210、#213）

### Wi-Fi / SSH ESP OTA 只读检查

- `receipt.py` 验证签名安装回执，要求回执中的恢复镜像身份与 PREV 实测证据匹配。引导程序流式计算 `BOOT.PREV.BIN` 的 SHA-256，`PianoBootMailbox` 和 `boot-switch --ota-status` 提供该测量结果。（#199、#205、#206、#212、#226）
- `next_layout.py` 离线检查 `macos_esp` 上的 `BOOT.NEXT.BIN` 布局和恢复空间。`plan.py` 根据离线启动证据对签名候选包执行只读诊断。（#222、#227）
- NEXT 加载器保留已测量的字节范围，宿主机模拟覆盖重试和回退。NEXT 试启动仍禁用，`write_provider` 仍为 `unsupported`。（#229）

### Touch ID / Goodix 路线 B 准备检查

- `piano-fp-cli doctor` 仅通过元数据检查 sudo 准备情况，不调用传感器。`validate-assets.pl --report` 离线检查全部 16 个文件，一次列出所有缺失或无效项。中英文常见问题文档均介绍了这项文件检查。（#219、#220）

## 2.4.2

2026-12-31 · **正式版** · 小米平板 8 Pro（`piano`）· macOS 27.3（`26C62`）

### 屏幕键盘

- 一键切换停靠、桌面悬浮和横屏分体布局，触控板模式固定停靠。拖动紧凑悬浮键盘底部的把手即可移动键盘。系统会记住相对位置，旋转屏幕后自动将键盘限制在可见区域内。（#184）

### 睡眠、唤醒与外设

- 从进入睡眠起算，至少 45 秒后，若延迟不足 1 秒的电源键、开盖或实体键盘输入到达时系统处于稳定的 DarkWake 状态，仍可触发完整唤醒。（#183，跟进 #180）
- `Sm8750UsbHost` 报告首次 SPI 133 中断风暴，并合并记录 Apple xHCI 状态变化。时钟关闭时，寄存器采样推迟到恢复后，若最终仍无法采样，则标记为不可用。（#182）
- 蓝牙 H4 接收缓冲区放不下 FIFO 中的待收数据时，避免 CPU 忙等重试。计算所需空间时，`RX_LAST_VALID` 为 5–7 按 4 字节处理。此项调整仅涉及传输调度，A2DP 音频断续问题仍待验证。（#188）
- 物理拆下磁吸键盘保护套时，`PianoKeyboard` 清除 `CoverPower.h` 中的 `touchSeen_` 标志，让重新连接的键盘可以再次回退到鼠标模式。（#195）

### Wi-Fi OTA 只读预检

- `UniXNU.efi` 将所选 Darwin 启动包的 SHA-256 记录到 `/chosen/piano-ota-v1`。仅在确认已识别的卷为 `macos_esp` 时，才一并记录其分区 UUID。（#191）
- `PianoBootMailbox` 发布可选的 `boot_evidence`。`userland/esp-update/preflight.py`（#192）和 `boot-switch --ota-status`（#193）将其解码为 `loaded_sha256` 等字段。
- `drivers/soc/ufs/EspNextLayout.h` 只读检查 `macos_esp` 的 GPT 和 FAT32 布局，验证 `BOOT.NEXT.BIN` 是否占用连续区间。远程验证仍默认拒绝通过，仍不支持写入 ESP（`write_provider: unsupported`）。（#196）

### 独立 Gunyah 用户空间工具（默认安装包不含）

- `gh-linux` 可用 `--disk` 挂接只读磁盘镜像（#186），或用 `--disk-rw` 启用写入（#187）。若客体未协商 `FLUSH`，则采用直写模式。
- 可用 `--net-fd` 通过继承的 Unix 数据报套接字启用 `virtio-net`（#190），用 `--cpus 1|2` 选择单核或双核 SMP，默认仍为单核（#194）。
- `gh-nat` 新增以太网、ARP、IPv4 和 ICMP 的基础报文处理，尚不转发流量。（#197）

## 2.4.1

2026-12-31 · **正式版** · 小米平板 8 Pro（`piano`）· macOS 27.3（`26C62`）

### 充电与温控

- 监管充电时阻止空闲睡眠，退出旁路前先降低充电电流上限。保留此前的温度和电荷泵读数，便于排查异常。
- CPU 温度首次达到 94°C 时立即限制睿频。调度器按实际睡眠时间衰减负载估计，减少唤醒后的多余升频。

### 屏幕键盘与指纹

- 屏幕键盘跟随桌面插入点，空格键显示当前输入法。自动弹出不可用时仍可手动输入，PianoStatus 会说明原因。
- 个人版可选装 Goodix 指纹工具。启用指纹认证（Touch ID）需要所有者提供本机的私有资源。安装前校验资源，失败时回滚。在 PianoStatus 中管理指纹或更改授权设置时须验证本机所有者身份。

### 更新与虚拟化

- 工具在本地校验已签名的 OTA 包，再通过固定主机密钥的 SSH 连接执行只读预检。启动邮箱尚未提供全部必要信息，预检会阻止远程校验。目前不支持写入更新。试启动选择逻辑仅在模拟存储上验证。
- Gunyah 单虚拟 CPU Linux 客户机使用独立启动器 `gh-linux`，默认安装包不含该工具。启动器新增可选的双向 virtio 控制台，启动和客户机错误写入标准错误。客户机完整启动及最终发布包的安装和升级仍待实机验证。

## 2.4.0

2026-12-30 · **正式版** · 小米平板 8 Pro（`piano`）· macOS 27.3（`26C62`）

### Wi-Fi、蓝牙与 PCIe 运行时电源管理

- **WCN7860 PCIe 与 MHI**。缓存 PCIe 电源管理能力并记录 MHI 状态转换增量。新增默认关闭的影子门铃，限制每轮 ER0 排空的工作量。协商 16 个 MSI 向量，失败时回退到单向量。
- **断链保护与空闲节能**。挂接全局 SPI 140 前设置 PARF 掩码 `0x7f800002` 并清除待处理中断。断链时阻断 SM8750 PCIe 出站访问。ASPM L1（`aspm`）、MHI M2（`mhipm`）和 WMI IMPS（`imps`）可独立开启，默认均为 `0`。
- **收发与扫描**。`en0` 发送时只需一次复制即可将数据包写入 DMA 缓冲区。编码 AWDL 对端的传统速率，在 A-MSDU 子帧间保留 MPDU 元数据。Apple80211 各读取线程使用独立扫描游标，隐藏网络仅统计成功的扫描。
- **关联与蓝牙**。对端明确拒绝时终止关联，收到完整的开放网络信标时清除过期 RSN 信息，已授权链路空闲时降低轮询频率。使用单调时钟确定认证轮询截止时间，在 AirLink 媒体字典中发布 IEEE 802.11 自动模式，过滤常规 errno 日志。蓝牙 LE 随机寻址须经控制器确认，限制 CVSD 路由并按接收节奏写入 SCO 音频。

### 显示、图形、视频与相机

- **夜览与刷新率**。通过 SM8750 DPU UCSC 在线性光空间应用夜览。可从菜单栏为当前会话切换兼容的刷新率。实验性 DisplayPort 在发布所选时序后确认模式切换完成，在 IOWorkLoop 外等待。
- **Adreno 830 与多媒体**。在恢复和电源状态切换前统计 GPU 驻留时间，等待 WPTR 时释放环形缓冲区锁。关键帧间隔取帧数与时长限制中更严格的一项，编码器销毁时先完成待处理帧再应答 `einv`。相机使用 ARM64 NEON 对 420v 输出降噪。

### 输入、屏显键盘、菜单栏与传感器

- **PianoTouchKeyboard**。新增触控板模式。桌面手动打开的键盘固定在底部，仅在遮挡插入点时避让。忽略 `IOUserResources` 下没有传输类型的 DriverKit 虚拟键盘。
- **会话与状态**。`piano-osk` 按有效 UID 区分 Aqua 与 LoginWindow，实时刷新锁屏状态，修复 `PianoStatus` 显示“Unavailable”的问题。指纹可用性归入硬件卡片，支持离线导出有大小限制的脱敏诊断信息。`sm8750-rotated` 改由 IOKit 和会话通知驱动。
- **按键与触控笔**。解锁后同时按下电源键和音量减键，松开时截图。实体按键独立消抖，空 HID 报告不再触发键盘提频。将 Focus Pen 的蓝牙低功耗压感和按键信息与面板坐标合并到鼠标事件流，落笔时预唤醒 GPU。

### 温控、电源、虚拟化与安装

- **CPU 与 ADSP**。启动后前 45 秒将睿频上限设在能效拐点。CPU 传感器超过 90°C 时有限度地软降频，保留 118°C 硬件被动温控和 125°C 紧急停机。默认优先级（`NONUI`）交接不再触发交互频率下限。ADSP MDT 解析失败时释放固件镜像。
- **实验性 Gunyah（第 1–4 阶段）**。睡眠恢复后唤醒仍在运行且未滞留的 vCPU，在唤醒等待者前保存 RM 退出原因。新增 XNU 补丁，为命名内存分配锁定的连续物理页。命名 RAM 与启动镜像后端尚未启用，type 0 ABI 保持不变。
- **镜像与安装器**。`project-links` 和 `persist` 日志移出控制台，轮转时防范符号链接误写。限制 RAM 临时空间，复用同系统版本的下载前重新校验，保护 Wi-Fi 页面切换，连接成功后才保存代理，并串行处理工作线程交接。

### 验证范围

- **BOE 实机**。候选构建 `2edd2ff1c499` 使用持久化种子 `73de0598` 启动进入 macOS，未见内核崩溃、SMMU 故障、DPU 欠载或 GPU 恢复。Wi-Fi 首轮用时 479 ms 进入任务模式（`PARF 7f800002`，SPI 140 杂散中断及保护触发均为零）。夜览 UCSC 生效，DPU 在 119.893 Hz 下完成 1832/1832 次压缩 10 位翻转。`piano-osk` 报告 `session=aqua`。蓝牙、音频、相机和旋转正常。
- **温度**。温控驱动在 809 ms 时挂接，稳态温度为 60–66°C。45 秒限频结束后，Prime 核睿频时曾短暂达到 103.9°C，计划继续调校。
- **仅主机检查**。可选 Wi-Fi 节能模式（`aspm`、`mhipm`、`imps`）、外接 DP 显示器、尚未启用的 Gunyah 第 4 阶段后端，以及使用最终公开发布包进行端到端抹盘安装和升级，均待实机验证。

## 2.3.0

2026-12-30 · **正式版** · 小米平板 8 Pro（`piano`）· macOS 27.3（`26C62`）

### 图形与外接显示

- **TurnipMetal 1.1.0（PR #96）**。修复 Gen8 环形缓冲区围栏写入只检查一半的问题，加强 GX 恢复期间的中断保护，并在 SMMU 中断入口记录活动队列与围栏。同步 NIR 和 ir3 修复，校验 LLVM 原子读写，串行处理呈现和调度事件回调。
- **10 位色升级与回退**。压缩 `&BGA` 帧统一采用 `ABGR2101010`。**升级和回退都必须使用同一构建的完整 `BOOT.BIN`**，让只读 Project 卷中的 `TurnipMetal`、`gop-shot` 与 KC 中的 `Sm8750Dpu` 保持一致。混用版本会误读帧格式。
- **实验性 DisplayPort 与色彩**。断开通知前排空扫描输出，训练时根据关闭训练图样的应答决定是否继续，支持 HBR3 和加扰 TPS4 速率回退。隔离损坏的 EDID 条目及扩展块，停止重试永久拒绝的外显帧。新增 `qdcm-to-icc.py`，可用规范化 QDCM 数据或实测 xy 坐标离线生成 ICC 配置文件。
- **垂直消隐时间戳（PR #100）**。在垂直消隐边沿原子采集 ABI 2 `FrameInfo` 时间戳，内屏进入空闲并停止扫描时清除旧样本。
- **测试用 DP 接收端（PR #101）**。支持在 1440p60 和 2160p60 两种模式间切换，可通过 `machdep.sm8750_dp_test_plug` 模拟热插拔。

### 输入、无线与电源

- **屏显键盘与指纹**。内置签名的 `PianoTouchKeyboard`，可从 `PianoStatus` 菜单栏开关原生键盘，支持分体布局和受保护会话。默认账户关闭备用键盘。手动打开菜单时才查询实验性 Goodix 驱动和服务的可用性。该状态不代表已录入指纹、启用 PAM 或支持原生 Touch ID。
- **Wi-Fi、AWDL 与蓝牙**。仅在无线电空闲时执行周期扫描，按 AWDL 调度选择信道。蓝牙扫描等待前一次扫描结束时休眠等待 UART 接收事件。
- **功耗、显示与触控**。GPU 跟踪视频帧率，低电量模式允许使用 607 MHz。关机或重启前确认充电退出完成，入睡期间排队处理主动唤醒。输入事件重新启用空闲内屏的 DPU VSync，合上键盘盖时屏蔽面板触控。
- **相机、存储与 USB**。改善顶灯下前摄人像测光与白平衡。UFS 在支持时启用 WriteBooster，由四个专用线程处理完成通知。USB HID 接口匹配优先选择 Apple DriverKit 驱动。

### 安装器、系统与验证

- **独立 EFI 更新（PR #71，议题 #62）**。可由主机通过专用 RAM 会话单独更新 EFI。平板安装器支持 evdev 备用导航，确认操作仍需经验证的触控面板。新增脱敏 Fastboot `preflight` 检查，检查更新失败后可更换网络或代理重试。
- **磁盘与备份**。同步后读回磁盘元数据，不一致即停止。逐项验证 ESP 备份文件后才写入备份记录。
- **副核首次启动（PR #99）**。串行启动副核并保留 `ArmCpu` 在注册期间的上线状态，避免注册返回时覆盖已上线的状态。
- **视频、构建与文档**。未上电且尚未占用资源的新解码会话在映射前返回忙。源码构建在缓存前检查 KC 链接后的安全钩子类型。新增实验性 Gunyah 虚拟化组件和 `piano-virt`。双语 FAQ 补充 Mac 键盘与触控板共享、迁移助理反复提示重启及指纹状态说明。
- **实机与主机验证边界**。PR #96 报告 BOE 实机候选构建 `b921c014` 成功启动并恢复持久卷。内屏在 119.876 Hz 下完成 538/538 次压缩翻转，期间未见 GPU 恢复、SMMU 故障或 DPU 欠载。主机编译器测试通过。该轮未做 `gop-shot --10bit` 截图或长时间 `piano-bench` 压测，也未验证色准、外接显示器兼容性、指纹认证或最终发布包的端到端安装与回退。
- **原地升级**。先在设备外独立备份。仅在同为 `26C62` 且 System、Preboot 和启动钩子匹配时，兼容的 ESP 更新才可保留 macOS `Data`、Android 用户数据与 LUN0 布局。仅用 `fastboot boot installer.img` 临时启动，**切勿将 `installer.img` 刷入 `boot_a`**。

## 2.2.1

2026-12-30 · **正式版** · 小米平板 8 Pro（`piano`）· macOS 27.3（`26C62`）

### 核心稳定性与安全修复（4 项 P0 + 同源 P1）

- **视频、Wi-Fi/AirLink 与 UFS（PR #57）**。`d0d42d14` 在 `Sm8750VideoVTEncoder.h` 中按累计槽位限制 `ReferenceL0` 写入，修复重复 plist 键导致的内核栈越界写；`8a922478` 为 `IOSurfaceAllocSize` 计入首平面 `planeAlignment`，避免非 4K 对齐分辨率退化为 CPU 拷贝。`a77caec4` 在 BSD 附加与 `registerService()` 之前为 `awdl0` 设置 `HiddenInterface=true`，避免 `configd` 为 `awdl0` 建网口服务并干扰局域网 mDNS；`4d950186` 仅在首个成功 GTK 轮询后累计组播丢包，防止密钥轮换锁死自愈。`6a603dc4` 在 `NativeUfs` 通用槽位检查与轮询提交路径加入 `hostPowerClocksUp()` 时钟门控，避免关钟窗口触发总线异常。
- **背光与显示（PR #53）**。`37fdbe03` 在双 KTZ8866 `applyLamps()` 所有返回路径与启动发布前、持有 `hwLock` 期间恢复共享 I²C 引脚，消除休眠并发竞态。`d5691bbd` 修正 `DpuDsc.h` 的 C++20 `constexpr` 限定写法。
- **电源与充电（PR #52）**。`f546a2ce` 在 `AppleSmartBattery::stale()` 与 s2idle 唤醒路径（锁外）重置 `reserveState`，消除低电插充唤醒误触发紧急休眠。`12f2c2ce` 让 SC8541 `writeChecked()` 在掩码读回出现瞬态位翻转时要求新的一致读对且不重放写入，同时记录失败字节；`f379b233` 补充无密钥 OS4 合同恢复与 5000 ms 退泵重启冷却时间线回放测试（未改既有充电策略）。

### 输入、手写笔、外接显示、图形、相机与加密

- **键盘盖、触控板与屏显键盘（PR #47、PR #60）**。`9f2de36d`（议题 #42 第一阶段）在 `CoverMt` 接管多指手势期间停止合成 `fr.button = 1` 假微动脉冲并移除错帧抬手回落点击路径；`93143b42` 拆出触控板独立故障恢复路径，截断坏尾仅释放卡死触点而不释放长按修饰键。`aa27c10c` 让 `piano-osk` 联合检查 `_UniversalAccessAssistiveControlIsRunning` 与 `UASwitchControlIsEnabled`（符号不可用且 Assistive Control 在虚拟键盘偏好关闭时运行时按未知态不干涉），修复偏好与进程失步。
- **手写笔 PR2a（PR #49，议题 #33，`7451af06`）**。修正 BOE `p81 35-02-0b`（NT36532E 固件 `0x13`）+ Focus Pen Pro `P81C` 的 Type-29 平面行主序排布与倾角标定；保持 `piano-touch-stylus=0` 默认行为不变且不发送主动开笔命令（PR2b/PR3 仍在评审中）。
- **外接 DisplayPort（PR #54）**。`0e64d59e` 补齐 CTA VIC 120（3840×2160@120 64:27）；`39c4a09f` 在纯 `BSD-2-Clause-Patent` 热插拔路径支持零未压缩 RGB 的纯 DSC 显示器探测、按训练实得链路重建模式表并在切换 FEC/回退 RGB 前安全退役链路。
- **TurnipMetal（PR #59）**。原样同步上游 6 项修复（`ea55f703..c264e920`：hazard 缓存命中借用指针减 ARC 开销、half/float 舍入保留 `-0.0`、AIR 1.8 可选 LOD/bias 采样、half/bfloat 算术与余数、动态 `memset` lowering、编译器测试仅拷贝序列化 NIR），并单独分离本地回归测试提交（`2a70f54d`）。
- **相机扩展与加密（PR #55、PR #58）**。`dc227bb9` 为 `PianoCameraExtension` 加入无溢出 NV12 长度计算与双平面拷贝前校验及 C11 ASan/UBSan 套件。`2bb93b67` 为 `NativeAES` 同步 raw AES-ECB/CTR 与可选 IV 支持，保留 ECID-only 128 位 CBC 派生键策略与逐次 `cc_clear` 擦除。

### 安装器、文档与实机验证边界

- **安装器与文档（PR #46、PR #48、PR #56）**。`cef0ccaa` 区分 Android A/B 切槽与一般 GPT 不匹配并在启动 RAM 安装器前提示当前激活槽 B（所有受保护 GPT 不匹配仍致命阻止）；`fdc0fa67` 新增双语《恢复原厂 Android 与 GPT 核验指南》（`docs/RESTORE-ANDROID.md` / `docs/RESTORE-ANDROID.en.md`）；`b23eef34` 补充 Docker Desktop（EL2/`kern.hv_support`）限制与 Colima 替代方案（修复 #44）；`c7ed1fd6` 将 `pins/stock-piano.toml` 头部注释改为纯文本上游元数据溯源说明。
- **实机与主机验证边界**。国行 16 GB / 512 GB BOE `p81 35-02-0b`（macOS 27.3 `26C62`，基于 `aa27c10c` 构建）实机冷启通过：SSH 61.5s 上线、`WindowServer` 空载 CPU `0.0%`、`dmesg` 异常 `NONE`、`awdl0` 已确认 `HiddenInterface=Yes` 且无 IPv4/网口服务、`NativeAES` 开机 KAT 通过、`piano-metal-probe` 正常、`piano-osk --probe` 通过、键盘盖唤醒 ACK 全 `0`、`PianoTouch` 息屏唤醒 0 ms 恢复（`errors=0`）、`Sm8750Dpu` 1,493 帧 0 欠载、`Sm8750Bluetooth` 0 重同步、`NativeUfs` 0 错误。WN8030 双指滚动与外接纯 DSC 显示器热插拔、4K120/5K60 DSC 及整机睡眠（`pmset sleepnow`）仍待实机/社区进一步验证。
- **[原地升级](docs/INSTALL.md#升级)**。升级前请先做独立离线备份。同一 `26C62` 构建下从 `2.2.0`、`2.1.1`、`2.1.0`、`2.0.0` 或 `1.4.0` 升级至 `2.2.1` 仅更新 ESP，保留 macOS `Data`、Android 用户数据与 LUN0 分区布局。

## 2.2.0

2026-12-29 · **正式版** · 小米平板 8 Pro（`piano`）· macOS 27.3（`26C62`）

### 实验性 USB-C DisplayPort 外接显示（PR #43）

- **默认开启，供社区试用**。`d586380c` 接入 I2C3 `0x42` 上的 DIO4485 SBU 多路复用器和共享 QMP 组合 PHY。`a8b3617f` 为 `Sm8750Dp` 加入 SST/DSC 链路训练和可选 DP 音频回调。`c84ad912` 通过 `NativeGopDisplayExternal` 和 `Sm8750Dpu` 独立输出外屏（`CTL1/LM4-5/DMA0-2/INTF0`），由 `IOPower` 按 `Sm8750Dwc3 -> Sm8750UsbHost` 父子关系安排电源顺序。
- **实机未接外屏**。国行 16 GB / 512 GB BOE `p81 35-02-0b` 在 macOS 27.3 `26C62` 连续启动 3 次（1 次 Fastboot 冷启、2 次 `sudo reboot` 热重启），无内核恐慌（`piano-panic-record: none`、`piano-reset-cause: orderly restart`）。`WindowServer` 空闲 CPU 占用 0.1%。
- 内屏（`3200x2136@120 Hz`、`swap-finishes-unseen=0`）与外屏（`frames-shown=0`）实例均活跃。`Sm8750Dp = off`（`aux=0`、`aux-errors=0`）。`IOPower` 已确认上述父子关系（`sm8750-usbhost-pm = ready`）。`Sm8750Dpu` 欠载 0 次、SMMU 故障 0 次、`scale-ready=Yes`。`pmset displaysleepnow` 后唤醒，`PianoTouch` 在 0 ms 内恢复（`errors=0`）。
- **仅有代码或主机模型，尚未实测**。USB-C 转 DP/HDMI 显示器或扩展坞的热插拔、4K120、5K60 DSC、DP 音频、USB 3 与 DP 共存，以及整机睡眠唤醒（`pmset sleepnow`）和 `sm8750-dp=0` 启动均待实测。主机模拟仅验证了 40,000 轮 USB 电源管理挂起与恢复顺序。
- **停用与反馈**。若 USB-C 转接器或扩展坞影响启动，**先拔掉转接器或扩展坞**，恢复正常启动。随后从双启动 Ubuntu 或 RAM 安装器编辑 `macos_esp` 上的 `EFI/UniXNU/unixnu.toml`，或回退到 `v2.1.1`。在 `id = "macos"` 的 `[[entry]]` 中，若已有 `args`，**在原值的结束引号前追加 ` sm8750-dp=0`**。重复的 `args` 键可能导致加载器无法解析 TOML。仅在该键不存在时添加 `args = "sm8750-dp=0"`。`DarwinLoader` 将条目 `args` 追加到 `/chosen/piano-boot-args`，同名参数以最后一次为准。无需重建 `BOOT.BIN` 即可停用 DP 的路径仅在加载器和驱动代码中核对过，尚未在实机上复测。报错请附转接器和显示器型号，以及 `piano-panic-record` / `machdep.sm8750_last_console` 或 USB `COM8` 控制台日志。

### 图形、显示、背光与触控

- **TurnipMetal（#36）**。`4cc55a1c` 同步至 360 项一致性测试套件。`d047998b` 让 memoryless 缓冲池保留空闲缓冲区 15 秒，内存紧张时清空。
- **背光与显示（#37）**。`PianoBacklight` 将零尼特请求限制在 `piano` 最低可见亮度（`7f961641`）。`NativeGopDisplay` 在黑屏时推迟扫描输出，安全释放被替换的等待图层（`50e7c190`）。可移植 DP 核心选择最低可用链路速率，切换模式时复用 EDID，并准备双通道 DSC 模式（`f5b23b0d`、`212899bb`）。
- **触控（#40，`212f264d`）**。显示唤醒后重新学习失效的矩阵基线，避免残留按压帧造成误触（#34）。
- **手写笔 PR1（#38，议题 #33，`093b9c57`）**。`StylusHidModel.h` 支持 `M80p` 和 Focus Pen Pro `P81C`，修正 14 位压感和笔身按键描述符。`StylusSolver.h` 的 Type-29 定点解算器已通过主机测试。PR1 仅提供笔报告和解算基础，默认 `piano-touch-stylus=0`。BOE 实机平面转置和 HID Pen 接入仍待 PR2a/PR2b。

### 菜单栏、安装器、Wi-Fi、蓝牙与 AirDrop 准备

- **界面（#35）**。PianoStatus 新增重启更新流程、十进制存储容量和繁体中文（`zh-Hant`）（`ffe2b6bc`）。构建时从根目录 `VERSION` 读取 `2.2.0`，写入 `PianoStatus.app` 的 `CFBundleShortVersionString`。“关于”显示此版本，更新检查也用它与最新版本比较。平板安装器在设置程序响应前显示中性启动卡片（`8284b9ad`）。
- **无线与镜像（#39）**。Wi-Fi 校验 `en0` 父节点并准备 AirLink TX 池（`70274b6d`）。蓝牙处理重复 BLE 扫描并保留暂存的 H4 字节（`504afb8b`）。镜像默认 `PINPairingAirDrop = 0`，用 `uchg` 保护受管理的 `SetupAssistant` plist（`30e935ab`）。`piano` 的端到端 AirDrop 传输、蓝牙音频与配对仍待实测。

### 账户、安全与升级

- **Wave 2B（仅澄清文档，无代码变更）**。基础 Apple 账户登录可用（App Store 下载与 iCloud 同步仍待验），但以下依赖 SEP 的功能仍不受支持：**查找我的 Mac 开关**、激活锁（`mobileactivationd` 已停用）、FileVault 和 iCloud 高级数据保护（ADP）。本地密码由 `KeyStoreStandIn::fvVerify` 使用真正的 PBKDF2 校验。`piano` 没有 Apple 硬件 SEP，无法提供由 SEP 支持的 `LocalPolicy`、`UIK`/`UCRT` 或设备所有者凭据。macOS 原生 ACM 内核扩展在 `acm_fastsim` 软件模式下仅通过内核私有接口 `performCommandV3` 接受凭据上下文注入。项目明确不逆向 ACM 的私有内核凭据接口，也不注入凭据上下文。
- **原地升级**。请先在设备外独立备份。同为 `26C62` 时，从 `2.1.1`、`2.1.0`、`2.0.0` 或 `1.4.0` 通过 ESP [升级](docs/INSTALL.md#升级)至 `2.2.0`，保留 macOS `Data`、Android 用户数据和 LUN0 分区布局。

## 2.1.1

2026-12-29 · **正式版** · 小米平板 8 Pro（`piano`）· macOS 27.3（`26C62`）

- **平板新装（PR #31，修复 #27）**。`/init` 保持 `umask 077`，APFS `volume_job` 改用 `umask 022`。覆盖包显式写入 `root:root 0755` 父目录，Data 解包用 `tar --no-overwrite-dir` 保留模板目录权限和属主。
- **离线提交号**。安装器打包提交号并导出 `PROJECT_REVISION`，可从 `release-identity.json` 回读，无需 `git`。在线安装仍需下载发布资产和 Apple 文件。
- **原厂固件**。确认 HyperOS `4.0.6.0.XPYCNXM` 的 Virtual A/B 合并完成后，`super` LP 解析接受 `UPDATED`（`0x4` 或含只读位的 `0x5`）、空 `cow` 组和零 extent 的 `*-cow` 占位。仍拒绝已分配空间的快照。
- **双语文档**。指南与子系统说明补充双路 QSEED4、冷唤醒 LUT 重载、三页 Liquid Glass PianoStatus 和无 SEP 时不支持查找我的 Mac 与 FileVault 的限制。修正从 `VERSION` 派生包版本的规则和只读 `inspect` 示例，按版本区分验证记录。
- **[原地升级](docs/INSTALL.md#升级)**。从 2.1.0、2.0.0 或 1.4.0 升级前独立备份两套系统。同为 `26C62`、System/Preboot 和引导钩子匹配且无需替换系统时，更新 ESP 即可保留 macOS 用户数据、Android 用户数据和 LUN0 布局。旧安装缺少匹配扫描时先用主机检查。
- **验证范围**。#27 通过 HyperOS 4.0.6.0 真机只读 RAM 与 ARM64 内核 tmpfs 检查。平板擦盘新装、重装、恢复 Android、CSOT `42-02-0a` 实机、缩放冷唤醒目视检查、内置相机采集和 `piano` 端到端 AirDrop 仍待验证。

## 2.1.0

2026-12-28 · **正式版** · 小米平板 8 Pro（`piano`）· macOS 27.3（`26C62`）

在同一 `26C62` 构建上，系统和引导钩子匹配时，可从 2.0.0 或 1.4.0 [原地升级](docs/INSTALL.md#升级)至 2.1.0。更新 ESP 文件即可保留 macOS 的 APFS `Data` 卷、Android 用户数据和 LUN0 分区布局。升级前请独立备份两套系统。旧安装缺少匹配的扫描记录时，请先用主机检查。

### 显示缩放（#28）

- Sm8750Dpu 的 QSEED4 硬件缩放现支持覆盖全屏的双路 VIG（VIG0 + VIG1 各 1600 像素，接 LM0 + LM1）和四路 VIG。驱动在开始服务前发布缩放就绪状态，开始服务后才允许通过 sysctl 读取 MISR。冷唤醒时仅在 CTL 活跃时重载缩放系数表。
- BOE `p81 35-02-0b`（OS4.0.6.0）已直接启动到此前会冻结的已保存模式 `1280×854 @ 2×`（UBWC 2560×1708）。运行中切换五档 HiDPI（250% 2560×1708、225% 2844×1898、200% 3200×2136、175% 3658×2442、150% 4266×2848）均显示正常，`sm8750-dpu-scale-ready=Yes`、`result=shown`、`frames-copied=0`，欠载、解码错误、SMMU 故障和锁存超时均为 0。CSOT `42-02-0a` 实机验证和缩放状态下冷唤醒的目视验收仍待完成。

### PianoStatus（#25、#29）

- 菜单栏指标两侧留白更紧凑、对称。GPU 显示频率上限（如“未限频 · 最高 1100 MHz”）。Liquid Glass 面板改为“概览 / 供电 / 硬件”三页，共用待启动提示。“概览”和“供电”同步显示 80%、85%、100% 和旁路选项，标准设置经驱动确认后隐藏重复说明。
- 自适应深色衬底减少背景文字干扰，空值和空闲接口自动隐藏，小窗口可整页滚动。修正“整机估算”“最活跃接口”标签并统一内存压力指示颜色。五套原生 `arm64e` 测试通过，已在壁纸和系统设置窗口上实机截图检查三页。

### 升级指南（#26）

- 中英文指南区分保留数据的升级与全新安装、重装及恢复原厂系统，并列出各操作对两套系统数据和分区的影响。

## 2.0.0

2026-12-28 · **正式版** · 小米平板 8 Pro（`piano`）· macOS 27.3（`26C62`）

本版加入中英文触控安装器，可从机主自己的 HyperOS 提取固件。BOE 样机已分别验证 RAM 安装器和无密钥 Option A 构建的 macOS 首次启动。下列变更自 1.4.0 起算。

**全新安装会清空 Android 用户数据，重装会清空 macOS 数据。** 请先独立备份并阅读[安装指南](docs/INSTALL.md)。核对同一版本的 `installer.img` 与 `installer-manifest.json`，仅用 `fastboot boot` 临时启动，切勿将安装器刷入 `boot_a`。

### 安装、更新与分发

- 3200×2136 的 LVGL 界面在 RAM 中运行，用户态解码 THP 触控并使用本机校准，`ath12k` 提供 Wi-Fi。机主在平板上长按两秒确认写入。本地操作与 USB ACM 恢复共用一把写锁，主机上的 `tools/install` 全新安装和重装止于预览。
- 从 1.4.0 [升级](docs/INSTALL.md#升级)前核对 26C62、扫描记录与实时检查点，`BOOT.BIN` 和 `VERSION` 须配套。缺少匹配记录、跨 macOS 构建或需要重建引导时转主机处理。跨构建会在旧卷旁写入新 System 与 Preboot 并保留 Data，重建引导须通过 UEFI 试启。
- UniXNU 的“安装与更新”入口不扣减已安装系统的启动次数。固件通过 `/chosen/piano,abl-bootargs` 传递 ABL 命令行。`installer-self-image` 验证新一代 ESP 安装器后原子切换菜单，等匹配的 EFI 启动再清理。arm64 `apfs.ko` 匹配 `7.4.0-rc2-piano113`，修复后的 `apfsck` 可检查 1 GiB iSC 为 xART、Hardware、iSCPreboot 预留的四个槽位。
- [Option A](docs/BUILD.md) 将 `tools/build prebuilt` 的六个公开文件与两个安装器文件分开，递归审计排除 Apple 载荷、厂商固件和私钥。UEFI 移除 `SecParti.cfg` 与 `--secpart`。只读采集使用本机 `super`、`persist`、`modem_a` 和 `bluetooth_a`。触控、键盘和功放在运行时读取 ESP 上的固件或预设。组装后的安装包须私有保存。
- 公开构建使用线性 QSEED 滤波，保留 5/9/12 V PD、QC、充电上限、旁路和最高 5000 mA 的标准 PPS 2:1 电荷泵。仅小米 MiPPS 从 5 A 到 6 A 的认证扩展需要机主的本地密钥。

### 候选版后的实机修复

- **#19、#21 · PianoStatus** 从右向左排紧图标和读数，把余量留在起始端。图标与读数的间距通常为 4 pt，网络项为 3 pt，项目间距为 11 pt。为 `99.95 W` 舍入到 `100 W` 及 `GlyphUnknown` 仪表预留宽度。间距测试覆盖 1× 和 2× Retina。
- **#20 · 显示、触控与 Wi-Fi** 新增九个固定版本的 `piano113` 模块，包括 `qcom-vadc-common`、`qcom-spmi-adc5-gen3`、`qcom_pdr_msg`、`pdr_interface`、`aux-hpd-bridge`、`fsa4480`、`pmic_glink`、`pmic_glink_altmode` 和 `phy-qcom-qmp-pcie`。启用 `clk_ignore_unused pd_ignore_unused regulator_ignore_unused` 防止探测期间断电。`installer-ui` 在 `/dev/fb0` 交接时限次重试，启动日志私存于 `/run/installer-setup.log`。Wi-Fi 依次加载 PHY、PCIe 和 `ath12k`。
- **#22 · 多 ROM 固件** 支持 `OS3.0.303.0.WPYCNXM` 和 `OS4.0.6.0.XPYCN`。后续 OTA 必须通过分区与路径白名单、ELF/MDT 非重叠区间及哈希检查。GPU SQE 至少 32 KiB，AQE 至少 8 KiB，版本均须非零。蓝牙 NVM 上限统一为 16,384 字节。已知地区严格区分国行 `bd_p81.elf` 与 Global `bd_p81gl.elf`。采集、打包、桌面和驱动共用 `EFI/DARWIN/firmware/current/COMPLETE` 的实测长度和 SHA-256 清单，保留 `previous/` 供回退。通过结构校验不代表每个 OTA 都已实测。
- **#23 · RTC** 固定并加载 `nvmem_qcom-spmi-sdam.ko` 和 `rtc-pm8xxx.ko`，`installer.img` 合计 27 条模块路径，已对照导出表核验 2,278 项符号导入。`/etc/installer-board` 的 `CLOCK_FLOOR` 取提交时间与 2026-01-01 UTC 的较晚者。启动时在 ACM 路径之外只读 `rtc0/since_epoch`，仅用下限至 2100 年之前的值设置系统时间。
- **#23 · HTTPS 校时** 仅在时钟低于下限或尚未确认时，第一阶段才用 `X509_V_FLAG_NO_CHECK_TIME` 暂缓证书日期检查。仍校验 CA 和主机名，`NoRedirectHandler` 拒绝重定向，要求 `CLOCK_FLOOR ≤ Date < 2100`，计入最多一小时的 `Age` 后仍须早于 2100 年。先写 `/run/installer/clock-unconfirmed` 再设临时时间。第二阶段使用全新默认 TLS 连接，误差不超过 60 秒才清除标记。失败时保留标记，仅在回退目标仍低于下限时尝试按单调时钟补偿回退。

### 图形、外设与桌面

- [TurnipMetal 1.0.0](docs/METAL.md) 集成上游 `b3a3e7f` 和本机固件与带宽策略，新增光线追踪、网格着色器、稀疏内存、Metal 4 张量、机器学习、管线归档、分块着色器、图像块和光栅化速率图。GPU ABI 为 2，提交选择器为 7。仅启用四混合器硬件路径时，缩放光标能在 GPU 等待期间独立移动。双混合器 BOE 默认使用 WindowServer 软件光标。
- VideoToolbox 改进 8K 编码、低延迟码率控制和队列拒绝处理，关闭时等待完成回复并释放资源。AirPlay 选择 H.264。修复功放 I²C 强上拉、增益取整和音频周期存储，改进蓝牙宽带 SCO、LE 扫描与唤醒、Wi-Fi AirLink 归属及停滞链路恢复。
- 传感器采集支持多种 ODM 路径和 66 份参考文件。主机可单独修复传感器包。`piano-touch-rotate=1` 使触控跟随方向。HID 暴露两个 CPU 簇和 GPU 温度、电池温度、净电流与电压，样本缺失时撤回读数。非 PD 接入也会刷新电量计。
- PianoStatus 修复 18 项审计问题。启动时读取驱动的充电上限，偏好不同时可一键恢复已存设置。区分输入功率与电池功率，在取消重启后显示待生效的下次启动项。直接读取 `main` 上的 `CHANGELOG.md` 和 `CHANGELOG.en.md`，解析时排除嵌套示例。1.4.0 与本版候选版均会收到 2.0.0 提示。`VERSION`、固件标识、清单、`CFBundleShortVersionString`、`CFBundleVersion` 和项目内依赖版本统一为 `2.0.0`。
- 恢复 16 KiB 用户映射，保留各方电源轨请求，平衡空闲保持和显示电源切换。缩减键盘、音频和 USB 栈帧后，所有 kext 启用 `-Wframe-larger-than=2048` 和 `-Werror`。USB 角色切换保留传输归属，UFS 回收延迟完成请求并报告轮询 DMA。区分可编程鼠标与键盘，批量读取引导数据并验签，改进菜单写入、磁盘和辅助程序错误处理。CI 安装 `dtc`，传感器 RPC 测试修复唤醒竞态。

**早期实测（#10–#11）** 之前的 BOE 测试通过 `metal-conformance` 358/358，光追达 411.6 M rays/s，计算达 2664.8 GFLOPS，管线构建耗时下降 77.0%。跳过绑定后的恢复耗时 2011.9 ms，120 Hz 光标持续更新时等待 2022.3 ms。另测过 8 位 8K HEVC 编码、4K 低延迟编码和六项 HID 读数。这些数据来自此前的测试，8K 结果不包含帧率承诺。

### 本版实机验证与范围

机主在 BOE `p81 35-02-0b`、HyperOS `OS4.0.6.0.XPYCN` 的小米平板 8 Pro 上完成以下验证，保留了 Android 和 macOS 用户数据。

| 路径 | 实测结果 |
|---|---|
| RAM 显示与触控 | `fastboot boot installer.img` 未写 `boot_a`。`af54000.displayport-controller` 绑定成功。两次轮询（200 ms）后 `fb0` 切到 3200×2136 `msmdrmfb`，`/dev/dri/card1` 可用。显示子系统和两路面板电源在 133 秒后仍开启，未再出现 31.7 秒断电。`installer-ui` 正常运行，`nt36532e-thp` 在 124 ms 收到首帧（5192 字节），`thp-touch` 提供 `/dev/input/event3`。 |
| RAM 时钟与网络 | PMIC `rtc0` 在启动 6.37 秒时同步至 2026-12-28 UTC。`1c00000.pcie` 建立 PCIe Gen 3 ×2 链路，`wcn7860 hw2.0` 上线。`installer-net scan` 在 2.4 和 5 GHz 扫到 20 多个热点。 |
| OS4 固件 | `collect-owner`、`unpack`、`verify` 和 `stage_esp` 成功处理全部 17 个文件并发布带回退副本的清单。变化的文件为 `gen80000_aqe.fw`（25,340 字节）、`gen80000_sqe.fw`（111,892 字节）、`gen80000_zap.mbn`（12,088 字节）及 `vpu35_4v.mbn`（2,413,256 字节）。 |
| 无密钥启动 | 全新环境构建的六文件 `DIST` 不含厂商固件或私钥。主机用 `tools/build bundle --prebuilt` 和 `--firmware-root` 加入本机 OS4 固件，核验 `BUILD-MANIFEST.json` 的 28 个文件后，首次即启动 macOS 27.3（`26C62`）。 |
| 图形、视频与显示 | `/Library/Firmware/` 的 SHA-256 与本机 OS4 一致。`Sm8750Gpu`（Adreno 830、TurnipMetal、`sm8750-gpu = 2`）通过 PAS 13 ZAP，`Sm8750Video`（`sm8750-video = 6`）通过 PAS 9 VPU35。VideoToolbox 的原生 V11 AVC、HEVC、VP9、AV1 检查返回 0。`Sm8750Dpu` 在双 KTZ8866 下以 3200×2136、120 Hz 运行，欠载 0 次、故障 0 次。 |
| 输入、音频与无线 | `PianoTouch` 到达阶段 7，`PianoKeyboard` 到达阶段 6，`PianoKeyboardMT` 与 `AppleMultitouchTrackpadHIDEventDriver` 配套运行。`PianoAudio` 报告 `PlaybackAmplifiers=ready`（4 个 FS19xx 与 ADSP）。`Sm8750Wifi` 的 `en0` 为 −25 dBm、2402 Mbps。`Sm8750Bluetooth` 注册 H4。 |
| 电源 | 无密钥 `PianoChargePump` 无 `MiPpsKeys` 属性（0 个密钥），`Present=1, Enabled=1, Faults=0, HwFaultLatched=0`。`PianoChargePolicy` 正在监管。机主在另一次私有构建中单独验证了 `MiPpsKeys=10`。 |
| 光感与旋转 | `Sm8750Sensors` 从 ESP 载入 318 项、338,483 字节的 `piano-sensors.pack`。机主确认 `Sm8750AlsService` 实时光感、自动亮度与 `sm8750-rotated` 四向重力旋转均正常，接上键盘保护套时暂停旋转。 |
| PianoStatus | 五套已签名的 `arm64e` Darwin 测试 `boot_state_test`、`update_test`、`metrics_test`、`test_power`、`StatusFixture.app` 均以 0 退出。`popover-test` 的 `en` 和 `zh-Hans` 均通过，机主目视确认桌面间距，两份 GitHub 更新日志均返回 HTTP 200。 |

**尚未实机验证** 的范围包括 CSOT 面板、Global ROM 平板、蓝牙配对与音频串流、内置摄像头采集，以及 FAT 重命名途中真实掉电。Global 板文件仅经主机模拟测试。平板端清盘全新安装、重装、`restore-android` 及在时钟为 1970 年的未改动原厂 HyperOS 上经 Wi-Fi 从 GitHub 下载发布包，仅有相应的主机、QEMU 或 KVM 测试覆盖。实机无线测试止于扫描，ESP 更新未清空数据。

## 1.4.0

2026-12-27

### 图形与显示

[TurnipMetal v0.17.0](https://github.com/yzddmr6/onepluspad-2pro-macos/tree/8ba1bacd308cd8c9f370867ffa0f331450a854c4) · macOS `26C62`

以下为 2026-12-27 在 16 GB / 512 GB `piano` 上以 `500a4b3a` 配套 TurnipMetal v0.17.0 桌面与启动镜像实测。

- **单一签名驱动包**。`TurnipMetal.bundle` 在独立进程中加载 `libAdrenoCompiler.dylib`。Metal 4 编码器、间接命令缓冲区（ICB）、8×8 SIMD 组矩阵和资源冲突跟踪共用锁定版本的 Mesa 后端。LLVM 21.1.8 执行优化。共享纹理和事件协调 CPU、合成器和编码器访问，上传前拒绝截断的着色器数据。
- **Adreno 830**。WindowServer 独占环 0，可抢占三个应用环。应用公平共享 GPU 时间。调频器使用面板帧截止时间，触摸预唤醒时遵守温控上限。样机报告 6 个 GPU 核心、11520 MiB 内存（WindowServer 预留 1536 MiB），DCVS 达到 1100 MHz，ACD 开启。Slumber 唤醒耗时 5.57 ms。

`AGXAccelerator` · `MetalPluginName = TurnipMetal` · `MetalPluginClassName = TurnipMetalDevice` · `gpu-core-count = 6` · 11520 MiB GPU / 1536 MiB WindowServer · DCVS 1100 MHz · ACD on · Slumber 5.57 ms.

`/opt/piano/libexec/piano-metal-probe` · `system` PASS · `surface-sync` PASS (0/8) · `tg-barrier` PASS (0/22, ≤32 KiB) · `pass-hazard` PASS (0/4) · `fp32` 2654–2690 GFLOPS.

`Sm8750Dpu` 在 3200×2136 @ 120.0 Hz 完成 2515/2515 次 UBWC 翻转，欠载、延迟锁存和 SMMU 故障均为 0。早期启动曾观察到一次 GPU 页故障，无挂起或重置，探针期间未复现。主机编译并运行一致性测试框架的单元测试，有 `clang++` 时还检查着色器语法。主机未执行 `Metal4.mm` 或 `IndirectCommands.mm`，Metal 4 与 ICB 的实机覆盖和压力测试仍在扩展。

- **致谢**。感谢 [@Row-hj](https://github.com/Row-hj) 的 [PR #1](https://github.com/counhopig/xiaomipad-8pro-macos-linux/pull/1)（`edc3a84a`）修复索引绘制、Stencil8、Depth16Unorm 和拷贝边界。后续 `8d202b82` 加强 D16 拷贝、模板绑定与压缩纹理 mip 检查。两次修复均先进入原 Metal V2 路径，本版由 TurnipMetal 接替。

### 六项 GPU 恢复与预算修复

1. 多个环被已关闭客户端遗留的作业占满时触发恢复，让存活队列继续运行。
2. 挂起排空期间即使驻留策略阻止常规忙碌探测，也能在有限时间内处理挂死。
3. 小容量配置先限制工作集预算，再扣除桌面预留，避免无符号下溢。
4. 暂停向环 0 补交新作业，待桌面在途任务完成再重置被遗留作业占用的应用环。
5. 为 CPU 和 GPU 等待者追踪事件及 IOSurface 依赖，覆盖已下发、软件排队和链式生产者。重置前再次确认是否仍有需求。
6. 区分作业退休和切环。GPU 停止后复核原环和栅栏，防止迟到的完成事件或切入 WindowServer 导致新队列被误判，并重放未受影响的作业。

### 充电与外设
采用含 10 个密钥的私有构建并显式开启 `piano-power-cp=1`，两款适配器均进入 MiPPS 2:1。默认无密钥，电荷泵默认关闭。

`Sessions = 2` · `Faults = 0` · `StartDetachFails = 0`

- 4.1 A 适配器协商 9.84 V / 4.10 A，双电芯 3096 + 3050 mA，最高 4398 mV，无 CV 误拒。
- 6 A 适配器单轮摘要耗时 65 ms（`mipps-done v=1 id=0000a819 ki=2`），协商 9.90 V / 6.00 A（`BusOcpMa = 6500`）。80% 电量时输入 34.2 W（9.303 V × 3.680 A），电池峰值 5.952 A，热拔后正常回到 500 mA SDP。
- `tools/build` 自动选择外部 `$INPUTS/mipps_keys_local.h`，只读挂载给电源编译。私有对象、集合与缓存 0600，启动载荷 0400。
- **PianoPower** 在恒压收尾阶段按电芯实际浮充电压判断，保留 20 mV 容差。温控降低浮充电压时，旁路保护延续至睡眠。`floorSync` 回读空闲输入限流（ICL）是否回到 100 mA。迟到的应答仍纳入回滚。OS4 `grouped-list` 仅供诊断。
- **PianoKeyboard** 在处理输入和唤醒重放后计算空闲时间，官方键盘盖实测保持照明至空闲 30 秒。**Sm8750Dwc3** 保护充电器切换和重复挂起期间的新枚举与恢复事件。SPI 133 不可用时，或启用 wall-idle 且处于空闲、未配置或链路休眠状态时，角色轮询间隔上限为 250 ms。空端口或符合条件的充电器通常防抖 500 ms，未配置的 PD 可直接进入 wall-idle。

### 安装与升级

- [快速入门](docs/HOW-TO-START.md)和 [Agent 安装手册](docs/INSTALL-RUNBOOK.md)涵盖备份、预览和脱敏诊断。`tools/piano-doctor.py` 要求 GPU 与 Wi-Fi 固件齐全。Fastboot 仅根据精确匹配的原厂 userdata 长度推断容量。已改分区的设备（如 512 GB 平板分给 Android 192 GiB）须在打包前通过 `--installer-image` 在 RAM 中检查。
- [已有安装](docs/INSTALL.md#升级)请使用相同布局预览 `tools/install update`。磁盘大小、System UUID、根卷代码与启动组件均匹配时，使用同一构建的 `BOOT.BIN` 与 `VERSION` 更新 ESP，无须抹除 macOS 或 Data。只读 Project 覆盖层替换 Metal V2 扩展，`piano-project-links` 迁移可识别的旧启动脚本并保留本地修改。不要单独替换插件。
[许可](LICENSE) `PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1` 适用于 counhopig 指定原创与无其他许可的独立原创。组合分发须同时满足所有条件，限非商业使用，禁止捕获。项目排除 Anthropic 和 Claude 工具。上游逐文件 SPDX 与配套声明优先。

## 1.3.3

2026-12-26

本版为实机启动与安装修复补丁版，汇总 `v1.3.2` 之后的 6 个提交（`v1.3.2..d89758e0`），修复实机内核 panic、启动菜单参数被覆盖、Fastboot 重启清除试启动确认字节与高通 A/B 槽位 Type GUID 互换校验失败问题。感谢社区在 **12GB/512GB CSOT** 与 **12GB/256GB BOE** `piano` 实机平板上的测试反馈！

- **XNU SDAM SPMI 映射 panic（P0）修复与 unmap 契约测试**（`9b696129`、`0683b105`）：
  - **全部 4 个 SPMI 窗口改用可解除映射接口**（`9b696129`）：`sm8750_sdam_map()` 原先通过 `ml_io_map()` 映射 `core`、`cnfg`、`obsv_page` 与 `chnl`，在 `startup_phase >= STARTUP_SUB_KMEM` 后会创建 `KMA_PERMANENT` VM 条目，导致 `piano_reset_init()` 调用 `ml_io_unmap()` 时触发 XNU 内核 panic；在 `kernel/patches/xnu-12377.121.6/local/arm64-export-serialized-PMIC-SDAM-read-write-helpers.patch` 中将全部 4 个窗口切换为 `ml_io_map_unmappable(..., VM_WIMG_IO)`。
  - **unmap 契约回归测试**（`9b696129`、`0683b105`）：新增 `tests/kernel/test_io_unmap_contract.py` 扫描补丁系列，禁止将永久 `ml_io_map*()` 分配的映射传入 `ml_io_unmap()`，并将 `io_map(` 检测改为词边界正则 `\bio_map\s*\(`，确保 `(const void *)io_map(...)` 等强转紧邻调用形式同样校验 `unmappable=true`。

- **DarwinLoader 菜单 `boot-args` 尾部合并与选择器回退**（`be1f28cd`、`d09ddff1`）：
  - **追加至 ADT `/chosen/piano-boot-args` 尾部**（`be1f28cd`）：当 `BOOT.BIN` 的 `boot-args` 超过 1023 字节时，原先将 `Request->BootArgs` 追加至 `args->CommandLine` 会早于 XNU 补丁 0066 追加的 `/chosen/piano-boot-args`；由于 `PE_parse_boot_argn_internal()` 后写生效，ADT 尾部默认值（如 `piano-reset-to=normal`）会静默覆盖试启动 `piano-reset-to=bootloader` 等菜单参数。现于 `boot/darwin/DarwinBundle.{h,c}` 新增 `darwin_adt_append_chosen_boot_args()`（同时校验 `cap` 与 XNU 0066 的 `DARWIN_PIANO_BOOT_ARGS_SIZE = 4096` 字节合并预算），将 `DARWIN_ADT_EXTRA_BYTES` 增至 `12288`，并在 `AdtNode()` 重新解析偏移前将菜单参数追加至 `/chosen/piano-boot-args` 尾部；补充 `boot/darwin/tests/identity.c` 的 ASan+UBSan 宿主测试。
  - **任意 `piano-boot-args=` 选择器回退至 `CommandLine`**（`d09ddff1`）：新增 `darwin_boot_args_has_selector()`，同时检查 `input->command_line` 与 `Request->BootArgs` 是否携带任意独立 `piano-boot-args=` 令牌（`=0`、`=NAME` 或空值）；一旦检测到选择器，或 `/chosen/piano-boot-args` 缺失、无法容纳时，跳过 ADT 追加并回退至 `args->CommandLine`，确保 XNU 0066 能看到选择器且不丢失菜单覆盖参数，并补充对应 ASan+UBSan 宿主测试。

- **PMIC SDAM2 试启动确认字节迁移至 `0x45` 并保留 `0x7d..0x7f`**（`dd3f938b`）：HyperOS `4.0.6.0.XPYCNXM` 原厂小米/高通 `piano` 固件会在 Fastboot 重启期间将 PMIC SDAM2 `0x7d..0x7f` 清零为 `0x00`，清除待确认的试启动 ack 令牌并导致官方 UEFI 试启动校验失败；经两台 `piano` 实机重启验证 `0x45..0x46` 可在 Fastboot 重启后稳定保留。将 `boards/piano/board.toml` 中的 `sdam_trial_offset` 从 `0x7d` 迁至 `0x45`，在 `tools/build-support/sdam.py` 的 `SDAM_RESERVED` 中保留 `0x7d..0x7f`，并同步更新相关测试与夹具（`drivers/common/boot-mailbox/tests/inventory.cpp`、`tests/boot/test_boot_hook.py`、`tests/build/test_build_cache.py`、`tests/installer/test_install.py`、`tests/tools/test_hw_contracts.py`）。

- **安装器兼容高通 A/B 互换的受保护分区 Type GUID 对**（`d89758e0`）：高通 `bootctrl` 会在 OTA 槽位切换时互换 `countrycode_{a,b}`、`vm-bootsys_{a,b}` 与 `vbmeta_system_{a,b}` 的 active/inactive GPT Type GUID，导致 `tools/installer/layout.py` 的 `validate()` 拒绝槽位奇偶性相反的实机平板。新增 `_protected_ab_pairs()`，对配置中 Type GUID 不同的受保护 `_a`/`_b` 分区对同时接受原始与互换组合，继续拒绝重复、外来 GUID 及非成对不匹配；在 `plan()`、`stock()` 与 `commands()` 中保持受保护分区的实际 GUID 不变，并在 `tests/installer/test_install.py` 补充单元测试。

## 1.3.2

2026-12-25

本版为架构与文档收敛补丁版，汇总 `v1.3.1` 之后的 37 个提交（`v1.3.1..047b8ab2`），统一跨 kext 与内核 ABI 契约头、对齐启动/固件/内核/安装器硬件契约、收敛构建缓存与 CI 测试门禁，并完成全仓文档核对与子系统 README 补齐。

- **驱动与跨 kext/内核 ABI 契约**（`d87f272d`、`0a5ff240`、`8e6cdd84`、`3345c4c0`、`a04f790d`、`d8663088`、`c162419b`、`d15b4db7`、`e93315a6`、`1ae6f944`、`7329749c`、`0b64484c`）：
  - **统一共享契约头与头文件路径去重**（`0a5ff240`、`7329749c`、`a04f790d`、`d8663088`、`e93315a6`、`0b64484c`）：在 `drivers/common/include/` 新增 `Sm8750RpmhAbi.h`、`Sm8750SdamAbi.h`、`ArmCpuSpiAbi.h`、`Sm8750SharedLocks.h`、`Sm8750IosurfaceAbi.h`、`Sm8750RscIrq.h`（为 C11 `-Wall -Wextra -Werror` 补齐 `stdbool.h` 与 `__cplusplus` 守卫）、`Sm8750KernelAbi.h`（无条件声明 `console_pstore_follow`，在 `#ifdef KERNEL` 下声明 `ml_stack_remaining`）与 `Sm8750UsbcWake.h`（命名空间 `pianopower` 重命名为 `sm8750usbc`）；在 `Sm8750MmVotes.h`、`Sm8750BoardTemps.h`、`Sm8750UsbcContract.h` 与 `Sm8750AdspContract.h` 补齐跨 kext `extern "C"` 契约声明，替换分散的临时声明并移除 `Sm8750Bluetooth.cpp` 中非原子的 `gVoteLocked` 与 `Sm8750Rpmh.c` 计数类型漂移；将 `SmmuStream.h`、`BtRpmh.h` 与 `WifiSmmuWindow.h` 分别提升至 `drivers/common/smmu/Sm8750SmmuStream.h`、`drivers/common/rpmh/Sm8750BtRpmh.h` 与 `drivers/common/smmu/Sm8750SmmuWindow.h`，旧路径与两份非 `ORIGIN.toml` `BitI2c.h` 转为兼容转发垫片；移除 `Sm8750Camera` 对 `board/piano/keyboard` 的包含路径依赖并新增 `drivers/soc/camera/piano/CmdDb.h`。
  - **原子 SDAM2 写入、DP 包校验与单实例启动守卫**（`d87f272d`、`8e6cdd84`、`3345c4c0`、`c162419b`、`d15b4db7`、`1ae6f944`）：`PianoBootMailbox` 与 `Sm8750Dwc3` 改经 `Sm8750SdamAbi.h` 调用原子 `sm8750_sdam_update8` 更新 SDAM2 `0x48` 重启原因（移除 `Sm8750Dwc3` 中对 PPID `0x071` 字节 `0x48` 的直接 SPMI MMIO 映射）；`DpNotification.h` 切至 BSD-2-Clause-Patent `DpPort.h` 拒绝 `message-type != 2` 的 PMIC GLINK 包，并要求 USB3 复用引脚满足 `kMuxUsb3Dp`；为 `Sm8750Wifi`、`Sm8750Dwc3`、`Sm8750UsbHost`、`Sm8750Camera`、`PianoTouch` 与 `PianoKeyboard` 的 `start()` 增加原子单实例 CAS 守卫，在 `Sm8750Dwc3`/`Sm8750Wifi` 早期 `IOLockAlloc` 失败时复位 `gStarted`，并更新多处过时注释；移除 `Sm8750Bluetooth.cpp` 中已废弃的 `lockAcquire`/`lockRelease`。

- **启动、固件、内核与安装器硬件契约**（`c602347b`、`afe40480`、`8e129d4f`、`07e25efa`、`80df437f`、`eecc76e2`）：
  - **PDC 键盘唤醒、动态内存图与 `BOOT.PREV.BIN` 校验**（`c602347b`、`afe40480`、`80df437f`）：将 `k27/0062` `sm8750_pdc.h` 及 `tests/kernel/test_pdc_wake.c` 中的键盘唤醒对齐至 `piano` GPIO 95 / PDC 引脚 128 / GIC INTID 671；同步 `tools/piano-memory.py` 与 `PianoMemoryFdt.c` 的头对齐、`EM_MAX_*` 与边界规则，在 `DarwinLoader.c` 与 `DiagnosticMemory.c.inc` 共享 `em_classify_base_region()`，收紧 `dpc_extract_root_code_sha256()` 仅匹配顶层 JSON 键，去掉 `stage0_fdt.h` 对 `dt_strings >= dt_struct` 的假设并校验 `boot/installer/device` 的 SDAM2 base64 哨兵；`dpc_prev_bundle_compatible_volume()` 在读取 `VERSION` 与 `BOOT.PREV.ID` 前显式验证 `\EFI\DARWIN\BOOT.PREV.BIN` 存在并补充 mock-UEFI 单测。
  - **UEFI 固件与安装器对齐**（`8e129d4f`、`07e25efa`、`eecc76e2`）：`PianoButtonsDxe` 容忍最多 5 次连续瞬态 SPMI 错误并复用 `PianoSdam.h`（带 APID 边界与 `STAGE0_SDAM_BYTES` 保护，辅助函数标为 `static inline` 以消除 `CLANGPDB` `-Werror,-Wunused-function`）；通过 `DarwinPrevCompat.h` 共享 `ReadSmallEspFile`/`PrevBundleCompatible`；修复 `UfsGpt.c`/`UfsDmaLayout.c` 两处 `misleading-indentation` 警告并新增 `UfsGpt`/`UfsDmaLayout`/`BaseUcs2Utf8Lib` 的 ASan+UBSan 宿主单测；安装器 `layout.py` 统一使用 `ESP_NAME`/`LINUX_ROOTFS_NAME` 并按 `CFG['disk']` 推导 `lsblk` 前缀，文档化 `transaction.py` 十六进制 SHA-256 策略，抽取共用 `_run_uefi_trial()`。

- **构建缓存、工具链、测试门禁与 CI**（`70442282`、`feb5a264`、`6567f7e0`、`2a85e90a`、`14b93d3c`、`701cb041`、`56cbdcd7`、`2f79c75a`、`587af34d`、`adaa1e6e`、`3e5ca553`、`ddd45576`）：
  - **构建缓存、输入身份与共享辅助模块**（`70442282`、`feb5a264`、`6567f7e0`、`2a85e90a`）：将 `image/apfs-tools/scripts/data_store.py` 纳入 `image/root_inputs.py` 输入身份；抽取 `cargo_home.py`、`host_env.py`（含 `docker_run` 与 `PYTHONDONTWRITEBYTECODE=1`）、`kc_hooks.py` 与 `path_safety.py` 消除循环耦合，在 `desktop.py` 与 `volumes.py` 共享 `DATA_VOLUME_FILES` 与 `board['desktop']` 哈希，在 `extra_version()` 纳入无扩展名 `MANIFEST`/`Makefile`；加固 `product_cache.py` 并发恢复、移除 `preflight.py` 过时 `<8` CPU 拒绝（改为检查显式 `PIANO_BUILD_JOBS`，空值视作未设）、哈希容器/编译器身份与排序后的 Mesa 补丁、`utilities.py` 启用 `ccache` + `llvm-21` clang、`image/trust_gate.py` 注入 `PYTHONDONTWRITEBYTECODE=1` 并清理无效 `erhai` registry pin；移除 `f1_pac_rewrite.py` 中失效的仓外 `rust-pac-rewrite` 回退路径。
  - **硬件契约校验、宿主测试修复与 CI 接线**（`14b93d3c`、`701cb041`、`56cbdcd7`、`2f79c75a`、`587af34d`、`adaa1e6e`、`3e5ca553`、`ddd45576`）：新增 `tools/build-support/sdam.py` 集中校验完整 `SDAM_RESERVED`、成对 SDAM2 区间非重叠与跨文件 CVP/ramoops/panic-record/pstore-console 布局（`cvp@<hex>` 限定在 `reserved-memory` 并剥离注释）；收紧 `tools/check-docs.py` 排除全部 `ORIGIN.toml` 子树、拒绝 `is_github_relative()` 越界路径并显式报告缺失 `CONTRIBUTING` 标题；`tools/pr-check` 在纯 `.md` 改动时跳过非 `.md` 宿主测试，并在 `.github/workflows/pr-check.yml` 启用 `main` push 触发；在 `tests/host-tests.toml` 注册 `image-system-disk`、`wifi-iouc-host`、`metal-v2-schema-layout`、`metal-v2-compiler-shim`、`hw-contracts`、`check-docs`、`boot-installer-sdam`、`firmware-ufs-loader`、`audio-hardware-jobs`（含 `Sm8750AudioReach.h` 触发路径，并清理两处冗余引用）、`gpu-paged-boundaries`、`metal-v2-pm4-flex`、`wifi-host` 与 `sensors-board-compat`，去重 `sensors-rotate-host` 并移除 `sensors-core-host` 的 `--only` 过滤以运行全部 10 个宿主可执行 `Sm8750Sensors` 测试套件（`kernel` 目标约束在不支持 `-target arm64-apple-macos13` 时跳过）；修复 `wifi_host.cpp` 越界读取（改用 `static_assert(kPmicPinCount == 1)`）以及 `Sm8750Sensors` 打包工具根路径深度（`parents[5]`）、`PianoSensorsBoard.h` 生成、`FatVolume.c` 链接与测试断言。

- **文档收敛**（`7548f241`、`5b557230`、`50d627a6`、`2f7c19bf`、`7358f9b8`、`926e88c5`、`047b8ab2`）：
  - **顶层与存量文档修正**（`7548f241`、`5b557230`、`926e88c5`、`047b8ab2`）：修正 `README`、`SECURITY`、`docs/ARCHITECTURE`、`docs/BUILD`、`kernel/README` 与 `CHANGELOG.en.md` 中的 Wi-Fi LaunchDaemon 标签、路径、安全边界、ABI/Turnip 计数与参数名；明确 `PIANO_PULL_IMAGE=1` 仅在 lockfile 配置 `registry` 时生效；同步 `wifi-host`/`sensors-board-compat` 测试清单、Wi-Fi ABI（69 符号、`206 pure_slots + 483`）与 xHCI 4 个覆写槽位（含 395）、`Sm8750Wifi/README.md` 将 `WifiSmmuWindow.h` 说明为指向规范头 `drivers/common/smmu/Sm8750SmmuWindow.h` 的兼容转发垫片、`drivers/common/fat/FatVolume.{c,h}` 共享路径与符号名引用。
  - **新增 9 份驱动子系统 README 与交叉评审收敛**（`50d627a6`、`2f7c19bf`、`7358f9b8`）：为 `power`、`video`、`ufs`、`thermal`、`bluetooth`、`common/platform`、`common/boot-mailbox`、`board/piano/touch` 与 `board/piano/ir` 新增基于代码核实的 README，并完成两轮交叉评审修正 boot-arg/默认值、`sysctl` 名、延迟单位与失效行号引用；`tools/check-docs.py --release` 覆盖 68 个非 `ORIGIN.toml` Markdown 文件与 19 组双语配对（0 错误、0 待处理）。

## 1.3.1

2026-12-25

本版为补丁加固版，汇总 `v1.3.0` 之后的 38 个全仓深度加固提交（`83a373fd..ecd705d7`），修复 64 项已验证的 P1/P2 缺陷，覆盖启动/固件/XNU、核心 SoC 驱动、板级与音视频外设以及用户态/镜像/安装器/构建管线。

- **启动、固件与本地 XNU 补丁加固**（`ae524ea9`、`358c3467`、`e8824c2b`、`158dc2f8`、`08d7f345`）：
  - **PDC 唤醒、SPMI/SDAM 与重启守卫**（`ae524ea9`、`158dc2f8`）：修复 SM8750 霍尔 GPIO 80 TLMM `INTR_STATUS` 写 `0` 清中断极性；在 `sm8750_pdc_arm_s2idle()` 失败时完整回滚 PDC/TLMM/PON/RTC，仅在解除 PDC/TLMM/QPNPINT/RTC 锁存后再恢复共享 Hall（`INTID 665`）/SPMI（`INTID 778`）中断线；在全部 `sm8750_spmi_lock` 持锁点关中断并释放临时 `ml_io_map()` 映射、引入 4 槽 PPID 缓存；有序重启仅在 SPMI 写入成功后标记 `STARTED`/`SM8750_GUARD_HEALTHY` 并以 release/acquire 原子序同步 `sm8750_reboot_halt`/`sm8750_reboot_ns`；加固 16 KiB ASLR 槽位边界与 `load_rosetta()`，恢复 NECP `SIGNING_IDENTIFIER` 取反掩码检查，收紧 RPMh 锁竞争上限（关中断 `100000` 步 / 开中断 `200000` 步）并传播 `sm8750_rpmh_tcs_wr32_sync()` 读回超时；同步修复两处本地补丁系列合并上下文冲突。
  - **UEFI 固件、启动交接与 `GetMap()`**（`358c3467`、`e8824c2b`、`08d7f345`）：加固 `checkpoint()` 与 `UfsRecord()` 诊断邮箱边界；`UfsStop()` 在门铃非零时仍停用 `UTRLRSR` 并调用 `UfsReleaseContext()`；`UfsAttachStream()` 要求 `inputBits` 在 `[36, 39]` 并按 `CTR_EL0.DminLine` 推导缓存行步长；`linux_fdt_transplant()` 按精确名或 `@` 前缀复制全部 `/memory@...` 节点；为 `struct handoff` 追加 `bundle_bytes` 并在 `embedded_manager()` 做完整越界/溢出校验；`Entry.S` 跳过 `< 128` 字节短帧缓冲清零循环；`GetMap()` 预留 `max(32 * Stride, EFI_PAGE_SIZE)` 余量并在 `FreePool()` 后清零指针与容量以防双重释放；`clear-boot-state` 拒绝前导零 nonce 并在独立会话中运行传感器工作进程以防超时残留 `tar`。

- **核心 SoC 驱动与公共 IRQ/`UsbSpiMux` 加固**（`52c4e71e`、`871be802`、`fa24684e`、`f714d734`、`c8342b73`、`cfc32b06`、`2b4a0080`、`d0686a5c`、`1b4958e0`、`5b66073d`、`c6683ede`、`046ae864`、`4b624e4b`）：
  - **UFS、TLMM IRQ 与 `UsbSpiMux`**（`52c4e71e`、`046ae864`、`871be802`、`fa24684e`）：`hostSuspend()` 在关时钟前先屏蔽 HC `IE`（`0x24`）与 GIC SPI 265 并排空在途 ISR，仅在时钟恢复后解除；`NativeUfs::stop()` 先在 `gHost.lock` 下置 `gHost.down = true`/`gHost.ready = false` 再排空 QoS、屏蔽中断并等待 `thread_call_cancel_wait()`；`native_ufs_part_find()` 校验 `entriesLba >= 2` 与 GPT CRC32，`sysctlFaultTest()` 加锁序列化；`Sm8750Irq`/`Sm8750TlmmIrq` 改用 `SEQ_CST` CAS 保留 `kStateStorm`；`Spi133MuxState` 打包 `(ownerGen << 32) | owner` 消除 `unmask()` ABA，`KernelMuxHal::drainIsr()` 超时返回 `bool` 并 fail-closed 保持屏蔽。
  - **温控、电源策略、蓝牙、USB Host 与 Wi-Fi**（`f714d734`、`c6683ede`、`c8342b73`、`4b624e4b`、`cfc32b06`、`5b66073d`、`2b4a0080`、`1b4958e0`、`d0686a5c`）：`Sm8750Thermal` 在 `fcLock[d]` 外通过 `SEQ_CST` `bwSeq`/`bwBusy` 串行化按域 DDR 带宽上报（满足 ARM64 弱序一致性）并在单域未就绪时 `continue` 避免跳过另一簇提频；`PianoPower` 为 `AskHv` 增加 `!bypassOwned && !thermalHold` 约束、经 `scopeBypassOverrideOffer()` 限定 `bypassHoldOverride` 仅放行 `SetBypass`，并将 `computeSleepHandover()` 快照新鲜度收紧至 `3000 ms`（对齐 `McaProtection::cool()`）；`PianoBtUartIrq` 以常驻静态 `sm8750bt::PianoBtIrqSlot` 托管 SPI 461 并在销毁时禁用 GIC 中断线（移除重复全局模板）；`Sm8750UsbHost` 增加 `canRollbackSwitch()` 阻止在未确认 Apple 停机或设备 halt 时误调用 `backToDevice()`；`Sm8750Wifi` 将 `deferPrinter()` 运行态隔离至按次分配的 `DeferLogCtx`。

- **`piano` 板级、音频、视频、触控、传感器与按键加固**（`a36a0dfb`、`2f2c27df`、`457c62db`、`96439b9e`、`35743a79`、`d55f5189`、`f1d4e0f5`、`ea9a7b10`）：
  - **充电泵、音频与按键**（`a36a0dfb`、`2f2c27df`、`f1d4e0f5`、`35743a79`）：`PianoPump` 暴露 `Session::fenceRemainingMs()` 并在 `PumpSleep.h`（`kSleepAckUs = 8000000`、`kSleepRetryMs = 1100`）统一休眠/唤醒状态机，SC8547A 5 s PPS 看门狗栅栏未到期前不提前收尾，且 `kOn` 抵达时取消 `sleepPending` 并保留 `resumed`；`HardwareJobs` 增加 `cancelHardwareJobs()` 复用 `work` 并以 acquire/release 原子序存取持久句柄，`PianoAudio::worker()` 退前排空任务并关功放，`Sm8750AudioDevice` 释放异常通知端口、校验 64 位音量值并在 `notificationLock` 下同步 `startedIO`；`PianoButtons::setPowerState()` 将 `fWentOff` 读写移入 `fLock`。
  - **视频、触控与传感器**（`457c62db`、`ea9a7b10`、`96439b9e`、`d55f5189`）：`hfi::parse()` 修复 32 位长度回绕并补齐数量/缓冲上限；`Sm8750Video` 在 4 个解码/编码提交与轮询入口检查 `gSystemSleeping`/`residentCollapsed`；`Sm8750VideoVTParavirt` 修复通知端口泄漏、补齐 `capture->prepare()`/`complete()` 与空指针检查，以原子读写同步 `droidvm_vtpv_{buffer_fail,stage,capture_pa}` 并在 `publishLock` 下串行化启动 `publish()`；`PianoTouch::geniUp()` 配对 `fDma->prepare()`/`complete()`，`GeniSpi.c` 取消时转入恢复与 FSM 复位路径；`Sm8750Sensors` 在 `kOn` 以 release 序清零 `gAckDue` 并在 `SensorsRpc::load_pack()`/`mapArena()` 错误路径释放部分分配。

- **用户态、镜像/APFS、安装器与构建管线加固**（`e09b4393`、`99534ada`、`27d04b74`、`c4281045`、`112052ca`、`70c2b2e3`、`6d0c70cd`、`432b6ae2`、`0d1b1571`、`2c9b808e`、`dea5f506`、`ecd705d7`）：
  - **用户态服务与诊断工具**（`e09b4393`、`99534ada`、`27d04b74`、`c4281045`、`112052ca`、`70c2b2e3`、`6d0c70cd`）：`piano-persist.sh` 按启动会话记录 `baseline-session` 避免中断的开机恢复覆盖并丢失已保存 NVRAM；`PianoCameraExtension.m` 在 `AVFoundationErrorDomain` 下报告 AVError；`sm8750-wifi-supplicant` 改用 `CLOCK_MONOTONIC` 追踪四次握手超时并在 `sock_send()` 短写时返回 `-EMSGSIZE`；`sm8750-rotated` 监听 `gTouch` 终止通知并以 `strtol()` 严格校验 `--set`/`--level`；`piano-bench` 改用 `mkstemp()` 并校验 trace 写入返回值；`piano-bt-probe` 经 `fdopen()` 直接写入 `mkstemps()` 描述符并检查 `ferror()`；`StorageBenchmark.h` 增加 `diagWriteAll()`/`diagReadAll()` 循环重试 `EINTR` 与短 I/O。
  - **安装器、APFS、缓存与清单**（`432b6ae2`、`0d1b1571`、`2c9b808e`、`dea5f506`、`ecd705d7`）：安装器回滚将 `BOOT.PREV.BIN`、`BOOT.PREV.ID` 与 `UniXNU.prev.efi` 纳入 `original_esp` 并在改动/删除前备份，`write_system()` 扩展断连捕获至 `OSError` 且防止二次清理异常覆盖原始错误，`macos_serial_ports()` 使用 `dict.get()` 规避缺失 `IOObjectInheritance` 键；APFS 检查点扫描器在缺失有效 `NXSB` 时报错退出，`system_disk.copy_into()` 在 `copy_file_range()` 返回 `0` 时抛出 `EOFError`；`desktop.py` 在本地缓存与扫描两条路径均计算并持久化 `_inventory_tools_key()`，`compiler_inputs.py` 将 `run_group` 移出 `ALL_SCOPED_FUNCTIONS` 纳入全部驱动组缓存键，`product_cache.prune()` 增加 60 s 宽限期、`O_NOFOLLOW` 与 inode 复核防误删新建 `.tmp-*` 暂存目录；`release_manifest.py` 要求 `(size, mtime_ns, dev, ino)` 一致才复用预计算 SHA-256；`collection.py:shift_function_starts()` 增加空表返回与负偏移下溢检查。

## 1.3.0

2026-12-25

本版汇总 `cdd7c969..17a0bbdf` 共 60 个优化与修复提交（含同步上游 [`yzddmr6/onepluspad-2pro-macos`](https://github.com/yzddmr6/onepluspad-2pro-macos) `v0.15.0`、参考 [`slwyts/Project-SunUEFI`](https://github.com/slwyts/Project-SunUEFI) 以及全局 Linus 审计的 P1/P2 修复）。

- **CPU / GPU / DDR 调度、显示与 Mesa 修复**（`99186fed`、`6f4739c5`、`45f2bd7f`、`f7591ae5`、`2d1eb715`、`ffa618c0`、`939a83c5`、`a5fe8844`、`737a31f7`、`d4d016b8`、`b400204e`、`82e62db5`、`e335fe4a`、`ab1cc363`、`5b7028e6`、`17a0bbdf`）：
  - **对称 CPU 调频与 `UTIL_EST` 保留**（`99186fed`、`6f4739c5`）：恢复单一对称硬件限速，防止 <5 ms 突发后集群滞留高频达 100 ms；按 XNU `scheduling_latency_at_same_basepri` 仅在真正睡眠后衰减 `fiEst`，保留抢占期间的利用率估计（参考 `yzddmr6/onepluspad-2pro-macos` `d459bdf`、`6b11008`）。
  - **按需 split-BCM DDR 投票**（`45f2bd7f`、`f7591ae5`、`a5fe8844`、`5b7028e6`）：将 SH0/MC0 拆分为平均（四通道总带宽）与峰值（单通道）投票，新增 `Sm8750BandwidthVotes` 聚合器（显示/欠载即时抬升、CPU 簇 8 ms 升频防抖、64 ms 降频回滞），按面板时序计算 `piano` `3200×2136` 扫描带宽（144 Hz `5109350 kB/s`、120/60 Hz `4257792 kB/s`、90 Hz `3193344 kB/s`）；避免在自旋锁内调用 `thread_call` 并支持 `WAKE_UNSAFE` 延迟执行（`sm8750_bandwidth_nowake` / `sm8750_bandwidth_flush`）。
  - **GPU 提频、挂起隔离与 `busyMs` 审计修复**（`2d1eb715`、`ffa618c0`、`939a83c5`、`17a0bbdf`）：非触控 `wakeBoostKhz` 对齐至 `734 MHz` 并加入慢速视频节奏阻尼（连续 8 帧 ≥1.5 刷新周期且忙度 <50% 时目标 45% 忙度）；`NativeAdrenoSubmit::plan()` 自动将非 0 号故障客户端队列中同源后续任务取消为 `CP_NOP`，60 s 内挂起 3 次的非合成器客户端封禁提交（`#530`），活跃计算允许运行 10 s（`busyMs`）；修复 `sm8750-gpu-hang-ms` 设在 `10001..60000` ms 时未同步抬升 `recovery.busyMs` 导致 `A830Recovery::init()` 静默失败的问题，记录初始化错误并补充 `hang-recovery.cpp` 回归断言（`17a0bbdf`）。
  - **显示抗瞬态 SMMU 故障、`gop-shot` 与 Mesa `ir3`**（`737a31f7`、`d4d016b8`、`b400204e`、`82e62db5`、`e335fe4a`、`ab1cc363`）：DPU SMMU 开启 `SCTLR.HUPCF` 避免单次故障导致后续取数全黑屏并将 `kSm8750DpuFlipVersion` 升至 `6u`；`gop-shot` 读帧期间保持显示帧持有；`piano-bench` 将指针更新与新帧分开统计（`PIANO_TRACE_VERSION=2u`）；在 `0001-mesa-85fda3b-darwin-a830-gen8.patch` 中合入 `ir3_legalize.c` 循环出口重汇聚修复。

- **中断驱动功耗、休眠卫生、Wi-Fi MSI 与 `piano` 霍尔唤醒**（`00056eb2`、`b5bf6315`、`40ad2f4a`、`8c8e3eb7`、`3f2f7515`、`02cacdc0`、`afb0b95c`、`02482fbe`、`b8c05b86`、`8dbaa4b2`、`ea4c5da9`、`f677a0a3`、`08332791`、`9765f292`、`84b8eb7c`、`2059e6ed`）：
  - **Wi-Fi MSI 与 AWDL 收敛**（`00056eb2`、`b5bf6315`、`40ad2f4a`、`8c8e3eb7`、`3f2f7515`）：端点 MSI、CE 与数据通路环改由根端口 iMSI-RX（GIC SPI 141）驱动（保留 10 ms 丢中断兜底），补齐 `SpiLine::enable()`、修复 `deferPrinter` 丢唤醒竞争并改用原子 MSI 计数；仅在收到对端 AWDL 帧后开启 AWDL RX 选择（`reo_rx`），关闭时丢弃排队帧；延迟日志线程改为按事件唤醒。
  - **按键、USB、传感器与休眠唤醒**（`02cacdc0`、`afb0b95c`、`02482fbe`、`b8c05b86`、`8dbaa4b2`、`ea4c5da9`、`f677a0a3`、`08332791`）：`PianoButtons` 改为休眠等待 PMIC SPMI 中断；`Sm8750Dwc3` 接入 `console_pstore_follow` 与截止时间等待并保留 `Sm8750UsbSpiMux`（SPI 133）；`Sm8750Sensors` 亮屏下按流截止时间等待（消除 4 Hz 轮询）；将 `SM8750_PDC_HALL_GPIO` 从一加遗留 GPIO 97 修正为 `piano` 实测霍尔引脚 **GPIO 80（PDC 122 / GIC INTID 665）**；`Sm8750TlmmIrq` 升至 v2 引入 `wakeSlot` 共享唤醒槽，并在 `PianoTouch` 固件上传前发布共享表以防阻塞电源/手写笔驱动。
  - **WN8030 键盘盖休眠修复**（`9765f292`、`84b8eb7c`、`2059e6ed`）：参考 `slwyts/Project-SunUEFI`（`b70cf46`、`2255795`）解析 `0x28` 休眠报告、已休眠时跳过 `0x25=0`、合盖关触控板并独立跟踪 `touchpadOffByLid_` 以在息屏开盖后亮屏时恢复；收紧覆盖层唤醒截止时间并在 GPIO 80 边沿等待 5 ms 消抖。

- **USB 等时传输、电源安全、音频、视频、相机、KeyStore 与手电筒**（`801b5953`、`7d753e60`、`32f5d5b2`、`28601f1b`、`4124ab95`、`0a68579a`、`0cac3e2c`、`2eb59e0f`、`e9a24334`、`c49430f0`、`4a964d28`、`b16b7c05`、`ec99e656`、`b10e6054`）：
  - **USB xHCI 等时完成与 5 个 Apple USB kext**（`801b5953`、`7d753e60`）：在 `Sm8750XhciHost` 覆写 `AppleUSBXHCI::primaryInterrupt`（slot 395）排空等时完成并更新 `abi-26C62-mac17j.json`；保留 `AppleUSBTopCaseDriver`、`AppleHIDKeyboard`、`AppleUSBHostiOSDevice`、`usb.cdc.acm`、`AppleUSBAudio`，并在 `ARMPlatformStandIn` 提供 `AppleAudioClock::Utility::getUSBAudioAlignment()` 桩。
  - **SC8541 降档保护与音频**（`32f5d5b2`、`28601f1b`、`4124ab95`、`0a68579a`、`0cac3e2c`、`2eb59e0f`）：参考 `slwyts/Project-SunUEFI`（`9e6d342`、`f79bf2d`）在并联 Buck 降档前计入泵+Buck 合计电流并在同轮 PPS 降压请求期间推迟收紧 BUSOCP；按屏幕旋转角度映射 `piano` 四角扬声器声道（`SpeakerRoute.h` + `sm8750-rotated`）；参考 `slwyts/Project-SunUEFI`（`216a9635`）在启动稳定 300 ms 后恢复 VA 麦克风 150 Hz HPF 截止频率，并确定性初始化 `gHpfLock`/`gHpfCall` 且断连时安全取消等待。
  - **视频、相机、KeyStore 与 `piano-torch`**（`e9a24334`、`c49430f0`、`4a964d28`、`b16b7c05`、`ec99e656`、`b10e6054`）：视频属性发布对齐的 `IOSurfaceAllocSize` 并收敛至 level-6 生命周期日志（保留失败诊断环）；相机 `startLive()` 休眠中 `waitForWake()`，前摄发布 `'bltn'` 默认输入策略并将 `kIOReturnBusy` 映射为设备占用错误；`KeyStoreStandIn` 支持 26C62 selector 142/150/`device.uuid` 及 selector 43 软件 NIST P-256/P-384 与 Kyber/ML-KEM 引用密钥；`Sm8750Torch` 允许 root 或活跃控制台用户免 `sudo` 访问。

- **XNU、安装器、构建缓存与测试注册**（`7e40b492`、`ae35aec9`、`66f5321f`、`eadf9c85`、`f5a90a73`、`8eac77ee`、`c9065e6b`、`a424c90f`、`136bd863`、`8e5cc178`、`fd6fbace`、`3b0d8ef4`、`b9600b21`、`56861615`、`17a0bbdf`）：
  - **XNU 内核**（`7e40b492`、`ae35aec9`、`66f5321f`）：合入瞬态共享缓存缺页重试（`#548`，源自 `GuangYiDing/UniXNU` `67d8112`）；新增 `sm8750_pdc_line_take()` 唤醒中断共享、`console_pstore_follow()` pstore 唤醒及 `piano_panic_trace()` 最多 8 帧调用栈记录。
  - **安装器可靠性**（`eadf9c85`、`f5a90a73`、`8eac77ee`、`c9065e6b`、`a424c90f`、`136bd863`、`8e5cc178`）：新增 `boot_slot.py` 在 `/dev/sde` GPT 中安全标记 `boot_a` A 槽成功（`umask 077` `/run` 暂存、字节长度与 SHA-256 校验、损坏回滚失败时写入 `/run/installer-hold` 阻止 RAM 安装器重启）；备份已含 macOS 时由 `layout.stock()` 重建原厂 GPT；容忍并可经 `--android-backup` 恢复断电撕裂的 `boot_a`；打印磁盘扇区数与 `--disk-sectors` 提示；`seed_settings.py` 拒绝全部 30 个 macOS 保留账户名。
  - **构建与测试**（`fd6fbace`、`3b0d8ef4`、`b9600b21`、`56861615`、`17a0bbdf`）：`tools/xnu-tree` 通过本地 `refs/notes/xnu-tree` 保留补丁名与逐字节内容；加固 `tools/build-support/audio.py` 相对路径与 `.hpp`/`.inc` 缓存哈希；在 `tests/host-tests.toml` 注册 `wifi irq_host`、`isochronous_completion.py`、`audio-speaker-route`、`gpu-bandwidth-votes`、`common-pmic-irq` 与 `installer-boot-slot`。

## 1.2.0

2026-12-24

- **纯原生多点直触、`19.2 MHz` GENI SPI 与 GPU 触控预唤醒**（`e71191bd`、`488aa3de`、`498e8bb2`、`e0497890`、`91b64e8d`）：
  - **纯原生多点直触默认启用（`piano-touch-mt=0`，保留 `piano-touch-mt=1` 显式开启）**（`e71191bd`）：1–10 指全部直通 `PianoTouchScreen`，不再触发 `nativeCancel()` 分流至在 macOS 27.3 下不派发手势事件的 `PianoTouchMT`；当 `piano-touch-native=1` 且 `piano-touch-mt=0` 时跳过发布冗余的 `PianoTouchHID`，将 `IOHIDEventService` 监听拆为 `watchEventServices()` 保持 `displayUUID` 绑定，扩展 `PianoTouch.json` vtable 校验覆盖全部三个 `IOHIDDevice` 子类（`PianoTouchHID`、`PianoTouchScreen`、`PianoTouchMT`），`nativeWrite()` 在无 `fHid` 时返回 `ENOTSUP`，并补充 2–5 指路由单测。
  - **HID 上报缓冲复用与 GPU 输入提频预唤醒**（`498e8bb2`、`488aa3de`、`e0497890`、`91b64e8d`）：`PianoTouch` 预分配并复用 `fScreenReportBuf`（消除 120.9 Hz 帧率下每帧 `withBytes()` 分配/释放，失败时回退 `withBytes()` 并在 `freeFrameBuffers()` 释放）；`Sm8750Gpu` 默认启用 `sm8750-gpu-boost=1`（`sm8750-gpu-boost=0` 显式禁用，`machdep.sm8750_gpu_boost` 运行时可切换 `0`/`1`），并在输入提频请求（`0, 0, 0`）时调用 `sm8750_gpu_input_boost()` 将 GPU 从 slumber 预唤醒；`PianoTouch::sendNative()` 在调用 `handleReport()` 之前触发 `gGpuBoost.note()`。
  - **`piano-touch-khz=19200` GENI SPI 默认速率（`9600` 手动降频）**（`91b64e8d`）：默认将触控 GENI SPI 提至设备树上限 `19.2 MHz`（`GENI divider 1`，经回环校验；默认 `piano-touch-bus=0` 下 GENI 失败时回退至同引脚 GPIO 模拟 SPI，`--boot-arg piano-touch-khz=9600` 用于手动降低 GENI SPI 时钟）；BOE 实机单帧读取平均耗时由约 `5.44 ms` 降至约 `2.47 ms`，0 校验错误。注：三指横向切换 Spaces 的手势节奏仍在调优中。

- **事务化安装器恢复、APFS 提交证明与流式串口下载**（`6143b531`、`c92a062f`、`b0a7b5dd`、`5ef9dd0b`、`6d9d51e9`、`ba608b3a`、`e7529896`、`7a46aa85`、`6bb2cc68`、`c9623cc9`、`a07ced03`、`94ecf741`、`7d4a06ff`、`85b5f11d`、`5fd07fe5`、`1a5abb95`、`8b7e2d4b`、`1e8c3034`）：
  - **模块化重构与 `UPDATE.TXN` 崩溃恢复状态机**（`5ef9dd0b`、`b0a7b5dd`、`1e8c3034`、`6143b531`、`ba608b3a`、`e7529896`、`7a46aa85`、`a07ced03`）：将更新事务、ESP 操作、试启动与恢复逻辑拆分为独立模块（`tools/installer/{transaction,esp,trial,recovery}.py`）；持久化 `UPDATE.TXN` 状态机并绑定 `BOOT.PREV.BIN` 身份，经无依赖 `boot/darwin/DarwinPrevCompat.h` 在 `DarwinLoader` 与 `UniXNU` 菜单间共享兼容性校验；修复 `sgdisk` 告警干扰 `VERSION` 解析、断连重连后 ESP 决策重绑、成功后直接卸载 ESP、设备挂载泄漏、唯一化暂存路径、`esp.py` 与 `main.py` 远端路径 `shlex.quote()` 及路径校验与清理错误告警。
  - **APFS 检查点提交证明、提交后回读与事务化 ESP 回滚**（`94ecf741`、`5fd07fe5`、`1a5abb95`、`6bb2cc68`、`7d4a06ff`、`c9623cc9`）：`SystemUpdate` 与 `apfs-add-volumes.py` 记录并暴露检查点 `xid`、描述符块与提交超级块 SHA-256（`commit_check_of()`）；`UPDATE.TXN` 绑定 `pre_xid`/`target_xid`、`target_checkpoint_block` 与 `target_checkpoint_sha256`，`PREPARED` 同 UUID 续跑严格校验完整证明（跳过已提交的重复写入，对旧式仅含 XID 的记录 fail-closed），`write_system()` 清页缓存回读校验 `commit_check` 后才写入 `SYSTEM_COMMITTED`；引入 `SystemAction`/`UpdateDecision` 不变量与 `original_esp` 摘要，在清除 `UPDATE.TXN` 或重启前强制完成 ESP 完整回滚（准确区分 `drop_prev`、已还原备份与无备份三态）及 `boot_a` 闭环回读校验。
  - **流式 `Serial.download()`、SDAM2 三态读取与 Data 迁移加固**（`85b5f11d`、`c92a062f`、`8b7e2d4b`、`6d9d51e9`）：将 `Serial.download()` 重构为增量流式 base64 + 多段 gzip 解码至 `fsync` 临时文件并原子 `os.replace()`（保留 4 KiB 尾部错误缓冲）；将试启动确认与 SDAM2 守卫清除解耦；`stage0_sdam_guard_read()` 改为三态返回值（非法参数/偏移或 `read8` 失败返回 `-1` 且不改动 `*out`，避免误覆盖持久化守卫计数，含逐字节注入故障回归测试）；修复不完整 Data 卷迁移的重试与本地文件保留。

- **构建缓存格式 2、存储驱动分组拆分与原子发布清单**（`938319bf`、`fc64579a`、`a7823c7d`、`864595c7`、`c82f117b`、`f97798f0`、`310790a8`、`0fda7436`、`1ba9f31e`、`c9c40130`、`fda71399`、`9e5e13be`、`2d774e19`、`a61b18ff`）：
  - **`product_cache.py` 格式 2 与 CoW reflink**（`310790a8`、`fda71399`、`9e5e13be`）：将 `CACHE_FORMAT` 升至 `2`，在 `.complete` 中记录并流式校验 SHA-256（严格校验整数 `format`/`size`/`mode` 与多余文件，保留可执行位），以 Linux `FICLONE`（`0x40049409`）CoW reflink 取代易相互污染的共享硬链接（不支持时回退稀疏/普通拷贝），并修复过期临时文件 `flock` 失败时的 fd 泄漏。
  - **驱动分组拆分与输入哈希收紧**（`938319bf`、`fc64579a`、`a7823c7d`、`864595c7`、`c82f117b`、`f97798f0`、`1ba9f31e`、`2d774e19`）：抽取共享布局常量打破 `config`/`layout` 循环依赖，统一内核时间戳检查并流式计算 `system_disk` 校验和；声明驱动分组并补齐行为接线测试，将原存储组拆分为 `storage-common` 与 `ufs`（独立 `drivers/ufs-ro` 与 `drivers/ufs-rw` 缓存与戳记）；将共享 RPMh/SPMI 及跨目录驱动头文件纳入缓存键，从 `audio.py` 抽取共享 `tools/build-support/compiler_inputs.py`，并以显式 `_artifact_helpers()` 取代 `globals()`。
  - **不可变启动批次原子发布与发布清单校验**（`0fda7436`、`c9c40130`、`a61b18ff`）：将 `esp=True` 启动产物原子发布到不可变目录 `boot-products/<build-id>/` 并经相对软链 `boot-products/current` 切换，发布失败时回滚 `current` 与顶层兼容文件；`tools/installer-pack` 与 `tools/build bundle()` 锁定并读取同一不可变批次；新增 `tools/build-support/release_manifest.py` 生成并严格校验 `REVISION`、`VERSION`、`BUILD-MANIFEST.json` 与 `SHA256SUMS`（含 `--boot-batch-id` fail-closed 校验）。

- **Metal V2、GPU、显示与温控优化及 ABI v2 契约校验**（`c1e4ba4b`、`d31a2e81`、`19563c5a`、`5eb49c0b`、`4de2ae9d`、`e3f01083`、`42f9dbbc`、`4b334294`、`328eb796`、`7f9373ac`、`cddaa3c8`、`2fbb6c91`、`244075fe`、`7f720d68`、`5474800a`、`74c9db6e`、`b8420372`、`2227a686`、`c62a7982`、`6e81718a`、`f627178f`）：
  - **Wave 1–4 渲染、DPU 与 DDR 性能优化**（`c1e4ba4b`、`d31a2e81`、`19563c5a`、`5eb49c0b`、`4de2ae9d`、`e3f01083`、`42f9dbbc`、`4b334294`、`328eb796`、`7f9373ac`、`cddaa3c8`、`2fbb6c91`、`244075fe`）：抑制 A830 `SYSMEM` 降级并接入 `0x464E` fence 页；流水线化 GPU 客户端、接入 DPU DCVS 回调并抬高活跃 DDR 下限，`Sm8750Gpu`/`Sm8750Thermal` 汇总主机 DDR 频率下限（`cpu-ddr-floor-kbps`）并按 CPU 负载投票；提交/回收批量持 VM 锁并减轻上下文切换；修复误报 self-feedback、增加 `TILE6_3` 颜色描述符/RG8 行距/A2D 修正与 `uche_sp` 计数；实现 A830 按 pass GPU 时间戳剖析器（`/tmp/nm_prof_trigger_<pid>`）；延迟 GMEM 退出并裁剪纯 `LOAD+STORE` pass 至 scissor 并集与子矩形、加固 `fb_fetch` 屏障；新增 PSO/AIR 内存 LRU 缓存并移除 AIR 缓存 `fsync`；削减每 submit/pass/draw 热路径分配与 $O(N^2)$ 扫描，并将 `has_memory_pressure` 统一经由 `is_memory_pressure`。
  - **并发、生命周期、ABI v2 跨翻译单元契约与分配边界加固**（`7f720d68`、`5474800a`、`74c9db6e`、`b8420372`、`2227a686`、`c62a7982`、`6e81718a`、`f627178f`）：加速器启动前要求持有 Metal 模式锁；在 `g.lock` 外释放旧邮箱 owner 并串行化邮箱重置；将 `fSwapWaitLock`/`fCopyLock` 释放移至 `free()`；防护 `clientMemoryForType` 关闭竞争并串行化 `noteMarker`；防止 ring slab 回绕重叠并在 unclaim 时匹配 `retire_fence`；在 `BoFree`/`BoCpuUnmap` 持锁解绑 BO 视图；同步 `nmv2_transport.h` 并新增 91 项（21 个结构体）跨翻译单元 `gpu-abi-contract` 测试；`HostImport` 直分配路径支持 `max(4096, align_bytes)` 对齐并补齐 `align_up_checked_u64()` 溢出保护。

- **Wave-5 快充（`PianoPower`）、USB 墙充防误连与多轮驱动加固**（`9555a379`、`a281042f`、`1f710afd`、`74262492`、`61923405`、`58c5d064`、`13ee08f7`、`bf54f461`、`bd8be771`、`f4be0074`、`94f4a135`、`735153a4`、`4f1e1059`、`8ea17450`、`7a6084d3`、`073e9680`、`125b8b4f`、`2e32f785`、`bd6c14b7`、`dc13b3d1`、`c702be02`、`e8206c88`、`7815cea3`、`12ad847d`、`d624f4d6`、`458e1392`、`a9e0fe4e`、`d1cb88bb`、`6b031c17`、`573f3fa5`、`f7232860`、`f00ef56a`、`d0ad6787`、`b925f310`、`e808a19c`、`33b9eafb`、`e8f5fed1`、`77d6cc24`、`cc78bcb5`、`aa0a411f`、`9f09c49c`、`cb7d62f3`、`51714537`、`fc6cdf6b`、`adeffffa`）：
  - **Wave-5 快充与 USB `wall-idle` 机制**（`9555a379`、`a281042f`、`1f710afd`、`74262492`、`61923405`、`58c5d064`、`13ee08f7`、`bf54f461`、`bd8be771`、`f4be0074`、`94f4a135`、`735153a4`、`4f1e1059`、`8ea17450`、`7a6084d3`）：SC8541 单级保持在 4.8 A 上限内并放宽 MCA BUSOCP 裕量；MiPPS `cmd 4/5` 写后 500 ms settle 并在认证后跨越 `ActiveRDO` 刷新保留 `pdVerified_`；引入并扩展 `StartDetachGuard` 防止小米 45 W C2C 及 MiPPS `E_GONE` 断连循环；收敛 `SET_START` 实测裕量与 2 A 软启动、泵优先爬坡并门控并行 Buck 退让、放宽大电流 PPS 确认窗口与重试冷却、单标志热拔线判断 `isDetachSignature`、`CHLS` 80% / 手动旁路 `health_hold` 与休眠自主 5 V Buck 交接（`McaSleepHandover`）；新增 `McaUcsiTrace` 与 `McaMippsTrace` 只读诊断；`Sm8750Dwc3` 经 `0x2000c` 识别墙充并在墙充与空端口释放 `DCTL.RUN_STOP`（含 `kRoleNonPdSink` 1000 ms 退出 `wall-idle` 防抖）。
  - **UFS、蓝牙、音视频、无线、传感器与启动组件加固**（`073e9680`、`125b8b4f`、`2e32f785`、`bd6c14b7`、`dc13b3d1`、`c702be02`、`e8206c88`、`7815cea3`、`12ad847d`、`d624f4d6`、`458e1392`、`a9e0fe4e`、`d1cb88bb`、`6b031c17`、`573f3fa5`、`f7232860`、`f00ef56a`、`d0ad6787`、`b925f310`、`e808a19c`、`33b9eafb`、`e8f5fed1`、`77d6cc24`、`cc78bcb5`、`aa0a411f`、`9f09c49c`、`cb7d62f3`、`51714537`、`fc6cdf6b`、`adeffffa`）：新增 `drivers/soc/ufs/HostLifecycle.h` 状态机安全回滚 `hostBringUp()` 部分初始化状态（含 ASan+UBSan 宿主单测），校验 GPT 条目几何并隔离存活 DMA 阶段；统一 `PianoPower` 生命周期契约与充电配置存储、对齐 `ChargeContract` RDO Capability Mismatch / GiveBack 并为泵与手写笔断连排空加界；去重 `SpmiObserver.h` 与 `CmdDb.h`；修复 `PianoAudio` 启失败双重 UAF、`PianoAudio::start()` 全局 `::probe` 限定与通知端口锁；加固 `Sm8750Camera` 缓存失效后与超时 DMA 故障复查、`VideoVT` 队列/映射原子提交与 UUID `memcpy` 重叠及 `sendLock` 串行化；同步 `Sm8750Bluetooth` worker 与 `QbtTty` 回调销毁；修复 `SensorsRpc` `std_seek` `int64` 溢出、`PianoBootMailbox` SDAM2 两两非重叠校验与重启标记顺序、`boot-switch` 挂载选项匹配与 `BlockingIOError` 重试、`PianoStatus` 分簇 CPU 温度键与请求失败回滚、`PianoButtons` 复用 `resultName`、EAPOL/KeyStore/SAE 边界、`SystemUpdate` 句柄关闭及多处错误清理与等待保护。

## 1.1.0

2026-12-22

- **USB-C 双角色零轮询 SPI 133 中断复用、USB 3.2 QMP PIPE 正反盲插、`PMRegisterDevice` 电源层级与触摸事件驱动绑定**（`911473b0`、`fb01340b`、`9354697e`、`85d48ed6`、`b594c05e`、`a0c748b9`、`6ed0491f`）：
  - **共享 GICv3 SPI 133 中断多路复用（默认启用 `sm8750-usb-irq=1`）**（`b594c05e`）：在 `ARMPlatformStandIn` 中新增 `Sm8750UsbSpiMux`（`drivers/common/include/Sm8750UsbSpiMux.h`、`drivers/common/platform/UsbSpiMux.cpp`），一次性挂载 INTID 165（SPI 133）并以无锁 `SEQ_CST` Dekker 同步在 `Sm8750Dwc3`（Device 模式）与 `Sm8750UsbHostNub`（Host 模式）之间原子移交所有权（含 10 场景 ASan+UBSan 单测 `platform-usb-spi-mux`）；实机验证休眠/唤醒与两次 Device ↔ Host 往返零丢中断、零风暴（Host 外接鼠标 `1,400/1,400` 硬件中断、0 strays、0 polls；Device 回收后累计 `4,122` 次硬件中断、0 missed）。
  - **USB 3.2 5 Gbps QMP PIPE + 实时 UEFI 校准快照与正反盲插（默认启用 `sm8750-usbhost-utmi=0`，可 `--boot-arg sm8750-usbhost-utmi=1` 回退）**（`a0c748b9`、`6ed0491f`）：在 `XhciHost.h` / `Sm8750UsbHost.cpp` 新增时钟门控 `glueRmw()`、`selectQmpPipe()`、`QmpUsb3Snapshot`（开机零硬编码表捕获 166 个 SM8750 QMP v8 校准寄存器）、`qmpSwitchOrientation()`（DP 占用保护、UTMI 停泊、快照恢复、BCR 重试）及 `DCTL.CSFTRST` 超时自动无毛刺回退 UTMI、`backToDevice()` 恢复 UTMI（新增 9 场景主机测试）；实机捕获 `155/166` 有效 UEFI 校准寄存器，1.4 ms 完成 `reverse (0x03) -> normal (0x02)` 实时翻转（`bcr 0`），0.6 s 枚举外接鼠标（`046d:c52b`），并将唤醒期 `AppleUSBXHCI` 上电等待 `readyEnd` 由 1 s 放宽至 5 s 以避免唤醒瞬间插外设误判超时。
  - **XNU `PMRegisterDevice` 电源层级、USB Host 功率预算与触摸 publish-UUID**（`fb01340b`、`9354697e`、`911473b0`、`85d48ed6`）：为 XNU 补齐 `IOPlatformExpert::PMRegisterDevice` 沿 provider 链挂接真实父子电源层级（消除 `AppleUSB20XHCIPort` 误挂 `IOPMrootDomain` 导致 `setAddress` 后立即挂起 U3 的问题）；在 `Sm8750UsbHostNub` 发布 `NubPowerPolicy` 功率预算（`piano` OTG 升压 `1250 mA`、USB 3.x `900+350/1250 mA`）与 U1/U2 LPM 属性；`PianoTouch` 改由 `NativeGopDisplay` publish 通知零轮询绑定 `displayUUID`；同步在 README 加入小米平板 8 Pro macOS 交流群（QQ 群 `1138820925`）。

## 1.0.0

2026-12-22

- **上游 `v0.14.1` 精华同步与全仓整理**：修复 `Sm8750PowerContract` / `Sm8750Gpu` `serviceMatching()` 字典泄漏；`Sm8750Dpu` 补齐全部活跃 DSPP 夜览 PCC 与休眠唤醒重放、QSEED4 跨 4×800 分割管线连续采样（消除非原生缩放接缝锯齿）并注册 `dpu_host` / `dpu_panel_host` / `dpu_pcc_host`；`Sm8750Wifi` 按信号强度优选可用 5 GHz/DFS AP 并在弱信号时自动刷新扫描；`Sm8750UsbHost` 支持同连接 UFP→DFP→UFP 角色切换后恢复 Host 模式；`Sm8750DisplayFollow` 与 `Sm8750Sensors` 改为事件驱动通知（同时响应 `piano-keyboard-attached` 与霍尔 `piano-keyboard-hall`）；`Sm8750Camera` 100 us 轮询仅查 SMMU 故障位、每帧 `BUF_DONE` 校验 DMA guard；Turnip V1 回退路径补齐 Metal Performance HUD（`MTL_HUD_ENABLED=1`）FramePacing 生命周期上报（Metal V2 已原生内置 `NMV2FramePacingAPI`）；补齐 GPU/DP/USB/DPU 主机测试并提速 Video/Bluetooth/Metal 主机测试；移除已废弃的 `Sm8750Firmware*`、`AwRegisters.h`、WCD9390 SoundWire 死后端、旧 plist 与冗余图片，并将全仓版本号与文档统一更新至 **`1.0.0`**。

- **全桌面原生零转译 Metal V2 默认启用、`Sm8750Video` 内核栈溢出修复、待机功耗/蓝牙优化与 `26C62` 稳定性修复**（`6d0bc02e`、`073ab9d1`、`dfa97d60`、`07e7441b`、`0c88071b`、`232939b8`、`814d30ce`、`86fac3e3`、`4fbefe63`、`b79f66fd`、`6ecfec97`、`210bb0bf`、`22cce4fb`、`cd55c933`、`13457031`、`f372f43c`、`923cb129`）：
  - **原生零转译 Metal V2 默认启用（已合入 `main`，`AIR -> NIR -> IR3 -> PM4`）**（`6ecfec97`、`b79f66fd`、`4fbefe63`、`86fac3e3`、`232939b8`、`07e7441b`、`6d0bc02e`）：导入、编译签名并打包 `NativeAdrenoMetalV2.bundle`，在 `AGXDeviceUserClient` 中支持 NTNL IOKit 隧道封包，并在 `main` 默认开启全桌面零转译模式（`sm8750-metal-v2=1 piano-metal-v2-ws=1`，保留启动参数、`sysctl machdep.sm8750_gpu_metal_v2=0|1`、按进程 `machdep.sm8750_gpu_metal_v2_pid`、`PianoStatus.app` 一键切换 `AGXAccelerator::setProperties("piano-metal-v2")` 与 `.disable_ws` 回退至 Turnip V1）；全桌面实机全项门禁通过：`WindowServer` + 19+ 应用零加载 `libvulkan_freedreno.dylib`，Wired 内存下降 **48.1%**（`2,846 -> 1,476 MiB`），GPU `owned-unmapped` 下降 **72.8%**，6.88 分钟深度休眠（`cxsd`/`ddr`/`apss` 99.9% 驻留）+ 唤醒解锁 0 崩溃/0 GPU 故障/0 DPU 欠载，1080p H.264（311/212 fps）与 4K HEVC（213/172 fps）VideoToolbox 硬编硬解 + `CVMetalTextureCache`/`CoreImage` 零拷贝渲染 `30/30` 帧通过；实机 **Geekbench 7.1.2 GPU Metal** 由 V1 Turnip `6,168`（`Path Tracer` 校验失败）跃升至 **V2 Native `10,331`（`+67.5%`，全部子项通过）**，**CPU**（4.32 GHz Interactive）达 **Single-Core `2,157` / Multi-Core `6,988`**（峰值 `67.8 °C`，零降频）。
  - **`Sm8750Video` 冷启栈溢出修复与 `usb-shell` Interactive QoS**（`dfa97d60`、`073ab9d1`）：拆分 `Bringup::v3()` 中的 level-5 `SelfTest`（~2.1 KiB）至 `noinline` `runV4SelfTest()`，以原地 `Slots::clear()`/`Report::reset()` 消除 `releaseResidentSession()`（3.7 KiB）与 `run()` 栈临时对象，为 `piano_log::{vemitf,logLine,vlogf,logf}`、`Sm8750Video` `note`/`fwRead` 及 VT 消息处理辅助函数加 `noinline` 并将 `dsts` `requirements` 移至堆，彻底消除首次加载 Iris VPU 固件走 `vn_rdwr -> bindfs -> APFS -> _upl_create` 触发的 16 KiB 内核栈溢出 Panic；为开发用 `org.piano.sm8750-usb-shell.plist` 设置 `ProcessType=Interactive`，避免在 `all_clusters=0` 下串口测试被 launchd 限在 3.53 GHz 效率簇。
  - **空闲 DDR 降档、蓝牙 UART RX 合并与稳定性修复**（`814d30ce`、`0c88071b`、`210bb0bf`、`22cce4fb`、`cd55c933`、`13457031`、`f372f43c`、`923cb129`）：将 `piano` 空闲 DDR 档位 `idle_ddr_level` 由 `8` 降至 `5`（`6,671 MB/s`，为 `3200×2136@120 Hz` 扫描输出保留 2× 带宽余量，0 DPU 欠载，亮屏静置功耗降至约 `3.9 W`、息屏约 `1.5–1.7 W`；酷态科 10 号 mini 67 W / MiPPS 2:1 实测仍待实机复验）；`Sm8750Bluetooth` 将 GENI UART RX FIFO 水位提高至 `rx.depth / 2` 并按 tty 读背压门控 `bt_kick()`，实机测得每 BLE 包 UART 中断由 `1.60` 降至 `1.000`、`bluetoothd` 上下文切换 `-67%`、空闲唤醒 `-96%`；同步修复多平面 `&BGA` DPU 零拷贝翻页归一化、GPU 休眠期间 SMMU TLB 失效保护、Data 模板同步前先禁用 launchd 作业、`PianoStatus` 启动挂起竞争与弹窗预加载、`piano_reset_init` 字符串解析及安装器试启后 USB 稳定重连。

- **macOS 27.3 `26C62` 正式版升级与保留 Data 卷的原地系统更新（RAM-Linux `blkstream` 流式写盘）**（`15ebb314`、`0e8db724`、`1d6b70c4`、`98b3e052`、`1dbe42fb`、`8030ba14`）：
  - **macOS 27.3 `26C62` 正式版**（`1d6b70c4`、`98b3e052`）：将 `pins/apple.lock.toml`（全部 13 个 IPSW 构件）、`pins/kernel-build.lock.toml`（`[desktop_collection]` 与 `[mac17j_segments]` `+0x4000/+0xc000` 段偏移）、`Sm8750AirLink` 与 `Sm8750XhciHost` ABI（含 `route-ir0` 15/15 `text_sha256`）从 27.3 beta `26C5035r` 切换至 `26C62` 正式版，新增 `tests/build/test_desktop_collection.py` 锁定构件一致性；移除 `boards/piano/board.toml` 静态 `root_match_volume_uuid`，由 `tools/build` `pack_boot()` 动态读取 `disk.json` 中的 System 卷 UUID 注入 ADT（`A1F403C5-...`）。完整离线隔离构建验证通过：162 补丁 XNU + 全套 `26C62` 驱动冷/热 KC 字节一致（`fa5df034...`）、`apfsck` 与 `trust_gate`（15,411 Mach-O slices, 0 missing）零错误通过。
  - **保留 Data 卷的原地系统更新 + `blkstream` 流式传输**（`8030ba14`、`1dbe42fb`、`0e8db724`、`15ebb314`）：移植上游 APFS checkpoint 卷替换（`apfs-add-volumes.py`、`image/system_disk.py`）与 Data 模板开机同步（`image/project-links.sh` 经 `/private/var/db/piano-data-template`），`tools/install update`（及 `--reinstall-system`）可原地替换 System 与 Preboot 卷并完整保留 Data、VM 与 macOS Update 卷；针对小米 ABL 大稀疏镜像 fastboot 断连限制，新增 4.8 KiB 静态 aarch64 接收端 `boot/installer/blkstream.c` 与 `Serial.stream_sparse()`，在 RAM 维护环境内直写原始 USB ACM 流（写前 CRC-32 校验、`/run/installer-active` 心跳续期、`fsync` + `BLKFLSBUF` 与 `sync && echo 3 > /proc/sys/vm/drop_caches` 真实介质回读屏障）；`boot/installer/init` 断线保活 PID 1 并逐会话 `stty raw -echo`，修复 `tools/installer-build` 读取 `stage0.boot_bytes` 与 Arch/Fedora 无 `plugdev` 组时 `70-piano-macos-installer.rules` 跳过 `TAG+="uaccess"` 的问题；已在实机纯 RAM 零写入验证新版 `installer.img`、`init` 断线重连、原生 arm64 `blkstream` 及完整 `26C5035r -> 26C62` 只读替换预演（0.45 s 读取 14.5 MiB 元数据，精确识别全部 5 卷并规划 20.1 GiB 空闲块替换，exit 0 安全退回 Fastboot）。

- **原生 `ld64-957.1` 构建容器、动态 UEFI/ADT 内存表与企业级 Wi-Fi / 内核取证**（`f9744b98`、`48dfe0a9`、`92d23d11`、`22f0172c`、`f221f568`、`3a88a12c`、`a0776e73`、`26a393f8`）：
  - **动态 UEFI + ADT 内存表**（`f9744b98`）：新增独立无依赖解析器 `boot/darwin/PianoMemoryFdt.{h,c}` 与板级保留区生成头 `PianoBoardReserved.h`（覆盖 `piano.dts` 与 `board.toml` 全部 11 项保留区：`splash_region`、`cvp@9cb00000`、`lost-reg-mem*`、`gunyah-hyp`、`cmd-db`、`smem`、`adsp.{image,dtb,soccp}`、`video.carveout`，移除仅适用于 16 GB 的 `ramoops@bffe00000` 并避免与 `PIL_ReservedHeld*` 重复）；UEFI SEC（`BuildDynamicMemoryMap`）与 `DarwinLoader` 每次开机按 ABL 实时 FDT 动态构建 UEFI 内存图与 ADT `/chosen` 内存属性，全链路移除静态 `--memory-map` / `memory_sha256` / `piano-memory.json`（保留 `inspect`/`install`/`update` 的实时 FDT 校验），单份安装包覆盖 8/12/16 GB 机型；实机 16 GB 纯 RAM 启动验证通过（`hw.memsize=16257449984`、`/chosen` 动态写入 3 组 DDR bank 与 14 GiB 主窗口及 3 处固件空洞、11 项核心驱动全部在线零内存故障）。
  - **原生 `ld64-957.1` 构建容器**（`48dfe0a9`）：彻底移除 Darling 特权容器、Apple `CLTools` 包、`26A434` 参考内核缓存与废弃 macOS 主机构建分支，统一切换至单一无特权原生 Linux 容器 `piano-macos-build:72bd104aabefd5bd`（支持 `PIANO_PULL_IMAGE=1` 拉取预构建镜像）；XNU 改用原创 BSD-2-Clause-Patent 独立 PGO stub 归档、直接由 26C5035r mac17j 经 `liblzfse1` 生成 `IOMobileFramebufferABI.h`、`macho-weak-self-binds.py` 修复 Turnip 弱自绑定、显式 `rcodesign` 签名 `adreno-firmware` 与 `piano-metal-probe`、缓存键收紧至 git 跟踪源码与 AST 源码片段；实机完整编译并验证全部原生 `ld64-957.1` 产物（162 补丁 XNU、冷/热 KC 字节一致、Metal + Turnip + `piano-metal-probe` 实机识别 `Adreno (TM) 830`、全套 Utilities/Wi-Fi/Rotate 零崩溃运行）。
  - **WPA2/WPA3-Enterprise 802.1X、内核卡核取证、工具与测试加固**（`26a393f8`、`a0776e73`、`3a88a12c`、`f221f568`、`22f0172c`、`92d23d11`）：合入 `Sm8750Wifi` 原生 802.1X EAPOL 状态机与 `org.piano.driver.Sm8750Wifi.8021x` 路径；`piano-bench` 精确归因显示延迟至所等待的 GPU fence（实机 `telemetry` 验证通过）；`PianoBootMailbox` 接入 IOPM 电源树并在系统关机时清除挂起 fastboot 请求；XNU 合入卡核取证（`piano_panic_*`/`piano_reset_*`）、AMFI 启动约束读取接口（面向 `26C62` GA 兼容）与 DEBUG-only `vm.footprint_suspend`（实机确认 DEVELOPMENT 内核不暴露）；修复并注册 11 项此前未运行的主机回归测试并新增 Metal 协议覆盖检查（`25 classes, 31 no-ops, 132 known gaps`）。

- **低电量模式、电源、AppleSMC、PPS 2:1 电荷泵与温控**（`d8d103ad`、`7c792878`、`23badacf`、`e099fa22`、`dfb13701`、`8accc1fc`、`f4bd8384`、`02c0fbfc`、`71323acb`）：接入 macOS 系统低电量模式端到端链路（`piano-thermald` 监听 `NSProcessInfo.lowPowerModeEnabled` 经 `machdep.sm8750_policy_lpm` 与 `Sm8750Policy` 联动 `Sm8750Thermal` `"sm8750-thermal-profile"`，实机实测开启 `lowpowermode=1` 后 Perf 锁 `2400 MHz` / Prime 锁 `2246.4 MHz` / GPU 锁 `342 MHz` 且 CPU 瞬时降温约 10 °C，关闭后干净恢复）；原子移植 `AppleSMC` / `AppleSMCClient`（type 0/1、平台二进制与双 entitlement 门控、`0x50`/`0xa8` selector 2、仅服务 `CHLS` 并对 `GET_KEY_FROM_INDEX` cmd 8 返回 `0xb8` 防 `PerfPowerServices` 占满单核）及 `ChargerData[NotChargingReason] = 0x01000000`，实机验证 `AppleSMC` 就绪、`PerfPowerServices` 0.0% 空载、80% 限充触发旁路与 `NotChargingReason=16777216` 且恢复 `0` 后正常复充；修复 OS4 干净 RDO 切换时 `McaSource::check()` 提前撤销 `armed` 导致 `set-start -> ex=contract` 回落的根因，补齐 Verify/Commit 中途刷新、≤1 次有界瞬态重试及 `STOPPING` 一次性诊断日志（实机 3 A PPS PD 充电器全状态机零故障验证通过 `8.54–9.20 V`、双电芯峰值 `+3,347 mA`、`Faults=0`，酷态科 10 号 mini 67 W / MiPPS 高功率 2:1 待实机复验）；`Sm8750Thermal` 默认 `allClusters=0` 后台锁六核、输入提频调至 2.4 GHz OPP 并去掉 `holdFreq`（实机稳态 CPU/GPU 约 41–43 °C，静置约 2.6–4.5 W）；解耦 OS4 `McaBoardConfig` 并修复直插 9 V PD 协商。
- **USB xHCI、SecureToken、Launchd、内核调度、ADT、UFS/SMMU、背光与系统默认策略**（`d084b62a`、`8171b747`、`27b1f694`、`18c90612`、`f1ccfa28`、`4f6f1aff`、`f25f087f`、`f6def741`、`910955c1`）：为 `26C5035r` 内核集合启用 `xhci-abi.py route-ir0` 将 `AppleUSBXHCI` 全部 15 处 TRB/`addTD` 字面量中断器（IR 1/2）改路由至 SM8750 唯一接通 GIC 的 0 号中断器（构建与冷/热 KC 字节一致验证通过，实机 `Sm8750UsbHost` 正常上线）；在 `boards/piano/board.toml` 声明 `/defaults/no-effaceable-storage = 1` 并在 `KeyStoreStandIn` 实现软件 FileVault SecureToken（`aks_fv_*` selector `74..78, 84, 85`，保留 handle `-6`，实机确认 ADT 属性与 `AppleKeyStore` 就绪）；`PianoBacklight` 改用独立工作线程并去重无变化请求，消除 CoreBrightness 渐变期间抢占系统 `thread_call` 线程池导致 `NativeUfs` 饥饿的风险（实机验证 `piano-backlight-applied=Yes` 零错误）；保留蓝牙扩展扫描（移除 `DisableScanEnhancements` 种子并开机清理）并将「屏幕共享」锁定在标准模式（`preventHighPerformanceConnections=1`，实机已验）；`piano-osk` 支持无外接键盘时手动重开、`PianoStatus` 新增「锁定旋转」（`org.piano.sm8750-rotated`）并修正弹窗动态高度与中英 144/144 词条对齐；移植上游 `7e91e2a7` 精确 7 项有害后台服务禁用表（`image/disabled-jobs` + `project-links.sh`，二次开机实测 7 项进程全部清零），移除 `k27-deny-exec` 与 XNU 补丁 `0035`，保留 Spotlight/应用程序/SMB/SSO；合入 ARM64 EL0 `mach_absolute_time` 快速路径、SM8750 6+2 Oryon 拓扑/12 MiB L2 ADT、WindowServer 合成线程组 clutch 调度、`persona`/`work_interval` 接口与 `KeyStoreStandIn` handle `-6`；`NativeUfs` 启用每 bank 独立 SMMU ASID（`bank=82 asid=82`）、150 ms Auto-Hibern8（`AHIT=0xc96`）与硬件一致性 DMA，配合 `NativeRamBlock` 5 stages 实机 `F_NOCACHE` 128 MiB 测得写 `1,609.5 MiB/s` / 读 `1,275.5 MiB/s` 且零故障。
- **图形、Metal、Turnip、显示、Wi-Fi 与视频**（`c5c52fc0`、`2fed00a7`、`22a92f85`、`e417cdf3`、`89b9bc8b`、`95e36529`、`a67d6820`、`0317e76c`、`81174737`、`89b5d247`、`3f679b75`、`9b33889d`、`a80fb801`、`0fecdccb`、`353a4dee`）：补齐 28 补丁 `metal2vulkan`（与上游 `v0.14.0` 100% 补丁对齐，新增 `ycbcr-in-place-codes-and-read.patch` 支持 RGB8/RGB10 4:2:0 码值与 `texture2d.read()`）并在 macOS 全局默认启用零拷贝两平面 4:2:0 YCbCr 就地采样与 `kIOSurfaceYCbCrMatrix` / `iosurfacePlane` 透传（保留零 `setenv` 与 `/private/var/ngpu/debug/no-ycbcr-planes` 文件门控，实机验证非 WindowServer 客户端 1920×1080 `420v` BT.709 格式 500 走就地通路且 `plane=1` 返回准确）；加固 Wi-Fi 固件密钥安装完成校验（状态字、单播/组播位与不确定态围栏重载）并 volatile 擦除 Apple80211 IOUC 凭据缓冲（实机 `en0` 正常关联在线）；DPU 为 3200×2136 4×800 分割通道补齐精确 QSEED4 缩放范围与 10×33 原厂 QSEED3LITE LUT 表（实机 `119.875–120.876 Hz`、`sm8750-dpu-underruns=0`）；消除应用打开 Metal 设备时的插件 `setenv` 竞争；Turnip `0001..0060` 实机 WindowServer 物理占用 ~484–534 MiB；新增 `Sm8750VideoService.bundle` 只读联合挂载至 `/System/Library/Video/Plug-Ins` 支持 `VTDecoderXPCService` 沙盒硬解，并补齐 16 路并发宏块预算、多路编码会话、多 SPS/PPS 与 HEIC 网格解码（实机验证 `avc1`/`hvc1`/`av01` 硬解就绪）；`Sm8750Gpu` 放宽 512 GiB 地址空间（实机 WindowServer 63.5 GiB / 应用 7.0 GiB）、休眠清 `CX_MISC_INT_0_MASK`、660 MHz 唤醒提频与 1000 ms 空闲邮箱唤醒；Display 优化 `DisplayHold`/翻页/ICC/`FrameInfo`；Wi-Fi 修复 AWDL A-MSDU、默认 STA 省电并去轮询；Video 静默常规 SMMU 日志并改用 `IOMalloc` 账本。
- **相机、闪光灯与默认启用项**（`68a28150`、`3c6f2caf`、`6ee9f8db`、`88285b48`、`f54462d5`）：将 `PianoCamera`（与顶层模拟器）`CameraSmmuWindow` 升级为按需分配的三级 4 KiB L3 页表并移除开机 `reserveDma()`，回收开机常驻的 **16 MiB 物理连续内存**；实机验证开机零预留，前摄 OV32D40（`3264×1836`，`8 MiB` / 2048 个离散 4 KiB 页 + 6 页 L3 页表 24 KiB）与后摄 S5KJN1（`4080×3072`，`16 MiB` / 4096 个离散 4 KiB 页 + 10 页 L3 页表 40 KiB）均实时抓取 AE 收敛 RAW10 帧、`guard intact`、0 SMMU 故障且结束即完整释放内存并拉低全部 4 路相机 GPIO；默认启用 `sm8750-video=6 sm8750-video-vt=1`、`sm8750-torch=2` 与 `sm8750-camera=5`（仅 Hexagon NPU 仍待适配）。

> 以下为上游 `yzddmr6/onepluspad-2pro-macos` 历史记录，`#249`、`#250` 等编号均属上游仓库。

## 0.11.0

2026-12-15

本版是功能更新：支持与 Mac、iPhone 互传文件的 AirDrop，连接 WPA3 网络，前置摄像头成为系统摄像头，手写笔吸附即可充电；Wi‑Fi 下行吞吐在作者测试中提高约 40%，内存交换改用 macOS 的加密交换与压缩策略，视频编解码修复一批兼容性问题，并开启三项处理器特性。从 `0.8.2`、`0.9.x` 或 `0.10.x` 可以直接用 `tools/install update` 升级。

- **AirDrop**（#267、#268）：蓝牙补上 BT 5.0 扩展广播与扫描，Wi‑Fi 新增 `awdl0` 点对点接口，系统自带的 AirDrop 可以发现附近的 Mac 和 iPhone、用 6 位配对码认证并双向收发文件。不使用 AirDrop 时，Wi‑Fi 的数据通路和工作模式与之前相同。同一台平板加入前后对比：Wi‑Fi 大文件下载的速率与校验、关闭再打开 Wi‑Fi 后约 9 秒重连，以及经典蓝牙、低功耗蓝牙与蓝牙鼠标的回归检查都没有变化。感谢 @snwct。
- **WPA3 与受保护管理帧**（#249、#250）：支持 WPA3-SAE（含 H2E）、802.11w 受保护管理帧、BIP-CMAC-128 与 PSK-SHA256，可以连接只允许 WPA3 或强制管理帧保护的网络。感谢 @snwct。
- **Wi‑Fi 吞吐**（#243、#244）：Wi‑Fi 的 DMA 改走硬件一致的缓存映射，收发按批处理，开启 IPv4/IPv6 的 TCP、UDP 校验和卸载，并支持接收 A‑MSDU 聚合帧；接口速率按实际链路上报，不再固定为 150 Mbps。作者在千兆有线主机经 5 GHz HE80 下载实测，单流由 650 Mbps 提高到 919 Mbps（+41%）。A‑MSDU 内层的组播子帧按 Linux 的做法保留。感谢 @snwct。
- **前置摄像头成为系统摄像头**（#265）：前摄经 CoreMediaIO 提供给系统，FaceTime、Photo Booth、浏览器等应用都可以调用；支持抗频闪，修复待机后重开时的时钟配置问题。感谢 @snwct。
- **手写笔充电**（#218）：吸附在平板上的手写笔由无线充电芯片充电。去掉原厂驱动吸附 120 分钟后断电的充电时长策略；手写笔上报电量后不再停充，由手写笔自己的充电电路在充满时结束，芯片的过流、过压、异物和过温保护照常生效。感谢 @snwct。
- **内存与交换**（#286）：内核改用 macOS 的虚拟内存配置，磁盘交换用硬件 AES 加密，交换文件上限由 5 个恢复为 100 个，内存压缩池按内核地址空间确定，16 GB 机型由 6 GiB 增大到 9.2 GiB。感谢 @snwct。
- **视频编解码**（#283）：放宽 HEVC 的 `hvcC` 时域元数据、Main Still Picture 与 SAR=0 的校验；支持全范围 `420f`/`xf20` 解码；修复 AV1 分块组解析、VP9 不显示帧识别、4K/8K 大帧分片重组、出错时 VideoToolbox 死锁、编码器填充表面与 DCI 4K；视频处理器按负载选频率档，并新增 8K 级画面使用的 630 MHz 档。作者实测 1080p H.264 编码由 176 fps 提高到 319 fps。感谢 @snwct。
- **处理器特性**（#284）：用户线程启动时允许推测性存储旁路（SSBS），与 Linux 的默认一致：先写后读密集的测试由 57–58 ms 降到 7.4–7.7 ms（同机 Ubuntu 为 6.9 ms，各 3 次）。系统如实报告 AES、PMULL、SHA1 与 SHA256 指令（`hw.optional.arm.FEAT_*` 与 commpage），按这些标志选择实现的第三方程序可以用上硬件加密，系统自带的 CommonCrypto 吞吐不变。普通内存与页表遍历改为内部共享，同机各 5 轮取中位数：256 MiB 随机访存由 125.5 ns 降到 117.7 ns（Ubuntu 为 180 ns），核间往返由 67.6 ns 降到 61.3 ns（Ubuntu 为 92 ns）。感谢 @wuyi-levard 整理的调优路线。
- **状态栏与安装器**（#275、#290、#291）：状态栏改为直接更新图层内容，WindowServer 不再每秒记录约 1.5 次无效窗口错误；`tools/install update` 在预览更新前先检查已装系统与启动布局。感谢 @wuyi-levard 和 @kevin808。
- **系统日志**（#277、#278）：内核按 macOS 27.3 的新结构长度返回 `host_statistics64`，电池节点下补上电池组子节点，消除内核日志刷屏与 powerd 每 250 ms 一次的报错。感谢 @wuyi-levard 的报告。

## 0.10.3

2026-12-15

本版是修复更新，从根本上解决移动指针时窗口与程序坞闪烁、错位刷新和卡顿掉帧的问题（#263），并修复连接无密码 Wi‑Fi 后反复断开的问题（#261）。从 `0.8.2`、`0.9.x` 或 `0.10.x` 可以直接用 `tools/install update` 升级。

- **移动指针时的闪烁、错位与卡顿**（#263）：自 0.10.0 起，指针由显示控制器单独叠加，每次移动指针都是一次独立的画面提交。显示驱动此前每次刷新只处理一个提交，指针移动与窗口画面争用同一次刷新；系统框架又把指针提交排在队列最前，窗口画面因此积压、掉帧。已排队的窗口画面还会被提前判定为完成，其缓冲交还系统重绘后才被显示，造成闪烁与错位刷新。现在每次刷新把所有已就绪的提交合并显示，每个提交只在自身画面上屏后才算完成。在同一台平板上移动并重绘窗口，同时让指针跨越屏幕中缝扫动并切换形状，对比 0.10.2（三轮）与本版（两次开机共六轮）：窗口每秒上屏画面由 16–36 帧提高到 82–104 帧，画面从提交到上屏的最长等待由 3.0–4.0 秒降至 0.16 秒以内，提前交还的画面缓冲由每轮 75–198 次降为 0，无显示欠载。0.10.2 加入的指针非阻塞刷新路径一并删除。发布回归新增同类检查：画面在上屏前被交还或窗口帧率低于每秒 60 帧时判为失败。
- **无密码 Wi‑Fi**（#261、#262）：连接开放网络时不再等待并不存在的 WPA2 四次握手，修复关联约 10 秒后被主动断开、约每 13 秒重连一次的问题。

感谢 @wuyi-levard（#263、#269，查明队列顺序与提前完成）、@jimdeng1221、@weijia99、@bboyban、@WanYin1（#263 复测）和 @XFFHT（#261、#262）提交的报告、分析与代码。

## 0.10.2

2026-12-15

本版彻底修复了启用硬件光标后指针变绿、界面花屏与拖动掉帧的问题，并大幅优化触控与交互响应、内存压缩交换及日常能效。空载桌面触控中位延迟由 26.4 ms 降至 6.1 ms（降低约 77%），桌面空载整机功耗由 5.80 W 降至 4.88 W，同时开启了 macOS 内存压缩与加密磁盘交换以消除多网页场景下的内存抖动。从 `0.8.2`、`0.9.x`、`0.10.0` 或 `0.10.1` 可以直接用 `tools/install update` 升级。

- **修复硬件光标变绿、花屏与移动掉帧**（#263，合并改进 #269）：修复 DPU 硬件光标通道中像素解包与操作模式寄存器偏移被局部常量遮蔽的问题，以及混合模式与 macOS 非预乘指针图层不匹配的问题；同时将硬件光标 SMMU 映射池由 2 槽扩展至 16 槽、纯移动路径改为非阻塞直接刷新并支持最大 512×512 缩放指针。真机通过显示控制器硬件输出校验（左半屏、右半屏与屏幕中缝三处与软件合成逐像素位级一致）及实机抓图确认无变绿与花屏，多指针切换连续扫动实测 120.7 fps，零欠载、零拷贝回退。感谢 @wuyi-levard 的报告与分析。
- **触控与图形响应优化**：在触控屏与键盘盖输入事件到达时由事件直接预唤醒 GPU 并施加 150 ms 提频，将 GPU 休眠超时由 100 ms 放宽至 4000 ms，避免交互间隙反复掉电。同机空载桌面 `erhai-bench touchlat 8` 对比 `0.10.1`：中位端到端延迟由 26.43 ms 降至 6.14 ms（-76.8%），提交中位延迟由 16.44 ms 降至 4.66 ms（-71.6%）；息屏唤醒后首次触控中位延迟 3.25 ms；常规 120 Hz 桌面动画实测由 93.0 fps 提升至 99.1 fps（空桌面 110.4 fps，开浏览器实测 101.5 fps）。
- **非对称 CPU 调频与分域输入提频**：将 CPU 调频限速由对称 45 µs 改为非对称 500 µs 升频 / 5 ms 降频，并按性能核（3072 MHz）与超大核（3801.6 MHz）分域提供 200 ms 输入提频。触控测试期间调频写入次数由 16,515 次降至 826 次（-95.0%）；桌面空载整机功耗由 5.80 W 降至 4.88 W（-15.8%，最高温 36.6 °C）；`erhai-bench cpu 3` 单核中位 470.8（峰值 473.4，同机 Ubuntu 为 451.5）、八核 3214.1（Ubuntu 为 3250.5），满载最高温 88.4 °C 无降频。
- **内存压缩与加密磁盘交换**：启用 `vm_compressor=4`（内存压缩 + 加密磁盘交换）并按 macOS 策略平衡 4 KiB 换页水位。实机多应用桌面下内存压缩器正常工作（压缩 17.6 万页、解压 4.8 万页、换出 4.9 万页），消除此前 0 页压缩与高频内存异常统计开销。
- **arm64 内核微架构与虚拟内存热路径优化**：按 `FEAT_CCIDX` 正确向系统上报处理器三级缓存容量（L1I 128 KiB / L1D 64 KiB / L2 12 MiB）；核内休眠唤醒改用本地 TLB 失效、跳过 PIPT 指令缓存与非一致 DMA 冗余刷洗、将 `pmap_remove_options` 批处理放宽至 128 项并对 `host_statistics64` 计数扫描限频。
- **蓝牙诊断与回归加固**：在蓝牙驱动 IORegistry 中暴露低功耗事件掩码改写与就绪计数，为调试工具 `erhai-bt-probe` 增加 `--unpair` 与 `--power` 子命令；真机全量验证 BLE GATT（MTU 517）、经典蓝牙配对连接、睡眠唤醒后纯低功耗蓝牙鼠标（HOGP）及蓝牙开关机循环均通过。

## 0.10.1

2026-12-14

本版是修复更新，重点解决插电息屏后快充停充的问题，并合入社区提交的手写笔、蓝牙配对、屏幕键盘、图形、显示、Wi‑Fi 与系统状态监测等多项修复。从 `0.8.2`、`0.9.x` 或 `0.10.0` 可以直接用 `tools/install update` 升级。

- **插电息屏或合盖后继续充电**（#257）：修复插着充电器短按电源键或合上键盘盖后充电功率掉到 0 W 的问题。电荷泵驱动改为接入系统电源树，只在真正进入深度睡眠时暂停，并在暂停后同步交回普通充电通路，不再因暗唤醒通知被误停。感谢 @Rain2877 的报告。
- **手写笔书写与配对兼容**（#239、#240、#241、#242）：支持触控芯片上报的全部 6 种笔型，并忽略不表示抬笔的笔标识帧，修复 OnePlus Pencil Pro 无法正常书写或中途断笔的问题；屏幕键盘改按设备主用途识别外接物理键盘，不再把带键盘辅助功能的蓝牙主动笔误判为实体键盘而隐藏屏幕键盘。感谢 @snwct。
- **蓝牙配对**（#237、#238）：修正蓝牙协议垫片在启动时的构造方式并移除失效标志，修复部分低功耗蓝牙 5.0 外设无法完成被动配对的问题。感谢 @snwct。
- **图形与显示**（#198、#233、#251、#256、#259）：为 Metal 补全一致的矩阵乘加着色器翻译，支持依赖矩阵计算的图形与机器学习任务（#256）；收紧可写就地纹理的瓦片存储与缓冲区边界检查，修复图标缓存等进程偶发的内存损坏崩溃（#198、#259）；硬件色彩校正未启用时直接接受单位色彩矩阵，避免界面切换或输入法打字时出现不必要的色彩矩阵报错（#233、#251）。感谢 @wuyi-levard 与 @jimdeng1221。
- **Wi‑Fi 稳定性与信道上报**（#246、#247、#248）：正确回收驱动自有的接收异常链接描述符，避免资源泄漏（#246）；同一热点更改网络名时及时替换旧扫描记录（#247）；向系统上报无线固件真实的法规信道与带宽，并修复信道列表读取越界问题（#248）。感谢 @snwct。
- **状态监测脚本**（#253、#254）：修复存在历史崩溃或非崩溃诊断报告时后台状态监测脚本不退出并持续高占 CPU 的问题，同时按次刷新开机时间，避免开机后网络对时回拨导致漏报新崩溃。感谢 @snwct。

## 0.10.0

2026-12-14

本版重点提升系统性能、指针与触控流畅度，并修复 iOS 模拟器与 CoreML 的兼容性问题。精简内核调试开销后，单核与八核 CPU 性能分别提升约 16% 和 13%，系统调用与进程启动更快；鼠标指针改由显示控制器独立叠加，移动指针时不再拖累 120 Hz 动画；图形驱动启用了持久化的磁盘着色器缓存，并将 16 GB 机型的显存上限从 7 GiB 放宽到 11 GiB。此外，仓库清理了外部小型依赖、删除约 1.5 万行重复代码，并将内部驱动与启动参数统一改为本机与芯片命名。从 `0.8.2`、`0.9.0` 或 `0.9.1` 可以直接用 `tools/install update` 升级。

- **CPU 与系统响应**：移除内核中遗留的开发态调试检查与热点统计开销，按物理内存放大 4 KiB 页空闲页保留池，并在裸机上启用全局共享区 TLB。以 `erhai-bench cpu 3 8` 在同一台平板上各测三轮取中位数，对比 `0.9.1`：单核成绩由 398.2 提高到 460.8（+15.7%，同机 Ubuntu 为 451.5），八核由 2724.3 提高到 3070.6（+12.7%，6 秒持续负载为 3177.1，Ubuntu 为 3250.5）；`getppid` 系统调用延迟由 419.4 ns 降到 355.4 ns（-15.3%，大核 278.6 ns，Ubuntu 为 167.9 ns），`spawn /usr/bin/true` 耗时由 5.54 ms 降到 4.95 ms（-10.6%，Ubuntu 为 0.64 ms）。
- **硬件光标**：为 3392×2400 四路混合显示链路新增独立的硬件光标通道（左半屏与右半屏分别叠加，支持跨越屏幕中缝与仅光标更新），移动指针时不再触发整屏软件重绘，同时关闭通用多平面与 YUV 分离。测试中在 120 Hz 动画画面上持续跨中缝移动指针，实际帧率由 112.1 fps 提升到 119.9 fps（+7.0%），硬件光标翻转增加 132 次、仅光标翻转增加 131 次，零回退拷贝与欠载。
- **触控响应**：手指触控时改用 65 字节短读、内联时间戳并复用上报缓冲，同时在触控屏和键盘盖输入时为处理器提供 100 ms 短时提频（`erhai-bench touchlat` 提交中位延迟 5.26 ms）。
- **图形缓存与显存上限**（#134）：为 Turnip 图形驱动启用持久化磁盘着色器缓存（在沙箱应用内先检查目录写权限，不可写时干净关闭磁盘缓存，避免产生沙箱告警），并支持在构建时嵌入验证过的预编译内置着色器包；局部渲染通道按实际绘制范围收窄绘制区域；GPU 分页映射显存上限改为按物理内存动态计算，16 GB 机型由 7168 MiB 放宽至 11264 MiB（+57%）。120 Hz 桌面动画实测 116.5–119.97 fps，桌面空载功耗 4.68 W（最高温 44.4 °C）。感谢 @bigshezhang。
- **iOS 模拟器与 CoreML**（#192、#208、#212、#223、#228、#232、#236）：经 `metal2vulkan` 补全间接参数缓冲布局，修复 iOS 模拟器中部分应用崩溃（#223）；补全 CoreML / Vision 所需的本地库加载、图形缓冲区及着色器函数特化，修复相关推理失败（#208）；重新启用 `com.apple.security.cryptexd`，使 Xcode 可以挂载 iOS 模拟器运行时。感谢 @wuyi-levard。
- **依赖整理与命名统一**：移除 5 份外部小型仓锁文件与运行期补丁脚本，将 9 个内核集合链接脚本收归本仓 `tools/build-support/kc/`，合并 4 处重复的公共头文件目录（净删约 1.5 万行重复代码）；全仓内部驱动、启动参数、sysctl、USB 调试标识与 Metal 缓存路径统一改为 `Sm8750*` / `sm8750-*` 与 `Erhai*` / `erhai-*`，清理全部历史 `Piano*` 命名（预览期不保留旧别名）。

## 0.9.1

2026-12-13

本版修好了系统推送：Wi‑Fi 向系统报告真实的链路质量，推送服务开机后即可连接。同时合入社区对 iOS 模拟器、状态栏和安装器的修复，去掉视频编码时刷屏的日志，并完善深度睡眠后的显示恢复。从 `0.8.2` 或 `0.9.0` 可以用 `tools/install update` 升级。

- **系统推送**（#190）：802.11 介质下没有组件设置接口的链路质量（IOEthernetInterface 只为以太网介质设置），configd 发布的 LinkQuality 一直是 off，apsd 因此从不连接，iCloud 登录也走不完。驱动现在用 `ifnet_set_link_quality` 报告：未授权时为 off，授权后按信标信号分档，-75 dBm 以上为 good（macOS 开始漫游的门槛），-82 dBm 以上为 poor（802.11 在 MCS 0 的最低灵敏度），更弱为 minimally viable；从不报告 abort。根因最早由 @wuyi-levard 在 #190 中查明。
- **Wi‑Fi 信号强度**：关联期间每 5 秒向固件要一次设备计数，按 ath12k 的做法取信标信号（固件支持服务 178 时已是 dBm，否则加 -95 dBm 噪底）；此前一直是加入网络前扫描到的数值。`piano-wifi-l8stats` 启动参数随之删除。
- **iOS 模拟器**（#191、#221）：Metal 实现 `newCommandQueueWithDescriptor:`，iOS 模拟器可以启动并显示画面。感谢 @wuyi-levard。
- **状态栏**（#222、#224）：温度状态变化的通知改在主线程处理，展开面板时不再崩溃。感谢 @wuyi-levard。
- **视频编码日志**（#211）：SMMU 故障快照只在确有故障时记录；此前 H.264 硬件编码每帧记录两行。
- **深度睡眠后的显示**（#203）：冷路径重建链路时，按 Linux `dsi_pll_v7_2_program_slave` 为成对的从端 PHY 写入 PLL_OUTDIV_RATE、CLK_CFG0、CLK_CFG1 的 DSICLK_SEL 和 PERF_OPTIMIZE。基于 @deanu 的 #203。
- **安装**（#209、#215、#216）：安装器接受项目号 24976（刷了海外版 OxygenOS 的同一台平板），感谢 @snwct；安装文档补充活动槽为 B 时如何切到 A 槽。

## 0.9.0

2026-12-12

本版主要提升性能和稳定性。CPU 改按硬件的温控点降频，八线程性能提高约 16%；GPU 挂起后系统会自动恢复，不再注销当前会话；存储、音频、传感器、键盘盖和显示出错后也能自行恢复。Safari 的 WebGL 2 改由 GPU 渲染，手电筒可以正常使用。从 `0.8.2` 可以用 `tools/install update` 升级，从 `0.8.0`、`0.8.1` 升级需要只重装 macOS。

- **CPU 温控**：CPU 到 118 °C 才开始降频，GPU 到 105 °C，与 Linux 在这块板上的温控点和 step_wise 规则一致；机身温度按 XO 传感器的 88/90/100 °C 处理，机身热敏电阻的读数也已发布。以前 CPU 在 80 °C 就开始分级降频。`erhai-bench cpu 60 8` 各三轮的中位数：八线程 2659 → 3089（+16%），同一台平板在 Ubuntu 下为 3249；峰值 103 °C 时仍不降频。
- **GPU 挂住后恢复**（#196）：GPU 在某个进程的任务上挂住时，驱动复位 GPU、跳过这个任务，这个进程的连接保留，WindowServer 照常合成，当前会话不再被注销。只有复位本身失败时才停用 GPU。测试中在 Safari 的 GPU 进程和 WindowServer 上各制造 2 次真实挂死，4 次都恢复，会话保留。感谢 @wuyi-levard 的报告。
- **GPU 调频**：默认使用与 Linux 相同的 GPU 上电和调频序列，整张熔丝频率表可用，最高 1100 MHz；等待 GPU 完成改为事件触发，不再每 1 ms 轮询。省电的 GPU 上限只在开启低电量模式时生效。Safari 的 WebGL 2 现在由 GPU 渲染，负载下 GPU 到 1100 MHz（v0.8.x 中 GPU 不参与）。
- **Metal GPU 家族**：`supportsFamily` 对所有调用者给出同样的回答：支持 Mac2，不支持 Apple4 及以上。以前部分调用者会得到不实的 Apple 家族回答。
- **存储出错后恢复**：UFS 控制器报致命状态或命令超时时，按 Linux `ufshcd_err_handler` 复位主机并重发在途的命令；测试中一次复位约 0.21 秒，复位后读写正常。以前出一次错，存储就在这次开机里停用。
- **音频、传感器、键盘出错后恢复**：音频队列满时只丢包，DSP 断开后在通道恢复时重建，放大器在下一次打开时重新探测；传感器流和自动旋转失败后退避重试，不再连败几次就停用；键盘盖的串口启动失败后，下一次插上键盘盖时重新启动。
- **显示**：`swap_wait` 只在帧真正锁存后才报完成，调用方给的期限到了返回超时；一帧锁存超时只丢这一帧，下一帧照常走零拷贝（以前一次失败就在这次开机里关掉零拷贝）；丢失的 vsync 中断送达后自动恢复中断方式；gamma 表和色彩矩阵只有 DPU 实际用上时才回报成功。显示等待 GPU 栅栏改为中断唤醒。
- **其他恢复**：一个 CPU 空闲级只在固件明确拒绝时停用；视频解码断电前等中断处理退出，中断风暴按会话判定。
- **手电筒**：以前打开后立即熄灭：本机第二组 LED 的通道一直报开路，保护逻辑因此关掉整个手电。现在和 Linux 一样，只在短路、过温、过流和欠压时关灯，第一组 LED 以额定的 500 mA 常亮；打开时按 Linux 的规则读取模块温度并降低电流。
- **Metal 接口**（#193、#194、#195）：渲染和计算管线报告编译后的内存占用和线程组形状；堆只报告仍在分配的后备内存；纹理视图描述符和父资源可查询，PVRTC 纹理的视图和外部存储照旧可用。感谢 @EnglandLobster。
- **Turnip**（#206）：命令流失败后先复位再复用它的缓冲，修复映射被拒后多个进程崩溃（#197）。感谢 @wuyi-levard。
- **麦克风**（#202）：内置麦克风和扬声器发布固定的 IOAudio2 输入、输出源，唤起 Siri 不再提示连接麦克风（#199）。感谢 @wuyi-levard。
- **代码清理**：删去为别的机型写的显示、输入和外接显示代码，以及点亮期的开关、启动参数和测试接口；蓝牙按一条路径上电；外接显示按 Linux 的规则训练链路、列出模式；屏幕键盘按 Built-In 属性识别本机键盘。

## 0.8.2

2026-12-12

本版改进了锁屏、充电和 Wi‑Fi。锁屏后多久需要密码按系统设置生效，并在重启后保留；支持 PPS 的充电器按原厂流程进入快充；Wi‑Fi 菜单刷新时会重新扫描，Wi‑Fi 也改为内置主网口 `en0`。此外，拔插 USB 线后无需重启，多项内核接口收紧了访问权限，并删除了约 5.5 万行未使用的代码。从 `0.8.x` 升级需要只重装 macOS。

- **锁屏与密码**（#153）：设备钥匙包跟随屏幕锁定，锁屏后要求密码的时间按“锁定屏幕”设置生效：设为“立即”时，唤醒需要输入密码；设为 5 分钟时，锁屏 5 分钟内唤醒无需密码，超过 5 分钟则需要；设为“关闭”时不需要密码。锁屏时小组件显示占位内容，与 Mac 一致。带密码的解锁由内核对照本机用户记录中的密码哈希（SALTED-SHA512-PBKDF2）校验，每次约 0.16 秒；钥匙包不保存密码及其摘要，管理员重设密码后，新密码立即生效，旧密码失效。宽限期保存在 NVRAM 中，重启后保留。
- **PPS 快充**（#186）：按原厂流程进入 PPS：第一次请求前先暂停输入，电压逐级上调到电荷泵开始切换为止，不设时限；去掉原先的超时和重试上限。仿真中，负载超过请求就断电的充电器改前跳闸 2 次、始终没进入快充，改后不跳闸、电荷泵电流 4.9 A；3 A PPS 充电器从开始请求到快充 13.8 → 9.3 秒，只有 PPS 的充电器 9.2 → 4.7 秒。
- **Wi‑Fi 扫描**：菜单和系统发起的每次实时扫描都真正扫描一次（26 个信道，约 2.2 秒），扫完立即更新列表；以前直接用已有列表回答，新出现的网络要等后台扫描才显示。入网过程中后台扫描不再被停掉。
- **Wi‑Fi 是 en0**：Wi‑Fi 是内建主网口 `en0`，使用本机的 MAC 地址（与 NVRAM 的 ROM 一致），和 Mac 一致。修改 Wi‑Fi 状态只对持有 Wi‑Fi 权限的系统组件和 root 开放。
- **拔插 USB 线**（#180）：拔掉 USB 线时设备会话结束，插回 Mac 或换接扩展坞后重新建立，不用重启。感谢 @EnglandLobster。
- **接口权限**：充电上限只接受 root 或当前登录的用户，暂停充电输入只接受 root；麦克风和扬声器驱动只对系统音频进程开放，音量和静音只接受 root 或当前登录的用户；视频编解码只能访问调用者自己的图像缓冲区，以前能读到其他进程的。`SECURITY` 写明了这些边界。
- **代码清理**：删去不进任何构建的代码（导入的充电驱动、未编译的音频驱动、USB 主机驱动里的重复副本等）和为旧版本留的兼容、迁移代码，共约 5.5 万行；各驱动删前删后的编译结果不变。
- **开发构建**：临时启动的开发镜像自带它的启动文件和启动管理器，不再写 `macos_esp`；中途复位后平板进的是已装系统。

## 0.8.1

2026-12-11

本版让桌面小组件正常显示内容，支持加入隐藏网络，并修复了插着 PPS 充电器时反复中断充电的问题。“锁定屏幕”设置页可以正常打开，启动菜单的倒计时延长为 5 秒。从 `0.8.0` 可以用 `tools/install update` 升级。

- **小组件**（#182、#189）：系统钥匙包服务对锁状态查询（设备钥匙包的选择子 7、17、35）开放，和 macOS 一致，天气、日历、照片等小组件显示实际内容；持有认证或解锁用户授权（`console`、`device.verify`、`domain.select`、`stash.access`）又不匹配任何规则的进程（如 `loginwindow`）照旧连不上，钥匙包不会随锁屏变为已锁，它们若读到“已解锁”会在唤醒时撤掉锁屏；包装密钥和钥匙包的生命周期操作仍只给原有调用者。
- **锁屏宽限期**（#153）：钥匙包服务实现 `aks_set_configuration` / `aks_get_configuration` 的宽限期，“锁定屏幕”设置页可以打开，`sysadminctl -screenLock` 不再报 `MKBDeviceSetGracePeriod error -1`；修改时要求附带口令或 ACM 凭据，值保存在内存中，暂不影响唤醒时是否要求密码。
- **隐藏网络**（#188）：带名称、列表里又没有这个名称的扫描请求，先在 5 GHz 和 2.4 GHz 各发一轮带名称的主动探测，结果发布后再返回；其他扫描照旧立即用列表回答。
- **PPS 充电**（#186）：PPS 会话在泵量到 300 mA 后才算交付，接不住 PPS 的充电器改为稳定用 9 V 充电，重试按 30、120、480 秒退避（以前约每 30 秒重试一次，每次暂停输入；15 分钟仿真中断开输入的时间 155 → 35 秒）。`ErhaiPump` 新增每次重试的原因 `LastRetry` 和读数 `RearmDiffMV`、`RearmIbusMA`、`RearmSetMV`。
- **暖区充满**（#165）：45 °C 以上按暖区浮充电压充满、电量不到 100% 时，不再报 `FullyCharged`，显示未在充电，降温后继续充电，和原厂一致。
- **USB 冷启动**（#179）：固件没有打开 USB30 时钟、共用 SMMU 身份域时，在配置流之前先完成上电和停机准备。感谢 @EnglandLobster。
- **开机菜单**（#174）：多系统菜单默认倒计时 3 → 5 秒。
- **文档**：安装指南提醒不要升级到 ColorOS 17（社区反馈其 bootloader 进不了 fastboot）；`SECURITY` 说明钥匙包服务的锁状态和宽限期。

## 0.8.0

2026-12-11

大版本：深度睡眠，睡眠时芯片的 CX 电源域断电（断电时间占比 0 → 98–99%）；macOS 的系统卷和数据卷合进同一个 APFS 容器，磁盘布局与 Mac 一致，用户数据可用空间增加约 29 GB。从 `0.7.x` 升级需要只重装 macOS（`tools/install --keep-android-linux`），macOS 上的文件会清空，Android 和 Linux 连同数据保留。

- **深度睡眠**：睡眠时 CX 电源域断电、内存自刷新；连续 6 次各 60 秒的睡眠里 CX 断电时间占 98–99%（此前各版本为 0），每次按时醒来，图形、触摸、显示、存储、Wi-Fi、蓝牙、视频解码和扬声器醒后正常。睡前撤回开机链和不用的 HLOS BCM 投票；Wi-Fi 的 PCIe0 按 Linux 的顺序挂起；管 USB Type-C 和充电的 SoC 控制处理器（SoCCP）的镜像启动后停在 D3，它的总线路径在睡眠中撤票；s2idle 看门狗由 PMIC RTC 闹钟喂。GPU 下电时两个共享 RCG 停在 XO、不把频率写回 CFG，三个常开分支时钟不关，与 Linux 的 `clk_rcg2_shared_disable` 和 `clk_branch2_aon_ops` 一致：以前写回的 CFG 在 CX 断电后指向已停的时钟源，GPU 的 CX GDSC 上电卡住。
- **单容器磁盘布局**：`macos_root`（系统卷，固定约 51.5 GB）和 `macos_data`（数据卷，185.7 GB）合成一个 `macos` 分区，里面是一个 APFS 容器，系统卷、数据卷和 Preboot 组成卷组，与 Mac 相同；系统卷与 Preboot 实际只占约 21.7 GB。512 GB 机型装好后用户数据可用空间从约 184 GB 增加到 212.8 GB（同一份初始数据，+16%）。OS cryptex 放在 Preboot 卷，由 launchd 的 dyld 按 Apple 的方式加载（去掉了导入补丁里跳过 cryptex 加载的标志，`/chosen` 补上 `boot-uuid`）。离线制作卷组的工具来自 macOS-DroidVM。
- **Apple 账户**：可以登录 Apple 账户和 App Store；iCloud 暂不可用。
- **只重装 macOS**：`install --keep-android-linux` 只替换 macOS 的分区和内容，原厂分区、`userdata`、`linux_*` 的分区表项与数据、本机身份和菜单配置都保留；分区位置会变、布局与已装 `boot_a` 是否带 Android 不一致、身份文件缺失或读不出时，写盘前拒绝。中断后用 `resume` 续跑。
- **安装器串口**：RAM 安装环境的串口要等 udev 建好 `/dev/serial/by-id` 链接（权限已设好）才打开，修复重挂 `boot_a` 后偶发的权限错误。
- **安装包打包**：修复系统盘存储镜像打包时读位置错位的问题（Python 3.14 的 128 KiB 预读下会把数据段写到错误位置）；新增存储 flush 约定的复位测试。
- **SMB 与 NFS 网络共享**（#176）：桌面内核集合保留 `smbfs`、`nfs`、`autofs`。构建器把与内核代码段重叠的保留扩展的代码挪到被丢弃扩展腾出的空间（重写 ADRP、链式指针、段与节、符号和函数起点），以前这几个扩展装不进集合。
- **扬声器**（#171）：功放就绪按 Linux 的条件判断，修复部分机器开机后扬声器无声。
- **电池健康**（#166）：发布 `AppleSmartBatteryPack` 和 `BatteryData` 的健康字段，“电池状况”恢复正常，最大容量和循环次数可见；电池组序列号用固定值，不暴露芯片 ID。感谢 @wuyi-levard（#178）。

## 0.7.3

2026-12-10

修复版：屏幕上有大窗口时，动画和窗口合成恢复到约 120 fps，合成时 GPU 的负载和频率大幅下降。从 `0.6.x` 或 `0.7.x` 升级运行 `tools/install update`，无需重装。

- **大窗口下的帧率**：全屏窗口在后面时，前面的动画只有约 77 fps，GPU 每帧约 8.3 ms，频率顶到 1100 MHz。原因是两个 Turnip 补丁在模式选择之前，就把 WindowServer 的合成 pass 一律定成了 GMEM：一个针对不占内存的 memoryless 附件，一个针对读自身附件的 framebuffer fetch。合成 pass 每个只有几笔绘制，GMEM 下却要把整屏读进 tile 内存再写回。现在这两类 pass 由 Turnip 的 autotune 按带宽选择，framebuffer fetch 的读回也计入带宽估算（改动了 #57、#127 引入的 GMEM 偏好）。同一场景下动画达到约 116 fps，GPU 每帧约 2.9 ms，频率降到 734 MHz；没有大窗口时，合成从每帧约 4.2 ms 降到 0.8 ms。
- **合成遥测**：开启 `NATIVE_METAL_TIMING=1` 时，报告里每次提交多记屏幕大小 pass 的数目和目标 surface，便于排查合成问题。

## 0.7.2

2026-12-10

修复版：修复正常重启时内核崩溃的问题，系统睡眠时关闭屏幕和显示链路，macOS 与 Ubuntu 各多出 123 MiB 可用内存，修复睡眠唤醒后蓝牙无法使用，新增在 Apple 芯片 Mac 上构建的方式。从 `0.6.x` 或 `0.7.x` 升级运行 `tools/install update`，无需重装。

- **重启时内核崩溃**：系统卷和数据卷没有标记为系统挂载，关机的第一轮卸载就把它们卸掉，launchd 随后读取共享库失败而退出，多数正常重启以内核崩溃收尾，关机时的写回也随之中断。现在两个卷在 init 挂起后才卸载，与 macOS 一致。
- **睡眠时关闭显示**：系统睡眠时关闭面板、DSI 链路和整个显示子系统（MDSS），停用显示正在使用的 DISPCC PLL，并撤掉显示对 MMCX 电源轨的睡眠投票；唤醒时恢复电源并按开机时的配置重建。
- **内存图**：UEFI 内存图改按原厂 ABL 实际分配的内存生成，ADSP 区整段保留，macOS 与 Ubuntu 各多出 123 MiB；补上主线设备树缺少的两段原厂 no-map 保留区。
- **睡眠唤醒后蓝牙**：睡眠期间 WCN7860 保持供电，GENI UART 按原厂方式挂起和恢复，唤醒后扫描和连接恢复正常。
- **启动菜单看门狗**：主菜单、工具子菜单和确认对话框共用一处喂狗的输入等待，确认对话框停留约半分钟不再触发复位。
- **macOS 主机构建**：支持在 Apple 芯片的 macOS 主机上构建（#133，作者 `EnglandLobster`）。
- **复位原因与 panic 记录**：每次开机记录上一次会话的结束方式（正常重启、内核崩溃或硬件复位），panic 信息和之前的控制台跨复位保留；驱动日志超过内核单行长度时自动分行。

## 0.7.1

2026-12-09

修复版：解决配对 BLE 鼠标和经典蓝牙键鼠时的内核崩溃，新增 256 GB 存储支持、自定义分区比例与无损原地重挂 `boot_a` 升级，并加入面向 AI 助手的安装引导文档。从 `0.6.x` 或 `0.7.0` 升级直接运行 `tools/install update`，无需重新分区或重装系统。

- **蓝牙鼠标、键盘触发内核崩溃（#140、#159）**：`0.7.0` 修好 WCN7860 控制器 BLE 长包协商后，蓝牙鼠标已经能跑完配对流程，但系统紧接着会在启动用户态驱动 `AppleUserHIDDrivers` 时当场崩溃重启——这其实和之前老款蓝牙 3.0 鼠标一配对就秒重启（#140）是同一个锅。原因是交叉编译出来的 XNU 没有开启编译器自带的签名 Block 描述符支持，当苹果原厂驱动 `IOHIDFamily.kext` 把一个带 `ptrauth_key_asda` PAC 签名的 Block 传进内核 `_Block_copy` / `_Block_get_descriptor` 时，内核按普通指针直接解引用导致数据中止异常。现已合入带签名的 macOS Block 描述符兼容补丁（作者 `lateautumn233`），蓝牙鼠标与键盘（经典蓝牙与低功耗 BLE HOGP）配对使用均恢复正常。
- **Metal 渲染与 640×480 视频硬件编码**：修正 `Sm8750Video` 中 H.264 8 位四管线行缓冲逐路对齐、`kCmdStart` 端口就绪等待与 VBR 档位处理，`640×480` 等中小分辨率 `H.264` 硬件编码不再出错（PR #160，作者 `bigshezhang`）；完善 Metal 设备能力查询与签名选择器检查（PR #154）、函数属性类返回（PR #155）、纹理危险追踪模式（PR #156）、块状纹理布局协议（PR #157）与资源组归属记录（PR #158，作者 `EnglandLobster`）。
- **开机选单看门狗与无损升级链路**：修复停留在图形化开机菜单的工具子页时不再喂狗导致的 32 秒强制重启；`tools/install update` 现支持在保留全部个人数据、系统卷、Android 与 Ubuntu 的前提下自动检测 `stage0` 或板级 UEFI 变化并安全重挂 `boot_a`（先将 RAM 安装环境停泊进 `boot_a` 并用 `fastboot boot` 临时试跑校验 PMIC SDAM2 启动守卫计数清零，再写入 `boot_a` 并做全分区 SHA-256 读回校验，升级 UEFI 类修复从此告别重装）。
- **256 GB 机型与自定义分区、`AGENT-INSTALL` 文档**：安装器放开 256 GB UFS（12 GB / 16 GB 内存，可用 `--disk-gib 256` 或 `--disk-sectors`）及自定义 Android / Linux 分区大小（`--android-gib` / `--linux-gib`）；新增中文 `docs/AGENT-INSTALL.md` (现见 [INSTALL-RUNBOOK.md](docs/INSTALL-RUNBOOK.md))，用户把一行指令交给 AI 编程助手就能在逐项确认配置后引导完成构建、安装、升级与恢复。

## 0.7.0

2026-12-09

大版本：4K 硬件视频编码、蓝牙 BLE 稳定、轻载功耗治理、`volfs` 与双语图形化启动选单。从 `0.6.x` 升级只需更新 ESP 上的启动文件（`tools/install update`）。

- **4K 硬件视频编码（`Sm8750Video`）**：将 Iris VPU 3.5 视频驱动转正为仓库内直管 C++ 实现，接入系统 `VideoToolbox` 硬件编码管线，支持最高 4K 分辨率的 `H.264 (avc1)`、`HEVC 8-bit (hvc1)` 与 `HEVC 10-bit Main10 (P010)` 零拷贝编码（PR #66–#68，修复 #64）。
- **轻载功耗、CPU 调频与 GPU 温控包络**：
  - 修复轻载桌面 `1.69 GHz` 交互地板常驻与 6 核周期性唤醒跨睡眠累加的问题（#141）：`coreInteractiveFloorKhz` 现严格检查核心运行态并在进入空闲 `>= 2 ms` 后清零历史突发分、缩短衰减半衰期，让两簇在空闲间隙直接回落至 `384 MHz` / `1.018 GHz` 最低频档。
  - 引入四级 GPU 渐进温控包络 `GpuEnvelope`（80 / 88 / 95 / 105 °C，不再等到 105 °C 才悬崖式限频）并与双 CPU 簇共享 Critical 温控包络（PR #148，作者 bigshezhang）；补齐 `QUANTUM_EXPIRY` 升频重评估、完成态 MMIO 写后计量限频间隔与 `CallbackScope` 原子停用排空（PR #146，作者 bigshezhang）。
  - 消除未开启帧追踪时每次命令缓冲区创建/提交的 `threadCpuUs()` Mach 系统调用与切片临时分配（PR #144，作者 bigshezhang）；XO ADC 采样与 60 s 日志周期对齐；未确认 BrickID 的 SUPERVOOC 探测收敛为单次。
- **蓝牙 BLE 长包、被动外设与 H4 修复（`Sm8750Bluetooth`）**：将 WCN7860 蓝牙驱动转正为仓库内直管 C++ 实现；按控制器 `0x2003` 特性位自动屏蔽会导致控制器无声丢包的 BT 5.4 PAwR bit 40，归一化 LE ACL TX 分片标志并为 `0x3e/0x04` 后缺少 `0x3e/0x07`/`0x3e/0x0c` 的被动 BLE 5.0 外设（鼠标、键盘等）补全链路就绪事件，根治建链后 MTU 协商卡死与 30 秒 `reason=22` 断连（#74、#123、#151）；修复 `ErhaiBtHciShim` 多分块超大帧排空、粘包帧边界停顿与初次上电 `fRxDecoder` 重置（PR #150，作者 bigshezhang）。
- **`volfs` 与数据卷 Spotlight 索引**：在内核 `VFS` 中启用 `CONFIG_VOLFS` 并支持联合挂载 `volfs` 父目录遍历（PR #131，作者 wuyi-levard），修复 `mds` `_oidParentForOid` 报错并恢复 `/System/Volumes/Data` 与用户目录的 Spotlight 索引。
- **图形、Metal 与内核 / 启动改进**：
  - 将 GPU 退休栅栏只读 `Memstore` 页暴露给 Turnip（PR #65，作者 bigshezhang），优化 Darwin 下异步 BO 缓存老化与无锁释放、惰性瞬态附件片上 `GMEM` 分配以及 A8XX GMEM 裁剪区外 tile 跳过（PR #127，作者 bigshezhang）。
  - Metal 桥接支持沙盒内 `MTLCompilerService` 编译缓存、渲染编码器状态去重以及 `Arc` 持有可回收 placement（PR #120，作者 bigshezhang）。
  - 内核暴露只读特权 `sysctl machdep.gic_spi_counts` 每核 SPI 分发计数（PR #145，作者 bigshezhang）；UFS 启动卷发布器按 `/chosen` 选择器与 BSD 设备就绪精准推进，消除冗余 500 ms 等待（PR #147，作者 bigshezhang）；安装器校验复用身份记录有效性（PR #137，作者 bigshezhang）与原子保护 NVRAM 快照（PR #138，作者 bigshezhang）。
- **状态栏 `ErhaiStatus 2.1` 与双语图形化启动菜单**：`ErhaiStatus` 默认采用简洁 Retina 图标顶栏与隐藏署名，面板新增「展开全部参数」以展示 CPU 分簇频点、热状态、GPU/显示/UFS 与电源详参；`UniXNU` 新增暗色极简中英双语触控图形启动菜单（PR #139，作者 wuyi-levard，关闭 #107），保留全部安全提示与 `.PREV` 自动回退。
- **架构正名**：已转正为仓库内直管 C++ 源码的模块统一命名规范（`Sm8750Thermal`、`ErhaiBacklight`、`Sm8750Camera`、`Sm8750Dp`、`Sm8750Torch`、`Sm8750Video`、`Sm8750Bluetooth`、`UfsGpt`/`UfsDmaLayout`、`erhai-thermald`/`erhai-bench`/`ErhaiStatus`）并由 `tools/pr-check` 命名分层规则持续守卫。

## 0.6.3

2026-12-08

紧急修复与体验增强版：修复 `0.6.2` 误对 `GPIO162` 下降沿中断线做低电平轮询导致的开机触控完全失灵与高 CPU 空转（#119、#122）；重设计 `ErhaiStatus` 状态栏为 Bento 面板并支持实时网速显示，同时修复 macOS 27 `Skywalk` 网卡接收统计。从 `0.6.0`、`0.6.1` 或 `0.6.2` 升级只需更新 ESP 上的启动文件。

- **紧急修复 · 触控与待机功耗**：`0.6.2` 在 `ErhaiTouch` 唤醒状态机与等待路径中对 NT36536 `GPIO162` 轮询物理低电平；而在本机硬件上 `GPIO162` 配置为下降沿触发（`IRQ_TYPE_EDGE_FALLING` + `bias-disable`）且空闲时静态处于低电平，致使驱动困在未挂中断的 SPI4 轮询风暴中，既导致开机后触控完全无响应，又在桌面空载时持续占满一颗大核触发温控。现已彻底移除电平轮询、仅凭 TLMM `INTR_RAW_STATUS_EN` 硬件锁存下降沿并恢复无手指触碰时的零定时阻塞，同时保留亮屏后主从级联固件重载与 `GPIO48..51` 掩码修复（#106）；补齐 `machdep.erhai_touch_native` 中断就绪与边沿计数遥测，并禁止合成注入路径绕过硬件中断状态检测。致谢 `minjeg`（#119 精准二分定位）与 `Gydio`（#122 报告并复现）。
- **状态栏与网络统计**：重设计 `ErhaiStatus` 菜单栏微件，采用 Retina 双行紧凑布局显示 `yzddmr6` 徽标与实时 `↑/↓` 网速、CPU、内存、功耗/电量，弹出控制中心风格 Bento 面板（含 30 秒历史曲线与网速详情），并支持在面板内直接自定义显示项与刷新间隔；修复 `PianoWifiEthernet` 与 `PianoUsbNet` 在 macOS 27 `IFCAP_SKYWALK` 启用后内核不再同步 `dlil` 接口接收字节与包数统计导致网速恒为 0 的问题。

## 0.6.2

2026-12-08

修复与体验增强版：补齐 120 Hz 显示交换链 `swap_wait` 时间线契约以解除 30 fps 合成退避锁；建立 80–102 °C 四级比例闭环温控、运行队列连续 DVFS 调频与 `ProcessInfo.thermalState` 系统热状态桥接；修复息屏后 SUPERVOOC 快充回落与亮屏后 NT36536 触控失灵；升级 GPU 分页虚拟内存 `O(N)` 别名索引、渲染服务跨帧 `IOSurface` 导入缓存、Fence/Turnip/Metal 错误契约与 macOS 27.3 内核系统调用 ABI。从 0.6.0 或 0.6.1 升级只需更新 ESP 上的启动文件。

- **显示与 120 Hz 合成**：修复 `NativeGopDisplay::swap_wait` 在 CoreAnimation 三缓冲队列及非零 SkyLight 标志位下误返 `kIOReturnBusy`（`0xe00002d5`）以及 `swap_submit` 读取 macOS 27.3 `IOMFBSwapRec` 偏移错位的问题，补齐跨回绕翻转时间线与取消帧对账契约，解除连续动画 30 fps 退避锁（#91）。
- **温控与 CPU 调频**：将原先 118 °C 单点断崖阈值升级为 80 / 88 / 95 / 102 °C 四级带迟滞比例闭环温控（80 °C 以下保持 4.32 GHz / 3.53 GHz 满血频率上限），桥接 `IOPMrootDomain` 与事件驱动守护 `erhai-thermald` 实时更新系统 `ProcessInfo.thermalState`（#92）；CPU 调频器在线程切换时保持每核运行队列利用率连续并提供约 1.69 GHz 交互突发下限（严格服从温控上限）。
- **快充、电源与 Type-C**：SUPERVOOC 快充会话期间持有 44 µs CPU 空闲退出延迟投票、高精度无合并定时器与 `GPIO163` PDC 唤醒，并在重握手与尾段 VBUS 瞬时掉压期间维持 3 秒在线窗口（真实拔线即时清除），修复息屏后快充从 45 W 跌落至 4 W 的问题（#105）；从 `ErhaiPump` 导出线程安全的 WCD939x-USBSS DisplayPort 模式切换接口（PR #46，作者 bigshezhang）。
- **触控与蓝牙**：`ErhaiTouch` 跟随显示电源状态，亮屏后经 500 ms TDDI 稳定窗口重载 NT36536 主从级联固件并排空 `GPIO162` 低电平帧，同时按板级设备树修正 TLMM 保留引脚掩码释放 `GPIO48..51`（#106）；蓝牙 H4 shim 补齐 HFP/eSCO 语音路由、控制器 SCO MTU 边界与 Broadcom WBS VSC 处理（PR #56，作者 bigshezhang）。
- **图形、视频与内核 ABI**：GPU 分页 VM 物理页别名扫描升级为 `O(N)` 按 PFN 稀疏索引，桌面导入延迟降至约 0.055 µs/页（PR #110，作者 wuyi-levard）；`WindowServer` 保留跨帧切换的 `IOSurface` 导入缓存（设 256 MiB / 64 项孤儿上限并联动 `gpu-reclaim`），消除每帧重复 `BoImport`/`BoFree` 开销（PR #111，作者 wuyi-levard）；默认启用 Adreno 830 `idle mode 2` 与 `idle_ddr_level = 8`（PR #81，作者 bigshezhang）；加固 32 位栅栏回绕、Turnip 容量回收与失败命令缓冲区的事件推进契约；Iris VPU 放行 `gaps_in_frame_num_value_allowed_flag=1` 的 H.264 码流（PR #109，作者 EnglandLobster）；补齐 macOS 27.3 `pipe2`、`FD_CLOFORK`、`fchflagsat`、`fsctlat` 内核 ABI、PMIC RTC 跨进位读校验与有序重启原因恢复。
- **启动、工具与工程构建**：macOS 主机端安装器按平板序列号自动匹配 RAM 安装器串口（PR #108，作者 EnglandLobster）；Ubuntu `boot-switch` 安装脚本自动清理旧共存残留入口并屏蔽改写 `boot_a` 的旧切换器图标；新增 `erhai-torch` 命令别名；解耦构建驱动缓存键与增量内核头文件刷新，补齐结构化 Issue/PR 模板与 `tools/pr-check` 架构门禁。

## 0.6.1

2026-12-07

修复版：修复 0.6.0 首次进入深度睡眠后醒来黑屏的问题；UFS 存储改为 31 槽中断驱动与块层并发零拷贝，顺序读吞吐追平同机 Linux；补齐睡眠下电、GPU 挂死单上下文隔离、音频低音量曲线与多系统已安装清单。从 0.6.0 升级只需更新 ESP 上的启动文件。

- **睡眠与唤醒**：修复 0.6.0 第一次进入 `s2idle` 睡眠后因 `mmcx.lvl` 掉电丢失 UEFI 配置的显示管线状态、醒来黑屏或画面停滞的问题；睡眠期间保持 `mmcx.lvl` 投票，醒后屏幕稳定恢复 120 Hz 刷新。背光驱动接入电源管理树，入睡前同步关闭双路 KTZ8868 背光并读回确认，后台暗唤醒期间保持熄灯。睡眠时停止 DPU 扫描输出并撤回 GPU 显示保底投票（PR #50，作者 bigshezhang），关闭 Wi‑Fi PCIe0 时钟与电源域（PR #43，作者 bigshezhang）、USB30 时钟（PR #44，作者 bigshezhang）与 UFS 时钟（PR #48，作者 bigshezhang），GPU 休眠握手发送零带宽/频率请求；睡眠期间排空 ADSP IPCC 门铃中断不再误唤醒系统，合盖入睡途中重新开盖时取消睡眠，并清理残留的键盘唤醒锁存（另致谢 bigshezhang 在 0.6.0 睡眠 RPMh/PDC 链路 PR #49、#87、#88、#89 上的工作）。SoC 仍未进入 CX 电源塌缩，待机耗电仍高于原厂水平。
- **存储**：UFS 驱动从单命令轮询改为中断驱动的 31 槽异步队列，支持单命令最高 1 MiB 散聚传输、44 µs CPU 退出延迟投票、按读写方向维护 DMA 缓存与 READ(10)/WRITE(10) LBA 边界校验；`NativeRamBlock` 升级为 31 并发无序队列与整页对齐零拷贝快路径，同步、睡眠与关机经屏障排空后双刷缓存落盘位图。实测 1 MiB QD8 顺序读从约 1.38 GB/s 提升至约 4.35 GB/s（达同机 Linux 的 99%），顺序写从约 526 MB/s 提升至约 2.55 GB/s，4 KiB QD32 随机读从约 1.6 万 IOPS 提升至约 10.7 万 IOPS。
- **视频**：直接写入 `IOSurface` 的零拷贝路径从首帧即生效并加写锁保护；支持从 CRA/BLA 帧起播的 HEVC Open-GOP 码流，自动丢弃首个随机访问点之前的 RASL 前导帧。
- **图形**：GPU 挂死时仅隔离出错的上下文并回收孤立槽位，健康应用与 `WindowServer` 继续运行；GMU 在恢复过程中无法停机时对 CX 电源域执行冷重启。
- **音频**：输出音量对齐 −60..0 dB 对数曲线，低音量档位过渡平滑。
- **启动与多系统**：`UniXNU.efi` 在 UEFI 阶段统一检测已安装的操作系统并通过设备树传给 macOS 与 Ubuntu，启动菜单与 `boot-switch` 自动隐藏或拒绝未安装的目标系统；修正安装文档中 `boot-switch` 写入 PMIC SDAM2 一次性请求的说明。

## 0.6.0

2026-12-07

大版本：状态栏与流畅度。新增状态栏应用；视频硬件解码扩展到 4K、VP9 与 AV1；Wi‑Fi 默认以 5 GHz 802.11ax 连接；显示按面板的垂直同步出帧，CPU 调频随调度实时决定；启动信箱移到 PMIC，切换系统的请求不再偶发丢失；系统睡眠稳定。从 0.5.0 及更早版本升级需要重新安装。

- **状态栏**：新增状态栏应用，登录后自动出现。显示 CPU 占用与频率、内存、充电协议、输入功率和电池充放电功率；一键重启到 Ubuntu 或 Android；每天最多一次匿名检查新版本，可查看更新日志和升级方法。充电协议和功率经 macOS 标准的 `AdapterDetails`、`PowerTelemetryData` 发布，其他监控工具也能读到。
- **视频**：解码能力改按硬件声明（取自 Linux iris 的 SM8750 平台数据），不再限于 1080p 与 HEVC 级别 4.0；新增 VP9 与 AV1 硬件解码。H.264 与 HEVC Main 10 的 4K、VP9 的 1080p 与 4K、AV1 的 1080p 输出与软件解码参考逐帧一致。解码会话的内存在打开时分配、关闭时释放，开机不再预留 256 MiB；兼容的 IOSurface 由解码器直接写入，不再拷贝；按 Linux iris 修正最小输出缓冲、VP9 与 AV1 的隐藏帧、空输出帧和较大的 `hvcC`（PR #20、#70、#71、#72、#86，作者 bigshezhang）。保留默认媒体路由服务，修复 Safari 播放带音轨视频失败（作者 EnglandLobster）。
- **无线**：Wi‑Fi 默认以 5 GHz 802.11ax（HE80/HE160）关联，支持 BA256 块确认窗口，并向系统报告实际协商的 PHY 模式、频宽、MCS、空间流数与速率；数据通路按 Linux ath12k 调整环大小，加入 DMA 内存屏障、批量补充接收缓冲、发送完成就地回收与按预算轮询（PR #103，作者 EnglandLobster）；入队即唤醒发送线程（作者 EnglandLobster）。蓝牙改由串口中断唤醒，不再每毫秒轮询，缓冲扩大到 32 KiB 以容纳完整 MTU 的 A2DP 音频帧（作者 bigshezhang）。
- **显示与图形**：显示驱动按 DPU 的硬件垂直同步出帧，像 GopFramebuffer 一样经 `relbufinfo` 与 vblank 通知 WindowServer，合成以面板的垂直同步为时间基准；帧的围栏眼看赶不上下一个垂直同步时，GPU 临时提频。新增显示等待（displayhold），按 ring 等待呈现帧的围栏（PR #59、#60、#61，作者 bigshezhang）；GPU 围栏超时时保留上一帧画面，不再黑屏闪烁（作者 bigshezhang）。Metal 驱动放到 `/System/Library/Extensions`，Safari 的 GPU 进程不再因沙盒拒绝而退回 CPU 渲染（作者 bigshezhang）；着色器改由 `MTLCompilerService` 在独立进程中编译，不再与 Blender 等自带 LLVM 的应用冲突，并补齐 `MTLGPUFamilyMac2`、重心坐标、胖二进制 AIR 加载和着色器缓存。Turnip 对读取自身输入附件的渲染通道与放大带宽的小通道使用片上 GMEM（PR #57，作者 bigshezhang），并导入上游 autotune 与围栏监视线程优先级的修复。
- **处理器调频**：CPU 频率改在调度器上下文切换时按 Linux schedutil 的方法决定，经 SCMI 快速通道直接写入，不再每 100 ms 采样一次。
- **音频**：播放改由 ADSP 交回的周期驱动并推进时间戳，去掉此前的双时钟与软件队列，不再因时钟漂移补静音或丢帧；ADSP 门铃改为中断唤醒，不再每 20 ms 轮询。
- **电源与充电**：充电器信息按标准结构发布，补全 USB PD 档位、充电器描述和电池容量与温度字段（作者 bigshezhang）；剩余使用时间与充满时间直接取自 ADSP（PR #53，作者 bigshezhang）；充电上限范围照 Linux `qcom_battmgr` 改为 55–100。
- **睡眠**：系统睡眠稳定，能按时醒来：合盖、电源键与 RTC 经统一的 PDC 中断唤醒，不再轮询；七个驱动的 RPMh 投票统一缓存，睡眠时下发睡眠与唤醒投票、撤回非保活的总线投票；空闲的视频解码器睡眠时下电。SoC 还没有进入 CX 电源塌缩，待机耗电还没有达到原厂水平。
- **启动与安装**：跨重启的启动信箱与启动计数从会在复位中衰减的内存移到 PMIC SDAM2，切换系统的一次性请求和启动计数不再偶发丢失（#35、#73、#85）；记录本次与上次开机走到的阶段，Ubuntu 下用 `boot-switch boot-stage` 查看。启动菜单与加载器的每个等待都有上限，默认项失败后自动换下一个可启动的系统，没有可启动的就停在 Fastboot。从菜单启动 Ubuntu 不再因控制台句柄为空或固件厂商字符串缺失而异常（作者 tyxu）。安装器新建 8 MiB 的 `macos_nvram` 分区；新增 `--next-boot`，装完第一次开机进指定系统；Linux 主机按平板序列号选择安装器串口；修复清除启动信箱时读写 `/dev/mem` 失败（作者 EnglandLobster）。
- **键盘盖**：合上时释放已按下的按键并停止上报（作者 bigshezhang）；睡眠唤醒后保留触控板开关状态，修正误清触点和顶排快捷键（作者 bigshezhang）；忽略硬件标为手掌的触控板触点（PR #51，作者 bigshezhang）。
- **USB-C 外设**：Realtek RTL8153/8156 USB 网卡可切到原生 CDC-NCM 模式（作者 bigshezhang）；关闭会让 USB 2.0 设备掉线的硬件 LPM，插拔改由 UCSI 事件唤醒（作者 bigshezhang）。
- **相机**：实时预览按传感器原生约 30 fps 输出，此前约 15 fps；软件 ISP 的 sRGB 转换改用查找表（作者 bigshezhang）。
- **系统与应用**：内核启用 `nullfs`，从浏览器下载、带隔离标记的应用可以打开（作者 bigshezhang）；`rapportd` 不再反复请求本地网络权限（作者 bigshezhang）；发布只读的 `SysCfg`，Safari 的网页进程不再等待 5 秒（作者 EnglandLobster）。Apple 账户、iCloud 与 App Store 仍在开发中，本版加入了部分前置组件（PR #17，作者 EnglandLobster；PR #37、#38、#39、#40、#77，作者 bigshezhang），这些服务还不能用。
- **构建与贡献**：拉取钉住的源码时先放进临时目录，网络失败不再留下损坏的目录；本地 XNU 补丁按主题命名；重写贡献指南。日常开发与 PR 改在 `dev` 分支，`main` 只在发布时更新，安装请用最新 Release 的标签。

## 0.5.0

2026-12-06

大版本：视频硬件解码。H.264 与 HEVC 视频默认交给 SM8750 的硬件解码器，经系统 VideoToolbox 提供给应用；Safari 与 Chrome 159 及以上无需按应用授权即可使用。从 0.4.0 升级只需更新 ESP 上的启动文件。

- **硬件解码**：解码器默认接入 VideoToolbox，支持 H.264 与 HEVC Main、Main 10，最高 1080p，输出与软件解码参考逐帧一致。启动参数 `piano-video-vt=0` 可改回软件解码。
- **浏览器**：系统沙盒按 WebKit 与 Chromium GPU 进程自带的虚拟设备规则放行解码器，移除此前按进程名、签名放行的名单；Chrome 159 及以上的 GPU 进程直接使用硬件解码，Chrome 158 及更早版本仍为软件解码。
- **解码驱动**：参照 Linux iris 驱动，接受 VideoToolbox 允许的全部样本格式，采用固件报告的码流档次与级别，单个会话出错不再让解码器停用到重启；工作线程改由解码器中断唤醒，不再每毫秒轮询；解码帧经内核物理地址窗口写入目标 IOSurface，不再每帧建立映射。
- **固件**：解码器固件 `vpu35_4v.mbn` 随仓库提供并装入项目映像，不再需要从原厂镜像提取。
- **功耗**：Safari 播放 1080p60 H.264 时，硬件解码的整机放电电流比软件解码低约 0.4–0.5 A（同一台平板接电脑 USB 口，交替开机各测两次）。
- **构建**：新增编译级缓存（ccache、sccache），修改单个补丁后的增量构建约一分钟。

## 0.4.0

2026-12-05

大版本：启动与蓝牙。新增统一开机启动菜单与四种独立安装布局；蓝牙改用系统原版服务并支持配对键盘、鼠标与耳机；触控屏升级为原生多点触控并随键盘盖插拔自动收放屏幕键盘；新增内置屏幕五档 HiDPI 缩放、原生自动亮度、键盘盖默认 Mac 键位、外接 USB 设备与扩展坞支持、低电量保护，并修复多处系统与应用崩溃。

- **启动与多系统**：安装器支持四种独立布局（`macos`、`android-macos`、`linux-macos`、`android-linux-macos`），Android、Ubuntu 与 macOS 可任意组合安装。`boot_a` 仅在安装时写入一次（先经 `fastboot boot` 临时启动检查），包含第 0 段引导与板级 UEFI 驱动；UniXNU 启动菜单与加载器移至 ESP 分区（`UniXNU.efi`），开机按住音量键可选择系统或进入 Fastboot。新增跨系统切换工具 `boot-switch`（在 macOS 与 Ubuntu 内预约下次启动系统，在 Ubuntu 内查看或修改默认系统）；Ubuntu 改由 `Ext4Dxe` 直接从 `linux_rootfs` 读取内核，内核升级不再改写 `boot_a`。升级时仅更新 ESP 上的启动文件并轮转保留 `BOOT.PREV.BIN` 与 `UniXNU.prev.efi` 供回退，保留现有的 `unixnu.toml`。从 0.3.0 及更早版本升级到 0.4.0 因 `boot_a` 启动架构变更，需要重新安装（#6）。
- **蓝牙**：驱动改为通过 `/dev/cu.BLTH` 提供 POSIX H4 传输与内核兼容垫片，直接运行系统原版 `BlueTool` 与 `bluetoothd`，移除此前的用户态补丁覆盖与重启重试脚本；同时新增面向系统密钥包的 `AppleKeyStore` 服务以持久化经典蓝牙链路密钥与低功耗蓝牙绑定记录。现支持扫描、配对并连接蓝牙键盘、鼠标与耳机，重启后自动保留配对信息。
- **触控与屏幕键盘**：触控屏驱动改用系统原生多点触控栈（不再换算为鼠标指针与滚轮），支持惯性滚动、双指捏合缩放与多指手势，并随屏幕方向自动旋转坐标。新增事件驱动的屏幕键盘代理：取下键盘盖且无外接键盘时自动显示无障碍键盘，重新接上键盘盖或外接键盘时自动收起，同时修复接回键盘盖时屏幕键盘收不回去的问题（完整传递开关参数并授予对应私有权限，不干扰切换控制）。
- **显示**：内置 13.2 英寸屏幕新增五档 2× Retina HiDPI 缩放（150%、175%、200% 默认、225%、250%），非原生档位由 DPU 的四条 QSEED4 管线硬件缩放输出，默认 200% 保持 1:1 零拷贝直扫，硬件拒绝缩放帧时自动回退到多线程 CPU 合成（PR #3，作者 Jack4A）。修正面板点距换算使系统设置完整展示推荐缩放图标；显示器覆盖配置随项目镜像分发并在新 Data 卷预置符号链接，首次开机即可生效；`gop-shot` 支持在画面持续刷新及各 HiDPI 档位下直接截取源帧，不再因翻页返回忙错误。
- **自动亮度**：环境光传感器改为通过原生 HID 环境光服务交给系统 CoreBrightness，系统设置中的自动亮度开关与学习曲线均可用；移除此前会在开机后被 WindowServer 亮度消息关闭的内核侧自动亮度回路。
- **USB-C 外设**：将 USB 控制器的 SMMU 映射收窄到内核实际管理的内存范围，异常 DMA 改为触发总线错误交由驱动处理，不再引起整机重启（#13）；支持 5 V OTG 对外供电（最高 1250 mA）以驱动总线供电的 U 盘与键鼠，并在接入带独立供电的扩展坞时按对端角色切入主机模式；补齐 USB 存储与 HID 驱动匹配，修复主机控制器释放超时时的竞态，并在维护镜像中挂载 `pstore` 以便故障后读取内核控制台日志。
- **键盘盖**：驱动默认按 Mac 键位重映射底部修饰键（空格两侧为 Command、外侧为 Option、左下角保持 Control），并将放大镜键映射为 fn（配合顶排按键输出 F1–F12，配合退格与方向键输出 Forward Delete、Home、End、Page Up、Page Down），在登录窗口与已有安装上均直接生效，且可叠加系统的修饰键自定义。
- **电源**：修复 macOS 下电量耗尽前无警告直接断电的问题。接入弱电源（如电脑 USB 口）持续净放电且电量不高于 10% 时触发系统低电量警告，电量降至 2% 时通知系统进入睡眠以保护数据。
- **应用兼容**：在保持 4 KiB 内核页大小不变的前提下，将 64 位用户态非固定内存映射（含 Mach VM、`MAP_JIT` 与随机分配）以及可执行文件与 dyld 的装载基址统一按 16 KiB 对齐，修复 VS Code 等 Electron/Chromium 应用启动即崩的问题。
- **内核**：支持 macOS 27 `libdispatch` 在 `EVFILT_WORKLOOP` 上使用的只探测属主标志位，避免残留唤醒事件或提前唤醒 `dispatch_sync` 等待线程，修复 `locationd` 与 `mds_stores` 排空串行队列时反复崩溃的问题。
- **图形**：修复 Turnip 驱动在 GPU 内存不足时，扩容私有内存、可见性流或曲面细分缓冲区失败留下悬空指针与状态损坏的问题，改为先分配成功再释放旧缓冲区并提交新状态。
- **存储**：将 Data 卷存储窗口改为从 `macos_data` 分区的第一个块开始，使不同布局的内核能够识别并保留已有的 Data 存储，不再错位覆盖。
- **构建与调试**：新增按内容寻址的共享产物缓存，并按各组件实际读取的输入切分缓存键、在复用前核对钉住的源码检出、工具链与 SDK；修复开发调试串口在整 512 字节包与满 PTY 队列下卡死的问题；扩展 `erhai-bench` 支持显示模式切换与帧时间、调度唤醒、内存带宽、存储读写等测量子命令。

## 0.3.0

2026-12-05

大版本：键盘盖触控板改由系统原生的触控板驱动处理；插上原装充电器很快进入快充；屏幕键盘在锁屏和登录窗口可用。

- **键盘盖**：触控板改由系统原生的触控板驱动处理：惯性滚动、无级缩放、三指和四指手势跟手，可以在“系统设置 → 触控板”里调整。此前驱动把触点换算成鼠标移动和滚轮刻度（PR #16，作者 EnglandLobster）。
- **充电**：插上原装 SUPERVOOC 充电器后很快进入快充。此前每次要先以约 10 W 充约 1 分钟：适配器在握手末尾第一次询问时我们还没准备好、回了“暂不快充”，等它再问的间隙被当成断线，连续重握手四次才放弃。现在照原厂的做法，回绝之后暂停帧超时计时。
- **相机**：修复前后摄拍出的画面红蓝颠倒（红色物体呈蓝色）。两颗传感器不翻转时按 BGGR 顺序读出，此前按 RGGB 处理（#9，PR #11，作者 bigshezhang）。
- **系统**：从旧版本升级时，不再把用户改过的电脑名改回默认名称（#10，PR #12，作者 bigshezhang）。
- **构建**：在 Linux 上提取 Apple SDK 时，归档里跨目录硬链接的文件不再被写成占位内容；此前数千个头文件损坏，编译 `gop-shot` 时失败（PR #14，作者 wuyi-levard）。
- **触控**：屏幕键盘（无障碍键盘）在登录后、锁屏时和登录窗口里都会显示，没有实体键盘也能输入文字和密码。此前只打开了它的开关，缺少决定显示哪种面板的那一项，进程在运行，键盘却不出现；登录窗口也没有打开。已安装的平板在“系统设置 → 无障碍 → 键盘”里把“无障碍键盘”关掉再打开一次；登录窗口也要用的话，在“系统设置 → 锁屏”的无障碍选项里勾选它。

## 0.2.2

2026-12-04

修复版：双系统下，Ubuntu 内核又能升级到 v1.0.2 了。

- **双系统**：Ubuntu 内核 v1.0.2 起又能升级了。v1.0.2 的内核大了约 15 MiB，合成的入口超出 `boot_a` 的 96 MiB，`erhai-kernel` 1.0.2 因此停在未配置状态；Ubuntu 侧按设计安全失败，`boot_a` 和切换存档都没有动（一加 Linux issue #38）。现在入口里的内核用 gzip 压缩，由引导程序解压，v1.0.2 时还有约 42 MiB 余量。合成器装在 Ubuntu 里，不随 APT 更新：已装双系统的平板用这一版的仓库在 Ubuntu 里再运行一次 `sudo boot/select/launcher/install /usr/lib/erhai/coexist/macos-entry.bin`（入口文件没变，用已装的那份），再运行 `sudo dpkg --configure -a` 装完卡住的内核包。用 `tools/install update` 升级 macOS 时，安装器也会提示这一步。

## 0.2.1

2026-12-04

修复版：修复 0.2.0 中系统设置等 App 平滑滚动时退出的问题。

- **系统**：修复 0.2.0 引入的回归：系统设置等 App 平滑滚动时退出。0.2.0 去掉了此前给所有进程的工作区间权限，而开源 XNU 创建工作区间时一律检查这个权限；现在照 macOS 的规则，App 的 CA_CLIENT 工作区间和成组的音频、默认工作区间不需要权限，其他类型仍需要（PR #7，作者 EnglandLobster）。
- **系统**：工作区间释放时一并释放它持有的线程组。此前这些线程组从不释放，每个 App 至少留下一个（PR #7）。

## 0.2.0

2026-12-04

大版本：充电。原装 SUPERVOOC 充电器经两颗电荷泵直充，PD 和 QC 充电器升到 9 V，充电由系统按电芯温度管理；同时修复外接 USB 设备、第三方 App 的库加载和锁屏偏色，并支持 Apple Magic Mouse。

- **显示**：修复锁屏唤醒时画面闪烁、部分画面红蓝颜色颠倒，以及桌面上残留的偏色色块。原因是 Turnip 从 GPU 片上内存读回线性 BGRA 帧缓冲时没有复位通道顺序。
- **USB-C**：修复主机模式下控制器的中断不送达：Apple 的 xHCI 驱动在一次会话里会注销再重新注册中断，之后的启用一律被拒绝，事件没人处理，外接设备因此无法枚举。现在主机会话直接用控制器的硬件中断（#1）。
- **第三方 App**：修复 ad-hoc 签名的 App 加载不了自带或第三方的动态库、框架和插件（Electron、Python 扩展、Node.js 原生模块等），带 `com.apple.security.cs.disable-library-validation` 授权的程序也一样（#4）。原因是内核配置沿用了 iOS 的代码签名选项，对所有进程强制库校验；现在代码签名和安全相关的选项与 macOS 一致。
- **充电**：充电改为一个整体模型：按充电器类型选择通路，一条走不通就回到下一条；判满、再充、充电电压和电流由系统按电芯温度决定。
  - 原装 SUPERVOOC 充电器改由平板的两颗电荷泵直充；支持 PPS 的 USB PD 充电器同样经电荷泵直充，电流按充电器的授权，最高 5 A；QC 充电器升到 9 V。
  - USB PD 充电器此前实际停在 5 V：充电固件把停在 5 V 的 PD 充电器报成电脑 USB 口，驱动因此从不请求 9 V（#2）。现在按适配器类型属性和 Type‑C 合同识别来源。
  - 新增电芯监督：充满后停止充电，电压回落后再充；充电电压按温度分档，低温限制充电电流，电芯过压时停充。此前这些都没有做，充电只由固件的默认值控制。
  - 固件的充电计时器到点自行停充后，自动重新开始充电。
  - 接着充电器（电脑 USB 口除外）且未充满时，系统不进入睡眠。
  - 启动参数 `erhai-charge-limit=80` 的 80% 上限对所有电源生效。
- **双系统**：共存入口改由平板上的 Ubuntu 生成，Ubuntu 内核每次升级都用新内核重新生成，`erhai-kernel` 不再固定在当前版本；需要 Ubuntu 内核 v1.0.1 及以上。
  - 安装包带 macOS 入口文件 `macos-entry.bin`，在平板的 Ubuntu 里运行一条命令就装好入口和“重启到 macOS”菜单，同时解除早期版本设的固定。
  - `install update` 在双系统时只更新 ESP，不再写 `boot_a`；`boot_a` 里入口的 macOS 部分和新安装包不同时，最后提示在 Ubuntu 里用新的入口文件重装。
- **构建**：不再编译 Linux 内核。RAM 安装环境改用一加 Ubuntu v1.0.1 发布的内核，macOS 启动镜像的 ABL 设备树也取自同一版本。
- **蓝牙**：配对的 Apple Magic Mouse 可以使用。此前内核集合没有保留它的驱动 `AppleBluetoothMultitouch`，鼠标连上后不产生输入（PR #5，作者 linux0922）。
- **构建**：重建时复用系统卷的文件清单，每个 Apple 输入文件只校验一次，没改动的步骤不再重做。
- **贡献**：新增贡献规范和自查脚本 `tools/pr-check`，拉取请求由 CI 运行同样的检查。

## 0.1.2

2026-12-02

修复版：没联网时的时钟、跨重启保留的 NVRAM 设置、Wi‑Fi 按地区设国家码并扩大扫描列表、每台平板各自的身份和电脑名、Data 卷的 TRIM，以及吸收的上游修复。

- **图形**：吸收 lenzhang 8 Pro 项目的四项 Metal 前端改进：WindowServer 的编码线程以合成线程的优先级运行，并减少线程唤醒；Chrome 等浏览器能用 GPU 的 WebGL 和 WebGPU；Core Image 运行时编译的内核可以取得函数反射信息，并保留调用方的编译参数。
- **安装**：一个安装包可以装多台平板。硬件 UUID（蓝牙地址由它派生）和 Wi‑Fi 地址不再在构建时写死，安装时为每台平板随机生成，写进 ESP，开机时填进设备树；此前同一个安装包装出的平板这些值全相同，Wi‑Fi 地址则所有平板都相同。已装的平板升级时补上身份，硬件 UUID、蓝牙和 Wi‑Fi 地址随之换成新的，蓝牙设备要重新配对。
- **安全**：内核启动时的随机种子每次开机都不同。此前它在构建时生成，同一个启动载荷每次开机都一样。
- **时钟**：没联网时开机不再是 1970 年。系统设置时间时，把偏移写进电源管理芯片的实时时钟（和 Linux 用同一个位置），下次开机（macOS 或 Linux）从这个时间开始；实时时钟还没有偏移时，用构建时间和上次关机前的时间中较晚的一个作起点，每次开机都生效。
- **设置**：macOS 运行时写进 NVRAM 的设置重启后保留。此前平板没有 NVRAM 存储，重启即丢。开机时由系统重新写入的变量（例如屏幕亮度）不经此保存。
- **Wi‑Fi**：国家码按系统地区设置（简体中文为 CN），不再固定为固件默认的 US；系统要求更换国家码时下发给固件。扫描列表上限从 32 个提高到 128 个，满了保留信号最强的，已连接的网络始终保留。
- **网络**：每台平板有自己的电脑名“OnePlus Pad 2 Pro (XXXX)”和本地主机名，XXXX 取自 Wi‑Fi 地址。此前所有平板在网络上同名。
- **存储**：APFS 释放的 Data 块在 UFS 上解除映射（TRIM），只作用于 macOS 的 Data 分区；存储设备不支持时不启用，启动参数 `data-store-unmap=0` 可关闭。
- **内存**：硬件视频解码未开启（默认）时，不再在开机时占用 256 MiB 内存。
- **重启和关机**：重启或关机卡住超过 120 秒时，系统自己完成复位或关机，不再需要长按电源键。
- **Wi‑Fi**：快速关开 Wi‑Fi 时，关闭的确认不再丢失；入网助手只认当前这次连接的回执，开机入网没成功时会再补一次（吸收上游修复）。
- **合盖**：重新打开键盘盖时先通知系统，避免刚打开就误睡（吸收上游修复）。
- **温控**：温度传感器某次读数无效时重读，按 Linux 的做法取稳定值；此前约 5%–9% 的样本少读一个传感器，持续无效的传感器被当作不热。
- **USB 调试通道**：控制器卡住时自动软复位并重新连上电脑（吸收上游修复）。
- **安装**：已装平板升级时，安装器能在同一次会话里往 ESP 写第二个文件（例如补写身份）；此前 RAM 安装器缺 `mountpoint`，ESP 不会卸载，第二次挂载失败。
- **构建**：在已有的输出目录上重新构建时，Metal 插件、Turnip 和图形包现在会按输入变化重新编译。此前只要旧文件存在就直接复用，所以在 0.1.0 的输出目录上构建的 0.1.1 带着旧的 Turnip，缺少 0.1.1 的显存缓存预算修复。这样构建过的，用当前版本再执行一次 `tools/build bundle` 即可；全新目录构建的不受影响。
- **构建**：社区来源的少量文件和 XNU 补丁（Droid-VM、veil、lenzhang、UniXNU、DarwinBoot、Project-SunUEFI、UniXNU-erhai）随仓提供，构建不再逐个下载；来源和许可证记在 `NOTICE`。构建产物不变。
- **构建**：去掉从完整 OTA 包重新提取原厂固件的可选路径；原厂文件已随仓提供。
- **构建**：RAM 安装器每次构建结果一致。
- **文档**：首页和常见问题写明支持的版本：512 GB 存储，内存 12 GB 或 16 GB。

## 0.1.1

2026-12-01

修复版，修复 0.1.0 发布当晚日常使用中发现的问题。

- **触控**：全新安装后触屏无反应。触控固件此前未包含在构建中，现随仓提供并装入系统。
- **图形**：多开应用时屏幕抽搐、无边记和天气等应用崩溃。GPU 驱动改用上游的分页显存管理，映射表和连接数不再受固定上限限制；同一负载下 GPU 连接被拒由每轮 9 个进程降到 0。Chrome 可识别 GPU。
- **Chrome 等第三方应用**：抛出异常时因指针认证失败崩溃。arm64 应用现在按 Apple 的规则关闭全部用户态指针认证密钥。
- **系统设置**：需要管理员解锁的面板（如“日期与时间”）不接受正确密码。凭据管理改由 Apple 的 AppleCredentialManager 以软件模式运行。
- **系统服务**：usermanagerd 开机崩溃。持久 Data 卷不再被标记为临时存储。
- **存储**：磁盘报告为内置固态硬盘。
- **默认设置**：全新安装按系统语言预设时区（简体中文为上海），不再自动下载无法安装的 macOS 更新。
- **构建与升级**：`tools/build bundle --development` 可开启 USB 调试通道（默认关闭）；同一工作目录可以反复执行 `tools/install update`；修改内核补丁后可增量更新内核。

## 0.1.0（预览版）

2026-11-30

第一个可以安装、能日常使用的预览版。部分功能仍在开发中，暂不建议作为主力系统；使用前请阅读[免责声明](README.md#许可与免责声明)。

### 能做什么

- **安装**：在电脑上用一条命令安装，可以只装 macOS，也可以和 Linux 双系统。写盘之前，安装器把分区表和启动分区备份到电脑上，出了问题可以恢复 Android。
- **升级**：只换启动载荷，系统卷和 Data 里你的文件、设置都不动。
- **系统**：macOS 27.3 开发者测试版，开机直接进桌面，默认简体中文、带拼音输入法。系统文件在构建时从 Apple 的服务器下载。
- **性能**：八个 CPU 核心全开，单线程约为同机 Linux 的 104%，多线程约 98%；Adreno 830 硬件图形加速，120 Hz 屏幕。
- **触控与输入**：触屏、主动笔（压感、倾斜）、键盘盖（键盘、触控板和手势）、USB 键盘和鼠标。
- **显示**：自动亮度、自动旋转、合上键盘盖熄屏。
- **连接**：Wi‑Fi、蓝牙、USB-C 外设。
- **声音**：六个扬声器、双麦克风。
- **电源**：电量显示、USB PD 9 V 快充、睡眠和唤醒。
- **相机**：前后摄拍照（专用应用）、手电筒。

### 已知问题

- 硬件视频解码默认关闭，视频和锁屏航拍壁纸由软件解码，比较耗电。
- 外接显示器还不能用。
- 还不能配对蓝牙外设。
- 还不支持原装 67 W 快充和深度待机。
- 不能用 Apple 账户、iCloud、App Store、系统在线更新、FileVault 和 x86 应用。
- 安装器只支持 512 GB 的机型。
- 双系统时，Ubuntu 的内核包被固定在当前版本。

逐项说明见[首页的支持状态](README.md)。
