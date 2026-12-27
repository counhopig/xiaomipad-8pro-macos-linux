<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Pinned inputs

[中文](README.md)

Git inputs are pinned by URL and commit; downloaded files by SHA-256. SDK settings hashes cover only SDKSettings.json, not the entire SDK. Apple inputs stay outside this repository.

- [apple.lock.toml](apple.lock.toml)
- [firmware.lock.toml](firmware.lock.toml)
- [image-tools.lock.toml](image-tools.lock.toml)
- [installer.lock.toml](installer.lock.toml)
- [kernel-build.lock.toml](kernel-build.lock.toml)
- [kernel.lock.toml](kernel.lock.toml)
- [keyboard.lock.toml](keyboard.lock.toml)
- [mesa.lock.toml](mesa.lock.toml)
- [metal-compiler.lock.toml](metal-compiler.lock.toml)
- [perf-benchmarks.lock.toml](perf-benchmarks.lock.toml)
- [piano-peripherals.lock.toml](piano-peripherals.lock.toml)
- [stock-license-status.lock.toml](stock-license-status.lock.toml)
- [vendor-firmware.lock.toml](vendor-firmware.lock.toml)

The builder in kernel-build.lock.toml pins the XNU host toolchain. TurnipMetal and its compiler plug-in share the revision in mesa.lock.toml and the patches in userland/metal/mesa. The three LLVM 21.1.8 source archives and their SHA-256 digests are pinned in metal-compiler.lock.toml.

stock-license-status.lock.toml lists every bundled stock member, with its redistribution status. Unknown permission is not a license grant.

When changing the Linux kernel pinned in `[linux_boot_piano]` of kernel-build.lock.toml, replace `boot/installer/socinfo.ko` with the module from the same release's kernel package and update `[socinfo]` in installer.lock.toml.
