// SPDX-License-Identifier: BSD-2-Clause-Patent
// piano-osk owns keyboard visibility and the per-user AutoShow preference.
// Unlocked Aqua accepts PianoStatus requests. LoginWindow and locked Aqua
// always reopen without hardware. Unlock removes a lock-only keyboard.
// Runs in both LoginWindow and Aqua sessions via org.piano.osk.plist. Event-driven, with zero polling:
//   - PianoKeyboard's "piano-keyboard-attached" property (kIOMessageServicePropertyChange)
//   - External keyboard IOHIDDevice arrival/termination (PrimaryUsage 0x01/0x06)
//   - Universal Access's Assistive Control settings change, also posted when the user closes the keyboard
//
// Diagnostics:
//   piano-osk --probe | --once | --stderr
#import <Foundation/Foundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/hid/IOHIDKeys.h>
#include <IOKit/hid/IOHIDUsageTables.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <os/log.h>
#include <notify.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#import <CoreGraphics/CGSession.h>
#include "OskPolicy.h"
#import "OskMessages.h"

_Static_assert(PIANO_OSK_HID_PAGE_GENERIC_DESKTOP == kHIDPage_GenericDesktop &&
                   PIANO_OSK_HID_USAGE_GD_KEYBOARD == kHIDUsage_GD_Keyboard,
               "OskPolicy.h HID keyboard usage constants must match IOHIDUsageTables.h");

#define APP_ID "org.piano.osk"
#define COVER_CLASS "PianoKeyboard"
#define COVER_ATTACH_KEY "piano-keyboard-attached"
// Posted to the distributed center by UAVirtualKeyboardSetEnabled (UniversalAccessCore) after it writes the setting,
// with the poster's pid in userInfo (libUAPreferences UAPreferencesSendNotification).
#define UA_DOMAIN CFSTR("com.apple.universalaccess")
#define UA_CHANGED CFSTR("UniversalAccessDomainAssistiveControlSettingsDidChangeNotification")

typedef Boolean (*UABoolGetFn)(void);
typedef void (*UAVirtualKeyboardSetFn)(Boolean enabled,
                                       Boolean dwell,
                                       Boolean startStopAssistiveControl,
                                       Boolean startStopDwell);

typedef struct {
    bool ready;
    const char *library;
    UABoolGetFn isEnabled;
    UABoolGetFn isRunning;
    UAVirtualKeyboardSetFn setEnabled;
    UABoolGetFn switchControlEnabled;
    char error[160];
} UaBackend;

typedef struct {
    uint64_t regId;
    uint32_t vendorId;
    uint32_t productId;
    uint32_t primaryUsagePage;
    uint32_t primaryUsage;
    char ioClass[128];
    char transport[64];
    char product[128];
    char serial[16];
} ExternalKeyboard;

static os_log_t gLog;
static bool gStderr = false;
static bool gRunning = false;
static UaBackend gUa;
static PianoOskPolicy gPolicy;
static bool gLoginWindow;

static IONotificationPortRef gPort = NULL;
static io_iterator_t gCoverMatchIter = 0;
static io_service_t gCoverService = 0;
static io_object_t gCoverInterest = 0;
static bool gCoverAttached = false;

static io_iterator_t gHidMatchIter = 0;
static io_iterator_t gHidTermIter = 0;
enum { kMaxExternalKeyboards = 32 };
static ExternalKeyboard gExternals[kMaxExternalKeyboards];
static unsigned gExternalCount = 0;

static void note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void note(const char *fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (gLog) os_log(gLog, "%{public}s", line);
    if (gStderr) fprintf(stderr, "piano-osk: %s\n", line);
}

