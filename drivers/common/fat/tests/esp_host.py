# SPDX-License-Identifier: BSD-2-Clause-Patent
"""A synthetic FAT32 partition with all four runtime file sizes and paths."""
import hashlib
import json
from pathlib import Path
import runpy
import subprocess
import sys

fat = Path(__file__).resolve().parents[1]
out = Path(sys.argv[1])
image = out / 'disk'
with image.open('wb') as f:
    f.truncate(64 << 20)


def m(tool, *args):
    subprocess.run([tool, '-i', image, *args], check=True)


m('mformat', '-F', '::')
current = 'EFI/DARWIN/firmware/current'
legacy = 'EFI/UniXNU/firmware'
for directory in ('EFI', 'EFI/DARWIN', 'EFI/DARWIN/firmware', current,
                  'EFI/UniXNU', legacy, legacy + '/PianoAudio'):
    m('mmd', '::' + directory)

pins = []
for label, filename, size, root in (
    ('boe', 'novatek_nt36532_piano_fw_boe.bin', 245760, current),
    ('csot', 'novatek_nt36532_piano_fw_csot.bin', 245760, legacy),
    ('mcu', 'MCU_Upgrade.bin', 83436, current),
    ('preset', 'fs19xx.fsm', 4348, legacy + '/PianoAudio'),
    ('corrupt', 'corrupt.bin', 4348, legacy),
):
    data = hashlib.shake_256(label.encode()).digest(size)
    src = out / filename
    src.write_bytes(data)
    pins.append((label + 'Pin', filename, size, hashlib.sha256(data).hexdigest()))
    m('mcopy', src, f'::{root}/{filename}')
    if label == 'corrupt':
        src.write_bytes(bytes(size))
        m('mcopy', src, f'::{current}/{filename}')

files = {}
sizes = {}
for label, size in [('changed', 8192), ('resized', 16640), ('unlisted', 8192), ('oversize', 245761)]:
    name = label + '.bin'
    data = hashlib.shake_256(label.encode()).digest(size)
    src = out / name
    src.write_bytes(data)
    pins.append((label + 'Pin', name, 8192, '0' * 64))
    m('mcopy', src, f'::{current}/{name}')
    if label != 'unlisted':
        files[name] = hashlib.sha256(data).hexdigest()
        sizes[name] = size
files['corrupt.bin'] = pins[4][-1]
sizes['corrupt.bin'] = 4348
marker = out / 'COMPLETE'
marker.write_text(json.dumps(dict(board='piano', schema=1, files=files, sizes=sizes), sort_keys=True))
m('mcopy', marker, f'::{current}/COMPLETE')

runpy.run_path(str(fat / 'esp_pin.py'))['emit'](out, pins)
(out / 'IOKit').mkdir()
(out / 'IOKit/IOLib.h').write_text("""#pragma once
void IOSleep(unsigned ms);
#define IOMallocType(T) new T
#define IOFreeType(p,T) delete (p)
#define IOMallocData(n) malloc(n)
#define IOFreeData(p,n) free(p)
""")
flags = ['-Wall', '-Wextra', '-Werror', '-O1', '-fsanitize=address,undefined', '-fno-sanitize-recover=all']
subprocess.run(['cc', '-std=c11', *flags, '-c', fat / 'FatVolume.c', '-o', out / 'fat.o'], check=True)
subprocess.run(['c++', '-std=c++17', *flags, '-I', out, '-I', fat, '-I', fat.parent / 'include',
                fat / 'tests/esp_host.cpp', out / 'fat.o', '-o', out / 'esp'], check=True)
subprocess.run([out / 'esp', image], check=True)
