<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
<div align="center">

# 小米平板 8 Pro（piano）原生 macOS — 纯 Linux 构建移植

**在纯 Linux + Docker 环境下为小米平板 8 Pro（SM8750 / `piano`）构建与移植原生 XNU / macOS**

![board](https://img.shields.io/badge/board-piano%20%28Xiaomi%20Pad%208%20Pro%29-blue) ![status](https://img.shields.io/badge/status-macOS%2027.3%20Desktop%20Verified-brightgreen) ![macOS](https://img.shields.io/badge/macOS-27.3-lightgrey) [![license](https://img.shields.io/badge/license-BSD--2--Clause--Patent-blue)](LICENSES/)

[上游致谢](#上游项目与致谢) · [当前进展](#当前进展与实测状态) · [构建说明](#纯-linux-诊断构建) · [架构与兼容](#与上游的关系) · [许可与免责声明](#许可) · [English](README.en.md)

</div>

> **实验性移植（已实现真机持久化桌面可用）**：本项目面向小米平板 8 Pro（`piano`）的纯 Linux + Docker 完整构建与真机安装。当前已在真机（16 GB RAM / 512 GB UFS，BOE 面板）上完成 **29 模块持久化 KernelCollection 构建、v4 `boot_a` 双启动落盘与纯磁盘冷启进入原生 macOS 27.3 桌面**，实测触屏、显示、Wi-Fi、蓝牙与四扬声器均可用。安装前请务必备份原厂 GPT 与 `boot_a` / `init_boot_a` / `vendor_boot_a`，切勿写入固件分区或 `_b` 槽。

## 上游项目与致谢

本仓库站在以下两个核心开源项目的基础上完成移植与整合，特此致谢：

1. **[`yzddmr6/onepluspad-2pro-macos`](https://github.com/yzddmr6/onepluspad-2pro-macos)**（Fork 自 `v0.11.0`）
   - 提供完整的纯 Linux + Docker 编译、XNU 内核构建、Fileset KernelCollection 链接、ADT 生成、系统盘构建与安装框架，以及共享的 SM8750 SoC 驱动架构。
   - 如需支持原作者或查阅一加平板 2 Pro（`erhai`）的完整安装文档与赞助信息，请访问原仓库。
2. **[`lenzhang/UniXNU-xiaomipad8pro`](https://github.com/lenzhang/UniXNU-xiaomipad8pro)**（参考 `v0.2.2`）
   - 提供小米平板 8 Pro（`piano`）的原生硬件 bring-up 事实、DTS/ADT、内核补丁与板级/SoC kext 参考实现（NT36532E 触控、Nanosic WN8030 键盘盖、KTZ8866 双背光、FS19xx 功放、SC8541 / BQ27Z561 / SC96231、BOE/CSOT 面板序列等）。

同时参考了主线 Linux SM8750 移植 [`yzddmr6/linux-sm8750`](https://github.com/yzddmr6/linux-sm8750) 以及 UniXNU、Droid-VM、Mesa（Turnip）、SunUEFI 等社区项目。完整来源与许可清单见 [NOTICE](NOTICE)。

## 当前进展与实测状态

以下结果均在小米平板 8 Pro（`piano`，16 GB RAM / 512 GB UFS，BOE 面板 `gpio100=1`）上基于纯 Linux + Docker 构建产物实测得到：

✅ 真机桌面/冷启实测通过　🟡 已移植/编译进 29 模块持久化 KC（部分高阶特性待进一步实测）

| 状态 | 模块 / 能力 | 实测与实现说明 |
| :---: | --- | --- |
| ✅ | 持久化冷启动全链路 | ABL → v4 `boot_a`（Stage 0 + Rollback Index 对齐）→ `piano-esp.fd` → `UniXNU.efi` → `BOOT.BIN` → XNU 25.5.0 → macOS 27.3 桌面；16 GiB RAM 全量采纳、纯磁盘冷启直达桌面 |
| ✅ | 显示与背光（BOE + 双 KTZ8866） | `NativeGopDisplay` + `Sm8750Dpu`（3200×2136 BOE/CSOT 双模组）+ `ErhaiBacklight`（双片 KTZ8866 + 613 点 SDR 校准）+ `Sm8750Gpu`（Adreno 830 / Turnip）实测桌面显示正常 |
| ✅ | 触控屏（NT36532E） | `drivers/board/piano/touch`：SPI2 16 MHz + GPIO100 双模组识别、BOE 固件 `v0x13` 下载与 HW-CRC 通过；默认 `piano-touch-flip=2` 修复 BOE 面板 Y 轴方向，桌面触控准确可用 |
| ✅ | Wi-Fi 与蓝牙（WCN7860） | `Sm8750Wifi`（PCIe0 + 8 路供电 + OS4.0.6.0 固件）与 `Sm8750Bluetooth`（UART14 + `PM8550VE_F` GPIO3 `BT_EN` + `gngbtfw20`/`gngbtnv20.b2e`）均在桌面实测可用 |
| ✅ | 音频（ADSP + 4× FS19xx） | `ErhaiAdsp`（`modem_a` + SMP2P/GLINK/QMP/RPMh + PAS 36）与 `drivers/board/piano/audio`（4× FS19xx、`-9 dB` 硬上限 + `fs19xx.fsm`）在桌面外放扬声器实测可用 |
| ✅ | 键盘盖与触控板（WN8030） | `drivers/board/piano/keyboard`：I2C6 + RPMh `ldob11/14` 上电、MCU 固件上传并启动，发布键盘与 `AppleMultitouchHIDEventDriverV2` 触控板 |
| ✅ | 物理按键 / 电池 / 温度 / USB | `ErhaiButtons`、`ErhaiPower`（双 BQ27Z561）、`ErhaiPump`（SC8541 只读）、`ErhaiPenCharger`（SC96231 只读 + 6 路霍尔）、`Sm8750Thermal`、`NativeUfs`（UFS 4.0 + `NativeRamBlock`）、`Sm8750Dwc3`（`1209:0001` + CDC-NCM + 3× ACM） |
| ✅ | 桌面系统盘与持久化安装 | `BOARD=piano` 支持完整 `android-macos` 构建包（默认管理员账号 `admin` / `admin`，菜单栏与相机扩展显示 `Xiaomi Pad 8 Pro`）；`park_boot=false` 保持 v4 `boot_a` 安全；大体积 `disk.sparse` 建议经 USB-NCM 维护内核流式写入以规避小米 ABL `fastboot flash` 断连 |
| 🟡 | 传感器 / USB Host / 相机 | `Sm8750Sensors`（bank 3 + `PianoKeyboard` 联动）、`Sm8750UsbHost`（DIO4485 只读 + GPIO61）、相机扩展均已编译并链接进 KC，待进一步外设联调 |

## 纯 Linux 诊断构建

> 本仓库**仅包含源码与配置**，不含任何 Apple 二进制（Xcode SDK / KDK / IPSW）或小米原厂闭源固件二进制。所有闭源输入均由用户在本地按锁定哈希准备，构建产物仅限本人设备自用，**严禁分发**。

1. **宿主机要求**：x86_64 Linux、Docker（建议 ≥ 8 核）、`liblzfse`、`fastboot`，以及本地准备好的 Apple KDK 26.5.2 / `iPhoneOS26.5.sdk` / `MacOSX26.1.sdk`（详见 [docs/BUILD.md](docs/BUILD.md)）与 `piano` 外部固件输入。
2. **构建 `piano` 27 模块 KernelCollection 与零写入诊断 `boot.img`**：

   ```sh
   export LD_LIBRARY_PATH=$HOME/.local/lib
   tools/build collection --board piano --inputs /path/to/inputs --output /path/to/out-piano
   tools/build boot --board piano --inputs /path/to/inputs --output /path/to/out-piano \
     --development --reset-after 60 \
     --boot-arg erhai-reset-to=bootloader \
     --boot-arg erhai-backlight=2 \
     --boot-arg erhai-buttons=2 \
     --boot-arg native-ufs-root=1 \
     --boot-arg sm8750-dpu=1 \
     --boot-arg sm8750-dpu-ahb-force=1 \
     --boot-arg sm8750-usb=2 \
     --boot-arg sm8750-usb-net=1 \
     --boot-arg sm8750-usb-net-txflow=1 \
     --boot-arg sm8750-bt=5 \
     --boot-arg sm8750-sensors=4
   ```

3. **零写入 RAM 启动验证**（仅加载到内存，不写任何分区，到期自动复位回 fastboot）：

   ```sh
   fastboot boot /path/to/out-piano/boot.img
   ```

4. **回归测试**（确保默认 `erhai` 构建与 `piano` 扩展互不破坏）：

   ```sh
   python3 -m unittest tests.boot.test_memory_map tests.boot.test_boot_hook \
     tests.boot.test_boot_compose tests.build.test_build_cache
   ```

## 与上游的关系

- 本仓库在保持上游默认 `--board erhai`（一加平板 2 Pro）行为与回归测试完全不变的前提下，通过 `boards/piano/`、`firmware/piano/`、`drivers/board/piano/` 以及参数化的 `drivers/soc/*` 扩展对小米平板 8 Pro（`piano`）的支持。
- 架构说明、构建细节与原始 `erhai` 文档仍保留在 [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)、[docs/BUILD.md](docs/BUILD.md) 与 [docs/FAQ.md](docs/FAQ.md)。

## 许可

原创代码采用 `BSD-2-Clause-Patent`，XNU 补丁采用 `APSL-2.0`，取自 Linux 的代码采用 `GPL-2.0-only`，Mesa/Turnip 补丁采用 `MIT`，项目图片采用 `CC-BY-4.0`。以各文件的 SPDX 标识为准，全文见 [LICENSES/](LICENSES/)，第三方来源与归属说明见 [NOTICE](NOTICE)。

本仓库仅发布源码；构建产物包含本地获取的 Apple 文件及混合许可链接代码，**不可分发**。

## 免责声明

<details>
<summary>下载、构建、测试或使用本项目，即表示你已阅读并同意以下条款（点击展开）</summary>

- 本项目是实验性的开发移植版本，按“现状”提供，不附带任何明示或默示的担保，包括但不限于适销性、特定用途适用性和不侵权的担保。
- 解锁 Bootloader、加载第三方内核或修改分区均有风险，可能导致数据丢失、设备无法启动或失去保修；请自行评估风险并提前做好完整备份。
- 无论在什么情况下，作者和贡献者都不对因使用本项目而产生的任何直接或间接损失承担责任。
- 本项目与 Apple、Qualcomm、Xiaomi、OnePlus 均无关联，亦未获得其认可。macOS 是 Apple Inc. 的商标。本仓库不包含、也不分发任何 Apple 二进制文件或小米原厂闭源固件；相关文件由你在本地合法获取并自行确认符合相应许可协议。

</details>
