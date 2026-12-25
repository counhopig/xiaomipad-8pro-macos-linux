<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
[English](INTEGRATION.en.md)

# 小米平板 8 Pro 相机驱动与 CoreMediaIO 扩展

`piano` 桌面构建在 [`tools/build`](../../../tools/build) 中默认启用 `sm8750-camera=5`（不传 `sm8750-camera` 时驱动跳过探测）。`Sm8750Camera` 由 [Sm8750CameraPiano.cpp](piano/PianoCamera/Sm8750CameraPiano.cpp) 编译，同时兼容 `sm8750-camera*` 与 `piano-camera*` 前缀：

- `sm8750-camera=1`：只读检查（GCC、CAMCC、MCLKCC、CCI0、QUP2 SE1、10 根 TLMM 引脚、8 路 PMIC LDO 经 SPMI 观察通道、SMMU 流 `0x1c00`），不写入硬件。
- `sm8750-camera=2`：在只读检查后按序为前后摄上电、读取芯片 ID（后摄 S5KJN1 `0x0000→0x38e1` / 前摄 OV32D40 `0x300a→0x5632`），随后按逆序完全断电复原（可用 `sm8750-camera-sensor=1|2|3` 选单摄或双摄）。
- `sm8750-camera=3`：有界实机抓帧测试（RAW10 或默认的 `piano-camera-pix=1` 走 Spectra TFE 980 硬件 ISP 1080p NV12，传 `piano-camera-pix=0` 关闭；支持 GT9764 自动对焦与 AE/AWB），完成后自动断电复原。
- 级别 `4` 已跳过（原为用户态 ISP 阶段；传入 `4` 时驱动按级别 `5` 运行）。
- `sm8750-camera=5`：常驻 `Sm8750CameraUserClient`（ABI v2 三槽 16 MiB 共享环，默认启用硬件 1080p30 NV12 与后摄连续自动对焦），配合 `userland/camera-extension`（`org.piano.camera.extension` LaunchDaemon）向 AVFoundation / CoreMediaIO 暴露前置与后置摄像头（Photo Booth / FaceTime / 浏览器）。

