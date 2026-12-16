# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Select the board whose files the host tools read.

The board name comes from the BOARD environment variable (set by `tools/build --board NAME`)
and defaults to erhai, the only board the repository ships.
"""
import os
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
DEFAULT = 'erhai'


def name(board=None):
    return board or os.environ.get('BOARD') or DEFAULT


def directory(board=None):
    path = REPO / 'boards' / name(board)
    if not path.is_dir():
        raise ValueError(f'Unknown board {name(board)!r}: {path} is not a directory')
    return path


def board_toml(board=None):
    return directory(board) / 'board.toml'


def gop_toml(board=None):
    return directory(board) / 'gop.toml'


def board_dts(board=None):
    """The board's device tree template: the one .dts file beside board.toml."""
    files = sorted(directory(board).glob('*.dts'))
    if len(files) != 1:
        raise ValueError(f'boards/{name(board)}: expected one .dts file, found {[p.name for p in files]}')
    return files[0]


def memory_map(inputs, board=None):
    return Path(inputs) / f'{name(board)}-memory.json'
