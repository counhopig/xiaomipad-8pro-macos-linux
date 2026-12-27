#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Copyright (c) 2026, UniXNU contributors and Leo Zhang. All rights reserved.
# Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro, 3365412ecd7bfe63fd7a7c83e309a25c8bec6119
"""Build a private sensor pack from the installed piano-sensors ROM configuration,
a copy of this unit's persist/sensors and a copy of its soc0 attributes."""
import argparse
import hashlib
import json
import os
import re
import stat
import struct
import tempfile
import tomllib
from pathlib import Path, PurePosixPath

MAX_ENTRIES = 8192
MAX_NAMES = 0x100000
MAX_PACK = 4 << 20
SOC_ATTRS = ("hw_platform", "platform_subtype", "platform_subtype_id",
             "platform_version", "soc_id", "revision")


def fail(message):
    raise SystemExit(message)


def pack(files):
    """The bytes of a pack (SensorsPack.h) of {absolute path: bytes}; every parent directory listed."""
    directories = {'/'}
    for path in files:
        if not path.startswith("/") or any(p in ("", ".", "..") for p in path.split("/")[1:]) or "\0" in path:
            fail("Invalid sensor pack path")
        parent = PurePosixPath(path).parent
        while str(parent) != '/':
            directories.add(str(parent))
            parent = parent.parent
    clash = directories & set(files)
    if clash:
        fail('both a file and a directory: ' + ', '.join(sorted(clash)))
    names = sorted(directories | set(files), key=lambda text: text.encode())
    if len(names) > MAX_ENTRIES:
        fail(f'{len(names)} entries, the kernel takes {MAX_ENTRIES}')
    area, offsets = bytearray(), {}
    for name in names:
        encoded = name.encode()
        if len(encoded) >= 256:
            fail(f'path too long: {name}')
        offsets[name] = len(area)
        area += encoded + b'\0'
    if len(area) > MAX_NAMES:
        fail(f'{len(area)} bytes of names, the kernel takes {MAX_NAMES}')
    at = 32 + 24 * len(names) + len(area)
    table, data = bytearray(), []
    for name in names:
        if name in directories:
            table += struct.pack('<QQII', 0, 0, offsets[name], 1)
        else:
            body = files[name]
            table += struct.pack('<QQII', at, len(body), offsets[name], 0)
            data.append(body)
            at += len(body)
    if at > MAX_PACK:
        fail("Sensor pack exceeds the loader's 4 MiB limit")
    head = table + area
    header = b'SSCPACK1' + struct.pack('<IIQII', len(names), len(area), at, sum(head) & 0xffffffff, 0)
    return header + head + b''.join(data)


VENDOR = "/vendor/etc/sensors"
ODM = "/odm/etc/sensors/config"
REGISTRY = "/mnt/vendor/persist/sensors/registry"
OPTIONAL = ("sns_reg_version", "parsed_file_list.csv", "file1", "file2")


def directory(path):
    if any(p.is_symlink() for p in (path, *path.parents)) or not path.is_dir():
        fail("Expected a local sensor directory without symlinks")


def regular(path, limit=MAX_PACK):
    directory(path.parent)
    if not stat.S_ISREG(path.lstat().st_mode):
        fail("Expected a regular sensor input")
    with os.fdopen(os.open(path, os.O_RDONLY | os.O_NOFOLLOW), "rb") as source:
        body = source.read(limit + 1)
    if len(body) > limit:
        fail("Sensor inputs exceed the loader's 4 MiB limit")
    return body


def add(files, name, path):
    if len(files) >= MAX_ENTRIES or name in files or len(name.encode()) >= 256:
        fail("Too many, duplicate or overlong sensor paths")
    files[name] = regular(path, MAX_PACK - sum(map(len, files.values())))


def add_tree(files, root, prefix):
    directory(root)
    before = len(files)
    for path in root.rglob("*"):
        if path.is_symlink():
            fail("Symlinks are not accepted in sensor inputs")
        if not path.is_dir() and (prefix.startswith(REGISTRY) or not path.name.endswith(".license")):
            add(files, prefix + "/" + path.relative_to(root).as_posix(), path)
    if before == len(files):
        fail("Empty sensor input directory")


def verify_manifest(files, manifest):
    """TOML [sensors] or JSON with a files array of stock-relative path, bytes and sha256."""
    raw = regular(manifest)
    doc = tomllib.loads(raw.decode()) if manifest.suffix == ".toml" else json.loads(raw)
    rows = doc.get("sensors", doc)["files"]
    seen = set()
    for row in rows:
        name = "/" + row["path"]
        if name in seen or name not in files:
            fail("Duplicate or unexpected sensor manifest path")
        seen.add(name)
        if (type(row["bytes"]) is not int or len(files[name]) != row["bytes"]
                or hashlib.sha256(files[name]).hexdigest() != row["sha256"]):
            fail("Sensor ROM size or SHA-256 mismatch")
    if seen != files.keys():
        fail("Sensor files do not match the manifest")