static bool loadUaBackend(void) {
    static const char *const kLibs[] = {
        "/System/Library/PrivateFrameworks/UniversalAccess.framework/Frameworks/UniversalAccessCore.framework/UniversalAccessCore",
        "/System/Library/PrivateFrameworks/UniversalAccess.framework/UniversalAccess",
        "/usr/lib/libUniversalAccess.dylib",
    };
    memset(&gUa, 0, sizeof(gUa));
    for (size_t i = 0; i < sizeof(kLibs) / sizeof(kLibs[0]); ++i) {
        void *handle = dlopen(kLibs[i], RTLD_LAZY | RTLD_LOCAL);
        if (!handle) continue;
        UABoolGetFn isEn = (UABoolGetFn)dlsym(handle, "UAVirtualKeyboardIsEnabled");
        UAVirtualKeyboardSetFn setEn = (UAVirtualKeyboardSetFn)dlsym(handle, "UAVirtualKeyboardSetEnabled");
        UABoolGetFn isRun = (UABoolGetFn)dlsym(handle, "_UniversalAccessAssistiveControlIsRunning");
        if (!isEn || !setEn || !isRun) continue;
        gUa.ready = true;
        gUa.library = kLibs[i];
        gUa.isEnabled = isEn;
        gUa.isRunning = isRun;
        gUa.setEnabled = setEn;
        gUa.switchControlEnabled = (UABoolGetFn)dlsym(handle, "UASwitchControlIsEnabled");
        return true;
    }
    snprintf(gUa.error, sizeof(gUa.error),
             "UniversalAccessCore symbols UAVirtualKeyboardIsEnabled/SetEnabled/_UniversalAccessAssistiveControlIsRunning unavailable");
    return false;
}

static const char *sessionName(void) {
    return gLoginWindow ? "loginwindow" : "aqua";
}

static bool readBoolProperty(io_service_t service, CFStringRef key, bool *out) {
    if (!service) return false;
    CFTypeRef v = IORegistryEntryCreateCFProperty(service, key, kCFAllocatorDefault, 0);
    bool ok = false;
    if (v) {
        if (CFGetTypeID(v) == CFBooleanGetTypeID()) {
            *out = CFBooleanGetValue((CFBooleanRef)v) != false;
            ok = true;
        } else if (CFGetTypeID(v) == CFNumberGetTypeID()) {
            long n = 0;
            if (CFNumberGetValue((CFNumberRef)v, kCFNumberLongType, &n)) {
                *out = (n != 0);
                ok = true;
            }
        }
        CFRelease(v);
    }
    return ok;
}

static bool readUint32Property(io_service_t service, CFStringRef key, uint32_t *out) {
    if (!service) return false;
    CFTypeRef v = IORegistryEntryCreateCFProperty(service, key, kCFAllocatorDefault, 0);
    bool ok = false;
    if (v) {
        if (CFGetTypeID(v) == CFNumberGetTypeID()) {
            long long n = 0;
            if (CFNumberGetValue((CFNumberRef)v, kCFNumberLongLongType, &n) && n >= 0) {
                *out = (uint32_t)n;
                ok = true;
            }
        }
        CFRelease(v);
    }
    return ok;
}

static void readStringProperty(io_service_t service, CFStringRef key, bool searchParents, char *out, size_t cap) {
    if (!cap) return;
    out[0] = '\0';
    if (!service) return;
    CFTypeRef v = searchParents
        ? IORegistryEntrySearchCFProperty(service, kIOServicePlane, key, kCFAllocatorDefault,
                                          kIORegistryIterateRecursively | kIORegistryIterateParents)
        : IORegistryEntryCreateCFProperty(service, key, kCFAllocatorDefault, 0);
    if (v) {
        if (CFGetTypeID(v) == CFStringGetTypeID()) {
            CFStringGetCString((CFStringRef)v, out, (CFIndex)cap, kCFStringEncodingUTF8);
        }
        CFRelease(v);
    }
}

