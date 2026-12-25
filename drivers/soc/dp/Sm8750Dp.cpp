// SPDX-License-Identifier: BSD-2-Clause-Patent
// Last USB-C notification for the wired connector. No MMIO or mux writes.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <kern/thread_call.h>
#include "DpNotification.h"

class Sm8750Dp : public IOService {
    OSDeclareDefaultStructors(Sm8750Dp)
    IOSimpleLock *lock;
    thread_call_t publish;
    sm8750dp::Notification latest;

    static void event(void *ctx, const Sm8750PortEvent *raw) {
        auto *self = static_cast<Sm8750Dp *>(ctx);
        IOSimpleLockLock(self->lock);
        bool accepted = self->latest.receive(*raw);
        IOSimpleLockUnlock(self->lock);
        if (accepted) thread_call_enter(self->publish);
    }

    static bool number(OSDictionary *d, const char *key, unsigned value) {
        OSNumber *n = OSNumber::withNumber(value, 32);
        if (!n) return false;
        bool ok = d->setObject(key, n);
        n->release();
        return ok;
    }

    // A single dictionary keeps rapidly changing HPD, orientation and
    // pin assignment together. No registry work on the charger thread.
    static void report(thread_call_param_t ctx, thread_call_param_t) {
        auto *self = static_cast<Sm8750Dp *>(ctx);
        IOSimpleLockLock(self->lock);
        auto sample = self->latest;
        IOSimpleLockUnlock(self->lock);
        auto state = sample.state();
        auto plan = sm8750dp::plugPlan(state);
        OSDictionary *d = OSDictionary::withCapacity(6);
        bool ok = d && d->setObject("Attached", state.attached ? kOSBooleanTrue : kOSBooleanFalse) &&
            d->setObject("HPD", state.hpd ? kOSBooleanTrue : kOSBooleanFalse) &&
            d->setObject("AltMode", state.dp ? kOSBooleanTrue : kOSBooleanFalse) &&
            number(d, "LaneCount", plan.lanes) && number(d, "Orientation", state.orientation) &&
            number(d, "Sequence", sample.sequence) && self->setProperty("LastPortEvent", d);
        if (d) d->release();
        if (!ok) self->removeProperty("LastPortEvent");
    }

public:
    bool start(IOService *provider) override {
        if (!IOService::start(provider)) return false;
        lock = IOSimpleLockAlloc();
        if (!lock) return false;
        publish = thread_call_allocate_with_options(report, this, THREAD_CALL_PRIORITY_KERNEL, THREAD_CALL_OPTIONS_ONCE);
        static const Sm8750PortClient client = {event};
        if (!publish || sm8750_port_events(&client, this) < 0) {
            if (publish) thread_call_free(publish);
            IOSimpleLockFree(lock);
            return false;
        }
        retain(); // PortEvents has no unregister API; callback owner is resident.
        registerService();
        return true;
    }
};
OSDefineMetaClassAndStructors(Sm8750Dp, IOService)
