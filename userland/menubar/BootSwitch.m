// SPDX-License-Identifier: BSD-2-Clause-Patent
// OS switch support for PianoStatus: reads OS presence without touching any
// block device write path, sets PianoBootMailbox "request-next", and triggers
// a normal macOS restart via loginwindow kAERestart.
#import "BootSwitch.h"
#include <ApplicationServices/ApplicationServices.h>
#include <CoreServices/CoreServices.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOKitLib.h>
#include <string.h>

static NSString *canonicalSwitchTarget(NSString *target) {
    NSString *lower = [target lowercaseString];
    if ([lower isEqualToString:@"android"]) return @"android";
    if ([lower isEqualToString:@"fastboot"] || [lower isEqualToString:@"bootloader"]) return @"fastboot";
    // The EFI installer is a boot menu entry, not a Stage 0 mailbox target.
    if ([lower isEqualToString:@"menu"]) return @"menu";
    if ([lower isEqualToString:@"none"]) return @"none";
    return nil;
}

static NSDictionary *readMailbox(io_service_t svc) {
    CFMutableDictionaryRef values = NULL;
    if (!svc || IORegistryEntryCreateCFProperties(svc, &values, kCFAllocatorDefault, 0) != KERN_SUCCESS)
        return nil;
    NSDictionary *d = CFBridgingRelease(values);
    if (![d[@"have-android"] isKindOfClass:NSNumber.class] ||
        ![d[@"have-fastboot"] isKindOfClass:NSNumber.class] ||
        (d[@"pending-next"] && ![d[@"pending-next"] isKindOfClass:NSString.class])) return nil;
    return d;
}

NSDictionary *bootMailboxSnapshot(void) {
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("PianoBootMailbox"));
    NSDictionary *snapshot = readMailbox(svc);
    if (svc) IOObjectRelease(svc);
    return snapshot;
}

BOOL cancelPendingBoot(NSString *expected, ActionTicket ticket, NSString **errorOut) {
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("PianoBootMailbox"));
    NSDictionary *current = readMailbox(svc);
    BOOL same = expected.length && [current[@"pending-next"] isEqual:expected];
    BOOL allowed = action_allowed(ticket, NSProcessInfo.processInfo.systemUptime);
    kern_return_t kr = same && allowed ? IORegistryEntrySetCFProperties(svc,
        (__bridge CFDictionaryRef)@{@"request-next": @"none"}) : KERN_ABORTED;
    if (svc) IOObjectRelease(svc);
    if (kr == KERN_SUCCESS) return YES;
    if (errorOut) *errorOut = !allowed ? NSLocalizedString(@"switch.expired", nil) :
        !current ? NSLocalizedString(@"switch.unavailable", nil) :
        !same ? NSLocalizedString(@"switch.changed", nil) :
        [NSString stringWithFormat:NSLocalizedString(@"switch.rejected", nil), @"none", kr];
    return NO;
}

static BOOL bootAllowed(const ActionTicket *ticket) {
    return !ticket || action_allowed(*ticket, NSProcessInfo.processInfo.systemUptime);
}

static OSStatus sendLoginWindowRestart(const ActionTicket *ticket) {
    ProcessSerialNumber psn = { 0, kSystemProcess };
    AEAddressDesc targetDesc;
    OSStatus err = AECreateDesc(typeProcessSerialNumber, &psn, sizeof(psn), &targetDesc);
    if (err != noErr) return err;

    AppleEvent event = { typeNull, NULL };
    err = AECreateAppleEvent(kCoreEventClass, kAERestart, &targetDesc,
                             kAutoGenerateReturnID, kAnyTransactionID, &event);
    AEDisposeDesc(&targetDesc);
    if (err != noErr) return err;

    // Sleep or a newer choice may have arrived while the mailbox write blocked.
    err = bootAllowed(ticket) ? AESendMessage(&event, NULL, kAENoReply, kAEDefaultTimeout) : userCanceledErr;
    AEDisposeDesc(&event);
    return err;
}

BOOL pianoPerformSwitch(NSString *target, BOOL restart, const ActionTicket *ticket, NSString **errorOut) {
    NSString *canonical = canonicalSwitchTarget(target);
    if (!canonical) {
        if (errorOut) *errorOut = [NSString stringWithFormat:NSLocalizedString(@"switch.unknown", nil), target];
        return NO;
    }

    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("PianoBootMailbox"));
    if (!svc) {
        if (errorOut) *errorOut = NSLocalizedString(@"switch.unavailable", nil);
        return NO;
    }

    NSDictionary *props = @{ @"request-next": canonical };
    // Do not replace a different armed target while the confirmation was open.
    NSDictionary *current = readMailbox(svc);
    NSString *pending = current[@"pending-next"];
    BOOL conflict = restart && (!current || (pending.length && ![pending isEqual:canonical]));
    BOOL allowed = bootAllowed(ticket);
    kern_return_t kr = !allowed || conflict ? KERN_ABORTED :
        IORegistryEntrySetCFProperties(svc, (__bridge CFDictionaryRef)props);
    if (kr != KERN_SUCCESS) {
        IOObjectRelease(svc);
        if (errorOut) {
            *errorOut = !allowed ? NSLocalizedString(@"switch.expired", nil) :
                conflict ? NSLocalizedString(@"switch.changed", nil) :
                [NSString stringWithFormat:NSLocalizedString(@"switch.rejected", nil), canonical, kr];
        }
        return NO;
    }

    if (restart && ![canonical isEqualToString:@"none"]) {
        OSStatus err = sendLoginWindowRestart(ticket);
        if (err != noErr) {
            NSDictionary *rollbackProps = @{ @"request-next": @"none" };
            // No compare-and-clear in this ABI. Only undo our own newly armed target.
            BOOL ours = !pending.length && [readMailbox(svc)[@"pending-next"] isEqual:canonical];
            kern_return_t rkr = ours ? IORegistryEntrySetCFProperties(svc, (__bridge CFDictionaryRef)rollbackProps)
                                     : KERN_ABORTED;
            IOObjectRelease(svc);
            if (errorOut) {
                if (rkr == KERN_SUCCESS) {
                    *errorOut = [NSString stringWithFormat:
                                 NSLocalizedString(@"Restart failed (%d). Next Boot was rolled back to none.", nil),
                                 (int)err];
                } else if (!ours) {
                    *errorOut = NSLocalizedString(@"switch.changed", nil);
                } else {
                    *errorOut = [NSString stringWithFormat:
                                 NSLocalizedString(@"Restart failed (%d) and failed to roll back request-next to none (0x%x). Next Boot may still be armed.", nil),
                                 (int)err, rkr];
                }
            }
            return NO;
        }
    }
    IOObjectRelease(svc);
    return YES;
}