static void hidInspectUsages(io_service_t service,
                             uint32_t *primaryPage,
                             uint32_t *primaryUsage,
                             bool *hasKeyboard) {
    *primaryPage = 0;
    *primaryUsage = 0;
    readUint32Property(service, CFSTR(kIOHIDPrimaryUsagePageKey), primaryPage);
    readUint32Property(service, CFSTR(kIOHIDPrimaryUsageKey), primaryUsage);
    if (!hasKeyboard) return;
    *hasKeyboard = (*primaryPage == kHIDPage_GenericDesktop && *primaryUsage == kHIDUsage_GD_Keyboard);
    if (*hasKeyboard) return;

    CFTypeRef pairs = IORegistryEntryCreateCFProperty(service, CFSTR(kIOHIDDeviceUsagePairsKey), kCFAllocatorDefault, 0);
    if (!pairs) return;
    if (CFGetTypeID(pairs) == CFArrayGetTypeID()) {
        CFArrayRef arr = (CFArrayRef)pairs;
        CFIndex count = CFArrayGetCount(arr);
        for (CFIndex i = 0; i < count; ++i) {
            CFTypeRef item = CFArrayGetValueAtIndex(arr, i);
            if (!item || CFGetTypeID(item) != CFDictionaryGetTypeID()) continue;
            CFDictionaryRef dict = (CFDictionaryRef)item;
            CFTypeRef p = CFDictionaryGetValue(dict, CFSTR(kIOHIDDeviceUsagePageKey));
            CFTypeRef u = CFDictionaryGetValue(dict, CFSTR(kIOHIDDeviceUsageKey));
            long pv = -1, uv = -1;
            if (p && u &&
                CFGetTypeID(p) == CFNumberGetTypeID() &&
                CFGetTypeID(u) == CFNumberGetTypeID() &&
                CFNumberGetValue((CFNumberRef)p, kCFNumberLongType, &pv) &&
                CFNumberGetValue((CFNumberRef)u, kCFNumberLongType, &uv) &&
                pv == kHIDPage_GenericDesktop && uv == kHIDUsage_GD_Keyboard) {
                *hasKeyboard = true;
                break;
            }
        }
    }
    CFRelease(pairs);
}

// Follow the provider chain only for a keyboard with no inherited transport.
// An unavailable parent leaves the normal physical keyboard fallback intact.
static bool underUserResources(io_service_t service) {
    io_registry_entry_t parent;
    if (IORegistryEntryGetParentEntry(service, kIOServicePlane, &parent) != KERN_SUCCESS) return false;
    const bool found = IOObjectConformsTo(parent, "IOUserResources") || underUserResources(parent);
    IOObjectRelease(parent);
    return found;
}

static void inspectHidDevice(io_service_t service, ExternalKeyboard *info, bool *hasUsage, bool *isExternal) {
    memset(info, 0, sizeof(*info));
    IORegistryEntryGetRegistryEntryID(service, &info->regId);
    io_name_t cls = {};
    if (IOObjectGetClass(service, cls) == KERN_SUCCESS) {
        strlcpy(info->ioClass, cls, sizeof(info->ioClass));
    }
    readUint32Property(service, CFSTR(kIOHIDVendorIDKey), &info->vendorId);
    readUint32Property(service, CFSTR(kIOHIDProductIDKey), &info->productId);
    readStringProperty(service, CFSTR(kIOHIDTransportKey), true, info->transport, sizeof(info->transport));
    readStringProperty(service, CFSTR(kIOHIDProductKey), false, info->product, sizeof(info->product));
    readStringProperty(service, CFSTR(kIOHIDSerialNumberKey), false, info->serial, sizeof(info->serial));
    hidInspectUsages(service, &info->primaryUsagePage, &info->primaryUsage, hasUsage);
    bool builtIn = false;
    readBoolProperty(service, CFSTR(kIOHIDBuiltInKey), &builtIn);
    *isExternal = piano_osk_is_external_keyboard(builtIn,
                                                 info->transport,
                                                 !info->transport[0] && underUserResources(service),
                                                 info->primaryUsagePage,
                                                 info->primaryUsage);
    if (!*isExternal) return;
    // Some transports omit the report descriptor. Keep the primary-usage decision in that case.
    CFTypeRef descriptor = IORegistryEntryCreateCFProperty(service, CFSTR(kIOHIDReportDescriptorKey), kCFAllocatorDefault, 0);
    if (descriptor && CFGetTypeID(descriptor) == CFDataGetTypeID() && CFDataGetLength(descriptor) > 0)
        *isExternal = piano_osk_types_letters(CFDataGetBytePtr(descriptor), (size_t)CFDataGetLength(descriptor));
    if (descriptor) CFRelease(descriptor);
}

static bool addExternalKeyboard(const ExternalKeyboard *info) {
    for (unsigned i = 0; i < gExternalCount; ++i) {
        if (gExternals[i].regId == info->regId) return false;
    }
    if (gExternalCount >= kMaxExternalKeyboards) {
        note("external keyboard table full (%u), ignoring %#llx", gExternalCount, (unsigned long long)info->regId);
        return false;
    }
    gExternals[gExternalCount++] = *info;
    return true;
}