> 注：BOE 样机已完成 `1 → 2 → 3 → 5` 实机验收并升级为按需 4 KiB L3 SMMU 页表，详见[硬件支持状态](../../../README.md#硬件支持状态)。

## 检查范围

`board-header.py` 从 [board.toml](../../../boards/piano/board.toml) 的 `[camera]` 读取引脚配置。两条总线的设备地址都是 `0x10`。下表来自板级设备树，实机模组仍需读取芯片 ID 确认。

| 位置 | 设备树型号 | SDA / SCL | MCLK GPIO | 复位 | AVDD 使能 | 时钟 | 预期 ID 寄存器 / 值 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 后摄 | S5KJN1 | 115 / 116 | 90 | 6 | 175 | 24 MHz | `0x0000` / `0x38e1` |
| 前摄 | OV32D40 | 4 / 5 | 93 | 7 | 176 | 19.2 MHz | `0x300a` / `0x5632` |

[设备树](https://github.com/yzddmr6/linux-sm8750/blob/e87020348141086978e542fcd9661fbf4359e82a/arch/arm64/boot/dts/qcom/sm8750-xiaomi-piano-camera.dtsi)为后摄分配三路 LDO，为前摄分配两路。另有三路共享 PHY 电源。两路 AVDD 都是 GPIO 控制的固定电源。表中时钟和 ID 只是参考值，检查时不设置时钟，也不读取 ID。

内核使用 [PianoCamera 采样代码](piano/PianoCamera/CameraSurvey.h)，关闭全部可选寄存器窗口。完整读取后，可选的 `GpioOutputHigh` 字典分别列出 `rear-reset`、`rear-avdd-en`、`front-reset` 和 `front-avdd-en`。为真表示引脚处于 GPIO 模式，已启用输出且锁存为高电平。两路复位均为低电平有效。仅凭配置无法确认引脚归属、实际电压或相机是否工作。任一读取失败时不发布该字典。

在只读检查模式（`sm8750-camera=1`）下，服务读取 GCC 的 16 个时钟寄存器和上述 10 个 TLMM 引脚各自的配置、输入输出寄存器；不改变供电、时钟或复位，不发起传感器总线传输，也不创建 DMA 缓冲区或取景接口。桌面默认的 `sm8750-camera=5` 则启用实时取景路径。

## 主机相机测试

单独运行 `make -C drivers/soc/camera test-pipeline` 可检查[固定版本的小米上游模型](piano/ORIGIN.toml)。完整的 `test` 也包含这组测试。构建时先按清单核验[寄存器表](piano/data/camera/README.md)，再为前后传感器和四通道 D-PHY 生成独立头文件。SmartSens 模拟器使用另一套头文件路径。

测试给虚拟的 S5KJN1 和 OV32D40 上电、读取芯片 ID，再用模拟输入输出检查传帧、对焦、曝光、取消和资源释放。后摄同时覆盖模型默认的 19.2 MHz 和本机设备树指定的 24 MHz。前摄模型在 4、5 号引脚模拟软件 I²C。真机行为（QUP2 SE1、共享电源投票、时钟复原与 DMA 隔离）由内核集合中的 `sm8750-camera=5` 实时路径承担，主机单测本身不替代实机回归。

`make -C drivers/soc/camera test-identify` 的每个实例只模拟一次芯片 ID 读取流程。调用方独占两条总线和相机的电源投票位置，测试在模拟资源上运行本仓的多媒体共享投票代码。只有芯片 ID 匹配且清理得到确认才算成功。退出后检查传感器供电、引脚设置和 GCC 使能位。后摄的 PLL 可能保留待机配置。

S5KJN1 使用 24 MHz 的 MCLK1，读取一次 ID。OV32D40 使用 19.2 MHz 的 MCLK4，最多读取五次。后摄的 CCI 模型采用 19.2 MHz 时钟源和 400 kHz 总线，Linux 设备树分别指定 37.5 MHz 和 1 MHz。前摄模型使用软件 I²C，设备树则指定 1 MHz 的 QUP2 SE1。真机总线归属、隐私指示灯、休眠与采集权限仍待验证。没有新增服务或启动参数。

`make -C drivers/soc/camera test-preview` 在主机上把模拟前后摄的 RAW10 与 NV12 帧回调接到独立预览会话（`Sm8750CameraLive.h`），复用上游三槽环形缓冲、交接仲裁与 ABI v2 元数据布局。测试仅使用内存中的合成帧，检查元数据与逐字节拷贝隔离、槽位耗尽、拷贝前中后取消、多方停止与交接拒绝，以及真实模拟流上的 DMA 越界和 SMMU 故障锁存。真实设备上的 IPC、权限校验与取图服务仅在 `sm8750-camera=5` 实时模式下由 `Sm8750CameraUserClient` 与 `org.piano.camera.extension` 提供。

## 构建与核对

在仓库根目录使用已[准备好输入](../../../docs/BUILD.md)的构建目录。以下命令只在主机构建驱动和运行测试。

```sh
tools/build camera --inputs /path/to/inputs --output /path/to/build
make -C drivers/soc/camera test
```

启动后查看内核日志中的 `Sm8750Camera:`，或运行 `ioreg -r -c Sm8750Camera -l`。在只读检查模式（`sm8750-camera=1`）下，`sm8750-camera-survey=complete` 和 `sm8750-camera-loads=36` 表示寄存器读取完成（若映射失败则为 `failed`）；该检查模式不提供视频源。在桌面默认的 `sm8750-camera=5` 模式下，`Sm8750CameraUserClient` 配合 `org.piano.camera.extension` 向 AVFoundation / CoreMediaIO 提供前后摄视频源。

代码来源和许可见 [NOTICE](../../../NOTICE) 及[组件说明](NOTICE.md)。
