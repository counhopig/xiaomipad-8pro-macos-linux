# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Static x86_64 APFS guest tools. Adapted from yzddmr6/onepluspad-2pro-macos
tools/build-support/prebuilt.py at 4c19514fc7847b5dd0d81e6828c0347e28923fb3.
"""
import hashlib
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
import tempfile
import tomllib

REPO = Path(__file__).resolve().parents[2]


def sha256_file(path):
    with Path(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def identity():
    tools = tomllib.loads((REPO / 'pins/image-tools.lock.toml').read_text())
    image_dir = REPO / 'image'

    def pin_id(name):
        pin = tools[name]
        return '\n'.join([pin['commit'], *(sha256_file(image_dir / p) for p in pin.get('patches', []))])

    return {
        'guest_release': tools['guest']['release'],
        'apfsprogs_identity': pin_id('apfsprogs'),
        'linux_apfs_rw_identity': pin_id('linux-apfs-rw'),
        'macho_inventory_sha256': sha256_file(image_dir / 'macho_inventory.c'),
    }


def build_host_tools(output, inputs, build):
    """Build static mkapfs, apfsck, macho-inventory, and stripped apfs-<release>.ko inside the pinned container."""
    dest = output / 'prebuilt-host-tools'
    metadata = identity()
    sys.path.insert(0, str(REPO / 'image'))
    import apfs_vm
    import trust_gate

    image = build['container_image'](inputs, output)
    cpus = build['build_jobs']()
    tools_lock = tomllib.loads((REPO / 'pins/image-tools.lock.toml').read_text())
    volumes_mod = runpy.run_path(str(REPO / 'tools/build-support/volumes.py'))
    work = output / 'prebuilt-host-tools-work'
    work.mkdir(parents=True, exist_ok=True)
    prev_env = dict(os.environ)
    try:
        os.environ.pop('APFS_PREBUILT_DIR', None)
        for name in ('apfsprogs', 'linux-apfs-rw'):
            pin = tools_lock[name]
            archive = inputs / (name + '-' + pin['commit'][:8] + '.tar.gz')
            if archive.is_file():
                os.environ[pin['archive_env']] = str(archive)
        guest_root = volumes_mod['prepare_guest'](work, inputs, tools_lock['guest'])
        os.environ['APFS_GUEST_ROOT'] = str(guest_root)
        apfs_tools = apfs_vm.Tools(work)
        for name in ('apfsprogs', 'linux-apfs-rw'):
            local = inputs / 'git' / name
            if local.is_dir():
                apfs_tools.lock[name]['git'] = local.resolve().as_uri()
        apfsprogs_src = apfs_tools.source('apfsprogs')
        apfs_rw_src = apfs_tools.source('linux-apfs-rw')
        scanner_path = trust_gate.prepare_scanner(work)
    finally:
        os.environ.clear()
        os.environ.update(prev_env)

    apfsprogs_short = tools_lock['apfsprogs']['commit'][:8]
    apfs_rw_short = tools_lock['linux-apfs-rw']['commit'][:8]
    guest_rel = metadata['guest_release']
    with tempfile.TemporaryDirectory(dir=work, prefix='.host-tools-build-') as tmp:
        stage = Path(tmp)
        progs_copy = stage / 'apfsprogs'
        rw_copy = stage / 'linux-apfs-rw'
        shutil.copytree(apfsprogs_src, progs_copy)
        shutil.copytree(apfs_rw_src, rw_copy)
        (rw_copy / 'version.h').write_text(f'#define GIT_COMMIT "{apfs_rw_short}"\n')
        subprocess.run([
            'docker', 'run', '--rm', '--platform', 'linux/amd64', '--network', 'none',
            '--user', f'{os.getuid()}:{os.getgid()}', '--memory', '4g', '--cpus', cpus,
            '-v', f'{stage}:/work', '-v', f'{guest_root}:/guest:ro',
            '-w', '/work', image, 'bash', '-euo', 'pipefail', '-c',
            f'make -s -C /work/apfsprogs/mkapfs clean && '
            f'make -s -C /work/apfsprogs/mkapfs CC=gcc CFLAGS="-O2 -ffile-prefix-map=/work=." LDFLAGS=-static GIT_COMMIT={apfsprogs_short} && '
            f'make -s -C /work/apfsprogs/apfsck clean && '
            f'make -s -C /work/apfsprogs/apfsck CC=gcc CFLAGS="-O2 -ffile-prefix-map=/work=." LDFLAGS=-static GIT_COMMIT={apfsprogs_short} && '
            f'make -s -C /guest/usr/src/linux-headers-{guest_rel} M=/work/linux-apfs-rw -j{cpus} '
            f'KCFLAGS="-ffile-prefix-map=/work=. -ffile-prefix-map=/guest=." modules && '
            f'strip --strip-debug /work/linux-apfs-rw/apfs.ko',
        ], check=True)
        mkapfs_bin = progs_copy / 'mkapfs/mkapfs'
        apfsck_bin = progs_copy / 'apfsck/apfsck'
        module_path = rw_copy / 'apfs.ko'
        for name, binary in (('mkapfs', mkapfs_bin), ('apfsck', apfsck_bin), ('macho-inventory', scanner_path)):
            desc = subprocess.check_output(['file', '-L', str(binary)], text=True)
            if 'statically linked' not in desc:
                raise ValueError(f'Expected statically linked {name}, got: {desc.strip()}')

        with tempfile.TemporaryDirectory(dir=output, prefix='.prebuilt-host-tools-') as out_tmp:
            out_dir = Path(out_tmp)
            ko_name = f'apfs-{guest_rel}.ko'
            copied = [
                ('mkapfs', mkapfs_bin, 0o755),
                ('apfsck', apfsck_bin, 0o755),
                ('macho-inventory', scanner_path, 0o755),
                (ko_name, module_path, 0o644),
            ]
            files = {}
            for name, src, mode in copied:
                dst = out_dir / name
                shutil.copyfile(src, dst)
                dst.chmod(mode)
                files[name] = sha256_file(dst)
            meta = dict(metadata, files=files)
            (out_dir / 'host-tools.json').write_text(json.dumps(meta, indent=2, sort_keys=True) + '\n')
            shutil.rmtree(dest, ignore_errors=True)
            out_dir.rename(dest)
    return dest