static bool removeExternalKeyboard(uint64_t regId, ExternalKeyboard *removed) {
    for (unsigned i = 0; i < gExternalCount; ++i) {
        if (gExternals[i].regId == regId) {
            if (removed) *removed = gExternals[i];
            gExternals[i] = gExternals[--gExternalCount];
            return true;
        }
    }
    return false;
}

static void refreshCoverAttached(void) {
    bool attached = false;
    if (gCoverService && readBoolProperty(gCoverService, CFSTR(COVER_ATTACH_KEY), &attached)) {
        gCoverAttached = attached;
    } else {
        gCoverAttached = false;
    }
}

static PianoOskSession gTouch;
static int gModeToken, gSeenToken;
static void reconcile(const char *trigger);

static bool isTouchKeyboard(const ExternalKeyboard *info) {
    char user[16];
    snprintf(user, sizeof(user), "%u", getuid());
    return strcmp(info->product, TOUCH_KEYBOARD_PRODUCT) == 0 && strcmp(info->serial, user) == 0;
}

static void setMode(enum PianoOskMode mode) {
    if (gTouch.mode && (gTouch.mode & PIANO_OSK_MODE_BITS) == mode) return;
    // Reserve bit 2 for the hidden reply. A late reply cannot acknowledge a new request.
    gTouch.mode = (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) & ~UINT64_C(7)) | mode;
    char name[64];
    snprintf(name, sizeof(name), PIANO_OSK_MODE_FORMAT, getuid());
    notify_set_state(gModeToken, gTouch.mode);
    notify_post(name);
    gTouch.waiting = gRunning && mode != PIANO_OSK_MANUAL;
    if (!gTouch.waiting) return;
    const uint64_t generation = gTouch.mode;
    // Upstream allows five seconds for launchd, HID publication and window ordering.
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
        if (generation != gTouch.mode) return;
        gTouch.waiting = false;
        reconcile("touch-timeout");
    });
}

static void publishState(void) {
    if (gPolicy.protectedSession || !gRunning) return;
    @autoreleasepool {
        BOOL blocked = !gUa.switchControlEnabled || gUa.switchControlEnabled();
        [NSDistributedNotificationCenter.defaultCenter postNotificationName:OSK_STATE object:nil
            userInfo:@{@"shown": @((gTouch.device && gTouch.mode && gTouch.seen == gTouch.mode) ||
                                    (gUa.ready && gUa.isEnabled() && gUa.isRunning())), @"auto": @(gPolicy.automatic),
                       @"blocked": @(blocked)} deliverImmediately:YES];
    }
}

