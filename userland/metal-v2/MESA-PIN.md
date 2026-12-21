# Mesa pin for the F1 bundle

F1 builds the IR3 and NIR compiler archives for the Native Metal V2 bundle. The
pinned Mesa version is 26.2.0-devel at commit
85fda3b36405bcaea8bffc64aa4f2651dc90770d on freedesktop.org.

    git init metal-v2/mesa
    git -C metal-v2/mesa remote add origin https://gitlab.freedesktop.org/mesa/mesa.git
    git -C metal-v2/mesa fetch --depth 1 origin 85fda3b36405bcaea8bffc64aa4f2651dc90770d
    git -C metal-v2/mesa checkout --detach FETCH_HEAD
    git -C metal-v2/mesa apply "$PWD/metal-v2/patches/mesa/0001-mesa-85fda3b-darwin-a830-gen8.patch"

The patch enables standalone freedreno compiler tools and carries the Gen8 IR3
changes and Darwin utility fixes used by F1. The Darwin Turnip Vulkan backend and
Metal WSI are outside this profile. The legacy translation bundle needs its own
complete source and ABI pin before it can be built from a fresh clone.

On the Debian build host, set MACOS_SDK to the supplied SDK path, LLVM_BIN to
the tool directory and DARWIN_LLD to the absolute path of ld64.lld-24. Start with
an empty MESA_BLD directory. The bundle builder verifies the thin arm64e subtype
and LC_DYLD_CHAINED_FIXUPS before signing and again before packaging.

The Meson build needs version 1.4.0 or newer. Optional freedreno tools may use
libxml2, libarchive, or Lua from the pinned Mesa wrap files. The 11 archives
explicitly named in the F1 builder are the F1 build targets.
