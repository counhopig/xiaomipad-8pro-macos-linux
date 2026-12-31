<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 贡献示例

[English](contributing-examples.en.md) · [贡献指南](../CONTRIBUTING.md)

## 被重写的模式

这些是从上游 `5491d946` 继承的设计问题与简化反例。以下 piano 源码定位以 `500a4b3a` 为准。该历史提交不是 `1988ee6a` 的祖先。行号仅对当时源码有效，引用前应在目标版本复核，尤其是蓝牙工作线程。示例不代表本仓库 PR 结论或实测，也不授予设备操作权限。

| 误区 | 核对方法 |
|---|---|
| SDAM 多数表决 | 按 `boards/piano/board.toml` 与 `PianoBootMailbox.cpp` 区分请求、阶段和试启动字段。 |
| 套用旧 OnePlus UART 重试 | 按 `CoverPower.h:177–201` 检查合盖、睡眠的触控板抑制和恢复重放。 |
| 通用等待 | `UfsSleepClocks.h:92–106,162–180` 分别核对 bit 15、可投票时钟与忙状态的 2000/200 µs 轮询条件。 |
| 猜测掌压 | WN8030 报告 0x19 先查 tip 位 0，再查 confidence 掩码 0x04，保留点击取消。见 `Wn8030Piano.h:925–942`。 |
| HEVC 厂商特判 | 针对码流特征构造失败测试，KC 入选只说明参与链接。 |
| 常驻轮询 | `Sm8750Bluetooth.cpp:1594–1611` 的 UART14 SPI 461 在 IRQ 缺失、发送排空或接收背压时才用 1 ms 回退。 当前见 [`Sm8750Bluetooth::run()`](../drivers/soc/bluetooth/Sm8750Bluetooth.cpp) 中的 `sleepInterruptibleMs(1)`。 |
| 新增默认关闭开关 | `native-ufs-gdsc-sleep` 仍是可选项，默认 0。新增机制需说明硬件条件。 |
| 兼容占位驱动 | 对虚构的 ExampleDriver 应修复产物生成端，并测试支持的更新路径。 |
| 自证配置 | 注入错误，验证可观察行为。 |
| 夸大结果 | 报告设备、构建、过程、失败数与总样本。 |
| 重写工具 | 用模拟寄存器验证既有接口，先确认 BusyBox 实际包含所需命令。 |
| 重估已有读数 | `Bq27z561Gauge.h:208–241` 与 `PowerSourceMap.h` 汇总双电量计，放空取较小时间，充满取较大时间，保留不可用状态。 |

## 值得效仿的例子

- `DiagnosticDataReadOnly.cpp:16–31` 在注册服务前发布 SysCfg。
- `firmware/boot-manager/UniXNULaunchDxe.c:101,301` 对照契约两端。
- `drivers/soc/video/tests/bringup_host.cpp:1581–1599` 核对 SMMU SMR、快照与清理。
