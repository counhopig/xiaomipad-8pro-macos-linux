<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->

小米平板 8 Pro 的 USB 主机线程接收 PianoPower 转发的端口 0 通知，管理 DIO4485 AUX 开关和组合 PHY。C/E 使用四条 DP 通道，D/F 使用两条并保留 USB 3。两种模式均保留 USB 2。WCD9390 模型仅供测试。

Sm8750Dp 在 HPD 有效、显示客户端已连接且 DPU 已保电时启动单路 SST。链路最高训练到 HBR3，支持的 DSC 时序排在非压缩模式之后，睡眠时关闭链路。音频需要独立客户端。可用 `sm8750-dp=0` 关闭外显路径，服务属性 `sm8750-dp`、`sm8750-dp-aux-errors` 和 `sm8750-dp-sound` 提供诊断。主机模型覆盖 DSC 4K120 和 5K60，线缆、显示器和平板仍需实机验证。

外显恢复步骤见[硬件支持状态](../../../README.md#硬件支持状态)。
