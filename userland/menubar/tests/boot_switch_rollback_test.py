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
    def test_update_requires_fresh_release_and_conflict_free_mailbox(self):
        checker = (MAIN_M.parent / 'UpdateChecker.m').read_text()
        version = extract_function(checker, '- (NSString *)latestAvailableVersion')
        self.assertIn('_state == PianoUpdateStateAvailable ? _snapshot.latest : nil', version)
        action = extract_function(checker, '- (void)restartToUpdate:')
        self.assertIn('self.latestAvailableVersion && self.updateBootAvailable && self.onRestartToUpdate', action)
        self.assertIn('_restart.hidden = !self.latestAvailableVersion', checker)
        main = MAIN_M.read_text()
        self.assertIn('snapshot && (!pending.length || [pending isEqual:@"menu"])', main)
        self.assertIn('[weakSelf confirmAndSwitchTo:@"menu"]', main)
        confirm = extract_function(main, '- (void)confirmAndSwitchTo:')
        self.assertLess(confirm.index('runModal'), confirm.index('[version isEqual:_updater.latestAvailableVersion]'))
        self.assertLess(confirm.index('[version isEqual:_updater.latestAvailableVersion]'), confirm.index('pianoPerformSwitch'))
        self.assertIn('if ([lower isEqualToString:@"menu"]) return @"menu"', BOOT_SWITCH.read_text())

    def test_restart_failure_rolls_back_mailbox_and_reports_rollback_error(self):
        src = BOOT_SWITCH.read_text(encoding='utf-8')
        fn = extract_function(src, 'BOOL pianoPerformSwitch(')

        # svc must stay retained across sendLoginWindowRestart() so rollback can reuse it.
        restart_call = fn.index('sendLoginWindowRestart(ticket)')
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

    def test_never_clear_a_replacement_or_preexisting_target(self):
        src = BOOT_SWITCH.read_text()
        switch = extract_function(src, 'BOOL pianoPerformSwitch(')
        self.assertRegex(switch, r'!allowed \|\| conflict \? KERN_ABORTED :\s+IORegistryEntrySetCFProperties')
        self.assertLess(switch.index('readMailbox(svc)'), switch.index('bootAllowed(ticket)'))
        restart = extract_function(src, 'static OSStatus sendLoginWindowRestart(')
        self.assertIn('bootAllowed(ticket) ? AESendMessage', restart)
        rollback = extract_function(switch, 'if (err != noErr)')
        self.assertIn('!pending.length && [readMailbox(svc)[@"pending-next"] isEqual:canonical]', rollback)
        self.assertIn('ours ? IORegistryEntrySetCFProperties', rollback)
        clear = extract_function(src, 'BOOL cancelPendingBoot(')
        self.assertIn('expected.length && [current[@"pending-next"] isEqual:expected]', clear)
        self.assertIn('same && allowed ? IORegistryEntrySetCFProperties', clear)
        self.assertIn('switch.changed', clear)
        self.assertIn('switch.unavailable', clear)

    def test_queued_restart_remains_cancellable_after_reactivation(self):
        src = MAIN_M.read_text()
        self.assertIn('refreshPopoverBootSwitch', extract_function(src, '- (void)applicationDidBecomeActive:'))
        self.assertIn('--no-restart', extract_function(src, 'static int runCliSwitch('))
        clear = extract_function(src, '- (void)popoverRequestCancelPendingSwitch')
        self.assertLess(clear.index('action_allowed(ticket'), clear.index('cancelPendingBoot(expected'))
        self.assertLess(clear.index('cancelPendingBoot(expected'), clear.index('finishBootAction:ticket'))
        finish = extract_function(src, '- (void)finishBootAction:')
        self.assertLess(finish.index('action_current(ticket)'), finish.index('refreshPopoverBootSwitch'))
        self.assertLess(finish.index('refreshPopoverBootSwitch'), finish.index('if (error)'))
        view = (MAIN_M.parent / 'StatusPopoverView.m').read_text()
        layout = extract_function(view, '- (void)relayoutPopover {')
        self.assertIn('[_container addSubview:_pendingBanner]', view)
        self.assertNotIn('[_switchCard addSubview:_pendingBanner]', view)
        self.assertLess(layout.index('_pendingBanner.hidden = !pending'), layout.index('if (_customizeMode)'))
        self.assertIn('BOOL pending = _pendingNext.length > 0', layout)
        for lang, warning in [('en', 'cancel the restart'), ('zh-Hans', '取消重启')]:
            table = (MAIN_M.parent / f'{lang}.lproj/Localizable.strings').read_text()
            self.assertIn(warning, next(line for line in table.splitlines() if 'switch.confirmBody' in line))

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

    def test_queued_actions_and_refreshes_are_guarded(self):
        src = MAIN_M.read_text()
        switch = extract_function(src, '- (void)confirmAndSwitchTo:')
        self.assertIn('epoch != _epoch', switch)
        self.assertLess(switch.index('action_allowed(ticket'), switch.index('pianoPerformSwitch(target'))
        self.assertLess(switch.index('pianoPerformSwitch(target'), switch.index('finishBootAction:ticket'))
        refresh = extract_function(src, '- (void)refreshPopoverBootSwitch')
        self.assertLess(refresh.index('++_mailboxGeneration'), refresh.index('dispatch_async(_collector'))
        self.assertIn('applyMailbox:snapshot epoch:epoch request:request', refresh)
        apply = extract_function(src, '- (void)applyMailbox:')
        self.assertLess(apply.index('mailbox_current('), apply.index('updateBootMailbox:'))
        for fn in ('- (void)updateActiveSubscriptions', '- (void)applicationWillTerminate:'):
            self.assertIn('cancelQueuedActions', extract_function(src, fn))
        invalidation = extract_function(src, '- (void)cancelQueuedActions')
        for gate in ('_bootGate', '_chargeGate'):
            self.assertIn(f'action_cancel(&{gate})', invalidation)

    def test_charge_click_and_restore_are_explicit(self):
        src = MAIN_M.read_text()
        charge = extract_function(src, '- (void)popoverRequestSetChargeLimit:')
        self.assertLess(charge.index('action_begin('), charge.index('dispatch_async(_collector'))
        self.assertLess(charge.index('action_allowed(ticket'), charge.index('applyChargeLimit:'))
        self.assertEqual(src.count('applyChargeLimit:'), 1)
        self.assertEqual(src.count('forKey:kPrefChargeLimitPct'), 1)
        self.assertEqual(src.count('forKey:kPrefManualBypass'), 1)
        read = extract_function(src, '- (void)requestSample:')
        self.assertLess(read.index('status_expire('), read.index('if (_collecting)'))
        self.assertLess(read.index('if (status_reconcile('), read.index('forKey:kPrefChargeLimitPct'))
        self.assertNotIn('kPrefChargeLimitPct', extract_function(src, 'static NSDictionary<NSString *, id> *defaultPrefsDictionary('))
        metrics = (MAIN_M.parent / 'SystemMetrics.m').read_text()
        write = extract_function(metrics, '- (kern_return_t)applyChargeLimit:')
        self.assertLess(write.index('readPowerFull:NO'), write.index('action_allowed(ticket'))
        self.assertLess(write.index('action_allowed(ticket'), write.index('IORegistryEntrySetCFProperties'))
        view = (MAIN_M.parent / 'StatusPopoverView.m').read_text()
        self.assertEqual(view.count('popoverRequestSetChargeLimit:'), 2)
        for fn in ('- (void)restoreSavedCharge:', '- (void)onPowerModeChanged:'):
            self.assertIn('popoverRequestSetChargeLimit:', extract_function(view, fn))

    def test_rotation_confirmation_and_menu_bar_source(self):
        src = MAIN_M.read_text()
        toggle = extract_function(src, '- (void)toggleRotationLock:')
        self.assertIn('rotationLocked(&locked, YES)', toggle)
        self.assertIn('rotationLocked(&readBack, NO)', toggle)
        self.assertIn('!known || !posted || readBack != wanted', toggle)
        self.assertIn('NSControlStateValueMixed', extract_function(src, '- (void)displayRotationLock:'))
        bar = (MAIN_M.parent / 'MenuBarRenderer.m').read_text()
        for direction in ('rx', 'tx'):
            self.assertIn(f'net.valid && net.{direction}BytesPerSec < 512', bar)
        self.assertNotIn('strcmp(', bar)
        self.assertIn('d.reserve', extract_function(bar, '- (NSString *)accessibilityValueForPrefs:'))
        metrics = (MAIN_M.parent / 'SystemMetrics.m').read_text()
        root = extract_function(metrics, 'static void readRoot(')
        for key in ('ExternalConnectedKey', 'AtWarnLevelKey', 'AtCriticalLevelKey'):
            self.assertLess(root.index(key), root.index('if (!full) return;'))


if __name__ == '__main__':
    unittest.main()
