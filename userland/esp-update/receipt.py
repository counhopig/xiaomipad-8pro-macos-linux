# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Read-only installation proof for a trusted caller supplying the pin and floor.

Pass mailbox_v1(ota_status) to verify_receipt and check_after_stream to
require both measurements. Legacy diagnostics without prev_boot_evidence
bind PREV to the installer claim only. Flat output loses the second probe.
A matching snapshot cannot establish current media integrity or enable staging.
"""
import json
from pathlib import Path
import re
import runpy
import subprocess

api = runpy.run_path(str(Path(__file__).with_name('preflight.py')))
require = api['require']
unique = api['unique']

FIELDS = {'schema_version', 'esp_partition_uuid', 'active_sha256', 'active_bytes',
          'root_code_sha256', 'prev_sha256', 'prev_bytes', 'generation', 'known_good'}
BINDINGS = {'esp_partition_uuid': 'esp_partition_uuid', 'active_sha256': 'loaded_sha256',
            'active_bytes': 'loaded_bytes', 'root_code_sha256': 'esp_root_code_sha256'}
EVIDENCE = {*BINDINGS.values(), 'boot_source', 'prev_probe', 'next_event'}
IDLE = dict(guard_healthy=True, attempts=0, macos_attempts=0, bundle_attempts=0,
            prev_latched=False, trial=False, trial_acked=False, selector=0,
            fastboot=False, write_provider='unsupported')
MAILBOX_V1 = (IDLE.keys() - {'write_provider'}) | {'boot_evidence', 'prev_boot_evidence'}


def parse_receipt(raw, min_generation):
    require(type(raw) is bytes and 0 < len(raw) <= 4096, 'receipt size')
    try:
        receipt = json.loads(raw.decode('utf-8'), object_pairs_hook=unique)
    except RecursionError as exc:
        raise ValueError('receipt nesting') from exc
    require(type(receipt) is dict and receipt.keys() == FIELDS, 'receipt fields')
    version = receipt['schema_version']
    require(type(version) is int and version == 1, 'receipt version')
    require(receipt['known_good'] is True, 'missing acknowledgment')
    generation = receipt['generation']
    require(type(min_generation) is type(generation) is int
            and 1 <= min_generation <= generation < 2**64, 'invalid or stale generation')
    for key in ('active_bytes', 'prev_bytes'):
        size = receipt[key]
        # Same conservative bundle cap as preflight.manifest.
        require(type(size) is int and 0 < size <= 240 << 20, key)
    for key in ('esp_partition_uuid', 'active_sha256', 'root_code_sha256', 'prev_sha256'):
        value = receipt[key]
        width = 32 if key == 'esp_partition_uuid' else 64
        require(type(value) is str and len(value) == width and re.fullmatch('[0-9a-f]+', value), key)
    require(receipt['esp_partition_uuid'] != '0' * 32, 'nil partition UUID')
    if receipt['active_sha256'] == receipt['prev_sha256']:
        require(receipt['active_bytes'] == receipt['prev_bytes'], 'inconsistent recovery length')
    return receipt


def mailbox_v1(ota_status):
    """Adapt one complete raw PianoBootMailbox ota-status read, before flattening."""
    require(type(ota_status) is dict, 'missing mailbox')
    raw = ota_status.copy()
    require(raw.keys() == MAILBOX_V1, 'mailbox fields')
    return {**raw, **api['PROVIDER']}


def snapshot(status):
    """Freeze the entire supported status, including evidence, before streaming."""
    require(type(status) is dict, 'missing ota-status')
    status = status.copy()
    for key, expected in IDLE.items():
        value = status.get(key)
        require(type(value) is type(expected) and value == expected, key)
    require(status.get('active_bundle') is None, 'unexpected active bundle')
    guard = IDLE.keys() | {'active_bundle'}
    measured = 'prev_boot_evidence' in status
    if measured:
        require(status.keys() == MAILBOX_V1 | {'write_provider'}, 'measured status fields')
        boot, prev = status['boot_evidence'], status['prev_boot_evidence']
        require(type(boot) is bytes and type(prev) is bytes, 'raw boot records')
        evidence = api['evidence'](boot)
        recovery = api['prev_evidence'](prev)
        require(recovery.get('prev_reused_loaded') is False, 'independent PREV measurement')
        # prev_evidence validates the v1 record but omits its probe (3 = compatible).
        require(prev[1] == 3, 'PREV probe')
    elif 'boot_evidence' in status:
        require(status.keys() <= guard | {'boot_evidence'}, 'unexpected status fields')
        evidence = status['boot_evidence']
        if type(evidence) is bytes:
            evidence = api['evidence'](evidence)
    else:
        require(status.keys() <= guard | EVIDENCE, 'unexpected status fields')
        evidence = {k: status[k] for k in EVIDENCE if k in status}
    require(type(evidence) is dict and evidence.keys() == EVIDENCE, 'boot evidence fields')
    require(evidence['boot_source'] == 'primary' and evidence['prev_probe'] == 'compatible'
            and evidence['next_event'] is None, 'unsafe boot evidence')
    require(type(evidence['loaded_bytes']) is int, 'loaded length')
    for key in ('esp_partition_uuid', 'loaded_sha256', 'esp_root_code_sha256'):
        require(type(evidence[key]) is str, key)
    if measured:
        evidence.update(recovery)
    # Keep the original representation so even a changed field layout fails closed.
    return evidence, json.dumps(status, sort_keys=True, allow_nan=False, default=bytes.hex)


def verify_receipt(raw, signature, status, *, pinned_key, min_generation):
    """Authenticate exact bytes with trusted local PEM and detached signature paths.

    Return an immutable snapshot for check_after_stream. The caller owns the
    monotonic floor and must never derive either trust input from the ESP.
    """
    receipt = parse_receipt(raw, min_generation)
    try:
        subprocess.run(['openssl', 'dgst', '-sha256', '-verify', pinned_key,
                        '-signature', signature], input=raw, check=True,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    except (OSError, subprocess.CalledProcessError) as exc:
        raise ValueError('receipt signature') from exc
    evidence, before = snapshot(status)
    for field, key in BINDINGS.items():
        require(receipt[field] == evidence[key], field)
    if 'prev_bytes' in evidence:
        for field in ('prev_bytes', 'prev_sha256'):
            require(receipt[field] == evidence[field], field)
    return before


def check_after_stream(before, status):
    _, after = snapshot(status)
    require(before == after, 'ota-status changed')
