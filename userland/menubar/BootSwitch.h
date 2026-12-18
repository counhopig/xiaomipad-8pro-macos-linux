// SPDX-License-Identifier: BSD-2-Clause-Patent
// Read-only OS presence checks, PianoBootMailbox one-shot request writes, and
// loginwindow kAERestart for PianoStatus (shared by menu actions and --switch).
#import <Foundation/Foundation.h>

BOOL pianoHaveAndroid(void);
BOOL pianoHaveFastboot(void);
NSString * _Nullable pianoPendingNext(void);

// target: "android", "fastboot", "bootloader", or "none".
// When restart is YES and target is not "none", sends kAERestart to loginwindow.
BOOL pianoPerformSwitch(NSString * _Nonnull target, BOOL restart, NSString * _Nullable * _Nullable errorOut);
