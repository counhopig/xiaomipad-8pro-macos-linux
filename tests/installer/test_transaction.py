# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure host unit tests for tools/installer/transaction.py."""
import json
from pathlib import Path
import sys
import unittest

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'tools/installer'))

import transaction as txn_mod  # noqa: E402
import recovery as rec_mod  # noqa: E402


def _manifest(
    version='1.0.0',
    root_code='a' * 64,
    payload='1' * 64,
    ver_file='2' * 64,
    uefi='3' * 64,
    ext4=None,
    stage0='4' * 64,
    uefi_esp='5' * 64,
    disk='7' * 64,
):
    files = {
        'payload': {'name': 'BOOT.BIN', 'bytes': 1, 'sha256': payload},
        'version': {'name': 'VERSION', 'bytes': 1, 'sha256': ver_file},
        'uni_xnu_efi': {'name': 'UniXNU.efi', 'bytes': 1, 'sha256': uefi},
        'stage0': {'name': 'stage0.bin', 'bytes': 1, 'sha256': stage0},
        'uefi_esp': {'name': 'uefi-esp.img', 'bytes': 1, 'sha256': uefi_esp},
    }
    if ext4 is not None:
        files['ext4_dxe'] = {'name': 'Ext4Dxe.efi', 'bytes': 1, 'sha256': ext4}
    if disk is not None:
        files['disk'] = {'name': 'disk.sparse', 'bytes': 1, 'sha256': disk}
    return {
        'version': version,
        'root_code_sha256': root_code,
        'files': files,
    }


