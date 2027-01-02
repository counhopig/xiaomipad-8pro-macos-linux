<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Pinned inputs

[中文](README.md)

Git inputs are pinned by URL and commit; downloaded files by SHA-256. SDK settings hashes cover only SDKSettings.json, not the entire SDK. Apple inputs stay outside this repository.

- [apple.lock.toml](apple.lock.toml)
- [arm64-apfs.lock.toml](arm64-apfs.lock.toml) pins the 14 files and provenance metadata for the experimental offline AArch64 TCG APFS kit, prepared into `inputs/kit/` on native `aarch64` Linux via `tools/prepare-arm64-kit` (online or `--offline DIR`).
- [firmware.lock.toml](firmware.lock.toml)
- [gunyah.lock.toml](gunyah.lock.toml) pairs separate driver and VMM commits. The [guest kernel](../docs/GUNYAH.en.md) has its own pin.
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
- [stock-piano.toml](stock-piano.toml) lists allowed partitions, paths, formats and sizes for 17 owner files. `OS3.0.303.0.WPYCNXM` and `OS4.0.6.0.XPYCN` are known profiles. Later OTAs that pass structural checks get their observed lengths and SHA-256 digests recorded in `COMPLETE`. The Global board file `bd_p81gl.elf` has synthetic host coverage only. The 66 OS3 ODM/vendor sensor records are a separate reference.
  - A known HyperOS 4.0.6.0 firmware profile does not guarantee older installers can parse `super` LP metadata. Stop until Virtual A/B merge completion is confirmed. After merge, empty `cow` groups and zero-extent `*-cow` placeholders are allowed. Partition attributes are limited to `0x0`, `READONLY` (`0x1`), `UPDATED` (`0x4`) or both (`0x5`). Reject allocated COW or snapshot members including ordinary names in snapshot groups, slot mismatches and invalid flags including disabled and slot-suffixed flags. Never edit `super` by hand.
- [stock-license-status.lock.toml](stock-license-status.lock.toml)
- [vendor-firmware.lock.toml](vendor-firmware.lock.toml) provides OS3 and OS4 reference lengths and digests for VPU35. Other versions still require ELF/MDT checks and PAS 9 authentication.

The builder in kernel-build.lock.toml pins the XNU host toolchain. TurnipMetal and its compiler plug-in share the revision in mesa.lock.toml and the patches in userland/metal/mesa. The three LLVM 21.1.8 source archives and their SHA-256 digests are pinned in metal-compiler.lock.toml.

`stock-license-status.lock.toml` records redistribution status for stock members. Unknown permission grants no rights. Public prebuilt builds omit OnePlus `DpuScaleLut.h` and generate linear QSEED filters.

When changing `[linux_boot_piano]`, align the kernel release, image, DTB, source, arm64 kernel package and member paths and digests in `installer.lock.toml`. Check `[socinfo]`, `[dm-mod]`, `[erofs]`, 2 `[[rtc]]`, 8 `[[display]]` and 11 `[[wifi]]` entries. The installer verifies the package and each member. Update tracked `boot/installer/socinfo.ko` and its license too. That file alone cannot change the selected package member.

The `piano113` image also carries 2 maintenance autoload paths and `apfs.ko`, for 27 module paths and 2,278 verified symbol imports in this build. `nvmem_qcom-spmi-sdam.ko` must match its autoload copy byte for byte. Recheck THP inputs, module ABI, dependencies and imports whenever the kernel changes.

`image-tools.lock.toml` places `apfsprogs-volume-limit.patch` between root-owner and compressed-metadata (`1988ee6a`). Rebuild the tools to validate the three volumes and four slots of the 1 GiB iSC.
