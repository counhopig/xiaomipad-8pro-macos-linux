<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
[English](README.en.md) · [驱动说明](../../drivers/soc/torch/README.md)

# 小米平板 8 Pro 补光灯工具

在平板终端运行 `piano-torch status` 读取驱动报告。直接运行 `piano-torch` 也只读。默认启动没有此服务，级别 1 仅能读取报告。

手动点灯需要级别 2 和管理员权限。`sudo piano-torch on 10 1` 请求以总电流 10 mA 点亮 1 秒。`sudo piano-torch off` 请求立即关灯。点灯时必须同时给出总电流和秒数，电流只接受 10 至 100 mA 的整十数，时长为 1 至 300 秒。

命令返回成功表示变更请求已排队。请再次读取状态，并观察灯是否实际亮起、按时熄灭。本机只完成了只读的控制器检查，尚未实测发光。
