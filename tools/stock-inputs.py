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
import sys
import subprocess
import tempfile

PROJECT = Path(__file__).resolve().parents[1]


def firmware_specs():
    source = PROJECT / 'drivers/soc/gpu/piano/StockFirmware.h'
    records = re.findall(r'\{"([^"]+)",\s*(\d+),\s*\{([^}]*)\}\}', source.read_text().split('kFilesOS4[', 1)[0])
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
                if hashlib.sha256(data).hexdigest() in digest:
                    result[name] = base64.b64encode(data).decode()
                    break
            if name in result:
                break
    print(json.dumps(result))


def collect(inputs, host):
    if inputs.resolve().is_relative_to(PROJECT):
        raise ValueError('Choose an inputs directory outside the source repository')
    specs = firmware_specs()
    paths = {name: inputs / 'piano-firmware/Adreno830' / name for name in specs}

    sys.path.insert(0, str(PROJECT / 'tools'))
    import stock_schema as schema
    manifest = PROJECT / 'pins/stock-piano.toml'
    policy = {Path(row['output']).name: row for row in schema.load(manifest)['firmware']
              if row['consumer'] == 'Sm8750Gpu'} if manifest.is_file() else {}

    def matches(name, data):
        if name not in policy or specs[name] != (policy[name]['bytes'], policy[name]['sha256']):
            return (len(data), hashlib.sha256(data).hexdigest()) == specs[name]
        try:
            schema.identify(policy[name], data)
            return True
        except ValueError:
            return False

    missing = set()
    for name in paths:
        try:
            limit = policy[name]['max_bytes'] if name in policy else specs[name][0]
            data = schema.read_file(inputs / 'piano-firmware', 'Adreno830/' + name, limit)
        except FileNotFoundError:
            missing.add(name)
        else:
            if not matches(name, data):
                missing.add(name)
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
        selected = {n: [specs[n][1], *(v['sha256'] for v in policy.get(n, {}).get('variants', ()))] for n in missing}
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
