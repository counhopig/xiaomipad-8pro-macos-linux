<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Pinned inputs

[中文](README.md)

Git inputs are pinned by URL and commit; downloaded files by SHA-256. SDK settings hashes cover only SDKSettings.json, not the entire SDK. Apple inputs stay outside this repository.

- [apple.lock.toml](apple.lock.toml)
- [firmware.lock.toml](firmware.lock.toml)
- [image-tools.lock.toml](image-tools.lock.toml)
- [installer.lock.toml](installer.lock.toml)
- [installer-ui.lock.toml](installer-ui.lock.toml) pins LVGL 9.6.1 lite, cJSON, Noto Sans CJK SC, licenses and arm64 build dependencies.
- [kernel-build.lock.toml](kernel-build.lock.toml)
- [kernel.lock.toml](kernel.lock.toml)
- [keyboard.lock.toml](keyboard.lock.toml)
- [mesa.lock.toml](mesa.lock.toml)
- [metal-compiler.lock.toml](metal-compiler.lock.toml)
- [perf-benchmarks.lock.toml](perf-benchmarks.lock.toml)
- [piano-peripherals.lock.toml](piano-peripherals.lock.toml)
- [prebuilt-exclusions.lock.toml](prebuilt-exclusions.lock.toml) identifies 17 owner files and a RAW record excluded from public assets. `SecParti.cfg` was removed and `--secpart` retired.
- [stock-piano.toml](stock-piano.toml) records read-only A-slot collection paths, sizes, digests and 66 ODM and vendor sensor metadata records for OS3.0.303.0.WPYCNXM.
- [stock-license-status.lock.toml](stock-license-status.lock.toml)
- [vendor-firmware.lock.toml](vendor-firmware.lock.toml)

The builder in kernel-build.lock.toml pins the XNU host toolchain. TurnipMetal and its compiler plug-in share the revision in mesa.lock.toml and the patches in userland/metal/mesa. The three LLVM 21.1.8 source archives and their SHA-256 digests are pinned in metal-compiler.lock.toml.

`stock-license-status.lock.toml` records redistribution status for stock members. Unknown permission grants no rights. Public prebuilt builds omit OnePlus `DpuScaleLut.h` and generate linear QSEED filters.

When changing `[linux_boot_piano]`, align the kernel release, image, DTB, source, arm64 kernel package and member paths and digests for `[socinfo]`, `[dm-mod]`, `[erofs]` and ten `[[wifi]]` entries in `installer.lock.toml`. The installer verifies the package and each member. Update tracked `boot/installer/socinfo.ko` and its license too. Changing that file alone cannot replace the module selected from the package. Recheck THP inputs, module ABI, `apfs.ko` imports and version.

`image-tools.lock.toml` places `apfsprogs-volume-limit.patch` between root-owner and compressed-metadata (`1988ee6a`). Rebuild the tools to validate the three volumes and four slots of the 1 GiB iSC.
