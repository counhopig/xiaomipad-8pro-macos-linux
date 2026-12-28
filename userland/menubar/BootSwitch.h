// SPDX-License-Identifier: BSD-2-Clause-Patent
// Read-only OS presence checks, PianoBootMailbox one-shot request writes, and
// loginwindow kAERestart for PianoStatus (shared by menu actions and --switch).
#import <Foundation/Foundation.h>
#import "StatusActions.h"

// A nil snapshot means the mailbox could not be read.
NSDictionary * _Nullable bootMailboxSnapshot(void);
BOOL cancelPendingBoot(NSString * _Nonnull expected, ActionTicket ticket,
                       NSString * _Nullable * _Nullable errorOut);

// target: "android", "fastboot", "bootloader", "menu", or "none".
// When restart is YES and target is not "none", sends kAERestart to loginwindow.
// Only the synchronous CLI has no queue ticket.
BOOL pianoPerformSwitch(NSString * _Nonnull target, BOOL restart, const ActionTicket * _Nullable ticket,
                        NSString * _Nullable * _Nullable errorOut);
