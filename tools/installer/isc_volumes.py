# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Read and validate the installed system store without mutating live APFS volumes."""
import os
from pathlib import Path
import sys

from layout import need

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'image'))
import system_disk  # noqa: E402

def read_blocks(path, blocks):
    """BLOCKS of the macos partition at PATH: {block: data}."""
    with path.open('rb') as disk:
        size = os.lseek(disk.fileno(), 0, os.SEEK_END)
        result = {}
        for block in blocks:
            need(type(block) is int and 0 <= block < size // system_disk.PAGE, 'Block outside the store')
            data = os.pread(disk.fileno(), system_disk.PAGE, block * system_disk.PAGE)
            need(len(data) == system_disk.PAGE, 'Short read from system store')
            result[block] = data
        return result


def check_live(system, layout):
    """Bind the ESP scan to the live System and Preboot UUIDs at the transaction checkpoint."""
    expected = {v['index']: v['uuid'].upper() for v in layout['main']['volumes']
                if system_disk.SYSTEM_SLOTS.get(v['index']) == v['role']}
    need(system.installed_xid > 0 and expected == system.system(system.installed),
         'System disk and ESP scan disagree. Use host recovery.')
    return system.installed_xid, system.installed_checkpoint_block, system.installed_checkpoint_sha256