class TransactionIdentityTests(unittest.TestCase):
    def test_bundle_identity_normalizes_hex_and_validates_files(self):
        m = _manifest(root_code='A' * 64, payload='B' * 64, ext4='6' * 64)
        ident = txn_mod.bundle_identity(m)
        self.assertEqual(ident['target_version'], '1.0.0')
        self.assertEqual(ident['target_root_code_sha256'], 'a' * 64)
        self.assertEqual(ident['files']['payload'], 'b' * 64)
        self.assertEqual(ident['files']['ext4_dxe'], '6' * 64)

        for bad in (
            None,
            {},
            {**_manifest(), 'version': ''},
            {**_manifest(), 'root_code_sha256': 'short'},
            {**_manifest(), 'files': None},
            {**_manifest(), 'files': []},
            {**_manifest(), 'files': {'payload': {'sha256': '1' * 64}}},
            {**_manifest(), 'files': {**_manifest()['files'], 'payload': {'sha256': 'zzzz'}}},
            {**_manifest(), 'files': {**_manifest()['files'], 'uni_xnu_efi': 'not-a-dict'}},
        ):
            with self.subTest(bad=bad):
                with self.assertRaises(ValueError):
                    txn_mod.bundle_identity(bad)

    def test_parse_update_txn_binds_all_managed_file_digests(self):
        m = _manifest(ext4='6' * 64)
        raw = txn_mod.make_update_txn('SYSTEM_COMMITTED', m, replace_system=True, previous_root_code='0' * 64)
        parsed = txn_mod.parse_update_txn(json.dumps(raw), m)
        self.assertEqual(parsed['state'], 'SYSTEM_COMMITTED')
        self.assertTrue(parsed['replace'])

        # COMPLETE returns None.
        done = txn_mod.make_update_txn('COMPLETE', m, replace_system=True)
        self.assertIsNone(txn_mod.parse_update_txn(json.dumps(done), m))

        # Same version & root_code_sha256 but ANY single file digest differs -> fail-closed ValueError.
        for role in ('payload', 'version', 'uni_xnu_efi', 'ext4_dxe', 'stage0', 'uefi_esp', 'disk'):
            other = json.loads(json.dumps(m))
            other['files'][role]['sha256'] = 'f' * 64
            with self.subTest(diff_role=role):
                with self.assertRaisesRegex(ValueError, 'another bundle'):
                    txn_mod.parse_update_txn(json.dumps(raw), other)

        # Missing/legacy bundle_sha256 or wrong bundle_sha256 -> fail-closed ValueError.
        legacy = {k: v for k, v in raw.items() if k != 'bundle_sha256'}
        with self.assertRaisesRegex(ValueError, 'another bundle'):
            txn_mod.parse_update_txn(json.dumps(legacy), m)
        bad_bsha = {**raw, 'bundle_sha256': '0' * 64}
        with self.assertRaisesRegex(ValueError, 'another bundle'):
            txn_mod.parse_update_txn(json.dumps(bad_bsha), m)

        # Missing/extra file role or invalid files type/digest -> fail-closed ValueError.
        for bad_txn in (
            {**raw, 'files': None},
            {**raw, 'files': {}},
            {**raw, 'files': {k: v for k, v in raw['files'].items() if k != 'payload'}},
            {**raw, 'files': {**raw['files'], 'extra': '9' * 64}},
            {**raw, 'files': {**raw['files'], 'payload': 'not-hex'}},
            {**raw, 'files': {**raw['files'], 'payload': 123}},
            {**raw, 'replace': 'true'},
            {**raw, 'schema': True},
            {**raw, 'schema': 2},
            {**raw, 'state': 'UNKNOWN'},
            {**raw, 'target_version': '2.0.0'},
            {**raw, 'target_root_code_sha256': 'f' * 64},
        ):
            with self.subTest(bad_txn=bad_txn):
                with self.assertRaises(ValueError):
                    txn_mod.parse_update_txn(json.dumps(bad_txn), m)

        with self.assertRaisesRegex(ValueError, 'Unreadable'):
            txn_mod.parse_update_txn('{bad json', m)

    def test_decide_update_matrix(self):
        old_code = '0' * 64
        new_code = 'a' * 64
        m = _manifest(root_code=new_code)

        # 1. No txn: same system, no reinstall -> no replace, keep prev.
        d = txn_mod.decide_update(system_differs=False, installed_root_code=new_code, target_root_code=new_code)
        self.assertEqual((d.replace_system, d.drop_prev, d.is_resuming, d.resume_state, d.skip_prepare_write),
                         (False, False, False, None, False))

        # 2. No txn: cross-version or system differs or reinstall -> replace + drop_prev.
        for differs, inst_code, reinstall in (
            (True, new_code, False),
            (False, old_code, False),
            (False, None, False),
            (False, new_code, True),
        ):
            with self.subTest(differs=differs, inst_code=inst_code, reinstall=reinstall):
                d = txn_mod.decide_update(
                    system_differs=differs, installed_root_code=inst_code,
                    target_root_code=new_code, reinstall_system=reinstall,
                )
                self.assertTrue(d.replace_system)
                self.assertTrue(d.drop_prev)
                self.assertFalse(d.is_resuming)
                self.assertFalse(d.skip_prepare_write)

        # 3. PREPARED txn:
        #    - replace=True, matching target, not reinstall_system, not system_differs:
        #      target APFS volumes are already committed; skip duplicate write and advance to SYSTEM_COMMITTED.
        prep_rep = txn_mod.make_update_txn('PREPARED', m, replace_system=True)
        d = txn_mod.decide_update(system_differs=False, installed_root_code=old_code,
                                  target_root_code=new_code, txn=prep_rep)
        self.assertEqual((d.replace_system, d.drop_prev, d.is_resuming, d.resume_state, d.skip_prepare_write),
                         (False, True, True, 'PREPARED', True))

        #    - replace=True with system_differs=True (interrupted before copy.sparse committed): must replace.
        d = txn_mod.decide_update(system_differs=True, installed_root_code=old_code,
                                  target_root_code=new_code, txn=prep_rep)
        self.assertEqual((d.replace_system, d.drop_prev, d.is_resuming, d.resume_state, d.skip_prepare_write),
                         (True, True, True, 'PREPARED', False))

        #    - replace=True with reinstall_system=True: must honor explicit reinstall.
        d = txn_mod.decide_update(system_differs=False, installed_root_code=old_code,
                                  target_root_code=new_code, reinstall_system=True, txn=prep_rep)
        self.assertEqual((d.replace_system, d.drop_prev, d.is_resuming, d.resume_state, d.skip_prepare_write),
                         (True, True, True, 'PREPARED', False))

        #    - replace=True with mismatched txn target_root_code_sha256: must NOT skip replace.
        other_m = _manifest(root_code=old_code)
        prep_other = txn_mod.make_update_txn('PREPARED', other_m, replace_system=True)
        d = txn_mod.decide_update(system_differs=False, installed_root_code=old_code,
                                  target_root_code=new_code, txn=prep_other)
        self.assertEqual((d.replace_system, d.drop_prev, d.is_resuming, d.resume_state, d.skip_prepare_write),
                         (True, True, True, 'PREPARED', False))

        prep_same = txn_mod.make_update_txn('PREPARED', m, replace_system=False)
        d = txn_mod.decide_update(system_differs=False, installed_root_code=new_code,
                                  target_root_code=new_code, txn=prep_same)
        self.assertEqual((d.replace_system, d.drop_prev, d.is_resuming, d.skip_prepare_write),
                         (False, False, True, False))

        # 4. Post-commit states (SYSTEM_COMMITTED / ESP_COMMITTED / ESP_UPDATED / BOOT_A_UPDATED):
        #    cross-version resume with APFS already committed (not system_differs) MUST skip APFS write
        #    while preserving drop_prev from txn['replace'].
        for state in ('SYSTEM_COMMITTED', 'ESP_COMMITTED', 'ESP_UPDATED', 'BOOT_A_UPDATED'):
            for orig_replace in (True, False):
                txn = txn_mod.make_update_txn(state, m, replace_system=orig_replace)
                with self.subTest(state=state, orig_replace=orig_replace):
                    d = txn_mod.decide_update(
                        system_differs=False, installed_root_code=old_code,
                        target_root_code=new_code, txn=txn,
                    )
                    self.assertEqual(
                        (d.replace_system, d.drop_prev, d.is_resuming, d.resume_state, d.skip_prepare_write),
                        (False, orig_replace, True, state, True),
                    )
                    # Unexpected system_differs=True fails closed unless --reinstall-system is passed.
                    with self.assertRaisesRegex(ValueError, state):
                        txn_mod.decide_update(
                            system_differs=True, installed_root_code=old_code,
                            target_root_code=new_code, txn=txn,
                        )
                    repaired = txn_mod.decide_update(
                        system_differs=True, installed_root_code=old_code,
                        target_root_code=new_code, reinstall_system=True, txn=txn,
                    )
                    self.assertTrue(repaired.replace_system)
                    self.assertTrue(repaired.drop_prev)
                    self.assertTrue(repaired.skip_prepare_write)