static void reconcile(const char *trigger) {
    const bool enabled = gUa.ready && gUa.isEnabled();
    const bool running = gUa.ready && gUa.isRunning();
    const bool switchControlKnown = gUa.switchControlEnabled != NULL;
    const bool switchControl = switchControlKnown ? (gUa.switchControlEnabled() != false) : false;
    const bool lockOnly = gPolicy.restoreHidden;
    const bool blocked = switchControl || (!switchControlKnown && running && !enabled);
    const bool hidden = gTouch.device && gTouch.mode && gTouch.seen == (gTouch.mode | PIANO_OSK_HIDDEN);
    const enum PianoOskMode mode = piano_osk_mode(&gPolicy, gCoverAttached, gExternalCount, blocked,
        hidden && (gTouch.mode & PIANO_OSK_MODE_BITS) == PIANO_OSK_PINNED);
    setMode(mode);
    const bool ready = gTouch.device && (gTouch.seen == gTouch.mode || gTouch.seen == (gTouch.mode | PIANO_OSK_HIDDEN));
    const bool owned = gPolicy.pinned && gPolicy.protectedSession && !blocked;
    PianoOskDecision d = piano_osk_evaluate(&gPolicy, gCoverAttached, gExternalCount,
        enabled || owned, running || owned, switchControl, switchControlKnown);
    d.action = gUa.ready ? piano_osk_fallback(mode, d.action, ready, gTouch.waiting, enabled, running,
                                             switchControl, switchControlKnown) : PIANO_OSK_NONE;

    // Record ownership before launching so an Aqua agent restart can undo only our show.
    if (!gLoginWindow && lockOnly != gPolicy.restoreHidden) {
        CFPreferencesSetAppValue(CFSTR("LockOnly"), gPolicy.restoreHidden ? kCFBooleanTrue : NULL, CFSTR(APP_ID));
        CFPreferencesAppSynchronize(CFSTR(APP_ID));
    }
    if (d.action == PIANO_OSK_SHOW) {
        gUa.setEnabled(true, false, true, true);
        const bool after = gUa.isEnabled() != false;
        note("trigger=%s cover=%d ext=%u -> SHOW (%s) enabled=%d->%d",
             trigger, gCoverAttached ? 1 : 0, gExternalCount, d.reason,
             enabled ? 1 : 0, after ? 1 : 0);
    } else if (d.action == PIANO_OSK_HIDE) {
        gUa.setEnabled(false, false, true, true);
        const bool after = gUa.isEnabled() != false;
        note("trigger=%s cover=%d ext=%u -> HIDE (%s) enabled=%d->%d",
             trigger, gCoverAttached ? 1 : 0, gExternalCount, d.reason,
             enabled ? 1 : 0, after ? 1 : 0);
    } else if (strcmp(trigger, "startup") == 0 ||
               strcmp(d.reason, "switch-control-active") == 0 ||
               strcmp(d.reason, "switch-control-unknown") == 0) {
        note("trigger=%s cover=%d ext=%u -> NONE (%s) switch=%d enabled=%d",
             trigger, gCoverAttached ? 1 : 0, gExternalCount, d.reason,
             switchControl ? 1 : 0, enabled ? 1 : 0);
    }
    publishState();
}

// Check the session snapshot at startup and before accepting menu or unlock notifications.
static bool screenLocked(void) {
    NSDictionary *session = CFBridgingRelease(CGSessionCopyCurrentDictionary());
    return !session || [session[@"CGSSessionScreenIsLocked"] boolValue];
}

@interface KeyboardEvents : NSObject
@end

@implementation KeyboardEvents
+ (void)receive:(NSNotification *)note {
    if ([note.name isEqual:OSK_REQUEST]) {
        NSString *command = note.object;
        const bool show = [command isEqual:OSK_SHOW], hide = [command isEqual:OSK_HIDE];
        const bool automatic = [command isEqual:OSK_AUTO], manual = [command isEqual:OSK_MANUAL];
        const enum PianoOskCommand kind = [command isEqual:OSK_QUERY] ? PIANO_OSK_QUERY :
            (show || hide || automatic || manual) ? PIANO_OSK_CHANGE : PIANO_OSK_UNKNOWN;
        const enum PianoOskRequestResult result = piano_osk_request(&gPolicy, screenLocked(), kind);
        if (result == PIANO_OSK_IGNORE) return;
        if (result == PIANO_OSK_PUBLISH) {
            publishState();
            return;
        }
        if (show) gPolicy.request = PIANO_OSK_SHOW;
        else if (hide) gPolicy.request = PIANO_OSK_HIDE;
        else if (automatic || manual) {
            gPolicy.automatic = automatic;
            gPolicy.dismissed = false;
            CFPreferencesSetAppValue(CFSTR("AutoShow"), gPolicy.automatic ? kCFBooleanTrue : kCFBooleanFalse,
                                     CFSTR(APP_ID));
            CFPreferencesAppSynchronize(CFSTR(APP_ID));
            if (!gPolicy.automatic) gPolicy.request = PIANO_OSK_HIDE;
        }
    } else {
        gPolicy.protectedSession = [note.name isEqual:@"com.apple.screenIsLocked"] || screenLocked();
    }
    reconcile("session-event");
}
@end

static void coverInterestCallback(void *ctx, io_service_t service, natural_t messageType, void *argument) {
    (void)ctx;
    (void)service;
    (void)argument;
    if (messageType == kIOMessageServiceIsTerminated) {
        note("%s terminated", COVER_CLASS);
        if (gCoverInterest) IOObjectRelease(gCoverInterest);
        if (gCoverService) IOObjectRelease(gCoverService);
        gCoverInterest = 0;
        gCoverService = 0;
        gCoverAttached = false;
        if (gRunning) reconcile("cover-terminated");
        return;
    }
    if (messageType == kIOMessageServicePropertyChange) {
        const bool prev = gCoverAttached;
        refreshCoverAttached();
        if (prev != gCoverAttached) {
            note("%s %s=%d", COVER_CLASS, COVER_ATTACH_KEY, gCoverAttached ? 1 : 0);
        }
        if (gRunning) reconcile("cover-property");
    }
}

