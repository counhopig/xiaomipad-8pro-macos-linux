<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 安全说明

[English](SECURITY.en.md)

这是使用自编内核和驱动的开发移植，不能提供原厂 Apple 设备的安全保证。请勿在此系统保存敏感数据。

- 旧版 `piano-virt`（`Sm8750Gunyah` type 0）要求 root，使用 vmnet，默认写盘，`-r` 改为只读。
- [独立 `gh-linux`](docs/GUNYAH.md)（type 1）检查调用任务的 `com.apple.security.hypervisor` 授权。`--disk` 只读，`--disk-rw` 持久写入，`--seed-ro` 另挂只读项目盘。`--share-ro` 只读导出实时目录，目录树不得含秘密、挂载别名或并发写入。网络可选 `gh-nat`。
- 仅使用可信客体与可丢弃的镜像。所有虚拟机的客体与共享内存合计最多预留宿主 RAM 的一半。连接关闭或进程死亡触发清理，资源管理器无法确认收回的页保持锁定并占用配额，直至重启。
- 保持引导程序解锁。持久启动使用算法 NONE 的 AVB 哈希页脚。`tools/boot-hook.py --no-android --bundle … --boot-manager …` 生成未封印的开发镜像。发布的 `installer.img` 是填充到 96 MiB 的 Android v2 RAM 镜像，带 AVB SHA-256 页脚（算法 NONE）。这只能校验完整性，不能建立厂商或 Apple 认证启动链，外部签名也无法补足 Apple 信任链。切勿把安装镜像刷入 `boot_a`。带种子的启动使用 `rootauth=0`。
- [板级配置](boards/piano/board.toml) 使用开发启动策略（`lp-sip0=2`、`lp-sip1=1`），不启用 Apple CTRR，boot manifest hash 为占位值。不能据此宣称完整 SIP、密封启动或 Apple 安全启动保护。
- 内核集合及信任缓存由本地构建组装，允许项目驱动和图形组件；支持 ad-hoc 签名的 arm64 程序。保留 AMFI 参数不等于恢复原厂信任链，也不表示所有 AMFI 检查都被关闭。
- 无自定义配方的新 Data 默认 admin/admin 自动登录。构建前配置私有账户和登录选项，或首次登录后立即运行 `passwd` 并单独检查自动登录。保护配方和种子。启动更新保留账户。平板安装器即使选自定义账户也会开启自动登录。仅改密码不会关闭自动登录。
- 无 Secure Enclave。AppleCredentialManager 使用软件模式（`acm_fastsim=1`）。AppleKeyStore 通过未封印的 ESP 身份包装蓝牙及用户密钥包。丢失 `IDENTITY.BIN` 或 Data 文件可能使配对和钥匙串失效。不提供硬件证明、硬件通行密钥、防重放或硬件隔离。
- [Goodix 指纹](docs/FAQ.md)的 Route B 默认关闭，仅适用于机主本地图形会话的 `sudo`，保留密码回退，不能解锁屏幕，也没有 SEP 保护。个人桌面构建的 `--fingerprint-helpers` 只暂存助手，不启用认证或录入指纹。`piano-fp-cli doctor` 只查元数据，`validate-assets.pl --report` 离线检查同机同固件的 16 个文件，两者均不能证明实时匹配成功。[平板四文件快照](docs/INSTALL.md#在平板上安装)不能通过这项手动检查。
- 原生 Touch ID（Route C）默认关闭。只有同时指定 `piano-fp=1 piano-fp-native=1` 才会发布 `/arm-io/mesa`（同时设置默认 `gIONameKey` 为 `"mesa"`，并注册 `0x52` 内置传感器记录及 `0x50`/`0x54`/`0x2e`/`0x41`/`0x38`/`0x3a` 等只读握手与诚实的零录入查询处理，均受 `com.apple.private.applemesa.allow` 门控）并启用内核接口。低 32 位 QTEE 预留支持采纳的 7 段内存（1306.461 MiB）与 XNU radix 连续页查找，并将未预留空隙（`low-gap`、`qdss-gap`、`ramoops`、`eva-lo`、`eva-hi`）保持为严格拒绝、最多临时跳过 32 个未触碰描述符（零原始地址日志）。本阶段不含登录代理或 ACM 桥接，也不提供原厂系统设置端到端录入或解锁。密码解锁始终可用。仓库和公开预构建版本均不含 Goodix 厂商固件、模型或可信应用（TA）。合成初始化包将 `cmd 1014` 统一为 `GF_GROUP = 0`，并在分片为三包 `cmd 1113` 前按固定 `1111` 请求装帧；初始化失败仅报告脱敏步骤与长度。机主图形会话已锁定、代理正在上报且绑定有效时，可[显式匹配一次](userland/fingerprint/README.md#trust-and-limits)向 AKS 提交收据。不会自动扫描或解除图形锁屏，普通 verify 和 sudo 均不能触发。系统设置端到端录入与解锁仍待实机验证。
- 已注册会话的用户用非空密码解锁后，有 30 秒时间完成一次内核观察到的指纹录入和保存。Route C 将最多十组 UID 与指纹 ID 绑定存入 `/options` NVRAM，用 `InstallationSecret` 作密钥进行 HMAC-SHA256 认证。每次启动后首次匹配时固定认证器 ID，提交删除或覆盖操作前即撤销已有绑定，即使操作失败也不会恢复。覆盖已绑定的 ID 会使密码授权失效。更换指纹时须先删除，再用密码解锁并重新录入。授权过期、会话变更或绑定表已满时，TA 保存成功的指纹仍可用于 Route B。原生解锁须另行确认 ABI 2 的 `bindingStatus` 为 `PianoFpBindingBound`。重启后首次解锁仍须输入 macOS 密码。软件认证不提供 SEP 或防回滚保护。关闭 Route C 期间更改模板可能留下过期绑定。root 可写的元数据不能授权录入。特权进程可在此窗口内发起录入。
- `sm8750-keystore-fp-bindings` 变量依赖 Data 软件回放，重启持久性待实机验证。在 Route C 开启时删除录入，卸载会保留状态。`metadata.v1` 与 `metadata.v1.generation` 必须成对保留。迁移后代际记录缺失或不匹配即拒绝操作，此检查独立于 NVRAM 认证。
- 独占设备的 root 客户端须在最终匹配后 10 秒内提交指纹 ID 和挑战值。内核核对 Goodix QTEE 响应和挑战值，仅允许同一控制器和密码建立的同一会话消费一次收据。Goodix 匹配结果没有 Apple SEP 签名，macOS 也没有 KeyMint HMAC 验证器。此机制依赖软件内核、特权客户端和 QTEE。AKS 只解锁绑定的会话，令牌状态最多保留 30 秒。锁定、密码解锁、注销（卸载会话密钥包）或重启会立即清除令牌。令牌过期不会重新锁屏。
- 软件 SecureToken（`aks_fv_*`）要求 `com.apple.keystore.filevault` 授权（与 `handle_filevault` 一致，不要求 root，以便用户会话的 `coreautha` 查询 selector 85），控制台验证另需域选择；verifier blob 经设备 MAC 校验后在 selector 85 中报告卷所有权标志位（`1 << 12`）。当已校验的 `aks_fv_verify_user_opts`（selector 75）携带 16 字节 ACM 句柄时，内核在锁外经 `performCommandV3`（`callerPid = -2`）向软件模式 `AppleCredentialManager` 记录上下文作用域口令（type 1）与 FileVault/SecureToken（type 10，BootPolicy）凭据；校验、令牌、输出缓冲或 ACM 失败均闭环拒绝，绝不接受未验证或非法长度句柄。密码派生使用 100,000 轮 PBKDF2-HMAC-SHA512，访问令牌绑定与软件密钥包包装各自独立。未加密 APFS 使用公开占位包装，无硬件尝试限速。
- Apple 账户已可登录，但不支持「查找我的 Mac」、FileVault 或 iCloud 高级数据保护。软件密钥包和 SecureToken 无法提供 SEP 支持的 LocalPolicy 和设备所有者凭据。没有持久硬件 NVRAM 控制器，预留的 `macos_nvram` 也不提供此能力。`piano-persist.sh` 仅从 Data 回放部分变量。App Store 下载与 iCloud 同步待验。
- 锁定查询取决于设备、会话或已解析的用户句柄。`sm8750-keystore-grace-period` 支持立即、限时或禁用锁定。免密解锁要求密钥包仍解锁。密码核对依赖 root 可修改的本地影子记录。带密码更改宽限期时校验会话用户。
- 选择器 23 要求状态或 UUID 能力并解析密钥包。142 要求 info，150 仅确认能力，无输出。选择器 42（`kSelVerifyPassword`）始终启用，对句柄 `0` 或 `<= -10` 要求 `com.apple.keystore.device.verify`，仅校验密码并清零临时缓冲，不解锁密钥包；按 16 个槽位隔离真实 UID 的连续时钟退避，缺失记录的 UID 走独立回退桶以防洪泛驱逐真实失败记录。仅当显式开启 `piano-fp=1 piano-fp-native=1`、调用方持有 `com.apple.keystore.device.verify`（对 `>= 500` 的用户句柄刷新 `allowEnrollGrant` 同样适用）、设备密钥包已解锁且无待决宽限锁定、UID 匹配 `fSessionUid` 且读取前后 `fSession` 未变时，选择器 42 的非空密码匹配才刷新 30 秒录入窗口（`fEnrollDeadline`）并推进 `fSession`；宽限期到期、改密（选择器 15）、休眠（`kOff`）及 `pianoAksBioClear` 会立即清除。43 校验权限并依赖每次安装独有的 root 私密文件。通过选择器 43 使用设备句柄 `-6` 时需要 `com.apple.keystore.access-keychain-keys` 权限。包裹与解包（选择器 10/11）亦对持有 `com.apple.keystore.access-keychain-keys` 的调用方接受设备句柄 `-6`。锁定状态查询接受公开设备句柄 `-6`。报告不得含密钥、密钥包或身份文件。
- 运行时整组校验。root 或控制台用户可设 `piano-charge-limit`（0 或 55–100）和 `piano-charge-bypass`（0/1）。仅 root 可设 `piano-input-suspend`（0/1）。启动限制另计。AppleSMC 端点只服务 `CHLS`（键枚举返回 0 个键）；type 0 和 type 1（经 `AppleSMCClient`，支持 80 字节和 168 字节 selector 2 请求）仅向同时持有 `com.apple.private.iokit.soc-limit`、`com.apple.private.applesmc.user-access` 且为平台二进制的任务开放。其他客户端类型返回 `kIOReturnUnsupported`，无授权打开返回 `kIOReturnNotPrivileged`。若引入真正的 AppleSMC，必须移除此端点。
- [PianoStatus 充电控制](docs/FAQ.md#智能旁路供电与充电上限怎么工作)登录时以驱动回读为准，恢复已存设置需用户点击。公开无密钥版保留 5/9/12 V PD、QC、上限与旁路。未列入白名单的 ADSP 固件在两轮一致且无错误的 `os4-candidate` 探测前保持 `State=idle`（`Reason=firmware`、`Supervised=0`、`ProfileSource=none`）；提升为 `probe-os4` 后若后续无错误探测矛盾，则立即撤回并锁定，仅允许安全回退写入。泵默认关闭，显式启用且满足条件时，标准 PPS 2:1 的电源预算最高 5000 mA。仅小米 MiPPS 从 5 A 解锁到 6 A（6000 mA）需要私有本地密钥和成功认证。
- WN8030 键盘盖离线认证生命周期在 `/chosen/piano-cover-auth` 缺失时由 `coverAuthFromDeviceTree()` 返回 `1`（默认启用，仓内无文件将其置 `0`），可显式通过 `piano-keyboard-auth=0` 或 `/chosen/piano-cover-auth` 关闭。启用后按 `(instance, connectionGen, requestId, stage)` 归属异步应答并在取消前作废 4 槽信箱，对照 5000 ms 超时仅接受 `status == 0` 且非零的 16 字节令牌；目前仅覆盖合成主机测试，不含实时提供方后端。
- `NativeUfs` 的只读 RPMB 会话边界（Well-Known LU `0xC4`、`UfsRpmbSession.h`）默认关闭（`native-ufs-rpmb-ro=0`），受 `gSlotLock` 同步，排除保留恢复槽 31，隐藏私有符号使 `arm64e` Mach-O 不导出任何 `*Rpmb*` 外部符号，不放宽普通 LUN 写入策略；目前仅覆盖纯状态主机测试，不能作为实机抗回滚 OTA 选择器。
- GPU 插件名和类名由驱动配置指定。PianoStatus 从 `AGXAccelerator` 读取 `MetalPluginName`，HardwareDiag 还会读取 `MetalPluginClassName`。用户客户端接受 ABI 2（`GpuOpenType = 0x41330002`，`GpuMethodSubmit` 的选择器为 7），检查方法的输入和输出长度，并以只读方式映射状态页。句柄属于各自的连接，共享事件通过 Mach 发送权跨任务传递。加载 `AdrenoFirmware` 需要管理员权限，并校验小米原厂固件。更改任一侧的 ABI 前请参阅 [TurnipMetal](docs/METAL.md)。
- `Sm8750Torch::setProperties` 通过 `drivers/common/privilege/CallerPrivilege.h` 限制调用者为 root 或当前图形控制台用户，其他调用者收到 `kIOReturnNotPrivileged`。常亮（`sm8750-torch-set`，10–100 mA）由驱动软件计时，最长 300 秒，可用 `sm8750-torch-seconds` 缩短。闪光（`sm8750-torch-flash-ma` / `sm8750-torch-flash-ms`，25–400 mA）由 PM8550 硬件定时 10–300 ms。驱动软件强制相邻闪光间冷却 1 秒。未指定启动参数时关闭，级别 1 仅探测，预置桌面级别 2 允许控制。
- 企业 Wi-Fi IOC 3 核对平台签名 `com.apple.eapolclient`、`com.apple.wlan.authentication` 与关联代次。从 64 字节 MSK 提取的 32 字节 PMK 临时副本在交接后清除。一个待发 PMK 可等待特权单客户端套接字，入队失败可重试，传输成功或重置才清除。预期消费者是 supplicant。
- 持久 NativeUfs 仅写核实过的 macos APFS 存储。System 只读，RAM 启动时 Data 也可能可写。主机更新还可能写 ESP、boot_a 与 A 槽 GPT 属性。
- 主机 `tools/install install` 新装和重装只预览。RAM 安装器有独立写盘权限。机主在平板最终确认页长按 2 秒即开始写入，新装清除 Android 用户数据，重装清除 macOS 数据。先在设备外保存个人文件和独立可恢复的原厂备份。跨构建并排替换及已有系统换钩子的 UEFI 试启动交给主机。详见[安装与恢复](docs/INSTALL.md)。
- 主机取得镜像后，平板全新安装通过内置六文件校验即跳过 GitHub 和菜单安装器，仍需联网获取 Apple 恢复文件和解密材料。未内置时须从 GitHub 下载，内置包损坏即停，续装或升级可能需要 GitHub。PianoStatus 从 `main` 直接读取双语更新日志用于提示版本和展示说明，不执行安装。
- 新装和仅升级 ESP 后启动时，piano 在默认策略下禁用自动更新、通过 `UF_IMMUTABLE`（`uchg`）及加锁后描述符复核保护 `/Library/Managed Preferences/com.apple.SoftwareUpdate.plist`，并按标记条件性禁用 `softwareupdated` / `SoftwareUpdateNotificationManager` 及清理 FollowUp 徽标。`26C62` 仍强制启用 `autoCheckForUpdates`。退出方式（`sudo touch /private/var/db/piano-allow-macos-updates` 并重启）与完整细节见[常见问题](docs/FAQ.md#怎么检查和安装更新)。App Store 安装独立处理，不支持手动 macOS OTA。
- [实验性 Wi-Fi OTA](docs/WIFI-OTA-DESIGN.md) 仅支持只读 SSH 诊断（`write_provider=unsupported`、`can_stage=false`、`trial=NULL`），不能暂存更新、写入 ESP 或启动 NEXT。
- [安装器校时](docs/ARCHITECTURE.md#ram-安装器)只读 PMIC RTC，修改 RAM 系统时间。仅在低于 `CLOCK_FLOOR` 或上次未确认时，首次 HTTPS HEAD 暂缓证书时间检查。两次请求均验证 CA 链、主机名和日期范围并拒绝重定向。设时后须通过全新默认 TLS 握手和 60 秒误差检查。失败时不标记网络就绪，保留 `/run/installer/clock-unconfirmed` 并在条件允许时按单调时钟补偿回滚。此例外不适用于下载。
- `EFI/DARWIN/firmware/current/COMPLETE` 记录 17 项机主文件的长度与 SHA-256，供后续一致性检查。可写 ESP 上的清单无法证明来源。仅使用本机原厂分区的文件，后续 OTA 仍受路径、结构和长度限制。保密 `/run/installer-setup.log`。可选 Goodix 采集由机主在本机另行只读提取原厂 ROM 与 `persist` 中的文件，仅用于新建 Data。`/private/var/piano` 与下级 `fingerprint` 目录（`0711`）和四个文件（`0600`）均属 root，不进入 ESP、Project 或公开产物。

桌面、安装包和带种子的启动默认启用 NCM 与内核控制台，裸启动不同。USB shell 和 HID 注入默认关闭，开发模式开启二者，桌面或安装包加入 `piano-bt-probe` 和 `piano-abi-probe`。boot 仅打包输入。shell 无认证，仅连接可信主机。

## 报告问题

如可用，请走[私密报告](https://github.com/counhopig/xiaomipad-8pro-macos-linux/security/advisories/new)，提供版本、影响与脱敏的最小复现。无响应期限承诺。公开复现不带密钥。严禁打开、读取、复制、粘贴、散列、收集、提交或上传 MiPPS 私有头文件。

代理和评审仅用隔离的无密钥输入。机主私有构建可能自动读取本地密钥并计算摘要。Goodix 仅报脱敏状态。评审与代理不得采集私有输入。任何人均不得上传或分享 TA、原始模型、元数据、初始化载荷、校准文件、指纹模板或数据库及原始诊断。

机主可在本机核验自己的备份和原厂固件，包括必要的摘要校验。仅分享脱敏的最少几行，移除 SSID、地址、序列号、身份、路径、账户和凭据。报告、评审和发布均不得包含完整日志、诊断归档、备份、固件、校准、Apple 载荷或含密钥产物。只有 [Option A 六个文件与独立安装镜像及清单](docs/BUILD.md#option-a-公开组件)经来源、许可、声明及源码提供复核后才可作为发布候选。

受覆盖原创采用 PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1。组合发布须同时满足所有适用条款，包括非商业和禁止捕获。文件 SPDX 与配套声明优先。项目排除 Anthropic 和 Claude 工具。