class RecoveryRollbackTests(unittest.TestCase):
    class _FakeEsp:
        def __init__(self):
            self.device = '/dev/fake-esp'
            self.removed = []

        def remove(self, paths):
            self.removed.extend(paths)

    class _FakeChannel:
        def __init__(self):
            self.commands = []

        def run(self, cmd):
            self.commands.append(cmd)

    def test_rollback_update_esp_distinguishes_all_three_states(self):
        # 1. drop_prev=True keeps ESP files for the replaced system.
        esp = self._FakeEsp()
        ch = self._FakeChannel()
        installed = []
        res = rec_mod.rollback_update_esp(
            esp=esp,
            install_files=lambda files, dev: installed.append((files, dev)),
            backed_up=[(Path('/tmp/BOOT.BIN'), 'EFI/DARWIN/BOOT.BIN')],
            drop_prev=True,
            clear_txn=True,
            channel=ch,
            clear_sdam=True,
        )
        self.assertEqual(installed, [])
        self.assertEqual(esp.removed, [txn_mod.UPDATE_TXN])
        self.assertEqual(ch.commands, ['installer-device clear-sdam-guard'])
        self.assertFalse(res.restored_esp)
        self.assertEqual(res.restored_paths, ())
        self.assertTrue(res.skipped_for_new_system)

        # 2. drop_prev=False with backed_up restores those files.
        esp = self._FakeEsp()
        installed = []
        backed = [(Path('/tmp/BOOT.BIN'), 'EFI/DARWIN/BOOT.BIN'), (Path('/tmp/VERSION'), 'EFI/DARWIN/VERSION')]
        res = rec_mod.rollback_update_esp(
            esp=esp,
            install_files=lambda files, dev: installed.append((files, dev)),
            backed_up=backed,
            drop_prev=False,
            clear_txn=True,
        )
        self.assertEqual(installed, [(backed, '/dev/fake-esp')])
        self.assertEqual(esp.removed, [txn_mod.UPDATE_TXN])
        self.assertTrue(res.restored_esp)
        self.assertEqual(res.restored_paths, ('EFI/DARWIN/BOOT.BIN', 'EFI/DARWIN/VERSION'))
        self.assertFalse(res.skipped_for_new_system)

        # 3. drop_prev=False with empty backed_up does NOT claim ESP restoration.
        esp = self._FakeEsp()
        installed = []
        res = rec_mod.rollback_update_esp(
            esp=esp,
            install_files=lambda files, dev: installed.append((files, dev)),
            backed_up=[],
            drop_prev=False,
            clear_txn=True,
        )
        self.assertEqual(installed, [])
        self.assertEqual(esp.removed, [txn_mod.UPDATE_TXN])
        self.assertFalse(res.restored_esp)
        self.assertEqual(res.restored_paths, ())
        self.assertFalse(res.skipped_for_new_system)


if __name__ == '__main__':
    unittest.main()
