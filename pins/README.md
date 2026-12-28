<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 固定输入

[English](README.en.md)

Git 输入以 URL 和提交固定，下载文件以 SHA-256 固定。SDK settings 哈希只覆盖 SDKSettings.json，不代表整个 SDK。Apple 输入留在仓外。

- [apple.lock.toml](apple.lock.toml)
- [firmware.lock.toml](firmware.lock.toml)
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
- [stock-piano.toml](stock-piano.toml) 记录 A 槽只读采集路径、长度、摘要和 OS3.0.303.0.WPYCNXM 的 66 条 ODM 与 vendor 传感器元数据。
- [stock-license-status.lock.toml](stock-license-status.lock.toml)
- [vendor-firmware.lock.toml](vendor-firmware.lock.toml)

kernel-build.lock.toml 中的 builder 固定 XNU 宿主机工具链。TurnipMetal 和编译器插件共用 mesa.lock.toml 固定的 Mesa 版本与 userland/metal/mesa 中的补丁。metal-compiler.lock.toml 记录 LLVM 21.1.8 的三个源码包和 SHA-256。

`stock-license-status.lock.toml` 记录原厂成员的再分发状态。许可未知不等于获得授权。公开预编译构建排除 OnePlus `DpuScaleLut.h`，生成线性 QSEED 滤波。

更新 `[linux_boot_piano]` 时，同步内核版本、镜像、DTB、源码、arm64 内核包与 `installer.lock.toml` 的 `[socinfo]`、`[dm-mod]`、`[erofs]`、10 个 `[[wifi]]` 成员路径和摘要。安装器校验整包及成员。同步仓内 `boot/installer/socinfo.ko` 与许可，但仅替换它不能改变安装器从包中选取的模块。复核 THP 输入、模块 ABI、`apfs.ko` 导入和版本。

`image-tools.lock.toml` 在 root-owner 和 compressed-metadata 之间加入 `apfsprogs-volume-limit.patch`（`1988ee6a`）。重新生成工具以验证 1 GiB iSC 的三个卷和四个槽。
