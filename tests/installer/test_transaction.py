# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1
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
        #      - Case A: valid (pre_xid, target_xid) + checkpoint block/sha256 matching live
        #        checkpoint proves commit succeeded -> skip duplicate APFS write and advance.
        cp_block = 108
        cp_sha = 'c' * 64
        prep_rep = txn_mod.make_update_txn(
            'PREPARED', m, replace_system=True, pre_xid=7, target_xid=8,
            target_checkpoint_block=cp_block, target_checkpoint_sha256=cp_sha.upper(),
        )
        self.assertEqual((prep_rep['pre_xid'], prep_rep['target_xid']), (7, 8))
        self.assertEqual((prep_rep['target_checkpoint_block'], prep_rep['target_checkpoint_sha256']),
                         (cp_block, cp_sha))
        d = txn_mod.decide_update(
            system_differs=False, installed_root_code=old_code,
            target_root_code=new_code, txn=prep_rep, current_xid=8,
            current_checkpoint_block=cp_block, current_checkpoint_sha256=cp_sha,
        )
        self.assertEqual((d.replace_system, d.drop_prev, d.is_resuming, d.resume_state, d.skip_prepare_write),
                         (False, True, True, 'PREPARED', True))
        #      - Case A2: case-insensitive live sha256 match succeeds.
        d = txn_mod.decide_update(
            system_differs=False, installed_root_code=old_code,
            target_root_code=new_code, txn=prep_rep, current_xid=8,
            current_checkpoint_block=cp_block, current_checkpoint_sha256=cp_sha.upper(),
        )
        self.assertEqual(d.system_action, txn_mod.SystemAction.ALREADY_COMMITTED)
        #      - Case A3: live_xid == target_xid with mismatched/missing checkpoint block or sha256
        #        (e.g. another APFS txn bumped XID to target_xid) -> fail closed.
        for bad_block, bad_sha in (
            (None, None),
            (cp_block, None),
            (None, cp_sha),
            (cp_block + 1, cp_sha),
            (cp_block, 'd' * 64),
            (True, cp_sha),
            (0, cp_sha),
            (cp_block, 'not-hex'),
        ):
            with self.subTest(bad_block=bad_block, bad_sha=bad_sha):
                with self.assertRaisesRegex(ValueError, '--reinstall-system'):
                    txn_mod.decide_update(
                        system_differs=False, installed_root_code=old_code,
                        target_root_code=new_code, txn=prep_rep, current_xid=8,
                        current_checkpoint_block=bad_block, current_checkpoint_sha256=bad_sha,
                    )
        #      - Case A4: legacy PREPARED with XIDs only (no checkpoint proof) and live_xid == target_xid
        #        when UUIDs match -> fail closed.
        prep_xid_only = txn_mod.make_update_txn('PREPARED', m, replace_system=True, pre_xid=7, target_xid=8)
        with self.assertRaisesRegex(ValueError, 'checkpoint block'):
            txn_mod.decide_update(
                system_differs=False, installed_root_code=old_code,
                target_root_code=new_code, txn=prep_xid_only, current_xid=8,
                current_checkpoint_block=cp_block, current_checkpoint_sha256=cp_sha,
            )

        #      - Case B: valid (pre_xid, target_xid) and current_xid == pre_xid proves commit did
        #        NOT happen -> MUST re-execute APFS replacement even when volume UUIDs match!
        d = txn_mod.decide_update(system_differs=False, installed_root_code=old_code,
                                  target_root_code=new_code, txn=prep_rep, current_xid=7)
        self.assertEqual((d.replace_system, d.drop_prev, d.is_resuming, d.resume_state, d.skip_prepare_write),
                         (True, True, True, 'PREPARED', False))

        #      - Case C1: legacy PREPARED missing pre_xid/target_xid when UUIDs match -> fail closed.
        prep_legacy = txn_mod.make_update_txn('PREPARED', m, replace_system=True)
        self.assertNotIn('pre_xid', prep_legacy)
        self.assertNotIn('target_xid', prep_legacy)
        for xid in (None, 7, 8):
            with self.subTest(legacy_xid=xid):
                with self.assertRaisesRegex(ValueError, '--reinstall-system'):
                    txn_mod.decide_update(system_differs=False, installed_root_code=old_code,
                                          target_root_code=new_code, txn=prep_legacy, current_xid=xid)

        #      - Case C2: unexpected/missing/invalid current_xid when UUIDs match -> fail closed.
        for bad_live_xid in (None, 0, 6, 9, True, -1, '8'):
            with self.subTest(bad_live_xid=bad_live_xid):
                with self.assertRaisesRegex(ValueError, '--reinstall-system'):
                    txn_mod.decide_update(system_differs=False, installed_root_code=old_code,
                                          target_root_code=new_code, txn=prep_rep, current_xid=bad_live_xid)

        #    - replace=True with system_differs=True:
        #      - current_xid == pre_xid -> proved NOT committed; must replace.
        d = txn_mod.decide_update(system_differs=True, installed_root_code=old_code,
                                  target_root_code=new_code, txn=prep_rep, current_xid=7)
        self.assertEqual((d.replace_system, d.drop_prev, d.is_resuming, d.resume_state, d.skip_prepare_write),
                         (True, True, True, 'PREPARED', False))
        #      - legacy txn missing xids -> old UUIDs visibly on disk; safe to replace.
        d = txn_mod.decide_update(system_differs=True, installed_root_code=old_code,
                                  target_root_code=new_code, txn=prep_legacy, current_xid=7)
        self.assertEqual((d.replace_system, d.drop_prev, d.is_resuming, d.resume_state, d.skip_prepare_write),
                         (True, True, True, 'PREPARED', False))
        #      - recorded xids with current_xid != pre_xid -> contradictory/unexpected; fail closed.
        for bad_live_xid in (None, 6, 8, 9, False):
            with self.subTest(differs_bad_xid=bad_live_xid):
                with self.assertRaisesRegex(ValueError, '--reinstall-system'):
                    txn_mod.decide_update(system_differs=True, installed_root_code=old_code,
                                          target_root_code=new_code, txn=prep_rep, current_xid=bad_live_xid)

        #    - replace=True with reinstall_system=True overrides fail-closed and forces replacement.
        for txn_case, live_xid in ((prep_rep, 8), (prep_rep, 9), (prep_rep, None), (prep_legacy, 7)):
            with self.subTest(reinstall_override=txn_case.get('pre_xid'), live_xid=live_xid):
                d = txn_mod.decide_update(system_differs=False, installed_root_code=old_code,
                                          target_root_code=new_code, reinstall_system=True,
                                          txn=txn_case, current_xid=live_xid)
                self.assertEqual((d.replace_system, d.drop_prev, d.is_resuming, d.resume_state, d.skip_prepare_write),
                                 (True, True, True, 'PREPARED', False))

        #    - replace=True with mismatched txn target_root_code_sha256: must NOT skip replace.
        other_m = _manifest(root_code=old_code)
        prep_other = txn_mod.make_update_txn('PREPARED', other_m, replace_system=True, pre_xid=7, target_xid=8)
        d = txn_mod.decide_update(system_differs=False, installed_root_code=old_code,
                                  target_root_code=new_code, txn=prep_other, current_xid=8)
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
                    # With recorded xids and checkpoint proof:
                    # - exact target_xid with matching checkpoint succeeds;
                    # - exact target_xid with missing, partial, or mismatched checkpoint fails closed;
                    # - higher xid (booted since commit) succeeds regardless of checkpoint;
                    # - lower xid (pre_xid) fails closed unless --reinstall-system is passed.
                    txn_xid = txn_mod.make_update_txn(
                        state, m, replace_system=orig_replace, pre_xid=7, target_xid=8,
                        target_checkpoint_block=cp_block, target_checkpoint_sha256=cp_sha,
                    )
                    d_ok = txn_mod.decide_update(
                        system_differs=False, installed_root_code=old_code,
                        target_root_code=new_code, txn=txn_xid, current_xid=8,
                        current_checkpoint_block=cp_block, current_checkpoint_sha256=cp_sha,
                    )
                    self.assertEqual(
                        (d_ok.replace_system, d_ok.drop_prev, d_ok.is_resuming, d_ok.resume_state, d_ok.skip_prepare_write),
                        (False, orig_replace, True, state, True),
                    )
                    d_booted = txn_mod.decide_update(
                        system_differs=False, installed_root_code=old_code,
                        target_root_code=new_code, txn=txn_xid, current_xid=12,
                        current_checkpoint_block=cp_block + 4, current_checkpoint_sha256='e' * 64,
                    )
                    self.assertEqual(
                        (d_booted.replace_system, d_booted.drop_prev, d_booted.is_resuming, d_booted.resume_state, d_booted.skip_prepare_write),
                        (False, orig_replace, True, state, True),
                    )
                    for bad_block, bad_sha in (
                        (None, None),
                        (cp_block + 1, cp_sha),
                        (cp_block, 'd' * 64),
                        (cp_block, None),
                        (None, cp_sha),
                    ):
                        with self.assertRaisesRegex(ValueError, state):
                            txn_mod.decide_update(
                                system_differs=False, installed_root_code=old_code,
                                target_root_code=new_code, txn=txn_xid, current_xid=8,
                                current_checkpoint_block=bad_block, current_checkpoint_sha256=bad_sha,
                            )
                    for bad_xid in (None, 0, 7, 6, False):
                        with self.assertRaisesRegex(ValueError, state):
                            txn_mod.decide_update(
                                system_differs=False, installed_root_code=old_code,
                                target_root_code=new_code, txn=txn_xid, current_xid=bad_xid,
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
                    self.assertEqual(repaired.system_action, txn_mod.SystemAction.REPLACE)
                    self.assertTrue(repaired.replace_system)
                    self.assertTrue(repaired.drop_prev)
                    self.assertFalse(repaired.skip_prepare_write)
                    repaired_same = txn_mod.decide_update(
                        system_differs=False, installed_root_code=old_code,
                        target_root_code=new_code, reinstall_system=True, txn=txn_xid,
                        current_xid=7,
                    )
                    self.assertEqual(repaired_same.system_action, txn_mod.SystemAction.REPLACE)
                    self.assertTrue(repaired_same.replace_system)
                    self.assertTrue(repaired_same.drop_prev)
                    self.assertFalse(repaired_same.skip_prepare_write)

    def test_update_decision_invariants(self):
        # Derived properties follow the four orthogonal stored fields.
        d_keep = txn_mod.UpdateDecision(
            system_action=txn_mod.SystemAction.KEEP, drop_prev=False,
            resume_state=None, skip_prepare_write=False,
        )
        self.assertFalse(d_keep.replace_system)
        self.assertFalse(d_keep.is_resuming)
        d_rep = txn_mod.UpdateDecision(
            system_action=txn_mod.SystemAction.REPLACE, drop_prev=True,
            resume_state='PREPARED', skip_prepare_write=False,
        )
        self.assertTrue(d_rep.replace_system)
        self.assertTrue(d_rep.is_resuming)
        d_done = txn_mod.UpdateDecision(
            system_action=txn_mod.SystemAction.ALREADY_COMMITTED, drop_prev=True,
            resume_state='SYSTEM_COMMITTED', skip_prepare_write=True,
        )
        self.assertFalse(d_done.replace_system)
        self.assertTrue(d_done.is_resuming)
        self.assertEqual(
            set(txn_mod.UpdateDecision.__dataclass_fields__),
            {'system_action', 'drop_prev', 'resume_state', 'skip_prepare_write'},
        )

        for bad_kwargs in (
            dict(system_action='replace', drop_prev=True,
                 resume_state=None, skip_prepare_write=False),
            dict(system_action=txn_mod.SystemAction.REPLACE, drop_prev=False,
                 resume_state=None, skip_prepare_write=False),
            dict(system_action=txn_mod.SystemAction.REPLACE, drop_prev=True,
                 resume_state='SYSTEM_COMMITTED', skip_prepare_write=True),
            dict(system_action=txn_mod.SystemAction.ALREADY_COMMITTED, drop_prev=False,
                 resume_state=None, skip_prepare_write=True),
            dict(system_action=txn_mod.SystemAction.ALREADY_COMMITTED, drop_prev=False,
                 resume_state='SYSTEM_COMMITTED', skip_prepare_write=False),
        ):
            with self.subTest(bad_kwargs=bad_kwargs):
                with self.assertRaises(ValueError):
                    txn_mod.UpdateDecision(**bad_kwargs)

    def test_update_txn_original_esp_validation(self):
        m = _manifest()
        orig = {
            'EFI/DARWIN/BOOT.BIN': 'A' * 64,
            'EFI/DARWIN/VERSION': 'b' * 64,
            'EFI/UniXNU/Ext4Dxe.efi': None,
        }
        raw = txn_mod.make_update_txn('PREPARED', m, replace_system=False, original_esp=orig)
        parsed = txn_mod.parse_update_txn(json.dumps(raw), m)
        self.assertEqual(parsed['original_esp'], {
            'EFI/DARWIN/BOOT.BIN': 'a' * 64,
            'EFI/DARWIN/VERSION': 'b' * 64,
            'EFI/UniXNU/Ext4Dxe.efi': None,
        })
        legacy = txn_mod.make_update_txn('PREPARED', m, replace_system=False)
        parsed_legacy = txn_mod.parse_update_txn(json.dumps(legacy), m)
        self.assertNotIn('original_esp', parsed_legacy)

        for bad_orig in (
            None,
            {},
            [],
            'not-a-dict',
            {'/EFI/DARWIN/BOOT.BIN': 'a' * 64},
            {'EFI/../BOOT.BIN': 'a' * 64},
            {'EFI\\DARWIN\\BOOT.BIN': 'a' * 64},
            {'EFI/DARWIN/\x00BOOT.BIN': 'a' * 64},
            {'EFI/DARWIN/BOOT.BIN': 'short'},
            {'EFI/DARWIN/BOOT.BIN': 123},
            {'': 'a' * 64},
        ):
            with self.subTest(bad_orig=bad_orig):
                if bad_orig is not None:
                    with self.assertRaises(ValueError):
                        txn_mod.make_update_txn('PREPARED', m, replace_system=False, original_esp=bad_orig)
                with self.assertRaisesRegex(ValueError, 'original_esp'):
                    txn_mod.parse_update_txn(json.dumps({**legacy, 'original_esp': bad_orig}), m)

    def test_update_txn_xid_validation(self):
        m = _manifest()
        valid = txn_mod.make_update_txn('PREPARED', m, replace_system=True, pre_xid=7, target_xid=8)
        parsed = txn_mod.parse_update_txn(json.dumps(valid), m)
        self.assertEqual((parsed['pre_xid'], parsed['target_xid']), (7, 8))

        # Legacy txn without xid fields still parses cleanly.
        legacy = txn_mod.make_update_txn('PREPARED', m, replace_system=True)
        parsed_legacy = txn_mod.parse_update_txn(json.dumps(legacy), m)
        self.assertNotIn('pre_xid', parsed_legacy)
        self.assertNotIn('target_xid', parsed_legacy)

        bad_pairs = (
            (0, 1),
            (0, 8),
            (7, None),
            (None, 8),
            (8, 8),
            (9, 8),
            (-1, 8),
            (True, 8),
            (7, True),
            ('7', 8),
            (7, '8'),
            (7.0, 8),
            (7, 8.0),
        )
        for pre, target in bad_pairs:
            with self.subTest(make_pair=(pre, target)):
                with self.assertRaises(ValueError):
                    txn_mod.make_update_txn('PREPARED', m, replace_system=True, pre_xid=pre, target_xid=target)

        bad_dicts = (
            {**legacy, 'pre_xid': 0, 'target_xid': 1},
            {**legacy, 'pre_xid': 0},
            {**legacy, 'pre_xid': 7},
            {**legacy, 'target_xid': 8},
            {**legacy, 'pre_xid': None, 'target_xid': None},
            {**legacy, 'pre_xid': 8, 'target_xid': 8},
            {**legacy, 'pre_xid': 9, 'target_xid': 8},
            {**legacy, 'pre_xid': -1, 'target_xid': 8},
            {**legacy, 'pre_xid': True, 'target_xid': 8},
            {**legacy, 'pre_xid': 7, 'target_xid': False},
            {**legacy, 'pre_xid': '7', 'target_xid': 8},
            {**legacy, 'pre_xid': 7, 'target_xid': 8.5},
        )
        for bad in bad_dicts:
            with self.subTest(bad_txn=bad):
                with self.assertRaisesRegex(ValueError, 'xid'):
                    txn_mod.parse_update_txn(json.dumps(bad), m)
                with self.assertRaisesRegex(ValueError, 'xid'):
                    txn_mod.decide_update(
                        system_differs=False, installed_root_code='0' * 64,
                        target_root_code=m['root_code_sha256'], txn=bad, current_xid=8,
                    )

    def test_update_txn_checkpoint_proof_validation(self):
        m = _manifest()
        sha_upper = 'AB' * 32
        sha_lower = sha_upper.lower()
        valid = txn_mod.make_update_txn(
            'PREPARED', m, replace_system=True, pre_xid=7, target_xid=8,
            target_checkpoint_block=108, target_checkpoint_sha256=sha_upper,
        )
        parsed = txn_mod.parse_update_txn(json.dumps(valid), m)
        self.assertEqual(parsed['target_checkpoint_block'], 108)
        self.assertEqual(parsed['target_checkpoint_sha256'], sha_lower)

        # Legacy txns with XIDs only or without XIDs parse cleanly.
        legacy_xid = txn_mod.make_update_txn('PREPARED', m, replace_system=True, pre_xid=7, target_xid=8)
        parsed_xid = txn_mod.parse_update_txn(json.dumps(legacy_xid), m)
        self.assertNotIn('target_checkpoint_block', parsed_xid)
        self.assertNotIn('target_checkpoint_sha256', parsed_xid)
        legacy = txn_mod.make_update_txn('PREPARED', m, replace_system=True)
        parsed_legacy = txn_mod.parse_update_txn(json.dumps(legacy), m)
        self.assertNotIn('target_checkpoint_block', parsed_legacy)
        self.assertNotIn('target_checkpoint_sha256', parsed_legacy)

        bad_cases = (
            (7, 8, 108, None),
            (7, 8, None, sha_lower),
            (None, None, 108, sha_lower),
            (7, 8, 0, sha_lower),
            (7, 8, -1, sha_lower),
            (7, 8, True, sha_lower),
            (7, 8, False, sha_lower),
            (7, 8, 108.0, sha_lower),
            (7, 8, '108', sha_lower),
            (7, 8, 108, 'not-hex'),
            (7, 8, 108, 'a' * 63),
            (7, 8, 108, 12345),
        )
        for pre, target, block, digest in bad_cases:
            with self.subTest(make_case=(pre, target, block, digest)):
                with self.assertRaisesRegex(ValueError, 'checkpoint'):
                    txn_mod.make_update_txn(
                        'PREPARED', m, replace_system=True, pre_xid=pre, target_xid=target,
                        target_checkpoint_block=block, target_checkpoint_sha256=digest,
                    )

        bad_dicts = (
            {**legacy_xid, 'target_checkpoint_block': 108},
            {**legacy_xid, 'target_checkpoint_sha256': sha_lower},
            {**legacy_xid, 'target_checkpoint_block': None, 'target_checkpoint_sha256': None},
            {**legacy, 'target_checkpoint_block': 108, 'target_checkpoint_sha256': sha_lower},
            {**legacy_xid, 'target_checkpoint_block': 0, 'target_checkpoint_sha256': sha_lower},
            {**legacy_xid, 'target_checkpoint_block': True, 'target_checkpoint_sha256': sha_lower},
            {**legacy_xid, 'target_checkpoint_block': 108.5, 'target_checkpoint_sha256': sha_lower},
            {**legacy_xid, 'target_checkpoint_block': 108, 'target_checkpoint_sha256': 'zzzz'},
        )
        for bad in bad_dicts:
            with self.subTest(bad_txn=bad):
                with self.assertRaisesRegex(ValueError, 'checkpoint'):
                    txn_mod.parse_update_txn(json.dumps(bad), m)
                with self.assertRaisesRegex(ValueError, 'checkpoint'):
                    txn_mod.decide_update(
                        system_differs=False, installed_root_code='0' * 64,
                        target_root_code=m['root_code_sha256'], txn=bad, current_xid=8,
                    )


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

        # 4. Resuming legacy txn without original_esp does NOT restore or clear UPDATE.TXN.
        esp = self._FakeEsp()
        ch = self._FakeChannel()
        installed = []
        res = rec_mod.rollback_update_esp(
            esp=esp,
            install_files=lambda files, dev: installed.append((files, dev)),
            backed_up=[(Path('/tmp/BOOT.BIN'), 'EFI/DARWIN/BOOT.BIN')],
            drop_prev=False,
            clear_txn=True,
            channel=ch,
            clear_sdam=True,
            original_esp=None,
            is_resuming=True,
        )
        self.assertEqual(installed, [])
        self.assertEqual(esp.removed, [])
        self.assertEqual(ch.commands, ['installer-device clear-sdam-guard'])
        self.assertFalse(res.restored_esp)
        self.assertFalse(res.complete)
        self.assertFalse(res.skipped_for_new_system)

        # 5. Removing only newly-created ESP files marks rollback complete and restored_esp=True.
        import contextlib

        class _LiveEsp:
            def __init__(self, files):
                self.device = '/dev/fake-esp'
                self.mountpoint = '/run/esp'
                self.files = dict(files)
                self.removed = []
                self.channel = self

            @contextlib.contextmanager
            def mount_ro(self):
                yield self

            @contextlib.contextmanager
            def mount_rw(self):
                yield self

            def exists(self, rel):
                return rel in self.files

            def run(self, cmd):
                path = cmd.split()[1].strip("'")
                rel = path.removeprefix(self.mountpoint + '/')
                return self.files[rel] + '  ' + path

            def remove(self, rels, *, mount=True, verify=False):
                for rel in rels:
                    self.removed.append(rel)
                    self.files.pop(rel, None)

        live_esp = _LiveEsp({'EFI/UniXNU/Ext4Dxe.efi': 'e' * 64})
        installed = []
        res = rec_mod.rollback_update_esp(
            esp=live_esp,
            install_files=lambda files, dev: installed.append((files, dev)),
            backed_up=[],
            drop_prev=False,
            clear_txn=True,
            original_esp={'EFI/UniXNU/Ext4Dxe.efi': None},
            is_resuming=True,
        )
        self.assertEqual(installed, [])
        self.assertEqual(live_esp.removed, ['EFI/UniXNU/Ext4Dxe.efi', txn_mod.UPDATE_TXN])
        self.assertTrue(res.complete)
        self.assertTrue(res.restored_esp)
        self.assertEqual(res.restored_paths, ())
        self.assertEqual(res.removed_paths, ('EFI/UniXNU/Ext4Dxe.efi',))
        self.assertFalse(res.skipped_for_new_system)


if __name__ == '__main__':
    unittest.main()