static void uaChangedCallback(CFNotificationCenterRef center, void *observer, CFNotificationName name,
                              const void *object, CFDictionaryRef userInfo) {
    (void)center;
    (void)observer;
    (void)name;
    (void)object;
    // Our own SHOW or HIDE is not a change by the user.
    CFNumberRef pid = userInfo ? CFDictionaryGetValue(userInfo, CFSTR("pid")) : NULL;
    int poster = 0;
    if (pid && CFGetTypeID(pid) == CFNumberGetTypeID() && CFNumberGetValue(pid, kCFNumberIntType, &poster) &&
        poster == getpid()) {
        return;
    }
    CFPreferencesAppSynchronize(UA_DOMAIN);
    if (gRunning) reconcile("ua-changed");
}

static void drainCoverIterator(io_iterator_t iterator, bool notifyReconcile) {
    bool foundNew = false;
    for (io_service_t s; (s = IOIteratorNext(iterator));) {
        if (gCoverService) {
            IOObjectRelease(s);
            continue;
        }
        gCoverService = s;
        IOServiceAddInterestNotification(gPort, s, kIOGeneralInterest, coverInterestCallback, NULL, &gCoverInterest);
        refreshCoverAttached();
        note("watching %s (%s=%d)", COVER_CLASS, COVER_ATTACH_KEY, gCoverAttached ? 1 : 0);
        foundNew = true;
    }
    if (foundNew && notifyReconcile && gRunning) reconcile("cover-matched");
}

static void coverMatchedCallback(void *ctx, io_iterator_t iterator) {
    (void)ctx;
    drainCoverIterator(iterator, true);
}

static void drainHidMatched(io_iterator_t iterator, bool notifyReconcile) {
    bool changed = false;
    for (io_service_t s; (s = IOIteratorNext(iterator));) {
        ExternalKeyboard info;
        bool isExternal = false;
        inspectHidDevice(s, &info, NULL, &isExternal);
        IOObjectRelease(s);
        if (isTouchKeyboard(&info)) {
            changed |= piano_osk_bind(&gTouch, info.regId);
        } else if (isExternal && addExternalKeyboard(&info)) {
            note("external keyboard added: reg=%#llx class=%s vid=%#06x pid=%#06x primary=%u/%u transport=%s product=%s (total=%u)",
                 (unsigned long long)info.regId, info.ioClass, info.vendorId, info.productId,
                 info.primaryUsagePage, info.primaryUsage,
                 info.transport[0] ? info.transport : "-", info.product[0] ? info.product : "-", gExternalCount);
            changed = true;
        }
    }
    if (changed && notifyReconcile && gRunning) reconcile("hid-added");
}

static void drainHidTerminated(io_iterator_t iterator, bool notifyReconcile) {
    bool changed = false;
    for (io_service_t s; (s = IOIteratorNext(iterator));) {
        uint64_t regId = 0;
        IORegistryEntryGetRegistryEntryID(s, &regId);
        IOObjectRelease(s);
        ExternalKeyboard removed;
        if (piano_osk_unbind(&gTouch, regId)) {
            changed = true;
        } else if (removeExternalKeyboard(regId, &removed)) {
            note("external keyboard removed: reg=%#llx class=%s vid=%#06x pid=%#06x (total=%u)",
                 (unsigned long long)removed.regId, removed.ioClass, removed.vendorId, removed.productId, gExternalCount);
            changed = true;
        }
    }
    if (changed && notifyReconcile && gRunning) reconcile("hid-removed");
}

static void hidMatchedCallback(void *ctx, io_iterator_t iterator) {
    (void)ctx;
    drainHidMatched(iterator, true);
}

static void hidTerminatedCallback(void *ctx, io_iterator_t iterator) {
    (void)ctx;
    drainHidTerminated(iterator, true);
}

