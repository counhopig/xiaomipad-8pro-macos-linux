// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the actual setProperties and private KPI with host IOKit and PMIC stand-ins.
#include "../BootInventory.h"
#include "../../privilege/CallerPrivilege.h"
#include "piano_halt_policy.h"
#include <cassert>

static MockTask caller;
static task_t current_task() { return &caller; }
static uint32_t sm8750_restart_word;
static void sm8750_restart_begin(const char *, int wait) {
    assert(wait == 1);
    sm8750_restart_mark(&sm8750_restart_word);
}
int
#include "prepare.inc"

constexpr int kIOReturnBadArgument = -1, kIOReturnNotReady = -2, kIOReturnIOError = -3, kIOReturnNotFound = -4;
constexpr int kRestartReasonNormal = 0, kRestartReasonBootloader = 2;
struct OSObject { virtual ~OSObject() = default; };
struct OSString : OSObject { const char *getCStringNoCopy() { return "fastboot"; } };
struct OSBoolean : OSObject { bool isTrue() { return false; } };
struct OSDictionary : OSObject {
    OSString value;
    int getCount() { return 1; }
    OSObject *getObject(const char *key) { return !strcmp(key, "request-next") ? &value : nullptr; }
};
#define OSDynamicCast(type, obj) dynamic_cast<type *>(obj)
static void IOLog(const char *, ...) {}
static void IOLockLock(bool) {}
static void IOLockUnlock(bool) {}
static unsigned parseTargetName(const char *) { return 0; }

struct PianoBootMailbox {
    bool fLock = true, fFastbootPending = false, published = false;
    unsigned fSdamPpid = 1, fSdamOffset = 1, fInstalledOs = 0, fSdamTrialOffset = 0;
    int reason = 0, clears = 0;
    stage0_sdam_io sdamIo() {
        return {nullptr, [](void *ctx, uint8_t, uint8_t byte) {
            assert(byte == 0 && sm8750_restart_is_started(&sm8750_restart_word));
            ++static_cast<PianoBootMailbox *>(ctx)->clears;
            return 0;
        }, this, STAGE0_SDAM_MIN_OFFSET};
    }
    int writeRestartReasonLocked(int value) { reason = value; return 0; }
    void publishPendingLocked() { published = fFastbootPending; }
    IOReturn setProperties(OSObject *);
};
#include "setter.inc"

static void request(MockTask task, IOReturn expected, bool busy = false) {
    caller = task;
    sm8750_restart_word = busy ? SM8750_RESTART_WRITING : 0;
    PianoBootMailbox box;
    OSDictionary dict;
    assert(box.setProperties(&dict) == expected);
    const bool ok = expected == kIOReturnSuccess;
    assert(sm8750_restart_is_started(&sm8750_restart_word) == (expected != kIOReturnNotPrivileged));
    assert((box.clears > 0) == ok && box.reason == (ok ? 2 : 0));
    assert(box.fFastbootPending == ok && box.published == ok);
}

int main() {
    request({501, 501, true}, kIOReturnSuccess); // PianoStatus
    request({0, 501, false}, kIOReturnSuccess); // sudo boot-switch
    request({501, 501, false}, kIOReturnNotPrivileged);
    request({502, 501, true}, kIOReturnNotPrivileged);
    request({501, 501, true}, kIOReturnIOError, true);
}
