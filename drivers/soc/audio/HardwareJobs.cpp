// SPDX-License-Identifier: BSD-2-Clause-Patent
// Only slow board hardware operations run here. GPR and PCM stay on the audio worker.
#include <kern/thread_call.h>
#include "AudioSequence.h"
#include "HardwareJobs.h"
namespace piano {
namespace {
thread_call_t work;
IOLock *lock;
void (*notifyLocked)();
HardwareAction pending;
void *owner;
bool done;
int result;
void execute(thread_call_param_t,thread_call_param_t) {
    IOLock *l=__atomic_load_n(&lock,__ATOMIC_ACQUIRE);
    IOLockLock(l);
    HardwareAction action=pending;
    void *context=owner;
    IOLockUnlock(l);
    if(!action) return;
    int rc=action(context);
    IOLockLock(l);
    result=rc; done=true;
    notifyLocked();
    IOLockUnlock(l);
}
}
void cancelHardwareJobs() {
    IOLock *l=__atomic_load_n(&lock,__ATOMIC_ACQUIRE);
    if(!l) return;
    IOLockLock(l);
    thread_call_t w=__atomic_load_n(&work,__ATOMIC_ACQUIRE);
    IOLockUnlock(l);
    if(w) thread_call_cancel_wait(w);
    IOLockLock(l);
    pending=nullptr; owner=nullptr; done=false; result=0;
    IOLockUnlock(l);
}
bool initializeHardwareJobs(IOLock *sharedLock,void (*notify)()) {
    cancelHardwareJobs();
    IOLockLock(sharedLock);
    __atomic_store_n(&lock,sharedLock,__ATOMIC_RELEASE);
    notifyLocked=notify;
    pending=nullptr; owner=nullptr; done=false; result=0;
    thread_call_t w=__atomic_load_n(&work,__ATOMIC_ACQUIRE);
    if(!w) {
        w=thread_call_allocate_with_options(execute,nullptr,THREAD_CALL_PRIORITY_KERNEL,THREAD_CALL_OPTIONS_ONCE);
        __atomic_store_n(&work,w,__ATOMIC_RELEASE);
    }
    const bool ok=w!=nullptr;
    IOLockUnlock(sharedLock);
    return ok;
}
bool hasHardwareAction(HardwareAction action) {
    IOLock *l=__atomic_load_n(&lock,__ATOMIC_ACQUIRE);
    if(!l) return false;
    IOLockLock(l);
    bool ours=pending==action;
    IOLockUnlock(l);
    return ours;
}
int runHardwareAction(HardwareAction action,void *context) {
    // Allocation failure leaves the existing output-only synchronous path available.
    thread_call_t w=__atomic_load_n(&work,__ATOMIC_ACQUIRE);
    if(!w) return action(context);
    IOLock *l=__atomic_load_n(&lock,__ATOMIC_ACQUIRE);
    IOLockLock(l);
    if(pending) {
        int rc=ArLocalPending;
        if(pending==action && done) { rc=result; pending=nullptr; done=false; }
        IOLockUnlock(l);
        return rc;
    }
    pending=action; owner=context; done=false;
    IOLockUnlock(l);
    thread_call_enter(w);
    return ArLocalPending;
}
}
