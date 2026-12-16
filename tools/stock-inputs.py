#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Verify local Xiaomi GPU firmware, optionally reading missing files from Ubuntu over SSH."""
import argparse
import base64
import hashlib
import inspect
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile
import tomllib

PROJECT = Path(__file__).resolve().parents[1]
PINS = tomllib.loads((PROJECT / 'pins/firmware.lock.toml').read_text())


def firmware_specs():
    source = PROJECT / 'drivers/soc/gpu/piano/StockFirmware.h'
    records = re.findall(r'\{"([^"]+)",\s*(\d+),\s*\{([^}]*)\}\}', source.read_text())
    specs = {}
    for name, length, values in records:
        digest = bytes(int(x, 0) for x in values.strip().removesuffix(',').split(','))
        if len(digest) != hashlib.sha256().digest_size or name in specs or Path(name).name != name:
            raise ValueError(f'Invalid GPU firmware record in {source}: {name}')
        specs[name] = (int(length), digest.hex())
    if len(specs) != 4:
        raise ValueError(f'Expected four Adreno 830 firmware records in {source}')
    return specs


def firmware_hashes():
    return {name: digest for name, (_, digest) in firmware_specs().items()}


def read_device(wanted):
    # Executed on the tablet using only its Python standard library and system tools.
    import base64
    import hashlib
    import json
    from pathlib import Path
    import shutil
    import subprocess

    result = {}
    for name, digest in wanted.items():
        relative = [Path('sm8750/xiaomi/piano') / name, Path(name), Path('sm8750') / name]
        for candidate in relative:
            plain = Path('/usr/lib/firmware/qcom') / candidate
            for path in (plain, Path(str(plain) + '.zst')):
                if not path.is_file():
                    continue
                if path.suffix == '.zst':
                    if not shutil.which('zstd'):
                        continue
                    decoded = subprocess.run(['zstd', '-dqc', '--', str(path)], stdout=subprocess.PIPE)
                    if decoded.returncode:
                        continue
                    data = decoded.stdout
                else:
                    data = path.read_bytes()
                if hashlib.sha256(data).hexdigest() == digest:
                    result[name] = base64.b64encode(data).decode()
                    break
            if name in result:
                break
    print(json.dumps(result))


def collect(inputs, host):
    if inputs.resolve().is_relative_to(PROJECT):
        raise ValueError('Choose an inputs directory outside the source repository')
    secpart = PROJECT / 'firmware/vendor/piano/SecParti.cfg'
    if hashlib.sha256(secpart.read_bytes()).hexdigest() != PINS['piano']['secpart_sha256']:
        raise ValueError(f'Bundled UEFI configuration differs from the firmware lock: {secpart}')
    specs = firmware_specs()
    paths = {name: inputs / 'piano-firmware/Adreno830' / name for name in specs}

    def matches(name, data):
        return (len(data), hashlib.sha256(data).hexdigest()) == specs[name]

    missing = {n for n, p in paths.items() if not p.is_file() or not matches(n, p.read_bytes())}
    inputs.mkdir(parents=True, exist_ok=True)

    def install(blobs):
        for name, data in blobs.items():
            if name not in missing or not matches(name, data):
                raise ValueError(f'Unexpected stock input or digest: {name}')
            dest = paths[name]
            if not dest.parent.resolve().is_relative_to(inputs.resolve()):
                raise ValueError(f'Use a writable directory inside --inputs for {dest.parent}')
            dest.parent.mkdir(parents=True, exist_ok=True)
            with tempfile.NamedTemporaryFile(dir=dest.parent, delete=False) as out:
                out.write(data)
            os.replace(out.name, dest)
            missing.remove(name)
            print(f'{name} verified')

    if host and missing:
        selected = {n: specs[n][1] for n in missing}
        code = inspect.getsource(read_device) + f'\nread_device({selected!r})\n'
        raw = subprocess.check_output(['ssh', '-T', '--', host, 'python3 -B -'], input=code.encode())
        install({n: base64.b64decode(b, validate=True) for n, b in json.loads(raw).items()})
    if missing:
        raise ValueError('Matching inputs still required: ' + ', '.join(sorted(missing)))
    print(f'Stock inputs ready under {inputs}')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--inputs', type=Path, required=True)
    parser.add_argument('--ssh', metavar='USER@TABLET',
                        help='read missing GPU firmware from the tablet running Ubuntu')
    args = parser.parse_args()
    try:
        collect(args.inputs, args.ssh)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f'stock-inputs: {error}\n')
