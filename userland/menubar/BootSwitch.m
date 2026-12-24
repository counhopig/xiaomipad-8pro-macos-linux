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
    if ([lower isEqualToString:@"none"]) return @"none";
    return nil;
}

static BOOL readMailboxBool(CFStringRef key) {
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("PianoBootMailbox"));
    if (!svc) return NO;
    CFTypeRef prop = IORegistryEntryCreateCFProperty(svc, key, kCFAllocatorDefault, 0);
    IOObjectRelease(svc);
    if (!prop) return NO;
    BOOL have = CFGetTypeID(prop) == CFBooleanGetTypeID() && CFBooleanGetValue((CFBooleanRef)prop);
    CFRelease(prop);
    return have;
}

BOOL pianoHaveAndroid(void) {
    return readMailboxBool(CFSTR("have-android"));
}

BOOL pianoHaveFastboot(void) {
    return readMailboxBool(CFSTR("have-fastboot"));
}

NSString *pianoPendingNext(void) {
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("PianoBootMailbox"));
    if (!svc) return nil;
    CFTypeRef prop = IORegistryEntryCreateCFProperty(svc, CFSTR("pending-next"), kCFAllocatorDefault, 0);
    IOObjectRelease(svc);
    if (!prop) return nil;
    NSString *result = nil;
    if (CFGetTypeID(prop) == CFStringGetTypeID()) {
        result = [(__bridge NSString *)prop copy];
    }
    CFRelease(prop);
    return result.length > 0 ? result : nil;
}

static OSStatus sendLoginWindowRestart(void) {
    ProcessSerialNumber psn = { 0, kSystemProcess };
    AEAddressDesc targetDesc;
    OSStatus err = AECreateDesc(typeProcessSerialNumber, &psn, sizeof(psn), &targetDesc);
    if (err != noErr) return err;

    AppleEvent event = { typeNull, NULL };
    err = AECreateAppleEvent(kCoreEventClass, kAERestart, &targetDesc,
                             kAutoGenerateReturnID, kAnyTransactionID, &event);
    AEDisposeDesc(&targetDesc);
    if (err != noErr) return err;

    err = AESendMessage(&event, NULL, kAENoReply, kAEDefaultTimeout);
    AEDisposeDesc(&event);
    return err;
}

BOOL pianoPerformSwitch(NSString *target, BOOL restart, NSString **errorOut) {
    NSString *canonical = canonicalSwitchTarget(target);
    if (!canonical) {
        if (errorOut) *errorOut = [NSString stringWithFormat:@"Unknown boot target '%@'", target];
        return NO;
    }

    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("PianoBootMailbox"));
    if (!svc) {
        if (errorOut) *errorOut = @"PianoBootMailbox kernel service is not available";
        return NO;
    }

    NSDictionary *props = @{ @"request-next": canonical };
    kern_return_t kr = IORegistryEntrySetCFProperties(svc, (__bridge CFDictionaryRef)props);
    if (kr != KERN_SUCCESS) {
        IOObjectRelease(svc);
        if (errorOut) {
            *errorOut = [NSString stringWithFormat:@"PianoBootMailbox rejected request-next=%@ (0x%x)", canonical, kr];
        }
        return NO;
    }

    if (restart && ![canonical isEqualToString:@"none"]) {
        OSStatus err = sendLoginWindowRestart();
        if (err != noErr) {
            NSDictionary *rollbackProps = @{ @"request-next": @"none" };
            kern_return_t rkr = IORegistryEntrySetCFProperties(svc, (__bridge CFDictionaryRef)rollbackProps);
            IOObjectRelease(svc);
            if (errorOut) {
                if (rkr == KERN_SUCCESS) {
                    *errorOut = [NSString stringWithFormat:
                                 @"Failed to send restart event to loginwindow (%d); request-next was rolled back to none",
                                 (int)err];
                } else {
                    *errorOut = [NSString stringWithFormat:
                                 @"Failed to send restart event to loginwindow (%d) and failed to roll back request-next to none (0x%x); PianoBootMailbox may still be armed",
                                 (int)err, rkr];
                }
            }
            return NO;
        }
    }
    IOObjectRelease(svc);
    return YES;
}
