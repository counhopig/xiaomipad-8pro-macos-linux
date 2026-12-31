<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
[English](INTEGRATION.en.md)

# 小米平板 8 Pro 相机驱动与 CoreMediaIO 扩展

`piano` 桌面构建在 [`tools/build`](../../../tools/build) 中默认启用 `sm8750-camera=5`。仅当最终级别为 0 时才跳过探测。别名 `piano-camera` 可启用探测，`sm8750-camera-plan`（别名 `piano-camera-plan`）可提升级别，解析失败时也可进入探测模式。`Sm8750Camera` 由 [Sm8750CameraPiano.cpp](piano/PianoCamera/Sm8750CameraPiano.cpp) 编译，同时兼容 `sm8750-camera*` 与 `piano-camera*` 前缀：

- `sm8750-camera=1` 启用硬件探测。六个可选开关默认开启，访问受时钟和映射约束。SPMI 观察器会写读取命令，不改 PMIC 寄存器。SMMU 范围为 0x1c00–0x1c1f。
- `sm8750-camera=2`：在只读检查后按序为前后摄上电、读取芯片 ID（后摄 S5KJN1 `0x0000→0x38e1` / 前摄 OV32D40 `0x300a→0x5632`），随后按逆序下电（可用 `sm8750-camera-sensor=1|2|3` 选单摄或双摄）。
- `sm8750-camera=3` 对单个传感器进行 RAW10 采集测试，限制帧数和采集时间，可选自动曝光（AE）。测试结束后关闭传感器电源。
- 级别 `4` 已跳过（原为用户态 ISP 阶段；传入 `4` 时驱动按级别 `5` 运行）。
- 高于 3 的级别映射到 `sm8750-camera=5`。实时采集默认使用 Spectra TFE 980 硬件 ISP 的像素路径（`piano-camera-pix=1`），输出 1080p NV12，支持后摄 GT9764 自动对焦（AF）和自动白平衡（AWB）。设为 `piano-camera-pix=0` 可关闭该路径。`Sm8750CameraUserClient` 检查权限，ABI v2 环形缓冲区有三个 16 MiB 槽，共 48 MiB。`org.piano.camera.extension` 提供实时取景。

> `1 → 2 → 3 → 5` 为分级检查流程。驱动按需分配 4 KiB L3 SMMU 页表。模拟测试和闪光灯结果不能证明摄像头出帧。见[硬件支持状态](../../../README.md#硬件支持状态)。

实时采集复用经核验的 MCLK PLL0 待机配置并检查输出是否就绪。只有实际尝试启动 PIX 后才能回退到 RAW。停流时，`ldoi1` 在 `EN_CTL=0x00` 后的首次读数仍可能为 `STATUS1=0x87`，驱动会复查已关闭的电源轨再决定是否锁存故障。

BOE RC2（`ea008a79`）上，同一 `PianoCameraExtension` 进程连续完成 8 轮 Photo Booth 后摄取景，均为 1080p 30 fps NV12（`pix=1`）。7 次热启动均复用 PLL0，8 次停流均为 `ldoi1 status 03 en 00` 和 `clean=1`，无不安全状态锁存、内核丢帧或 SMMU 故障。其间有 2 轮用户态各丢 1 帧。前摄在 v2.4.5 以相同格式采集 153 帧，停流为 `clean=1`。RC2 未复测前后摄交互切换。

## 检查范围

`board-header.py` 从 [board.toml](../../../boards/piano/board.toml) 的 `[camera]` 读取引脚配置。两条总线的设备地址都是 `0x10`。下表来自板级设备树，实机模组仍需读取芯片 ID 确认。

| 位置 | 设备树型号 | SDA / SCL | MCLK GPIO | 复位 | AVDD 使能 | 时钟 | 预期 ID 寄存器 / 值 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 后摄 | S5KJN1 | 115 / 116 | 90 | 6 | 175 | 24 MHz | `0x0000` / `0x38e1` |
| 前摄 | OV32D40 | 4 / 5 | 93 | 7 | 176 | 19.2 MHz | `0x300a` / `0x5632` |

[设备树](https://github.com/yzddmr6/linux-sm8750/blob/e87020348141086978e542fcd9661fbf4359e82a/arch/arm64/boot/dts/qcom/sm8750-xiaomi-piano-camera.dtsi)为后摄分配三路 LDO，为前摄分配两路。另有三路共享 PHY 电源。两路 AVDD 都是 GPIO 控制的固定电源。表中时钟和 ID 只是参考值，检查时不设置时钟，也不读取 ID。

仅受限宿主模型断言 36 次读取。实机通过 [CameraSurvey.h](piano/PianoCamera/CameraSurvey.h) 检查，`GpioOutputHigh` 仅在映射和字典构造成功时发布。它无法证明引脚所有权或电压。

级别 1 不启动传感器采集、DMA 或捕获客户端。桌面默认级别 5。

## 主机相机测试

单独运行 `make -C drivers/soc/camera test-pipeline` 可检查[固定版本的小米上游模型](piano/ORIGIN.toml)。完整的 `test` 也包含这组测试。构建时先按清单核验[寄存器表](piano/data/camera/README.md)，再为前后传感器和四通道 D-PHY 生成独立头文件。SmartSens 模拟器使用另一套头文件路径。 导入代码注释中的 `docs/drivers/camera.md` 等路径仅适用于上游仓库。

宿主模型模拟芯片 ID、取景、对焦、曝光、取消与释放。前摄实机使用 GPIO4/5 软件 I²C，后摄默认 CCI0 主控 1。QUP2 SE1 仅用于观察。

`make -C drivers/soc/camera test-identify` 的每个实例只模拟一次芯片 ID 读取流程。调用方独占两条总线和相机的电源投票位置，测试在模拟资源上运行本仓的多媒体共享投票代码。只有芯片 ID 匹配且清理得到确认才算成功。退出后检查传感器供电、引脚设置和 GCC 使能位。后摄的 PLL 可能保留待机配置。

区分设备树描述和模型参数。后摄级别 ≥3 默认 24 MHz，模型也测 19.2 MHz。后摄 CCI 模型为 19.2 MHz / 400 kHz，Linux DT 描述 37.5 MHz / 1 MHz。

`make -C drivers/soc/camera test-preview` 在主机上把模拟前后摄的 RAW10 与 NV12 帧回调接到独立预览会话（`Sm8750CameraLive.h`），复用上游三槽环形缓冲、交接仲裁与 ABI v2 元数据布局。测试仅使用内存中的合成帧，检查元数据与逐字节拷贝隔离、槽位耗尽、拷贝前中后取消、多方停止与交接拒绝，以及真实模拟流上的 DMA 越界和 SMMU 故障锁存。真实设备上的 IPC、权限校验与取图服务仅在 `sm8750-camera=5` 实时模式下由 `Sm8750CameraUserClient` 与 `org.piano.camera.extension` 提供。

## 构建与核对

在仓库根目录使用已[准备好输入](../../../docs/BUILD.md)的构建目录。以下命令只在主机构建驱动和运行测试。

```sh
tools/build camera --inputs /path/to/inputs --output /path/to/build
make -C drivers/soc/camera test
```

通过 `ioreg -r -c Sm8750Camera -l` 查看 `sm8750-camera-survey=complete`，它仅表示映射未失败。`sm8750-camera-loads` 是实测计数，另查 PMIC 失败日志。

代码来源和许可见 [NOTICE](../../../NOTICE) 及[组件说明](NOTICE.md)。
