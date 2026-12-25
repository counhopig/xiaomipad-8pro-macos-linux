// SPDX-License-Identifier: BSD-2-Clause-Patent
// ASan+UBSan regression test for HardwareJobs cancel/drain and restart reuse.
#include <assert.h>
#include <atomic>
#include <cstdio>
#include <thread>
#include <IOKit/IOLocks.h>
#include <kern/thread_call.h>
#include "AudioSequence.h"
#include "HardwareJobs.h"

struct fake_thread_call {
    thread_call_func_t func = nullptr;
    thread_call_param_t param0 = nullptr;
    std::thread worker;
    std::atomic<bool> active{false};
};

namespace {
std::atomic<int> gAllocs{0};
std::atomic<int> gCancels{0};
std::atomic<int> gNotifies{0};
std::atomic<bool> gInAction{false};
std::atomic<bool> gReleaseAction{false};
std::atomic<int> gActionCalls{0};
std::atomic<bool> gActionDone{false};
IOLock gLock;

void notifyLocked() {
    gNotifies.fetch_add(1, std::memory_order_relaxed);
}

int slowAction(void *) {
    gActionCalls.fetch_add(1, std::memory_order_acq_rel);
    gInAction.store(true, std::memory_order_release);
    while (!gReleaseAction.load(std::memory_order_acquire)) std::this_thread::yield();
    gActionDone.store(true, std::memory_order_release);
    return 7;
}
}  // namespace

thread_call_t thread_call_allocate_with_options(thread_call_func_t func, thread_call_param_t param0,
                                                int, uint32_t) {
    gAllocs.fetch_add(1, std::memory_order_acq_rel);
    auto *c = new fake_thread_call();
    c->func = func;
    c->param0 = param0;
    return c;
}

void thread_call_enter(thread_call_t call) {
    if (call->worker.joinable()) call->worker.join();
    call->active.store(true, std::memory_order_release);
    call->worker = std::thread([call] {
        call->func(call->param0, nullptr);
        call->active.store(false, std::memory_order_release);
    });
}

int thread_call_cancel_wait(thread_call_t call) {
    gCancels.fetch_add(1, std::memory_order_acq_rel);
    if (call && call->worker.joinable()) call->worker.join();
    return 1;
}

int main() {
    assert(piano::initializeHardwareJobs(&gLock, notifyLocked));
    assert(gAllocs.load() == 1);

    // Hold a hardware job in flight and verify cancelHardwareJobs() waits for it to finish.
    assert(piano::runHardwareAction(slowAction, nullptr) == ArLocalPending);
    assert(piano::hasHardwareAction(slowAction));
    while (!gInAction.load(std::memory_order_acquire)) std::this_thread::yield();

    std::atomic<bool> cancelDone{false};
    std::thread canceller([&] {
        piano::cancelHardwareJobs();
        assert(gActionDone.load(std::memory_order_acquire));
        cancelDone.store(true, std::memory_order_release);
    });
    for (int i = 0; i < 1000; ++i) std::this_thread::yield();
    assert(!cancelDone.load(std::memory_order_acquire));
    gReleaseAction.store(true, std::memory_order_release);
    canceller.join();
    assert(gCancels.load() >= 1);
    assert(!piano::hasHardwareAction(slowAction));

    // Restart reuses the existing thread_call_t (zero leak) and still runs actions cleanly.
    assert(piano::initializeHardwareJobs(&gLock, notifyLocked));
    assert(gAllocs.load() == 1);

    gInAction.store(false, std::memory_order_release);
    gActionDone.store(false, std::memory_order_release);
    assert(piano::runHardwareAction(slowAction, nullptr) == ArLocalPending);
    while (!gActionDone.load(std::memory_order_acquire)) std::this_thread::yield();
    piano::cancelHardwareJobs();
    assert(gActionCalls.load() == 2);
    std::puts("audio-hardware-jobs: ok");
    return 0;
}
