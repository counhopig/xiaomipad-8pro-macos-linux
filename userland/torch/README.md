<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
[English](README.en.md) · [驱动说明](../../drivers/soc/torch/README.md)

# 小米平板 8 Pro 补光灯工具

在平板终端运行 `piano-torch status` 读取驱动报告。直接运行 `piano-torch` 也只读。`piano` 桌面构建默认启用 `sm8750-torch=2`；若启动参数缺省则服务不存在，级别 1 仅能读取报告。

手动控制需要级别 2，并由 root 或当前活跃控制台用户发起（无需 `sudo`）：

- `piano-torch on <MA> <SECONDS>`：常亮请求，总电流 `10..100` mA（步进 `10`），时长 `1..300` 秒；例如 `piano-torch on 10 1`。
- `piano-torch flash <MA> <MS>`：硬件定时拍照闪光脉冲，总电流 `25..400` mA（步进 `25`），时长 `10..300` ms（步进 `10`），强制 1 秒冷却间隔。
- `piano-torch off`：请求立即关灯。

命令返回成功表示变更请求已排队。请再次运行 `piano-torch status` 核对控制器状态。`on`/`off`/`flash`（含 400 mA 硬件定时脉冲）已在 BOE 样机上实机通过，详见[硬件支持状态](../../README.md#硬件支持状态)。
