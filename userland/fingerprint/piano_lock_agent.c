// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: mccding/Snapdragon8Elite-Hackintosh PR 18 @ e28f14af (see NOTICE)
#include "piano_ipc.h"
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <membership.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <syslog.h>
#include <uuid/uuid.h>
#include <unistd.h>

typedef void (*SACLockScreenImmediateFn)(void);


static io_connect_t g_root_port = IO_OBJECT_NULL;
static SACLockScreenImmediateFn g_sac_lock = NULL;
static int g_locked_before_sleep = 0;
static int g_sent_locked = -1;
// Only the root installer publishes this identity. Never trust plist arguments
// or environment variables from the Aqua session to identify the owner.
static bool configured_owner(void) {
    int fd = open("/private/var/piano/fingerprint/bin/agent-owner",
                  O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return false;
    struct stat st;
    char text[80] = {0}, uuid_text[37] = {0}, extra;
    bool valid = !fstat(fd, &st) && S_ISREG(st.st_mode) && !st.st_uid &&
                 st.st_nlink == 1 && !(st.st_mode & 022) &&
                 st.st_size > 0 && st.st_size < (off_t)sizeof(text) &&
                 read(fd, text, (size_t)st.st_size) == st.st_size;
    close(fd);
    unsigned owner;
    uuid_t expected, actual;
    if (!valid || sscanf(text, "%u %36s %c", &owner, uuid_text, &extra) != 2 ||
        uuid_parse(uuid_text, expected) || mbr_uid_to_uuid(getuid(), actual)) return false;
    return fp_agent_owner(getuid(), geteuid(), owner, !uuid_compare(expected, actual));
}

static void load_sac_lock(void) {
    static const char *paths[] = {
        "/System/Library/PrivateFrameworks/login.framework/Versions/A/login",
        "/System/Library/PrivateFrameworks/login.framework/login",
        NULL
    };
    for (int i = 0; paths[i]; ++i) {
        void *handle = dlopen(paths[i], RTLD_LAZY | RTLD_LOCAL);
        if (!handle) continue;
        void *sym = dlsym(handle, "SACLockScreenImmediate");
        if (sym) {
            g_sac_lock = (SACLockScreenImmediateFn)sym;
            return;
        }
    }
    syslog(LOG_ERR, "piano-lock-agent: SACLockScreenImmediate not found");
}

static int session_flag(CFDictionaryRef state, CFStringRef key) {
    CFTypeRef value = CFDictionaryGetValue(state, key);
    if (!value) return -1;
    if (CFGetTypeID(value) == CFBooleanGetTypeID()) return CFBooleanGetValue(value) ? 1 : 0;
    int number = 0;
    if (CFGetTypeID(value) == CFNumberGetTypeID() && CFNumberGetValue(value, kCFNumberIntType, &number))
        return number != 0 ? 1 : 0;
    return -1;
}

static int session_state(int *on_console, int *screen_locked) {
    CFDictionaryRef session = CGSessionCopyCurrentDictionary();
    if (!session) return 0;
    int c = session_flag(session, kCGSessionOnConsoleKey);
    int l = session_flag(session, CFSTR("CGSSessionScreenIsLocked"));
    CFRelease(session);
    if (on_console) *on_console = (c == 1);
    if (screen_locked) *screen_locked = (l == 1);
    return 1;
}

static int should_lock_on_sleep(void) {
    CFPropertyListRef val = CFPreferencesCopyAppValue(CFSTR("askForPassword"), CFSTR("com.apple.screensaver"));
    if (!val) return 1;
    int enabled = 1;
    if (CFGetTypeID(val) == CFBooleanGetTypeID()) {
        enabled = CFBooleanGetValue((CFBooleanRef)val) ? 1 : 0;
    } else if (CFGetTypeID(val) == CFNumberGetTypeID()) {
        int n = 1;
        if (CFNumberGetValue((CFNumberRef)val, kCFNumberIntType, &n)) enabled = (n != 0);
    }
    CFRelease(val);
    return enabled;
}

static void notify_daemon(int locked, int force) {
    if (!force && locked == g_sent_locked) return;
    FpRequest request = {.version = FP_VERSION, .action = FP_LOCK_EVENT, .value = (uint32_t)(locked ? 1 : 0)};
    FpReply reply;
    FpCode result = fp_exchange(&request, NULL, NULL, &reply);
    if (result == FP_SUCCESS) g_sent_locked = locked ? 1 : 0;
}

static void lock_screen_now(int wait_for_lock) {
    if (!g_sac_lock || !configured_owner()) return;
    g_sac_lock();
    if (!wait_for_lock) return;
    for (int i = 0; i < 25; ++i) {
        int on_console = 0, locked = 0;
        if (session_state(&on_console, &locked) && locked) break;
        // PR 18 piano_lock_agent.c samples at 20 ms for up to half a second.
        usleep(20000);
    }
}

static void sample(CFRunLoopTimerRef timer, void *unused) {
    (void)timer;
    (void)unused;
    static unsigned ticks = 0;
    bool refresh = (ticks++ % 4) == 0;
    int on_console = 0, locked = 0;
    if (!session_state(&on_console, &locked)) return;
    if (!on_console) { g_sent_locked = -1; return; }
    notify_daemon(locked, refresh);
}

static void screen_note(CFNotificationCenterRef center, void *observer, CFNotificationName name,
                        const void *object, CFDictionaryRef userInfo) {
    (void)center; (void)observer; (void)object; (void)userInfo;
    int on_console = 0, locked = 0;
    if (!session_state(&on_console, &locked) || !on_console) return;
    if (CFEqual(name, CFSTR("com.apple.screenIsLocked"))) notify_daemon(1, 1);
    else if (CFEqual(name, CFSTR("com.apple.screenIsUnlocked"))) notify_daemon(locked, 1);
}

static void wake_check_timer(CFRunLoopTimerRef timer, void *info) {
    (void)timer;
    (void)info;
    int on_console = 0, locked = 0;
    if (!session_state(&on_console, &locked) || !on_console) return;
    if (g_locked_before_sleep) {
        g_locked_before_sleep = 0;
        if (!locked && should_lock_on_sleep()) {
            syslog(LOG_NOTICE, "piano-lock-agent: re-enforcing screen lock after wake");
            lock_screen_now(1);
            (void)session_state(&on_console, &locked);
        }
    }
    notify_daemon(locked, 1);
}

static void power_callback(void *refcon, io_service_t service, natural_t msg_type, void *msg_arg) {
    (void)refcon;
    (void)service;
    switch (msg_type) {
    case kIOMessageCanSystemSleep:
        IOAllowPowerChange(g_root_port, (long)msg_arg);
        break;
    case kIOMessageSystemWillSleep: {
        int on_console = 0, locked = 0;
        if (session_state(&on_console, &locked) && on_console && should_lock_on_sleep()) {
            // Preserve the pre-sleep lock request for wake_check_timer.
            g_locked_before_sleep = 1;
            if (!locked) {
                syslog(LOG_NOTICE, "piano-lock-agent: locking screen before sleep");
                lock_screen_now(1);
            }
            notify_daemon(1, 1);
        } else {
            g_locked_before_sleep = 0;
        }
        IOAllowPowerChange(g_root_port, (long)msg_arg);
        break;
    }
    case kIOMessageSystemHasPoweredOn: {
        int on_console = 0, locked = 0;
        if (session_state(&on_console, &locked) && on_console && (locked || g_locked_before_sleep)) {
            notify_daemon(1, 1);
        }
        CFRunLoopTimerRef timer = CFRunLoopTimerCreate(
            kCFAllocatorDefault, CFAbsoluteTimeGetCurrent() + 0.15, 0, 0, 0, wake_check_timer, NULL);
        if (timer) {
            CFRunLoopAddTimer(CFRunLoopGetCurrent(), timer, kCFRunLoopCommonModes);
            CFRelease(timer);
        }
        break;
    }
    default:
        break;
    }
}

int main(int argc, char **argv) {
    // One-shot invocation only. Keep the resident heartbeat independent of capture.
    if (argc > 1) {
        if (argc != 2 || strcmp(argv[1], "--bio-unlock")) return FP_INVALID;
        int on_console = 0, locked = 0;
        if (!configured_owner() || !session_state(&on_console, &locked) || !on_console || !locked)
            return FP_DENIED;
        FpRequest request = {.version = FP_VERSION, .action = FP_BIO_UNLOCK};
        FpReply reply;
        FpCode code = fp_exchange(&request, NULL, NULL, &reply);
        if (reply.message[0]) fprintf(code == FP_SUCCESS ? stdout : stderr, "%s\n", reply.message);
        return code;
    }
    if (!configured_owner()) return 0;
    openlog("piano-lock-agent", LOG_PID, LOG_AUTH);
    load_sac_lock();

    IONotificationPortRef notify_port = NULL;
    io_object_t notifier = IO_OBJECT_NULL;
    g_root_port = IORegisterForSystemPower(NULL, &notify_port, power_callback, &notifier);
    if (g_root_port != IO_OBJECT_NULL && notify_port) {
        CFRunLoopAddSource(CFRunLoopGetCurrent(),
                           IONotificationPortGetRunLoopSource(notify_port),
                           kCFRunLoopCommonModes);
    }

    CFNotificationCenterRef dist = CFNotificationCenterGetDistributedCenter();
    if (dist) {
        CFNotificationCenterAddObserver(dist, NULL, screen_note, CFSTR("com.apple.screenIsLocked"),
                                        NULL, CFNotificationSuspensionBehaviorDeliverImmediately);
        CFNotificationCenterAddObserver(dist, NULL, screen_note, CFSTR("com.apple.screenIsUnlocked"),
                                        NULL, CFNotificationSuspensionBehaviorDeliverImmediately);
    }

    CFRunLoopTimerRef timer = CFRunLoopTimerCreate(NULL, CFAbsoluteTimeGetCurrent(), 0.5, 0, 0, sample, NULL);
    if (!timer) return 1;
    CFRunLoopAddTimer(CFRunLoopGetCurrent(), timer, kCFRunLoopCommonModes);
    CFRelease(timer);
    CFRunLoopRun();
    return 0;
}
