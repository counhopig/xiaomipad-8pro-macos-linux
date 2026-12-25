# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Shared Cargo home setup for offline container Rust builds."""
import os
from pathlib import Path
import shutil


def prepare_cargo_home(cargo_home, cargo_ro=Path('/cargo-ro')):
    """Symlink read-only bin and registry directories into a writable CARGO_HOME."""
    if not cargo_ro.is_dir():
        return
    cargo_home = Path(cargo_home)
    cargo_home.mkdir(parents=True, exist_ok=True)
    for name in ('bin', 'registry'):
        src = cargo_ro / name
        dst = cargo_home / name
        if not src.exists():
            continue
        if dst.is_symlink():
            if os.readlink(dst) == str(src):
                continue
            dst.unlink()
        elif dst.is_dir():
            shutil.rmtree(dst)
        dst.symlink_to(src)
