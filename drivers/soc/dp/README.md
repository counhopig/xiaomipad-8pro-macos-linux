<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->

小米平板 8 Pro 的 `Sm8750Dp` 接收 `PianoPower` 转发的 USB-C 通知。它用 PianoDp 的解析器识别端口 0 的引脚分配、正反插方向和热插拔信号。注册前的通知不会重放。`LastPortEvent` 只代表最后收到的有效通知，不能证明外屏正在输出。

服务不读写 DIO4485、PHY 或显示控制器。目录中的 WCD9390 模型只用于主机测试。
