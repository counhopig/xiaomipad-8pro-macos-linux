<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
[English](README.en.md)

# 小米平板 8 Pro 相机

S5KJN1 和 OV32D40 的驱动、构建和测试见 [piano 集成指南](INTEGRATION.md)。piano 内核扩展不包含 SmartSens 取景路径。

## SmartSens 参考实现

`SmartSens.h` 负责 SC1300CS 和 SC820CS 的供电、识别、全尺寸与 binning 模式、曝光和增益。用 `BoardSensor` 提供设备树参数，用 `Ops` 实现总线、复位、MCLK 和电源投票。两颗传感器的整个会话须串行化。

`phyRear`、`phyFront`、`phyPll` 是共享 PHY 电源；模块拒绝向硬件下发它们的关断投票。传感器电源按 DOVDD → DVDD → AVDD 开启、逆序撤回。`Ops::vote` 必须只撤回本驱动的投票。

`CameraPreview.h` 复用软件 ISP，按 RAW10 的 Bayer 相位去马赛克、扣除调用者提供的黑电平，再将图像旋转 180° 并输出 BGRA。传感器配置保留原生读出（BGGR，不镜像不翻转），输出 ABI 应报告 BGGR 和黑电平 64，避免重复翻转。

`camera_host.cpp` 覆盖 L1–L4、全尺寸、故障下电、共享轨保持、SMMU 写锁和 UserClient 帧租约；`camera_sensor_host.cpp` 单独验证传感器表、增益编码、Bayer 相位和旋转。

`CameraIsp.h` 和 `Sm8750CameraABI.h` 源自 UniXNU，许可证为 BSD-2-Clause-Patent，版权声明见 `LICENSE`。SmartSens 寄存器数据与控制编码按 Linux 来源保留 GPL-2.0-only 及原作者声明；不能把这些文件重新标成 BSD。
