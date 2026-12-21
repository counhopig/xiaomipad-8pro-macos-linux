#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Option F1 PAC map validator, wrapper around stage4 rust-pac-rewrite.py, and post-verifier.

Cross-checked against upstream llvm/llvm-project `lld/MachO/MapFile.cpp`,
`lld/MachO/InputFiles.cpp`, and `lld/MachO/MarkLive.cpp` so ld64.lld `-Wl,-map`
hazards (such as ICF zero-size symbol folding, dead-stripped trampolines, or
archive substring collisions) fail loudly before signing.
"""

from __future__ import annotations

import argparse
import os
import re
import struct
import subprocess
import sys
from pathlib import Path

MH_MAGIC_64 = 0xFEEDFACF
LC_SEGMENT_64 = 0x19

OBJ_RE = re.compile(r"^\[\s*(\d+)\]\s+(.*)$")
SYM_RE = re.compile(r"^(0x[0-9A-Fa-f]+)\s+(0x[0-9A-Fa-f]+)\s+\[\s*(\d+)\]\s+(.*)$")
DEAD_SYM_RE = re.compile(r"^<<dead>>\s+(0x[0-9A-Fa-f]+)\s+\[\s*(\d+)\]\s+(.*)$")
TRAMP_RE = re.compile(r"^_nmb_pac_call_x(\d+)$")


def path_matches_archive(obj_path: str, archive_name: str) -> bool:
    """Return True only when obj_path names archive_name itself or a member Archive(member.o)."""
    p = obj_path.strip()
    if p == archive_name or p.endswith("/" + archive_name):
        return True
    if p.endswith(")"):
        if p.startswith(archive_name + "("):
            return True
        if ("/" + archive_name + "(") in p:
            return True
    return False


def parse_map_file(map_text: str):
    """Parse Apple ld64 / llvm lld/MachO MapFile.cpp sections."""
    files: dict[int, str] = {}
    text_section: tuple[int, int] | None = None
    live_symbols: list[tuple[int, int, int, str]] = []
    dead_symbols: list[tuple[int, int, str]] = []
    part: str | None = None

    for line in map_text.splitlines():
        if line.startswith("# Object files:"):
            part = "files"
            continue
        if line.startswith("# Sections:"):
            part = "sections"
            continue
        if line.startswith("# Symbols:"):
            part = "symbols"
            continue
        if line.startswith("# Dead Stripped"):
            part = "dead"
            continue
        if line.startswith("#") or not line.strip():
            continue

        if part == "files":
            m = OBJ_RE.match(line)
            if m:
                files[int(m.group(1))] = m.group(2).strip()
        elif part == "sections":
            fields = line.split()
            if len(fields) >= 4 and fields[2] == "__TEXT" and fields[3] == "__text":
                text_section = (int(fields[0], 16), int(fields[1], 16))
        elif part == "symbols":
            m = SYM_RE.match(line)
            if m:
                live_symbols.append(
                    (int(m.group(1), 16), int(m.group(2), 16), int(m.group(3)), m.group(4))
                )
        elif part == "dead":
            m = DEAD_SYM_RE.match(line)
            if m:
                dead_symbols.append((int(m.group(1), 16), int(m.group(2)), m.group(3)))

    return files, text_section, live_symbols, dead_symbols


def read_text_segment(data: bytes) -> tuple[int, int, int]:
    """Return (vmaddr, vmsize, fileoff) for Mach-O 64-bit __TEXT segment."""
    if len(data) < 32:
        raise ValueError("Mach-O binary truncated (< 32 bytes)")
    magic = struct.unpack_from("<I", data, 0)[0]
    if magic != MH_MAGIC_64:
        raise ValueError(f"Expected 64-bit little-endian Mach-O (0x{MH_MAGIC_64:x}), got 0x{magic:x}")
    ncmds = struct.unpack_from("<I", data, 16)[0]
    at = 32
    for _ in range(ncmds):
        if at + 8 > len(data):
            raise ValueError("Truncated Mach-O load command header")
        cmd, cmdsize = struct.unpack_from("<II", data, at)
        if cmdsize < 8 or at + cmdsize > len(data):
            raise ValueError(f"Invalid Mach-O load command size {cmdsize} at 0x{at:x}")
        if cmd == LC_SEGMENT_64 and data[at + 8 : at + 24].rstrip(b"\0") == b"__TEXT":
            if cmdsize < 48:
                raise ValueError("Truncated LC_SEGMENT_64 __TEXT command")
            vmaddr, vmsize, fileoff = struct.unpack_from("<QQQ", data, at + 24)
            return vmaddr, vmsize, fileoff
        at += cmdsize
    raise ValueError("Mach-O binary lacks LC_SEGMENT_64 __TEXT")


def is_jump_table_br(data: bytes, off: int, reg: int) -> bool:
    """Exact mirror of stage4 rust-pac-rewrite.py jump-table guard."""
    if off < 4:
        return False
    prev = struct.unpack_from("<I", data, off - 4)[0]
    if ((prev & 0xFFE0FC1F) == (0x8B000800 | reg)) and (((prev >> 5) & 31) == reg):
        return True
    if ((prev & 0xFFE07C1F) == (0x8B204800 | reg)) and (((prev >> 5) & 31) == reg):
        return True
    return False


def preflight_map(map_text: str, archive_name: str):
    files, text_section, live_symbols, dead_symbols = parse_map_file(map_text)
    if text_section is None or text_section[1] == 0:
        raise RuntimeError("Link map lacks a non-empty __TEXT __text section")

    exact_indices = {idx for idx, path in files.items() if path_matches_archive(path, archive_name)}
    substring_indices = {idx for idx, path in files.items() if archive_name in path}
    if not exact_indices:
        raise RuntimeError(f"Link map contains no object files belonging to archive {archive_name!r}")
    ambiguous = substring_indices - exact_indices
    if ambiguous:
        bad = [files[i] for i in sorted(ambiguous)]
        raise RuntimeError(
            f"Archive name {archive_name!r} matched non-exact object entries {bad}; "
            "stage4 rust-pac-rewrite.py uses substring matching"
        )

    text_lo, text_size = text_section
    text_hi = text_lo + text_size

    live_tramps: dict[int, int] = {}
    for addr, _size, _idx, name in live_symbols:
        m = TRAMP_RE.fullmatch(name)
        if m:
            reg = int(m.group(1))
            if not (text_lo <= addr < text_hi):
                raise RuntimeError(f"Trampoline {name} at 0x{addr:x} lies outside __TEXT,__text")
            live_tramps[reg] = addr

    missing = sorted(set(range(30)) - set(live_tramps))
    if missing:
        dead_tramps = [
            name
            for _sz, _idx, name in dead_symbols
            if TRAMP_RE.fullmatch(name)
        ]
        raise RuntimeError(
            f"Missing live PAC trampolines for regs {missing} (dead_stripped={dead_tramps}); "
            "link with -Wl,-u,_nmb_pac_call_x0 .. -Wl,-u,_nmb_pac_call_x29"
        )

    rust_text_syms = [
        (addr, size, idx, name)
        for addr, size, idx, name in live_symbols
        if idx in exact_indices and text_lo <= addr < text_hi
    ]
    if not rust_text_syms:
        raise RuntimeError(f"Archive {archive_name!r} has no live symbols inside __TEXT,__text")

    nonzero_ranges = [(addr, addr + size) for addr, size, _idx, _name in rust_text_syms if size > 0]
    for addr, size, _idx, name in rust_text_syms:
        if size == 0:
            covered = any(lo <= addr < hi for lo, hi in nonzero_ranges)
            if not covered:
                raise RuntimeError(
                    f"Rust symbol {name!r} at 0x{addr:x} has map size 0x0 with no covering live "
                    f"{archive_name!r} symbol (possible ld64.lld --icf fold onto non-Rust code; pass -Wl,--icf=none)"
                )

    return exact_indices, text_lo, text_hi, rust_text_syms, live_tramps


def postverify_binary(binary_path: Path, text_lo: int, text_hi: int, rust_text_syms) -> int:
    data = binary_path.read_bytes()
    vmaddr, vmsize, fileoff = read_text_segment(data)
    if text_lo < vmaddr or text_hi > vmaddr + vmsize:
        raise RuntimeError(
            f"__TEXT,__text [0x{text_lo:x}, 0x{text_hi:x}) exceeds __TEXT segment "
            f"[0x{vmaddr:x}, 0x{vmaddr + vmsize:x})"
        )

    checked_insns = 0
    for addr, size, _idx, name in rust_text_syms:
        if size == 0:
            continue
        end = min(addr + size, text_hi)
        for pc in range(addr, end, 4):
            off = pc - vmaddr + fileoff
            if off + 4 > len(data):
                raise RuntimeError(
                    f"Instruction at VA 0x{pc:x} (file off 0x{off:x}) out of bounds in {binary_path}"
                )
            word = struct.unpack_from("<I", data, off)[0]
            op = word & 0xFFFFFC1F
            reg = (word >> 5) & 31
            checked_insns += 1
            if op == 0xD63F0000 and reg != 30:
                raise RuntimeError(
                    f"Post-rewrite check failed: unrewritten blr x{reg} in {name} at VA 0x{pc:x}"
                )
            if op == 0xD61F0000 and reg != 30:
                if not is_jump_table_br(data, off, reg):
                    raise RuntimeError(
                        f"Post-rewrite check failed: unrewritten non-jump-table br x{reg} in {name} at VA 0x{pc:x}"
                    )
    return checked_insns


def default_rewrite_script() -> Path:
    here = Path(__file__).resolve()
    candidates = [
        here.parent.parent / "stage4-tools" / "rust-pac-rewrite.py",
    ]
    if len(here.parents) > 4:
        candidates.append(
            here.parents[4] / "reference" / "Snapdragon-Hackintosh" / "tools" / "stage4-native-metal" / "rust-pac-rewrite.py"
        )
    for cand in candidates:
        if cand.is_file():
            return cand
    return candidates[0]


def main() -> int:
    ap = argparse.ArgumentParser(description="F1 ld64.lld PAC preflight + rewrite + post-verification")
    ap.add_argument(
        "--rewrite-script",
        default=str(default_rewrite_script()),
        help="Path to unmodified stage4 rust-pac-rewrite.py",
    )
    ap.add_argument("binary", help="Unstripped Mach-O 64-bit arm64e binary")
    ap.add_argument("map_file", help="Link map emitted via -Wl,-map,<path>")
    ap.add_argument("archive_name", help="Renamed Rust staticlib archive filename (e.g. libnative_metal_v2_ffi_pac.a)")
    args = ap.parse_args()

    binary_path = Path(args.binary)
    map_path = Path(args.map_file)
    rewrite_script = Path(args.rewrite_script)

    if not binary_path.is_file():
        raise SystemExit(f"Missing binary: {binary_path}")
    if not map_path.is_file():
        raise SystemExit(f"Missing map file: {map_path}")
    if not rewrite_script.is_file():
        raise SystemExit(f"Missing rust-pac-rewrite.py: {rewrite_script}")

    map_text = map_path.read_text(encoding="utf-8", errors="replace")
    exact_indices, text_lo, text_hi, rust_text_syms, live_tramps = preflight_map(
        map_text, args.archive_name
    )

    subprocess.run(
        [sys.executable, str(rewrite_script), str(binary_path), str(map_path), args.archive_name],
        check=True,
    )

    checked_insns = postverify_binary(binary_path, text_lo, text_hi, rust_text_syms)
    print(
        f"[PASS] f1_pac_rewrite: archive={args.archive_name} members={len(exact_indices)} "
        f"trampolines={len(live_tramps)}/30 insns_verified={checked_insns}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
