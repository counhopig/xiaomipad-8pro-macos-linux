# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Personal desktop utilities, isolated from the public utilities tree and version."""
import hashlib
import os
from pathlib import Path
import runpy
import shutil
import subprocess

SUPPORT = Path(__file__).resolve().parent
PROJECT = SUPPORT.parents[1]
SOURCE = PROJECT / 'userland/fingerprint'
DEST = 'opt/piano/fingerprint'
BINARIES = ('piano_fpd', 'piano-fp-cli', 'piano_lock_agent', 'pam_piano_fp.so')
INSTALLER = ('install.sh', 'uninstall.sh', 'package.sh', 'jobs.sh', 'agent-package.sh',
             'validate-assets.pl', 'assemble-mdt.py',
             'org.unixnu.piano-fingerprint.plist', 'org.unixnu.piano-fingerprint.lock-agent.plist')


def version():
    pc = runpy.run_path(str(SUPPORT / 'product_cache.py'))
    state = hashlib.sha256(runpy.run_path(str(SUPPORT / 'utilities.py'))['version']().encode())
    pc['hash_paths'](state, PROJECT, [Path(__file__).resolve(), SOURCE,
                                     *pc['sources'](PROJECT / 'drivers/board/piano/fingerprint', '*.h')])
    return state.hexdigest()


def compile_helpers(directory):
    subprocess.run(['bash', SOURCE / 'build.sh', directory], check=True,
                   env=dict(os.environ, SDKROOT=os.environ['MACOS_SDK'], CC='/usr/lib/llvm-21/bin/clang'))
    for name in BINARIES:
        subprocess.run(['/usr/local/bin/rcodesign', 'sign', '--config-file', '/dev/null',
                        '--binary-identifier', 'org.unixnu.' + name, directory / name], check=True)


def artifacts(output, inputs, build):
    if os.environ.get('PIANO_PUBLIC_PREBUILT') == '1':
        raise ValueError('Fingerprint helpers are personal only')
    work = output / 'fingerprint-helpers'
    directory = work / 'bin'
    stamp = work / '.version'
    key = version()

    def signature():
        state = hashlib.sha256(key.encode())
        for name in BINARIES:
            state.update(hashlib.sha256((directory / name).read_bytes()).digest())
        return state.hexdigest()

    if not (stamp.is_file() and all((directory / n).is_file() for n in BINARIES)
            and stamp.read_text() == signature()):
        stamp.unlink(missing_ok=True)
        if directory.exists():
            shutil.rmtree(directory)
        directory.mkdir(parents=True)
        build['graphics_compile'](output, inputs, 'fingerprint_utilities.py', build['container_image'](inputs, output))
    validate = runpy.run_path(str(SUPPORT / 'prebuilt_audit.py'))['validate']
    cdhash = runpy.run_path(str(SUPPORT / 'trustcache.py'))['cdhash']
    hashes = {}
    entries = []
    for name in BINARIES:
        binary = directory / name
        validate(name, binary.read_bytes(), 0o755)
        target = f'{DEST}/bin/{name}'
        hashes[target] = cdhash(binary)
        entries.append((binary, target, 0o755))
    for name in INSTALLER:
        entries.append((SOURCE / name, f'{DEST}/{name}', 0o644 if name.endswith('.plist') else 0o755))
    stamp.write_text(signature())
    return dict(entries=entries, hashes=hashes)


def trust(helpers, records, base):
    # Only trust products whose signed bytes survived the final Project image scan.
    scanned = {(r['path'], r['cdhash'], r['hash_type'], r['filetype']) for r in records}
    hashes = []
    for name in BINARIES:
        target = f'{DEST}/bin/{name}'
        digest = helpers['hashes'][target]
        kind = 8 if name.endswith('.so') else 2  # MH_BUNDLE or MH_EXECUTE
        if ('/image/Project/' + target, digest.hex(), 2, kind) not in scanned:
            raise ValueError(f'Missing or mismatched Project fingerprint helper: {name}')
        hashes.append(digest)
    tc = runpy.run_path(str(SUPPORT / 'trustcache.py'))
    return tc['trust_bundle'](hashes, base, namespace='org.piano.utilities')


if __name__ == '__main__':
    compile_helpers(Path('/build/fingerprint-helpers/bin'))