def choose(root, *names):
    options = [root / n for n in names if (root / n).exists() or (root / n).is_symlink()]
    if len(options) != 1:
        fail("Missing or ambiguous sensor ROM layout")
    return options[0]


def rom_files(vendor, odm=None, manifest=None):
    directory(vendor)
    explicit = odm is not None
    if not explicit:
        odm = choose(vendor, "odm-sensors-config", "odm-config")
    directory(odm)
    files = {}
    config = vendor / "sns_reg_config" if explicit else choose(vendor, "sns_reg_config", "sns_reg.conf")
    add(files, VENDOR + "/sns_reg_config", config)
    if not explicit and odm.name == "odm-config" and not (odm / "json.lst").exists() and not manifest:
        add_tree(files, vendor / "config", VENDOR + "/config")
        add_tree(files, odm, "/odm/etc/sensor/config")
        if VENDOR + "/config/json.lst" not in files or "/odm/etc/sensor/config/json_list" not in files:
            fail("Missing legacy sensor configuration list")
        return files

    if manifest:
        allowed = {"config", config.name, "sns_odp_config", "hals.conf"}
        if not explicit:
            allowed.add(odm.name)
        if any(p.name not in allowed and p != manifest for p in vendor.iterdir()):
            fail("Unexpected vendor sensor manifest input")
    for name in ("sns_odp_config", "hals.conf"):
        if (vendor / name).exists() or (vendor / name).is_symlink():
            add(files, VENDOR + "/" + name, vendor / name)
    for root, prefix in ((odm, ODM), (vendor / "config", VENDOR + "/config")):
        directory(root)
        count = 0
        for path in root.iterdir():
            if not manifest and path.name.endswith(".license") and not path.is_symlink() and path.is_file():
                continue
            if re.fullmatch(r"[A-Za-z0-9_][A-Za-z0-9_.-]*\.json", path.name):
                count += 1
            elif prefix != ODM or path.name != "json.lst":
                fail("Unexpected sensor configuration path")
            add(files, prefix + "/" + path.name, path)
        if not count:
            fail("Missing sensor JSON files")
    if len({path.casefold() for path in files}) != len(files):
        fail("Ambiguous sensor configuration paths")
    if not files.get(ODM + "/json.lst") or not files[VENDOR + "/sns_reg_config"]:
        fail("Missing sensor configuration list or registry configuration")
    if manifest:
        verify_manifest(files, manifest)
    return files


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--rom-config", type=Path, help="combined legacy or plural sensor directory")
    parser.add_argument("--odm-config", type=Path, help="stock odm/etc/sensors/config")
    parser.add_argument("--vendor-dir", type=Path, help="stock vendor/etc/sensors")
    parser.add_argument("--manifest", type=Path, help="pinned plural ROM file paths, sizes and SHA-256 digests")
    parser.add_argument("--persist", type=Path, required=True, help="copy of persist/sensors")
    parser.add_argument("--soc0", type=Path, required=True, help="directory with the board's soc0 attributes")
    parser.add_argument("--out", type=Path, default=Path.home() / ".cache/piano-sensors/piano-sensors.pack")
    args = parser.parse_args()
    output = args.out.absolute()
    parent = output.parent.resolve()
    if (parent.is_relative_to(Path(__file__).resolve().parents[3])
            or any((p / ".git").exists() for p in (parent, *parent.parents))):
        fail("Choose a private output outside the project checkout")
    if bool(args.odm_config) != bool(args.vendor_dir) or (args.vendor_dir and args.rom_config):
        parser.error("Choose --rom-config or both --odm-config and --vendor-dir")
    rom = args.vendor_dir or args.rom_config or Path("/usr/share/piano-sensors/hexagonrpcd/sensors")
    files = rom_files(rom, args.odm_config, args.manifest)
    registry = args.persist / "registry"
    add_tree(files, registry / "registry", REGISTRY + "/registry")
    for name in OPTIONAL:
        if (registry / name).exists() or (registry / name).is_symlink():
            add(files, REGISTRY + "/" + name, registry / name)
    for name in SOC_ATTRS:
        add(files, "/sys/devices/soc0/" + name, args.soc0 / name)
    blob = pack(files)
    output.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
    directory(output.parent)
    with tempfile.NamedTemporaryFile(dir=output.parent, delete=False) as tmp:
        try:
            tmp.write(blob)
            tmp.close()
            os.replace(tmp.name, output)
        finally:
            Path(tmp.name).unlink(missing_ok=True)
    print(f"Sensor pack: {len(files)} files, {len(blob)} bytes")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, TypeError) as error:
        fail(f"Invalid sensor inputs ({type(error).__name__})")
