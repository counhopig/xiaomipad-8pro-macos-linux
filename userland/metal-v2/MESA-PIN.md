# Mesa pin for the F1 bundle

> **Note (`piano` integration):** Builds are orchestrated by `tools/build-support/metal_v2.py` using the pinned Mesa commit and nightly Rust toolchain in `pins/metal-v2.lock.toml` inside the pinned Ubuntu build container (see [docs/BUILD.en.md](../../docs/BUILD.en.md)). READMEs inside `unixnu-nativemetal/` reflect the upstream Xiaomi Pad 6S Pro (`sheng`) / Adreno 740 (`0x43050a01`) / `26C5035r` origin, not `piano` (Adreno 830 `0x44050001`, macOS `26C62`). `stage4-tools/prepare-air-sources.py` is an offline regeneration script and is not invoked during normal builds.

F1 builds the IR3 and NIR compiler archives for the Native Metal V2 bundle. The
pinned Mesa version is 26.2.0-devel at commit
`85fda3b36405bcaea8bffc64aa4f2651dc90770d` on freedesktop.org.

    git init userland/metal-v2/mesa
    git -C userland/metal-v2/mesa remote add origin https://gitlab.freedesktop.org/mesa/mesa.git
    git -C userland/metal-v2/mesa fetch --depth 1 origin 85fda3b36405bcaea8bffc64aa4f2651dc90770d
    git -C userland/metal-v2/mesa checkout --detach FETCH_HEAD
    git -C userland/metal-v2/mesa apply "$PWD/userland/metal-v2/patches/mesa/0001-mesa-85fda3b-darwin-a830-gen8.patch"

The patch enables standalone freedreno compiler tools and carries the Gen8 IR3
changes and Darwin utility fixes used by F1. The Darwin Turnip Vulkan backend and
Metal WSI are outside this profile; the V1 Turnip fallback lives separately under
`userland/turnip/` and `userland/metal/`.

Inside the pinned Ubuntu build container (`tools/build-support/metal_v2.py`), the
builder sets `SDK` to the supplied macOS SDK, uses the pinned LLVM clang toolchain
with `/opt/apple-toolchain/bin/aarch64-apple-darwin-ld` (`ld64-957.1`), and starts
from an empty `MESA_BLD` directory. The bundle builder verifies the thin arm64e
subtype and `LC_DYLD_CHAINED_FIXUPS` before signing and again before packaging.

The Meson build needs version 1.4.0 or newer. Optional freedreno tools may use
libxml2, libarchive, or Lua from the pinned Mesa wrap files. The 11 archives
explicitly named in the F1 builder are the F1 build targets.
