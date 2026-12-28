// SPDX-License-Identifier: BSD-2-Clause-Patent
// Run the real switch and rollback code against an in-memory mailbox.
#import <Foundation/Foundation.h>
#import <ApplicationServices/ApplicationServices.h>
#import <CoreServices/CoreServices.h>
#import <IOKit/IOKitLib.h>
#include <assert.h>

static NSString *pending, *replacement;
#import "StatusActions.h"
static ActionGate bootGate;
static BOOL failClear, invalidateOnRead, invalidateOnWrite;
static OSStatus sendResult;
static unsigned sends, writes;

static kern_return_t copyProperties(CFMutableDictionaryRef *values) {
    NSMutableDictionary *d = [@{@"have-android": @YES, @"have-fastboot": @YES} mutableCopy];
    if (pending) d[@"pending-next"] = pending;
    *values = (__bridge_retained CFMutableDictionaryRef)d;
    if (invalidateOnRead) action_cancel(&bootGate);
    return KERN_SUCCESS;
}

static kern_return_t applyProperties(CFDictionaryRef values) {
    ++writes;
    if (invalidateOnWrite) action_cancel(&bootGate);
    NSString *name = ((__bridge NSDictionary *)values)[@"request-next"];
    if ([name isEqual:@"none"] && failClear) return KERN_FAILURE;
    pending = [name isEqual:@"none"] ? nil : name;
    return KERN_SUCCESS;
}

static OSStatus restart(void) {
    ++sends;
    if (replacement) pending = replacement;
    return sendResult;
}

#define IOServiceGetMatchingService(port, matching) ((io_service_t)1)
#define IOObjectRelease(svc) ((void)(svc))
#define IORegistryEntryCreateCFProperties(svc, values, alloc, opts) copyProperties(values)
#define IORegistryEntrySetCFProperties(svc, props) ((void)(svc), applyProperties(props))
#define AESendMessage(event, reply, mode, timeout) restart()
#import "BootSwitch.m"

int main(void) {
    @autoreleasepool {
        NSString *error = nil;
        double now = NSProcessInfo.processInfo.systemUptime;
        ActionTicket first = action_begin(&bootGate, now);
        ActionTicket second = action_begin(&bootGate, now);
        assert(!pianoPerformSwitch(@"android", YES, &first, &error));
        action_cancel(&bootGate);
        assert(!pianoPerformSwitch(@"android", YES, &second, &error));
        ActionTicket expired = action_begin(&bootGate, now - 11);
        assert(!pianoPerformSwitch(@"android", YES, &expired, &error));
        ActionTicket interrupted = action_begin(&bootGate, now);
        invalidateOnRead = YES;
        assert(!pianoPerformSwitch(@"android", YES, &interrupted, &error));
        invalidateOnRead = NO;
        assert(!pending && !sends && !writes);
        interrupted = action_begin(&bootGate, now);
        invalidateOnWrite = YES;
        assert(!pianoPerformSwitch(@"android", YES, &interrupted, &error));
        invalidateOnWrite = NO;
        assert(!pending && !sends && writes == 2); // arm, cancel before restart, roll back
        writes = 0;
        ActionTicket cancel = action_begin(&bootGate, now);
        assert(pianoPerformSwitch(@"android", YES, NULL, &error));
        // loginwindow accepted the event, then the user cancelled the save prompt.
        assert(sends == 1 && [bootMailboxSnapshot()[@"pending-next"] isEqual:@"android"]);
        pending = @"fastboot";
        assert(!cancelPendingBoot(@"fastboot", first, &error) && writes == 1);
        assert(!cancelPendingBoot(@"android", cancel, &error) && writes == 1);
        failClear = YES;
        assert(!cancelPendingBoot(@"fastboot", cancel, &error) && [pending isEqual:@"fastboot"]);
        failClear = NO;
        assert(cancelPendingBoot(@"fastboot", cancel, &error) && !pending);
        sendResult = -1;
        assert(!pianoPerformSwitch(@"android", YES, NULL, &error) && !pending);
        replacement = @"fastboot";
        assert(!pianoPerformSwitch(@"android", YES, NULL, &error) && [pending isEqual:@"fastboot"]);
        assert(!pianoPerformSwitch(@"android", YES, NULL, &error) && [pending isEqual:@"fastboot"]);
        assert(sends == 3);
        assert(pianoPerformSwitch(@"none", NO, NULL, &error) && !pending);
        assert(pianoPerformSwitch(@"bootloader", NO, NULL, &error) && [pending isEqual:@"fastboot"]);
        assert(!pianoPerformSwitch(@"menu", YES, NULL, &error) && [pending isEqual:@"fastboot"]);
        assert(sends == 3);
        assert(pianoPerformSwitch(@"none", NO, NULL, &error));
        replacement = nil;
        assert(!pianoPerformSwitch(@"menu", YES, NULL, &error) && !pending);
        sendResult = noErr;
        assert(pianoPerformSwitch(@"menu", YES, NULL, &error) && [pending isEqual:@"menu"]);
        assert(sends == 5);
    }
    return 0;
}
