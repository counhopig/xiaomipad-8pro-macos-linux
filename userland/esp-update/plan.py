# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Read-only diagnostics. Inputs must remain immutable throughout the call.

Supply two captures (A1 status fields and raw mailbox_v1 under 'mailbox'),
exact manifest, payload and receipt bytes, local detached signature and PEM
paths, a full disk image and independent caller pins. UUID is raw bytes in
hex order. No capture establishes freshness or current on-media integrity.
"""
import io
import json
from pathlib import Path
import runpy
import subprocess

here = Path(__file__).parent
binding = runpy.run_path(str(here / 'receipt.py'))
layout = runpy.run_path(str(here / 'next_layout.py'))
api = binding['api']
require = api['require']


def diagnose(*, before, after, manifest, manifest_sig, release_key, payload,
             receipt, receipt_sig, installer_key, trusted_floor, pinned_uuid,
             image, container_bytes, record_lbas, standalone=False, reread=None):
    checks = {}
    report = dict(**api['PROVIDER'], can_stage=False, checks=checks,
                  provenance=dict(status='captured', evidence='mailbox_v1',
                                  geometry='offline image' if image is not None else 'absent',
                                  pins='caller',
                                  candidate='release', installed='installer'))

    def check(name, action, ready=True, missing='missing input or failed prerequisite'):
        if not ready:
            checks[name] = dict(status='unknown', reason=missing)
            return
        try:
            value = action()
        except (ValueError, KeyError, TypeError, OSError, subprocess.SubprocessError,
                RecursionError, OverflowError) as exc:
            checks[name] = dict(status='fail', reason=str(exc) if type(exc) is ValueError
                                else type(exc).__name__)
            return
        checks[name] = dict(status='pass')
        return value

    def local(path):
        path = Path(path).resolve(strict=True)
        require(path.is_file(), 'local file required')
        return path

    def candidate():
        require(type(manifest) is bytes, 'manifest bytes')
        m = api['manifest'](manifest)
        api['verify_signature'](manifest, local(release_key), local(manifest_sig))
        report['candidate'] = m
        return m

    def installed():
        guard = binding['mailbox_v1'](before.get('mailbox'))
        frozen = binding['verify_receipt'](receipt, local(receipt_sig), guard,
                                          pinned_key=local(installer_key), min_generation=trusted_floor)
        report['installed'] = binding['parse_receipt'](receipt, trusted_floor)
        report['trusted_floor'] = trusted_floor
        return frozen

    def geometry():
        result = json.loads(layout['verify'](image, container_bytes, record_lbas,
                                             standalone=standalone))
        require(result['verified'], result.get('error'))
        report['geometry'] = result
        return result

    def status(capture):
        api['check'](capture, m)
        require(capture['generation'] == r['generation'], 'installed generation')
        # If A1 exported decoded observations, they must describe this mailbox.
        raw = binding['mailbox_v1'](capture['mailbox'])
        decoded = {**api['evidence'](raw['boot_evidence']),
                   **api['prev_evidence'](raw['prev_boot_evidence'])}
        allowed = {*api['IDENTITY'], *decoded, 'mailbox', 'guard_healthy', 'attempts', 'trial',
                   'known_good', 'recovery_ready', 'generation', 'write_provider', 'pd', 'battery'}
        require(capture.keys() <= allowed, 'unexpected capture fields')
        for key, expected in decoded.items():
            value = capture.get(key, expected)
            require(type(value) is type(expected) and value == expected, key)

    def stable():
        binding['check_after_stream'](frozen, binding['mailbox_v1'](after.get('mailbox')))
        # B3a compares raw records. Keep A1 fields type-sensitive as well.
        def fields(capture):
            return json.dumps({k: v for k, v in capture.items() if k != 'mailbox'},
                              sort_keys=True, allow_nan=False)
        require(fields(before) == fields(after), 'capture changed')

    def verify_payload():
        require(type(payload) is bytes, 'payload bytes')
        api['verify'](io.BytesIO(payload), m)

    m = check('manifest', candidate, release_key is not None and manifest_sig is not None)
    frozen = check('receipt', installed, type(before) is dict and installer_key is not None
                   and receipt_sig is not None and trusted_floor is not None)
    r = report.get('installed')
    check('payload', verify_payload, m is not None and payload is not None)
    disk = check('layout', geometry, image is not None)
    check('full_disk', lambda: require(standalone is False, 'standalone image'))
    check('uuid', lambda: require(pinned_uuid == r['esp_partition_uuid'] ==
                                  disk['esp_partition_uuid'], 'partition UUID'),
          r and disk and type(pinned_uuid) is str)
    check('root', lambda: require(m['root_code_sha256'] == r['root_code_sha256'], 'root claim'),
          m and r)
    check('generation', lambda: require(r['generation'] < m['generation'], 'stale candidate'),
          m and r)
    # A1 hashes exactly the signed payload through EOF. B2 validates the FAT
    # extent, not boot contents. No padding, trailing digest or truncation rule
    # exists. Equal lengths alone cannot establish a structurally valid boot image.
    check('size', lambda: require(m['length'] == disk['container_bytes'], 'unresolved payload/container framing'),
          m and disk)
    if reread is not None:
        report['provenance']['status'] = 'pinned SSH'
        after = reread()
    for name, capture in (('before', before), ('after', after)):
        check(name + '_power', lambda: api['check_power'](capture), type(capture) is dict
              and capture.get('battery') is not None and capture.get('pd') is not None)
        check(name, lambda: status(capture), m and r and type(capture) is dict
              and capture.get('battery') is not None and capture.get('pd') is not None,
              'missing capture, power or authenticated inputs')
    check('stable', stable, frozen and type(after) is dict)
    unmet = [name for name, result in checks.items() if result['status'] != 'pass']
    report.update(diagnostics_passed=not unmet,
                  blockers=unmet + ['capture freshness unverified', 'unsupported write provider'])
    return json.dumps(report, sort_keys=True, allow_nan=False)
