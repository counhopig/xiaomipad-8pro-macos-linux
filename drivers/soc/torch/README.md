<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
[English](README.en.md)

# 小米平板 8 Pro 后置补光灯

`piano` 桌面构建默认在 [`tools/build`](../../../tools/build) 中启用 `sm8750-torch=2`（不传 `sm8750-torch` 时驱动仍跳过探测）。启动参数决定可用的功能。

* `sm8750-torch=1` 通过 SPMI 观察通道读取 PM8550 型号、APID 归属、配置和故障状态。此模式不映射写通道，也不会点灯。识别到控制器后，还需目视验证灯光。
* `sm8750-torch=2` 在板级参数、归属、寄存器和电源检查通过后启用[控制接口](Sm8750TorchClient.h)（`setProperties` 仅对 root 或当前活跃控制台用户开放，无需 `sudo`）。点灯需要另行请求。软件限制连续点亮时间最多 300 秒，期间重复请求只能缩短时限。系统睡眠或关机时请求立即熄灯。

[小米设备树](https://github.com/yzddmr6/linux-sm8750/blob/e87020348141086978e542fcd9661fbf4359e82a/arch/arm64/boot/dts/qcom/sm8750-xiaomi-piano.dts#L1211-L1224) 指定通道 1 和 2 的常亮总电流上限为 100 mA（5 mA/通道步进）。单独的拍照闪光脉冲支持 25–400 mA（12.5 mA/通道步进，10–300 毫秒，硬件定时步进 10 毫秒），必须启用 PM8550 硬件安全定时器并强制 1 秒冷却间隔，不能用于常亮；可通过 `piano-torch flash <MA> <MS>` 或内核接口 `Sm8750TorchFlash` 触发。`on`/`off`/`flash` 均已通过实机验证。
