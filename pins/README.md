<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 固定输入

[English](README.en.md)

Git 输入以 URL 和提交固定，下载文件以 SHA-256 固定。SDK settings 哈希只覆盖 SDKSettings.json，不代表整个 SDK。Apple 输入留在仓外。

- [apple.lock.toml](apple.lock.toml)
- [arm64-apfs.lock.toml](arm64-apfs.lock.toml) 固定实验性离线 AArch64 TCG APFS 工具包的 14 个文件与构源元数据；通过 `tools/prepare-arm64-kit` 在原生 `aarch64` Linux 上在线或 `--offline DIR` 准备 `inputs/kit/`。
- [firmware.lock.toml](firmware.lock.toml)
- [gunyah.lock.toml](gunyah.lock.toml) 分别固定配套的驱动和 VMM 提交。[客体内核](../docs/GUNYAH.md)另行锁定。
- [image-tools.lock.toml](image-tools.lock.toml)
- [installer.lock.toml](installer.lock.toml)
- [installer-ui.lock.toml](installer-ui.lock.toml) 固定 LVGL 9.6.1 lite、cJSON、Noto Sans CJK SC、许可文件和 arm64 构建依赖。
- [kernel-build.lock.toml](kernel-build.lock.toml)
- [kernel.lock.toml](kernel.lock.toml)
- [keyboard.lock.toml](keyboard.lock.toml)
- [mesa.lock.toml](mesa.lock.toml)
- [metal-compiler.lock.toml](metal-compiler.lock.toml)
- [perf-benchmarks.lock.toml](perf-benchmarks.lock.toml)
- [piano-peripherals.lock.toml](piano-peripherals.lock.toml)
- [prebuilt-exclusions.lock.toml](prebuilt-exclusions.lock.toml) 列出公开件须排除的 17 项机主固件及 RAW 记录。`SecParti.cfg` 已移除，`--secpart` 已退役。
- [stock-piano.toml](stock-piano.toml) 列出 17 项机主固件的允许分区、路径、格式和长度范围。`OS3.0.303.0.WPYCNXM` 与 `OS4.0.6.0.XPYCN` 为已知版本，后续 OTA 通过结构检查后按实收长度和 SHA-256 生成 `COMPLETE`。Global 无线板文件 `bd_p81gl.elf` 仅在主机用合成样本验证。另有 OS3 的 66 条 ODM/vendor 传感器参考记录。
  - 已知 HyperOS 4.0.6.0 固件配置不能保证旧安装器能解析 `super` 的 LP 元数据。Virtual A/B 合并未确认完成时停止。合并后允许空 `cow` 组、零 extent 的 `*-cow` 占位，分区属性仅允许 `0x0`、`READONLY`（`0x1`）、`UPDATED`（`0x4`）或两者组合（`0x5`）。仍拒绝分配了 extent 的 COW 或快照成员（包括快照组内的普通名称）、槽位不符及非法标志（含禁用和槽位后缀标志）。切勿手改 `super`。
- [stock-license-status.lock.toml](stock-license-status.lock.toml)
- [vendor-firmware.lock.toml](vendor-firmware.lock.toml) 提供 VPU35 的 OS3 和 OS4 参考长度与摘要，未知版本仍需通过 ELF/MDT 检查和 PAS 9 鉴权。

kernel-build.lock.toml 中的 builder 固定 XNU 宿主机工具链。TurnipMetal 和编译器插件共用 mesa.lock.toml 固定的 Mesa 版本与 userland/metal/mesa 中的补丁。metal-compiler.lock.toml 记录 LLVM 21.1.8 的三个源码包和 SHA-256。

`stock-license-status.lock.toml` 记录原厂成员的再分发状态。许可未知不等于获得授权。公开预编译构建排除 OnePlus `DpuScaleLut.h`，生成线性 QSEED 滤波。

更新 `[linux_boot_piano]` 时，同步内核版本、镜像、DTB、源码、arm64 内核包及 `installer.lock.toml` 成员路径和摘要。核对 `[socinfo]`、`[dm-mod]`、`[erofs]`、2 项 `[[rtc]]`、8 项 `[[display]]` 和 11 项 `[[wifi]]`。安装器核验整包及成员。同步仓内 `boot/installer/socinfo.ko` 和许可，仅更新该文件无法改变实际选用的包内模块。

`piano113` 镜像另含 2 条维护环境自动加载路径和 `apfs.ko`，共 27 条模块路径，本次核验 2,278 项符号导入。`nvmem_qcom-spmi-sdam.ko` 必须与自动加载副本逐字节一致。更换内核后重新核验 THP 输入、模块 ABI、依赖关系和导入符号。

`image-tools.lock.toml` 在 root-owner 和 compressed-metadata 之间加入 `apfsprogs-volume-limit.patch`（`1988ee6a`）。重新生成工具以验证 1 GiB iSC 的三个卷和四个槽。
