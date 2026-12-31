#!/usr/bin/env -S python3 -IB
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Install as /usr/local/libexec/piano-esp-update with Python 3.

Read-only status, snapshot or verify-stdin HEX_JSON. The host authenticates the manifest.
Missing mailbox ota-status fields stay null and block verification.
"""
import hashlib
import json
from pathlib import Path
import plistlib
import re
import subprocess
import sys
from xml.parsers.expat import ExpatError

VERSION = Path('/Library/Application Support/xiaomipad-8pro-macos-linux/VERSION')
IDENTITY = ('target', 'version', 'commit', 'root_code_sha256', 'abi')
UNAVAILABLE = (OSError, subprocess.SubprocessError, ValueError, KeyError, TypeError, AttributeError, ExpatError)
PROVIDER = {'write_provider': 'unsupported'}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def unique(items):
    result = dict(items)
    require(len(result) == len(items), 'duplicate field')
    return result


def manifest(raw):
    require(len(raw) <= 4096, 'manifest too large')
    m = json.loads(raw, object_pairs_hook=unique)
    require(set(m) == {*IDENTITY, 'generation', 'length', 'sha256'}, 'manifest fields')
    require(m['target'] == 'piano' and m['abi'] == 'arm64e', 'target or ABI')
    require(re.fullmatch(r'[0-9]+\.[0-9]+\.[0-9]+(?:-(?:dev|alpha|beta|rc)[1-9][0-9]*)?', m['version'])
            and re.fullmatch('[0-9a-f]{40}', m['commit']), 'build identity')
    for key in ('root_code_sha256', 'sha256'):
        require(re.fullmatch('[0-9a-f]{64}', m[key]), key)
    # Conservative transport cap from docs/BUILD.en.md temporary boot limit.
    require(type(m['length']) is int and 0 < m['length'] <= 240 << 20, 'length')
    require(type(m['generation']) is int and 0 < m['generation'] < 2**64, 'generation')
    return m


def verify_signature(raw, key, signature):
    subprocess.run(['openssl', 'dgst', '-sha256', '-verify', key,
                    '-signature', signature], input=raw, check=True, stdout=subprocess.DEVNULL,
                   stderr=subprocess.DEVNULL)


def verify(stream, m):
    digest = hashlib.sha256()
    left = m['length']
    while left:
        chunk = stream.read(min(left, 65536))
        require(chunk, 'short bundle')
        digest.update(chunk)
        left -= len(chunk)
    require(not stream.read(1), 'excess bytes')
    require(digest.hexdigest() == m['sha256'], 'digest mismatch')


def service(name):
    data = subprocess.check_output(['/usr/sbin/ioreg', '-arc', name, '-d', '1'])
    node, = plistlib.loads(data)
    return node


def evidence(p):
    # VERSION is an ESP claim. A compatible PREV ID says nothing about its contents.
    sources = (None, 'primary', 'prev', 'embedded', 'custom', 'next')
    probes = (None, 'absent', 'present', 'compatible')
    if (not isinstance(p, bytes) or len(p) != 96 or p[0] != 1 or p[1] >= len(sources)
            or p[2] >= len(probes) or p[3] or int.from_bytes(p[4:8], 'little') > 7
            or bool(p[4] & 1) != any(p[16:32]) or bool(p[4] & 2) != any(p[8:16])
            or (not p[4] & 2 and any(p[32:64])) or (not p[4] & 4 and (p[2] == 3 or any(p[64:])))):
        p = bytes(96)
    return dict(boot_source=sources[p[1]], loaded_bytes=int.from_bytes(p[8:16], 'little') or None,
                loaded_sha256=p[32:64].hex() if p[4] & 2 else None,
                esp_partition_uuid=p[16:32].hex() if p[4] & 1 else None,
                esp_root_code_sha256=p[64:].hex() if p[4] & 4 else None,
                prev_probe=probes[p[2]], next_event=None)


def prev_evidence(p):
    """Optional ota-status.prev_boot_evidence mirrors /chosen/piano-ota-prev-v1.

    Keep prev_probe owned by boot_evidence. A valid but unmeasured record
    reports nulls, while missing or malformed records add no status keys.
    """
    if (not isinstance(p, bytes) or len(p) != 48 or p[0] != 1 or p[1] > 3
            or p[2] & ~3 or any(p[3:8])):
        return {}
    valid, reused = bool(p[2] & 1), bool(p[2] & 2)
    length = int.from_bytes(p[8:16], 'little')
    if valid != bool(length) or (not valid and (reused or any(p[16:]))):
        return {}
    return dict(prev_bytes=length or None, prev_sha256=p[16:].hex() if valid else None,
                prev_reused_loaded=reused if valid else None)


def status(*, raw=False):
    # Live guard counters and boot observations cannot establish installation or recovery trust.
    snapshot = None
    keys = ('target', 'root_code_sha256', 'abi', 'generation', 'guard_healthy',
            'attempts', 'trial', 'known_good', 'recovery_ready')
    result = dict.fromkeys((*keys, 'version', 'commit', 'battery', 'pd'))
    try:
        version, *fields = VERSION.read_text().splitlines()
        result.update(version=version, commit=unique([v.split('=', 1) for v in fields])['commit'])
    except (OSError, KeyError, ValueError):
        pass
    try:
        guard = service('PianoBootMailbox')['ota-status']
        result.update({k: guard.get(k) for k in keys})
        if raw:
            result['mailbox'] = guard.copy()
            for key in ('boot_evidence', 'prev_boot_evidence'):
                record = guard[key]
                require(type(record) is bytes, key)
                result['mailbox'][key] = record.hex()
        snapshot = guard.get("boot_evidence")
        result.update(prev_evidence(guard.get('prev_boot_evidence')))
    except UNAVAILABLE:
        if raw:
            raise
    try:
        power = service('AppleSmartBattery')
        current, maximum = power['CurrentCapacity'], power['MaxCapacity']
        require(type(current) is type(maximum) is int and 0 <= current <= maximum and maximum, 'capacity')
        result['battery'] = current * 100 // maximum
        online = power['PowerTelemetryData']['AppleRawExternalConnected']
        require(type(online) is bool, 'source')
        result['pd'] = online and power['AdapterDetails']['Description'] in ('PD', 'PD PPS')
    except UNAVAILABLE:
        pass
    return {**PROVIDER, **result, **evidence(snapshot)}


def check(s, m):
    require(s['write_provider'] == 'unsupported', 'unexpected provider')
    require(all(s[k] == m[k] for k in IDENTITY), 'incompatible identity')
    require(s['guard_healthy'] is True and s['known_good'] is True and s['recovery_ready'] is True,
            'guard or recovery unavailable')
    require(type(s['attempts']) is int and s['attempts'] == 0 and s['trial'] is False, 'pending boot')
    require(type(s['generation']) is int and 0 <= s['generation'] < m['generation'], 'stale generation')
    check_power(s)


def check_power(s):
    # Adopt the installer 30% floor (docs/INSTALL.en.md) on reported pack charge.
    require(type(s['pd']) is bool and type(s['battery']) is int and 0 <= s['battery'] <= 100
            and (s['pd'] or s['battery'] >= 30), 'unsafe or unknown power')


def verdict(m):
    return {**PROVIDER, 'verified': True, 'sha256': m['sha256'], 'length': m['length'],
            'generation': m['generation']}


def main(args):
    if args == ['snapshot']:
        return status(raw=True)
    if args == ['status']:
        return status()
    require(len(args) == 2 and args[0] == 'verify-stdin', 'expected status or verify-stdin HEX_JSON')
    m = manifest(bytes.fromhex(args[1]))
    check(status(), m)
    verify(sys.stdin.buffer, m)
    check(status(), m)
    return verdict(m)


def report(action):
    try:
        print(json.dumps(action(), allow_nan=False))
    except UNAVAILABLE + (RecursionError, OverflowError) as exc:
        # CalledProcessError includes full SSH arguments and encoded metadata.
        message = str(exc) if isinstance(exc, (ValueError, KeyError)) else type(exc).__name__
        print(json.dumps({**PROVIDER, 'verified': False, 'error': message}))
        sys.exit(1)


if __name__ == '__main__':
    report(lambda: main(sys.argv[1:]))
