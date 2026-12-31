#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the 7.4.0-rc2 arm64 guest into a fresh directory.
Use Python 3.11+, GNU tar, LLVM 21.1.8 and a trusted unpacked source tree
from yzddmr6/linux-sm8750 at e87020348141086978e542fcd9661fbf4359e82a.
"""
import argparse
import hashlib
import os
from pathlib import Path
import shutil
import struct
import subprocess

FRAGMENT = Path(__file__).resolve().with_name("oci-7.4.fragment")
SOURCE = "af997337c8ff6b7a7d09d3c29d5b9399b81b00a22461762814ed89eb55f205f8"


def verify(config, image):
    settings = {line for line in FRAGMENT.read_text().splitlines() if line.startswith("CONFIG_")}
    disabled = {line[:-2] for line in settings if line.endswith("=n")}
    required = {line for line in settings if not line.endswith("=n")}
    required.update(f"# {name} is not set" for name in disabled)
    lines = config.splitlines()
    missing = required.difference(lines)
    conflicts = {line for line in lines if line.partition("=")[0] in disabled}
    if missing or conflicts:
        raise ValueError(f"unresolved guest configuration: {sorted(missing | conflicts)}")
    # gh-linux reserves the first 128 MiB before the DTB.
    if len(image) < 64 or image[56:60] != b"ARMd":
        raise ValueError("invalid arm64 Image")
    offset, size, flags = struct.unpack_from("<QQQ", image, 8)
    if offset or flags & 1 or not len(image) <= size <= 128 << 20:
        raise ValueError("Image incompatible with gh-linux")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--src", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    out = args.out.resolve()
    if out.is_relative_to(args.src.resolve()):
        parser.error("output must be outside source")
    out.mkdir(parents=True, exist_ok=True)
    if any(out.iterdir()):
        parser.error("output must be empty")
    src = out / "source"
    # Earlier guest builds left generated files in the input. Clean only our copy.
    shutil.copytree(args.src, src, symlinks=True, ignore=shutil.ignore_patterns(".git"))
    os.environ.update(ARCH="arm64", LLVM="1", KBUILD_BUILD_USER="piano",
                      KBUILD_BUILD_HOST="guest", KBUILD_BUILD_TIMESTAMP="@0", LC_ALL="C")
    subprocess.run(["make", "-s", "mrproper"], cwd=src, check=True)
    with subprocess.Popen(["tar", "--sort=name", "--mtime=@0", "--owner=0", "--group=0",
                           "--mode=u+rwX,go+rX,go-w", "-cf", "-", "."],
                          cwd=src, stdout=subprocess.PIPE) as tar:
        digest = hashlib.file_digest(tar.stdout, "sha256").hexdigest()
    if tar.returncode or digest != SOURCE:
        raise ValueError(f"unexpected 7.4.0-rc2 source digest: {digest}")
    make = ["make", "-s", "-C", src, f"O={out}", f"-j{len(os.sched_getaffinity(0))}"]
    subprocess.run(make + ["KBUILD_DEFCONFIG=tinyconfig", "defconfig"], check=True)
    subprocess.run([src / "scripts/kconfig/merge_config.sh", "-m", ".config", FRAGMENT],
                   cwd=out, check=True)
    subprocess.run(make + ["olddefconfig", "Image"], check=True)
    config = out / ".config"
    image = out / "arch/arm64/boot/Image"
    if "CONFIG_CLANG_VERSION=210108" not in config.read_text().splitlines():
        raise ValueError("expected Clang 21.1.8")
    verify(config.read_text(), image.read_bytes())
    with (out / "SHA256SUMS").open("w") as manifest:
        for path in (config, image):
            digest = hashlib.sha256(path.read_bytes()).hexdigest()
            print(f"{digest}  {path.relative_to(out)}", file=manifest)


if __name__ == "__main__":
    main()
