<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 安全说明

[English](SECURITY.en.md)

这是使用自编内核和驱动的开发移植，不能提供原厂 Apple 设备的安全保证。请勿在此系统保存敏感数据。

- 保持引导程序解锁。持久启动使用算法 NONE 的 AVB 哈希页脚，内嵌 RAM 镜像未封印。外部签名不能建立 Apple 信任链。带种子的启动使用 `rootauth=0`。
- [板级配置](boards/piano/board.toml) 使用开发启动策略（`lp-sip0=2`、`lp-sip1=1`），不启用 Apple CTRR，boot manifest hash 为占位值。不能据此宣称完整 SIP、密封启动或 Apple 安全启动保护。
- 内核集合及信任缓存由本地构建组装，允许项目驱动和图形组件；支持 ad-hoc 签名的 arm64 程序。保留 AMFI 参数不等于恢复原厂信任链，也不表示所有 AMFI 检查都被关闭。
- 无自定义配方的新 Data 默认 admin/admin 自动登录。构建前配置私有账户和登录选项，或首次登录后立即运行 `passwd` 并单独检查自动登录。保护配方和种子。启动更新保留账户。
- 无 Secure Enclave。AppleCredentialManager 使用软件模式（`acm_fastsim=1`）。AppleKeyStore 通过未封印的 ESP 身份包装蓝牙及用户密钥包。丢失 `IDENTITY.BIN` 或 Data 文件可能使配对和钥匙串失效。不提供硬件证明、硬件通行密钥、防重放或硬件隔离。
- 软件 SecureToken 需要 root 和 FileVault 权限，控制台验证另需域选择。密码派生使用 100,000 轮 PBKDF2-HMAC-SHA512，访问令牌绑定与软件密钥包包装各自独立。未加密 APFS 使用公开占位包装，无硬件尝试限速。
- 锁定查询取决于设备、会话或已解析的用户句柄。`sm8750-keystore-grace-period` 支持立即、限时或禁用锁定。免密解锁要求密钥包仍解锁。密码核对依赖 root 可修改的本地影子记录。带密码更改宽限期时校验会话用户。
- 选择器 23 要求状态或 UUID 能力并解析密钥包。142 要求 info，150 仅确认能力，无输出。43 校验权限并依赖每次安装独有的 root 私密文件。通过选择器 43 使用设备句柄 `-6` 时需要 `com.apple.keystore.access-keychain-keys` 权限。锁定状态查询接受公开设备句柄 `-6`。报告不得含密钥、密钥包或身份文件。
- 运行时整组校验。root 或控制台用户可设 `piano-charge-limit`（0 或 55–100）和 `piano-charge-bypass`（0/1）。仅 root 可设 `piano-input-suspend`（0/1）。启动限制另计。AppleSMC 端点只服务 `CHLS`（键枚举返回 0 个键）；type 0 和 type 1（经 `AppleSMCClient`，支持 80 字节和 168 字节 selector 2 请求）仅向同时持有 `com.apple.private.iokit.soc-limit`、`com.apple.private.applesmc.user-access` 且为平台二进制的任务开放。其他客户端类型返回 `kIOReturnUnsupported`，无授权打开返回 `kIOReturnNotPrivileged`。若引入真正的 AppleSMC，必须移除此端点。
- GPU 插件名和类名由驱动配置指定。PianoStatus 从 `AGXAccelerator` 读取 `MetalPluginName`，HardwareDiag 还会读取 `MetalPluginClassName`。用户客户端接受 `GpuOpenType`，检查方法的输入和输出长度，并以只读方式映射状态页。句柄属于各自的连接，共享事件通过 Mach 发送权跨任务传递。加载 `AdrenoFirmware` 需要管理员权限，并校验小米原厂固件。更改任一侧的 ABI 前请参阅 [TurnipMetal](docs/METAL.md)。
- `Sm8750Torch::setProperties` 通过 `drivers/common/privilege/CallerPrivilege.h` 限制调用者为 root 或当前图形控制台用户，其他调用者收到 `kIOReturnNotPrivileged`。常亮（`sm8750-torch-set`，10–100 mA）由驱动软件计时，最长 300 秒，可用 `sm8750-torch-seconds` 缩短。闪光（`sm8750-torch-flash-ma` / `sm8750-torch-flash-ms`，25–400 mA）由 PM8550 硬件定时 10–300 ms。驱动软件强制相邻闪光间冷却 1 秒。未指定启动参数时关闭，级别 1 仅探测，预置桌面级别 2 允许控制。
- 企业 Wi-Fi IOC 3 核对平台签名 `com.apple.eapolclient`、`com.apple.wlan.authentication` 与关联代次。从 64 字节 MSK 提取的 32 字节 PMK 临时副本在交接后清除。一个待发 PMK 可等待特权单客户端套接字，入队失败可重试，传输成功或重置才清除。预期消费者是 supplicant。
- 不支持 FileVault。持久 NativeUfs 仅写核实过的 macos APFS 存储。System 只读，RAM 启动时 Data 也可能可写。主机更新还可能写 ESP、boot_a 与 A 槽 GPT 属性。

桌面、安装包和带种子的启动默认启用 NCM 与内核控制台，裸启动不同。USB shell 和 HID 注入默认关闭，开发模式开启二者，桌面或安装包加入 `piano-bt-probe` 和 `piano-abi-probe`。boot 仅打包输入。shell 无认证，仅连接可信主机。

## 报告问题

如可用，请走[私密报告](https://github.com/counhopig/xiaomipad-8pro-macos-linux/security/advisories/new)，提供版本、影响与脱敏的最小复现。无响应期限承诺。MiPPS 输入放在外部，公开复现不带密钥。严禁打开、复制、散列或提交私密头文件、含密钥产物、固件及备份。

受覆盖原创采用 PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1。组合发布须同时满足所有适用条款，包括非商业和禁止捕获。文件 SPDX 与配套声明优先。项目排除 Anthropic 和 Claude 工具。