static void scanSnapshot(bool verboseProbe) {
    gCoverAttached = false;
    gExternalCount = 0;

    io_service_t cover = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(COVER_CLASS));
    bool coverFound = false;
    if (cover) {
        coverFound = true;
        readBoolProperty(cover, CFSTR(COVER_ATTACH_KEY), &gCoverAttached);
        IOObjectRelease(cover);
    }

    if (verboseProbe) {
        printf("piano-osk --probe\n");
        printf("  session: %s\n", sessionName());
        printf("  backend: %s\n", gUa.ready ? gUa.library : gUa.error);
        if (gUa.ready) {
            printf("  osk: enabled=%d running=%d switch-control=%d\n",
                   gUa.isEnabled() ? 1 : 0,
                   gUa.isRunning() ? 1 : 0,
                   (gUa.switchControlEnabled && gUa.switchControlEnabled()) ? 1 : 0);
        }
        printf("  cover: %s %s=%d\n", coverFound ? "found" : "absent", COVER_ATTACH_KEY, gCoverAttached ? 1 : 0);
        printf("  keyboard HID devices:\n");
    }

    io_iterator_t it = 0;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("IOHIDDevice"), &it) == KERN_SUCCESS) {
        for (io_service_t s; (s = IOIteratorNext(it));) {
            ExternalKeyboard info;
            bool hasUsage = false, isExternal = false;
            inspectHidDevice(s, &info, verboseProbe ? &hasUsage : NULL, &isExternal);
            IOObjectRelease(s);
            if (isTouchKeyboard(&info)) gTouch.device = info.regId;
            else if (isExternal) addExternalKeyboard(&info);
            if (verboseProbe && hasUsage) {
                printf("    reg=%#llx class=%s vid=%#06x pid=%#06x primary=%u/%u transport=%s product=\"%s\" external=%s\n",
                       (unsigned long long)info.regId, info.ioClass, info.vendorId, info.productId,
                       info.primaryUsagePage, info.primaryUsage,
                       info.transport[0] ? info.transport : "-", info.product[0] ? info.product : "-",
                       isExternal ? "yes" : "no");
            }
        }
        IOObjectRelease(it);
    }

    if (verboseProbe) {
        PianoOskPolicy preview = gPolicy;
        const bool enabled = gUa.ready ? (gUa.isEnabled() != false) : false;
        const bool running = gUa.ready && gUa.isRunning();
        const bool switchControlKnown = gUa.ready && gUa.switchControlEnabled != NULL;
        const bool switchControl = switchControlKnown ? (gUa.switchControlEnabled() != false) : false;
        const enum PianoOskMode mode = piano_osk_mode(&preview, gCoverAttached, gExternalCount,
            switchControl || (!switchControlKnown && running && !enabled), false);
        PianoOskDecision d = piano_osk_evaluate(&preview, gCoverAttached, gExternalCount, enabled, running, switchControl, switchControlKnown);
        const bool ready = gTouch.device && gTouch.mode && (gTouch.mode & PIANO_OSK_MODE_BITS) == mode &&
            (gTouch.seen == gTouch.mode || gTouch.seen == (gTouch.mode | PIANO_OSK_HIDDEN));
        d.action = piano_osk_fallback(mode, d.action, ready, false, enabled, running, switchControl, switchControlKnown);
        printf("  touch: device=%d mode=%u ready=%d (system decision after timeout)\n", !!gTouch.device, mode, ready);
        const char *act = d.action == PIANO_OSK_SHOW ? "show" : d.action == PIANO_OSK_HIDE ? "hide" : "none";
        printf("  external-keyboards: %u\n", gExternalCount);
        printf("  decision: %s (reason=%s has-keyboard=%d)\n",
               act, d.reason, d.hasKeyboard ? 1 : 0);
    }
}

