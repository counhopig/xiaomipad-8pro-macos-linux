<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Wi-Fi / SSH ESP OTA 契约

[English](WIFI-OTA-DESIGN.en.md) · [构建指南](BUILD.md) · [架构](ARCHITECTURE.md)

**在下列强制硬件验证全部完成前，`write_provider` 保持 `unsupported`，`DarwinLoader.c` 保持 `trial = NULL`。**
本二期契约约束 Piano（SM8750）的写入和试启动。诊断结果不授予任何操作权限。
输入缺失、格式错误、过期、冲突或未经验证时，一律禁止暂存，未知字段保持未知。

## 信任声明的来源与边界

即使 `tools/piano-wifi-update` 用固定主机密钥的 SSH 传输，远端快照仍可被重放。
在 `userland/esp-update/` 下，`plan.py` 分别用固定的发布公钥和安装公钥验证清单与回执原始字节的签名。
调用方独立提供可信基准和代次下限。两份签名文件都不能证明设备当前状态。
`PianoBootMailbox.cpp` 通过 `ota-status` 导出守卫状态和原始观测，尚未提供下表标为**缺失**的六项实时声明。

声明 | 来源 | 消费方与拒绝条件
---|---|---
`target`|发布清单与邮箱提供的已安装设备型号（**缺失**）|`preflight.py` 要求两者均为 `piano`。
`abi`|发布清单与邮箱提供的已安装运行环境 ABI（**缺失**）|`preflight.py` 要求两者均为 `arm64e`。
`root_code_sha256`|发布清单、安装回执、已安装身份（**缺失**）及 `dpc_probe` 读取的 ESP `VERSION`|`receipt.py`、预检与规划均要求一致。试启动快照还须匹配独立固定的安装根摘要。
`generation`|发布候选代次、安装回执及实时安装代次（**缺失**）|回执校验与规划要求 1 ≤ 可信下限 ≤ 回执 = 实时值 < 候选值 < 2⁶⁴。选择器另拒绝复用。
`known_good`|安装方签署的确认及本次安装的实时成功确认（**缺失**）|回执解析和预检各自要求布尔真值，守卫计数不能替代。
`recovery_ready`|通过邮箱上报的实时恢复验证器（**缺失**）|预检要求布尔真值，仅有 PREV 兼容性探测不能证明可恢复。
`esp_uuid`|加载卷、安装回执、独立基准和完整 GPT|各方须提供一致且非零的规范序 `esp_partition_uuid`。混用字节序会阻断规划。拒绝独立分区镜像。
`loaded_sha256`|`DarwinMeasure` 对实际加载字节计算摘要|`receipt.py` 要求来源为已安装主包，有效摘要和长度分别匹配 `active_sha256` 和 `active_bytes`。
`prev_sha256`|`DarwinMeasurePrev` 独立流式读取 PREV|`receipt.py` 要求兼容探测值为 3，摘要与长度匹配回执。拒绝复用加载数据或缺少第二条记录。
`write_provider`|`preflight.py` 常量和 `boot-switch` 状态|预检与回执校验仅接受 `unsupported` 进行诊断。规划始终返回 `can_stage=false`。

预检还要求 Application Support 下已安装的 `VERSION` 与清单版本、提交一致。
校验前后各采集一次原始 `mailbox_v1`，要求状态类型、值以及两份证据记录完全一致。
守卫必须健康，尝试计数与选择值为零，无 NEXT 事件，未锁定 PREV，无试启动、试启动确认或 fastboot。
两次电源读数均须有效，且 PD 在线或电量 ≥30%。两次一致仍不能证明新鲜度。

## 绑定启动卷

`boot/darwin/DarwinEvidence.h` 校验实际 EFI 句柄、GPT 系统标志、ESP 类型及 `macos_esp` 名称。
必须有有效启动证据、来源 1（已安装主包）和 UUID 存在位。仅校验记录格式不够。
`drivers/soc/ufs/EspNextLayout.h` 核对末尾 LBA、ESP 起点及长度与固定值是否一致，将 GPT 分区 GUID 转为 `DarwinEvidence.h` 使用的规范序，再与独立固定的 UUID 比对。
仅 `userland/esp-update/next_layout.py` 仍输出原始 `uid.hex()`。原始 GPT 字节只转换一次，分别反转开头的 4、2、2 字节组，末八字节不变。规范序字节禁止再次反转。

```text
GPT       33221100554477668899aabbccddeeff
EFI       00112233445566778899aabbccddeeff
UUID      00112233-4455-6677-8899-aabbccddeeff
```

`plan.py` 直接比较十六进制字符串，混用字节序会阻断关联。禁止尝试两种顺序择一通过或仅凭 UUID 推断 LUN。

## 存储权限

当前 `NativeUfs.cpp` 数据窗口属于 `macos` 存储区。严禁扩大 `gAllowedData` 或复用该窗口。
探测只返回诊断，禁止暴露原始块、任意 LUN/LBA、写出、UNMAP 或刷盘接口。
以下区域永久禁止 OTA 写入，恢复及操作中断期间也不例外。

