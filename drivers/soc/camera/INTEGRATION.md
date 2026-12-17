<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
[English](INTEGRATION.en.md)

# 小米平板 8 Pro 相机只读检查

默认启动时，内核集合里的 `Sm8750Camera` 不会接管设备。仅当启动参数中有且只有一个 `sm8750-camera=1` 时，`Sm8750CameraSurvey.cpp` 才会执行一次检查。裸参数、重复参数和其他值都会跳过检查。

## 检查范围

`board-header.py` 从 [board.toml](../../../boards/piano/board.toml) 的 `[camera]` 读取引脚配置。两条总线的设备地址都是 `0x10`。下表来自板级设备树，实机模组仍需读取芯片 ID 确认。

| 位置 | 设备树型号 | SDA / SCL | MCLK GPIO | 复位 | AVDD 使能 | 时钟 | 预期 ID 寄存器 / 值 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 后摄 | S5KJN1 | 115 / 116 | 90 | 6 | 175 | 24 MHz | `0x0000` / `0x38e1` |
| 前摄 | OV32D40 | 4 / 5 | 93 | 7 | 176 | 19.2 MHz | `0x300a` / `0x5632` |

[设备树](https://github.com/yzddmr6/linux-sm8750/blob/e87020348141086978e542fcd9661fbf4359e82a/arch/arm64/boot/dts/qcom/sm8750-xiaomi-piano-camera.dtsi)为后摄分配三路 LDO，为前摄分配两路。另有三路共享 PHY 电源。两路 AVDD 都是 GPIO 控制的固定电源。表中时钟和 ID 只是参考值，检查时不设置时钟，也不读取 ID。

完成全部读取后，如果某路复位或 AVDD 引脚配置为 GPIO 输出高电平，日志会列出该摄像头首个符合条件的引脚。判断只依据复用、输出使能和输出锁存位，不能确认引脚归属、实际电压或摄像头是否工作。

服务读取 GCC 的 16 个时钟寄存器和上述 10 个 TLMM 引脚各自的配置、输入输出寄存器。它不改变供电、时钟或复位，不发起传感器总线传输，也不创建 DMA 缓冲区或取景接口。

## 构建与核对

在仓库根目录使用已[准备好输入](../../../docs/BUILD.md)的构建目录。以下命令只在主机构建驱动和运行测试。

```sh
tools/build camera --inputs /path/to/inputs --output /path/to/build
make -C drivers/soc/camera test
```

测试启动后查看内核日志中的 `Sm8750Camera:`，或运行 `ioreg -r -c Sm8750Camera -l`。`sm8750-camera-survey=complete` 和 `sm8750-camera-loads=36` 仅说明寄存器读取完成。若映射失败，结果为 `failed`，日志会给出失败次数。当前版本不提供 AVFoundation 视频源。

代码来源和许可见 [NOTICE](../../../NOTICE) 及[组件说明](NOTICE.md)。
