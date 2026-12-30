# SPDX-License-Identifier: BSD-2-Clause-Patent
# Copyright (c) 2026 yzddMr6 and contributors. All rights reserved.
"""The security hooks' type check (tools/build-support/kc/check_hook_types.py) on a made-up policy."""
import contextlib
import importlib.util
import io
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

TOOL = Path(__file__).resolve().parents[2] / 'tools/build-support/kc/check_hook_types.py'
sys.path.insert(0, str(TOOL.parent))
spec = importlib.util.spec_from_file_location('check_hook_types', TOOL)
check_hook_types = importlib.util.module_from_spec(spec)
spec.loader.exec_module(check_hook_types)

HOOKS = 24
HEADER = ''.join(f'typedef int mpo_h{i}_t(\n\tkauth_cred_t cred, /* a (comment) */\n\tstruct s{i} value\n\t);\n' for i in range(HOOKS)) + (
    'typedef void mpo_reserved_hook_t(void);\nstruct mac_policy_ops {\n' +
    ''.join(f'\tmpo_h{i}_t *mpo_h{i};\n' if i != 5 else '\tmpo_reserved_hook_t *mpo_reserved05;\n' for i in range(HOOKS)) + '\n};\n')
TABLE, CONF = 0x1000, 0x2000


def collection(changed=None, count=HOOKS):
    """An extension whose policy fills the first count hooks; `changed` is signed with another type."""
    kinds = [check_hook_types.discriminator('FiP' + f'{len(str(i)) + 1}s{i}E') for i in range(count)]
    if changed is not None:
        kinds[changed] ^= 1
    sites = [(TABLE + 8 * i, 0, 0x9000, True, kind, False, 0) for i, kind in enumerate(kinds)] + [(CONF, 0, TABLE, False, 0, False, 0)]
    return mock.Mock(entries=['com.apple.kernel', 'org.example.policy'], chained_sites=lambda: sites,
                     macho=lambda name: {'segments': [{'name': '__DATA_CONST', 'va': TABLE, 'size': 0x2000}]})


class Hooks(unittest.TestCase):
    def check_types(self, kc):
        with tempfile.TemporaryDirectory() as work, mock.patch.object(check_hook_types.fileset_kc, 'Kernelcache', return_value=kc):
            header = Path(work, 'mac_policy.h')
            header.write_text(HEADER)
            out = io.StringIO()
            with mock.patch.object(sys, 'argv', ['check_hook_types.py', str(header), str(header)]), contextlib.redirect_stdout(out):
                check_hook_types.main()
            return out.getvalue()

    def test_matching_types_pass_and_uncalled_hooks_are_listed(self):
        self.assertEqual(self.check_types(collection()), 'org.example.policy: 24 security hooks; this kernel never calls 5\n')

    def test_a_changed_type_is_refused(self):
        with self.assertRaisesRegex(SystemExit, r'org\.example\.policy: hook 7 mpo_h7 is signed 0x[0-9a-f]{4}'):
            self.check_types(collection(changed=7))

    def test_four_populated_hooks_with_one_mismatch_are_refused(self):
        with self.assertRaisesRegex(SystemExit, r'org\.example\.policy: hook 2 mpo_h2 is signed'):
            self.check_types(collection(changed=2, count=4))

    def test_three_populated_hooks_are_too_sparse(self):
        self.assertEqual(self.check_types(collection(count=3)), '')

    def test_encoding(self):
        self.assertEqual([check_hook_types.encoded(k) for k in ('void', 'const struct cs_blob *', 'struct vnode', 'vnode_t', 'user_addr_t')],
                         ['v', 'P', '5vnode', 'P', 'i'])


if __name__ == '__main__':
    unittest.main()