int main(int argc, char **argv) {
    @autoreleasepool {
        bool doProbe = false, doOnce = false;
        for (int i = 1; i < argc; ++i) {
            if (strcmp(argv[i], "--probe") == 0) doProbe = true;
            else if (strcmp(argv[i], "--once") == 0) doOnce = true;
            else if (strcmp(argv[i], "--stderr") == 0) gStderr = true;
            else {
                fprintf(stderr, "usage: piano-osk [--probe | --once] [--stderr]\n");
                return 2;
            }
        }

        gLog = os_log_create(APP_ID, "daemon");
        loadUaBackend();

        piano_osk_init(&gPolicy);
        gLoginWindow = piano_osk_login_window(geteuid());
        if (!gLoginWindow) {
            if (!doProbe && !doOnce) {
                for (NSString *name in @[OSK_REQUEST, @"com.apple.screenIsLocked", @"com.apple.screenIsUnlocked"])
                    [NSDistributedNotificationCenter.defaultCenter addObserver:KeyboardEvents.class
                        selector:@selector(receive:) name:name object:nil
                        suspensionBehavior:NSNotificationSuspensionBehaviorDeliverImmediately];
            }
            piano_osk_resume(&gPolicy, screenLocked(),
                CFPreferencesGetAppBooleanValue(CFSTR("AutoShow"), CFSTR(APP_ID), NULL),
                CFPreferencesGetAppBooleanValue(CFSTR("LockOnly"), CFSTR(APP_ID), NULL));
        } else gPolicy.protectedSession = true;

        if (!gUa.ready) note("%s; no system keyboard fallback", gUa.error);
        char name[64];
        snprintf(name, sizeof(name), PIANO_OSK_MODE_FORMAT, getuid());
        notify_register_check(name, &gModeToken);
        snprintf(name, sizeof(name), PIANO_OSK_SEEN_FORMAT, getuid());
        notify_register_dispatch(name, &gSeenToken, dispatch_get_main_queue(), ^(int token) {
            notify_get_state(token, &gTouch.seen);
            if (gRunning) reconcile("touch-state");
        });
        notify_get_state(gSeenToken, &gTouch.seen);
        uint64_t previous = 0;
        notify_get_state(gModeToken, &previous);
        gPolicy.pinned = !gLoginWindow && !gPolicy.restoreHidden && previous == gTouch.seen &&
            ((previous & PIANO_OSK_MODE_BITS) == PIANO_OSK_PINNED ||
             (gPolicy.protectedSession && !gPolicy.automatic &&
              (previous & PIANO_OSK_MODE_BITS) == PIANO_OSK_ALWAYS));

        if (doProbe || doOnce) {
            gTouch.mode = previous;
            scanSnapshot(doProbe);
            if (doProbe) return gUa.ready ? 0 : 1;
            reconcile("startup");
            return 0;
        }

        gPort = IONotificationPortCreate(kIOMainPortDefault);
        if (!gPort) {
            note("IONotificationPortCreate failed");
            return 1;
        }
        IONotificationPortSetDispatchQueue(gPort, dispatch_get_main_queue());

        // Arm IOKit matching/termination watchers and drain initial iterators before reconciling.
        // Arm termination before first-match so a device removed during startup cannot be missed.
        if (IOServiceAddMatchingNotification(gPort, kIOTerminatedNotification,
                                             IOServiceMatching("IOHIDDevice"),
                                             hidTerminatedCallback, NULL, &gHidTermIter) == KERN_SUCCESS) {
            for (io_service_t s; (s = IOIteratorNext(gHidTermIter));) IOObjectRelease(s);
        }
        if (IOServiceAddMatchingNotification(gPort, kIOFirstMatchNotification,
                                             IOServiceMatching(COVER_CLASS),
                                             coverMatchedCallback, NULL, &gCoverMatchIter) == KERN_SUCCESS) {
            drainCoverIterator(gCoverMatchIter, false);
        }
        if (IOServiceAddMatchingNotification(gPort, kIOFirstMatchNotification,
                                             IOServiceMatching("IOHIDDevice"),
                                             hidMatchedCallback, NULL, &gHidMatchIter) == KERN_SUCCESS) {
            drainHidMatched(gHidMatchIter, false);
        }

        CFNotificationCenterAddObserver(CFNotificationCenterGetDistributedCenter(), NULL, uaChangedCallback, UA_CHANGED,
                                        NULL, CFNotificationSuspensionBehaviorDeliverImmediately);

        gRunning = true;
        note("started (session=%s cover=%d ext=%u)",
             sessionName(), gCoverAttached ? 1 : 0, gExternalCount);
        reconcile("startup");
        // The distributed center delivers on the main run loop, which also drains the main queue.
        CFRunLoopRun();
    }
    return 0;
}
