# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1
"""Contract test: pianoPerformSwitch rolls back PianoBootMailbox if kAERestart fails."""
from pathlib import Path
import re
import unittest

REPO = Path(__file__).resolve().parents[3]
BOOT_SWITCH = REPO / 'userland/menubar/BootSwitch.m'
MAIN_M = REPO / 'userland/menubar/main.m'


def extract_function(source: str, signature_prefix: str) -> str:
    start = source.index(signature_prefix)
    brace = source.index('{', start)
    depth = 0
    for idx in range(brace, len(source)):
        ch = source[idx]
        if ch == '{':
            depth += 1
        elif ch == '}':
            depth -= 1
            if depth == 0:
                return source[start:idx + 1]
    raise AssertionError(f'Unclosed function body for {signature_prefix}')


class BootSwitchRollbackTest(unittest.TestCase):
    def test_restart_failure_rolls_back_mailbox_and_reports_rollback_error(self):
        src = BOOT_SWITCH.read_text(encoding='utf-8')
        fn = extract_function(src, 'BOOL pianoPerformSwitch(')

        # svc must stay retained across sendLoginWindowRestart() so rollback can reuse it.
        restart_call = fn.index('sendLoginWindowRestart()')
        first_set = fn.index('IORegistryEntrySetCFProperties(svc,')
        self.assertLess(first_set, restart_call)

        before_restart = fn[first_set:restart_call]
        # Release before sendLoginWindowRestart is only valid inside the kr != KERN_SUCCESS error branch.
        self.assertEqual(before_restart.count('IOObjectRelease(svc);'), 1)
        kr_block = extract_function(before_restart, 'if (kr != KERN_SUCCESS)')
        self.assertIn('IOObjectRelease(svc);', kr_block)
        self.assertIn('return NO;', kr_block)

        after_restart = fn[restart_call:]
        # Rollback writes request-next=none to svc before releasing it on the restart failure path.
        err_block = extract_function(after_restart, 'if (err != noErr)')
        self.assertIn('return NO;', err_block)
        self.assertIn('@"request-next": @"none"', err_block)
        rollback_set = err_block.index('IORegistryEntrySetCFProperties(svc,')
        rollback_rel = err_block.index('IOObjectRelease(svc);')
        self.assertLess(rollback_set, rollback_rel)

        # If rollback fails, errorOut must warn that the mailbox may still be armed.
        self.assertIn('rkr == KERN_SUCCESS', err_block)
        self.assertIn('rolled back to none', err_block)
        self.assertIn('failed to roll back request-next to none', err_block)
        self.assertIn('may still be armed', err_block)

        # Success path releases svc before returning YES.
        tail = after_restart[after_restart.index(err_block) + len(err_block):]
        self.assertRegex(tail, r'IOObjectRelease\(svc\);\s*return\s+YES;')

    def test_balanced_release_after_service_lookup(self):
        src = BOOT_SWITCH.read_text(encoding='utf-8')
        fn = extract_function(src, 'BOOL pianoPerformSwitch(')
        svc_lookup = fn.index('if (!svc)')
        body = fn[svc_lookup:]
        # Every return after a successful IOServiceGetMatchingService must be preceded by IOObjectRelease(svc).
        returns = list(re.finditer(r'\breturn\s+(?:YES|NO)\s*;', body))
        self.assertEqual(len(returns), 4)  # !svc, kr fail, restart fail, success
        for ret in returns[1:]:
            preceding = body[:ret.start()]
            self.assertIn('IOObjectRelease(svc);', preceding)
        self.assertEqual(body.count('IOObjectRelease(svc);'), 3)

    def test_confirm_and_switch_refreshes_popover_on_failure(self):
        src = MAIN_M.read_text(encoding='utf-8')
        fn = extract_function(src, '- (void)confirmAndSwitchTo:')
        fail_branch = re.search(
            r'if\s*\(\s*!pianoPerformSwitch\(target,\s*YES,\s*&err\)\s*\)\s*\{(.*?)\}',
            fn,
            re.DOTALL,
        )
        self.assertIsNotNone(fail_branch, 'missing !pianoPerformSwitch failure branch in confirmAndSwitchTo:')
        self.assertIn('[self refreshPopoverBootSwitch];', fail_branch.group(1))


if __name__ == '__main__':
    unittest.main()