- 两份 GPT 头与分区表，以及 FAT 元数据，包括引导区、FSInfo、两份 FAT 和目录。
- 主包 `BOOT.BIN`、`BOOT.PREV.BIN`、`UniXNU.efi` 及 NEXT 精确范围以外的所有文件。
- Android 槽位、`macos` 存储区、`macos_nvram` 和 PMIC SDAM。

仅未来的提供方可持有预分配的 `EFI/DARWIN/BOOT.NEXT.BIN` 范围和两个专用记录块。
两份 FAT 必须一致且干净，路径唯一，别名与簇链有效，无环、交叉链接或孤链指入。
NEXT 必须连续、非空、按 4096 字节对齐且长度精确匹配，排除簇尾余量。
计入已有分配后，仍须保证主包与 PREV 各可达 240 MiB，并留一个目录簇。

首次配置时，`EspNextLayout.h` 已检查 A、B 是 ESP 保留区内两个互异的 4 KiB 绝对 LBA。两套主机校验器均检查重叠并读取整块。
每块均须满足 `3 <= LBA - esp_start < BPB_RsvdSecCnt`，排除 FSInfo、backup 至 backup+2 及 backup+FSInfo。
任一块存在非零字节，两套校验器都会拒绝。全零或测试地址均不能证明归属。未来安装器须在实机 ESP 上永久预留并独立固定这两块。
配置后须验证记录状态及持续归属，不得将未知内容当作空闲空间。

## 载荷封装尚未确定

预检按签名长度计算摘要并要求恰好到文件尾（1 字节至 240 MiB），布局检查仅验证分配。
规划拒绝载荷与容器长度不等的情况。等长仍须验证包头与组件边界。
暂存前须统一规定签名覆盖范围、填充、尾部规则、精确回读和加载器验收条件。
禁止靠截断、补齐或附加隐式摘要适配容器。

## 跨重启仅试启动一次

以下协议由 `firmware/boot-manager/BootHandoff.h` 定义。选择器必须独立于可重放介质。

1. 验证签名清单，按长度、SHA-256 和安装根基准核对结构有效的不可变 NEXT 快照。
2. 无待处理试启动时串行执行 `reserve`，将持久下限提高到严格更大的代次。
3. 向 A、B 写入相同的 96 字节规范小端 ARMED 记录，每写一份即刷盘，最后再次读取两份。
4. 仅在逐字节一致后，针对该预留原子执行一次 `publish`，发布固定清单。
5. 预启动阶段的 `take` 须先持久撤销发布，再返回清单或读取任一副本。
6. 核对两份 ARMED 与重新读取的不可变 NEXT 快照，再按上述流程写入、刷盘并回读两份 CONSUMED。
7. 此后才可将该缓冲区及其精确长度交接一次，交接完成前保持内容不变。

回复丢失不会撤销已提交操作。重启或断电后，未发布的预留仍消耗该代次。
已提交发布只允许领取一次。领取一经提交即失效，即便回复丢失、短读或后续失败也一样。
状态不明时跳过 NEXT，沿用主包与 PREV 策略，禁止从 A/B 重建发布状态。
恢复全部普通介质，包括旧 NEXT 和两份有效 ARMED，也不得降低下限或恢复已消耗的试启动。
领取后发现恢复内容不匹配也要消耗资格。CRC 和双副本一致性无法识别整体重放。

## SM8750 强制实机证据

两项验证均须提供目标板实测记录，宿主夹具与重启模型只能验证策略。

### 实时存储独占权

- 独立测量 LUN0 容量、末 LBA 和 4096 字节扇区，核对 READ(10) 边界和安装基准。
- 跟踪读取仅限固定 GPT 和已验证的 ESP 范围，核对双 GPT 互指、CRC、表项一致及分区互斥。
- 绑定启动卷、存储区几何、NEXT 和两处预留，证明全程无固件、挂载方或其他 I/O 争用。
- 发布前复核，证明忙碌、归属未知、内容变化、睡眠、复位、超时或 I/O 错误均触发拒绝。
- 证明探测零修改、各块独立持久化且断电后可验证，受保护范围始终不变。

### 抗回滚持久选择器

- 证明已配置的服务仅允许获授权的更新方与预启动消费方认证访问，且独立于普通 UFS 恢复。
- 在预留、发布、领取各阶段验证串行化、原子提交及回复丢失，并覆盖每次记录刷盘前后断电。
- 覆盖热复位、彻底断电和全介质恢复，记录下限单调、至多一次交接及后续更高代次成功。
- SDAM 守卫、DRAM、普通 UFS 和系统选择均无此证明。`drivers/soc/ufs/UfsRpmbSession.h` 新增的默认关闭（`native-ufs-rpmb-ro=0`）LU `0xC4` 只读 RPMB 会话边界与槽位托管仅有纯状态主机测试，不放宽写入权限，仍非实机部署的抗回滚 OTA 选择器；RPMB 或固件服务仍待实证。
