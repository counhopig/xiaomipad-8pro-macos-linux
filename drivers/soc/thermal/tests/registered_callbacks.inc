// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host stand-ins for the XNU entry points used by the scheduler callbacks.
namespace registered_callbacks {

enum perfcontrol_event { CONTEXT_SWITCH, QUANTUM_EXPIRY, THREAD_GROUP_UPDATE, PERFCONTROL_ATTR_UPDATE };
enum {
    PERFCONTROL_CLASS_IDLE = 1,
    PERFCONTROL_CLASS_KERNEL = 2,
    PERFCONTROL_CLASS_REALTIME = 3,
    PERFCONTROL_CLASS_BACKGROUND = 4,
    PERFCONTROL_CLASS_UTILITY = 5,
    PERFCONTROL_CLASS_NONUI = 6,
    PERFCONTROL_CLASS_UI = 7,
    PERFCONTROL_CLASS_ABOVEUI = 8,
    SCHED_PERFCONTROL_CALLBACKS_VERSION_5 = 5,
    PERFCONTROL_CALLOUT_WAKE_UNSAFE = 0x1,
};
enum {
    SM8750_BANDWIDTH_DISPLAY,
    SM8750_BANDWIDTH_CPU0,
    SM8750_BANDWIDTH_CPU1,
    SM8750_BANDWIDTH_UNDERRUN,
    SM8750_BANDWIDTH_USERS,
};
struct BandwidthNote { unsigned user = 0; uint32_t average = 0, peak = 0; bool nowake = false; };
BandwidthNote bandwidthNotes[2]{};
unsigned bandwidthWakeCalls = 0, bandwidthNowakeCalls = 0;
void sm8750_bandwidth(unsigned user, uint32_t average, uint32_t peak) {
    CHECK(user == SM8750_BANDWIDTH_CPU0 || user == SM8750_BANDWIDTH_CPU1);
    ++bandwidthWakeCalls;
    bandwidthNotes[user - SM8750_BANDWIDTH_CPU0] = {user, average, peak, false};
}
void sm8750_bandwidth_nowake(unsigned user, uint32_t average, uint32_t peak) {
    CHECK(user == SM8750_BANDWIDTH_CPU0 || user == SM8750_BANDWIDTH_CPU1);
    ++bandwidthNowakeCalls;
    bandwidthNotes[user - SM8750_BANDWIDTH_CPU0] = {user, average, peak, true};
}
struct perfcontrol_thread_data { int perfctl_class; void *perfctl_state; uint64_t scheduling_latency_at_same_basepri = 0; };
struct perfcontrol_cpu_counters {};
struct sched_perfcontrol_callbacks {
    unsigned version;
    void (*csw)(perfcontrol_event, uint32_t, uint64_t, uint32_t, perfcontrol_thread_data *,
                perfcontrol_thread_data *, perfcontrol_cpu_counters *, uint64_t *);
    void (*state_update)(perfcontrol_event, uint32_t, uint64_t, uint32_t, perfcontrol_thread_data *, uint64_t *);
};
sched_perfcontrol_callbacks installed{};
[[maybe_unused]] void sched_perfcontrol_register_callbacks(sched_perfcontrol_callbacks *table, unsigned bytes)
{
    CHECK(bytes == (table ? sizeof(governor::ThreadLoad) : 0));
    installed = table ? *table : sched_perfcontrol_callbacks{};
}
struct IOSimpleLock { bool held = false; unsigned misses = 0; };
using IOInterruptState = bool;
bool IOSimpleLockTryLock(IOSimpleLock *lock)
{
    if (lock->held) {
        ++lock->misses;
        return false;
    }
    lock->held = true;
    return true;
}
void (*onLockHook)() = nullptr;
IOInterruptState IOSimpleLockLockDisableInterrupt(IOSimpleLock *lock)
{
    CHECK(!lock->held);
    lock->held = true;
    if (onLockHook) {
        auto fn = onLockHook;
        onLockHook = nullptr;
        fn();
    }
    return false;
}
void IOSimpleLockUnlock(IOSimpleLock *lock)
{
    CHECK(lock->held);
    lock->held = false;
}
void IOSimpleLockUnlockEnableInterrupt(IOSimpleLock *lock, IOInterruptState) { IOSimpleLockUnlock(lock); }
// A CPU cannot service an interrupt cross-call from the time XNU loads its
// callback pointer at splsched until it returns and restores interrupts.
struct Dispatch {
    std::mutex irq, callback;
    bool skipIpi = false, slept = false;
    std::promise<bool> first;
    std::once_flag reported;
    std::future<void> stop;
    void report(bool waiting) {
        std::call_once(reported, [&] { first.set_value(waiting); });
    }
    void startStop();
};
Dispatch *remoteCpu;
bool stopOnClock;
uint64_t clockNow;
uint64_t mach_absolute_time()
{
    if (stopOnClock) {
        stopOnClock = false;
        remoteCpu->startStop();
    }
    return clockNow;
}
constexpr bool FALSE = false;
void cpu_broadcast_xcall_simple(bool self, void (*call)(void *), void *arg)
{
    CHECK(!self);
    if (remoteCpu && !remoteCpu->skipIpi) {
        remoteCpu->report(true);
        std::lock_guard<std::mutex> irq(remoteCpu->irq);
        call(arg);
    }
}
void IOSleep(unsigned)
{
    // The secondary does not accept IPIs yet. Resume stop once its admitted
    // callback has returned, even while this CPU still masks interrupts.
    CHECK(remoteCpu && remoteCpu->skipIpi && !remoteCpu->slept);
    remoteCpu->slept = true;
    remoteCpu->report(true);
    std::lock_guard<std::mutex> callback(remoteCpu->callback);
}
int cpuMode = 2;
bool lowPower = false;
static inline void IOLog(const char *, ...) {}

#include "../SchedulerCallbacks.inc"

void Dispatch::startStop()
{
    stop = std::async(std::launch::async, [&] {
        unregisterPerfcontrol();
        report(false);  // Detect removal of the rendezvous without hanging.
    });
    CHECK(first.get_future().get());
}

using IOReturn = int;
constexpr IOReturn kIOReturnSuccess = 0;
constexpr IOReturn kIOReturnBadArgument = -536870206;
struct OSSymbol {
    const char *text;
    bool isEqualTo(const char *other) const { return __builtin_strcmp(text, other) == 0; }
};
struct IOService {
    bool start(IOService *) { return true; }
    bool lastLowPowerProp = false;
    void setProperty(const char *key, bool v) {
        if (__builtin_strcmp(key, "low-power-mode") == 0) lastLowPowerProp = v;
    }
    const OSSymbol *forwarded = nullptr;
    bool waited = false;
    void *args[4]{};
    virtual IOReturn callPlatformFunction(const OSSymbol *name, bool wait, void *a, void *b, void *c, void *d) {
        forwarded = name;
        waited = wait;
        args[0] = a; args[1] = b; args[2] = c; args[3] = d;
        return -1;
    }
};
struct Sm8750Thermal : IOService {
    bool taskDemand = false, fastSwitchReady = true;
    using IOService::callPlatformFunction;
    IOReturn callPlatformFunction(const OSSymbol *, bool, void *, void *, void *, void *) override;
    bool start(IOService *);
    void startPolling() {}
    IOSimpleLock lock, lock1;
    uint32_t mmio = 0, mmio1 = 0;
    bool prepareHardware() {
        schedState = {};
        tracker = {};
        auto &domain = schedState.domains[0];
        domain = makeDomain(kPerfOpps);
        schedState.fcLock[0] = &lock;
        schedState.fcSet[0].chan = &mmio;
        schedState.domainMask[0] = 1;
        schedState.curKhz[0] = kPerfOpps[0];
        schedState.maxKhz[0] = kPerfOpps[15];
        schedState.sched[0].rateLimitAbs = governor::rateLimitUs(domain);
        schedState.sched[0].maxLevel = 15;
        auto &prime = schedState.domains[1];
        prime = makeDomain(kPrimeOpps);
        schedState.fcLock[1] = &lock1;
        schedState.fcSet[1].chan = &mmio1;
        schedState.domainMask[1] = 1ULL << 6;
        schedState.curKhz[1] = kPrimeOpps[0];
        schedState.maxKhz[1] = kPrimeOpps[15];
        schedState.sched[1].rateLimitAbs = governor::rateLimitUs(prime);
        schedState.sched[1].maxLevel = 15;
        schedState.fastSwitchReady = 1;
        schedState.inputBoostDurationAbs = uint64_t(governor::kInputBoostDurationMs) * 1000ULL;
        tracker.halfLife = 32000;
        tracker.base = mach_absolute_time();
        return true;
    }
};

#include "../ThermalServiceStart.inc"

struct TestDomain : Sm8750Thermal {
    TestDomain() {
        clockNow = 0;
        CHECK(start(nullptr));
        CHECK(installed.version == SCHED_PERFCONTROL_CALLBACKS_VERSION_5 && installed.csw && installed.state_update);
    }
    ~TestDomain() { unregisterPerfcontrol(); }
};

void testRegisteredQuantum()
{
    TestDomain hw;
    auto &domain = schedState.domains[0];
    constexpr uint64_t dispatch = 1000000;
    governor::ThreadLoad load{dispatch, governor::kUtilOne * 25 / 32, governor::kUtilOne / 16, 0, 0};
    perfcontrol_thread_data worker{PERFCONTROL_CLASS_NONUI, &load}, idle{PERFCONTROL_CLASS_IDLE, &load};
    clockNow = dispatch;
    installed.csw(CONTEXT_SWITCH, 0, dispatch, 0, &idle, &worker, nullptr, nullptr);
    CHECK(hw.mmio == domain.levels[0].key && schedState.levelChanges[0] == 0);
    const auto core = tracker.cores[0];
    const uint64_t quantum = dispatch + 10000;   // Normal AMP quantum, before the first 100 ms poll.
    clockNow = quantum + 1;
    installed.state_update(THREAD_GROUP_UPDATE, 0, quantum, 0, &worker, nullptr);
    installed.state_update(PERFCONTROL_ATTR_UPDATE, 0, quantum, 0, &worker, nullptr);
    installed.state_update(QUANTUM_EXPIRY, 0, quantum, 0, &idle, nullptr);
    installed.state_update(QUANTUM_EXPIRY, 0, quantum, 0, nullptr, nullptr);
    CHECK(hw.mmio == domain.levels[0].key && schedState.levelChanges[0] == 0);

    hw.lock.held = true;
    installed.state_update(QUANTUM_EXPIRY, 0, quantum, 0, &worker, nullptr);
    CHECK(hw.lock.held && hw.lock.misses == 1 && hw.mmio == domain.levels[0].key);
    hw.lock.held = false;
    installed.state_update(QUANTUM_EXPIRY, 0, quantum, 0, &worker, nullptr);
    CHECK(hw.mmio == domain.levels[15].key && schedState.sched[0].lastUpdate == clockNow);
    CHECK(schedState.levelChanges[0] == 1 && schedState.cswUpdates[0] == 0);
    CHECK(tracker.cores[0].slot == core.slot && tracker.cores[0].burstSlot == core.burstSlot &&
          load.stamp == dispatch);
}
// Stop between XNU loading the pointer and calling it, or after the callback
// has passed admission and is sampling the clock. Both dispatches still own IRQ.
void testUnregister(bool alreadyInside, bool skipIpi = false)
{
    TestDomain hw;
    Dispatch dispatch;
    remoteCpu = &dispatch;
    dispatch.skipIpi = skipIpi;
    governor::ThreadLoad load{};
    perfcontrol_thread_data worker{PERFCONTROL_CLASS_NONUI, &load};
    clockNow = 2000000;
    {
        std::lock_guard<std::mutex> irq(dispatch.irq);
        std::unique_lock<std::mutex> callback(dispatch.callback);
        const auto oldCsw = installed.csw;
        if (alreadyInside) stopOnClock = true;
        else dispatch.startStop();
        oldCsw(CONTEXT_SWITCH, 0, clockNow, 0, nullptr, &worker, nullptr, nullptr);
        CHECK(!installed.csw && !installed.state_update);
        CHECK(tracker.cores[0].rqRunning == alreadyInside);
        CHECK(dispatch.stop.wait_for(std::chrono::seconds(0)) == std::future_status::timeout);
        callback.unlock();
        if (skipIpi) dispatch.stop.wait();
    }
    dispatch.stop.get();
    CHECK(dispatch.slept == skipIpi);
    remoteCpu = nullptr;
    CHECK(hw.start(nullptr));
    CHECK(installed.csw && installed.state_update);
    installed.csw(CONTEXT_SWITCH, 0, ++clockNow, 0, nullptr, &worker, nullptr, nullptr);
    CHECK(tracker.cores[0].rqStamp == clockNow);
}

// A pre-IPI secondary can hold a callback pointer across stop and restart.
void testOldDispatchAfterRestart()
{
    TestDomain hw;
    Dispatch dispatch;
    dispatch.skipIpi = true;
    remoteCpu = &dispatch;
    std::lock_guard<std::mutex> irq(dispatch.irq);
    const auto old = installed;
    clockNow = 3000000;
    unregisterPerfcontrol();
    CHECK(hw.start(nullptr));

    // The new worker is already saturated at the minimum OPP. Releasing
    // that ceiling makes a wrongly admitted stale quantum observable in MMIO.
    ++clockNow;
    governor::ThreadLoad load{clockNow, governor::kUtilOne, governor::kUtilOne, 0, 0};
    perfcontrol_thread_data worker{PERFCONTROL_CLASS_NONUI, &load};
    auto &policy = schedState.sched[0];
    policy.maxLevel = 0;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, nullptr, &worker, nullptr, nullptr);
    CHECK(tracker.cores[0].rqRunning && schedState.levelChanges[0] == 0);
    policy.maxLevel = 15;
    for (uint64_t stale : {tracker.base - 1, tracker.base}) {
        old.state_update(QUANTUM_EXPIRY, 0, stale, 0, &worker, nullptr);
        CHECK(hw.mmio == schedState.domains[0].levels[0].key && schedState.levelChanges[0] == 0);
        old.csw(CONTEXT_SWITCH, 0, stale, 0, &worker, nullptr, nullptr, nullptr);
        CHECK(tracker.cores[0].rqRunning && tracker.cores[0].rqStamp == clockNow && load.stamp == clockNow);
    }
    installed.state_update(QUANTUM_EXPIRY, 0, ++clockNow, 0, &worker, nullptr);
    CHECK(hw.mmio == schedState.domains[0].levels[15].key && schedState.levelChanges[0] == 1);
    remoteCpu = nullptr;
}

void testFilteredSwitches()
{
    TestDomain hw;
    clockNow = 100000;
    governor::ThreadLoad high{clockNow, 0, 0, governor::kUtilOne / 2, 0}, low{clockNow, 0, 0, 0, 0};
    perfcontrol_thread_data a{PERFCONTROL_CLASS_NONUI, &high, 100}, b{PERFCONTROL_CLASS_NONUI, &low, 100};
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, nullptr, &a, nullptr, nullptr);
    for (unsigned i = 0; i < 80; ++i) {
        clockNow += 100;
        installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, i % 2 ? &b : &a, i % 2 ? &a : &b, nullptr, nullptr);
    }
    CHECK(schedState.levelChanges[0] > 1 && schedState.levelChanges[0] <= 9);
    clockNow += 100;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &a, nullptr, nullptr, nullptr);
    CHECK(!schedState.sched[0].nextLevel);

    auto &ds = schedState.sched[0];
    CHECK(!ds.allowSwitch(1, ds.lastUpdate + 1999, tracker.halfLife));
    CHECK(ds.allowSwitch(1, ds.lastUpdate + 2000, tracker.halfLife));
    CHECK(ds.allowSwitch(2, ds.lastUpdate + 1000, tracker.halfLife));
    // Real saturation bypasses the software hold, but never the firmware limit.
    governor::ThreadLoad hot{clockNow, governor::kUtilOne, 0, 0, 0};
    perfcontrol_thread_data runner{PERFCONTROL_CLASS_NONUI, &hot};
    clockNow += 50;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, nullptr, &runner, nullptr, nullptr);
    CHECK(ds.nextLevel == 15);
    clockNow += 50;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &runner, nullptr, nullptr, nullptr);
    CHECK(!ds.nextLevel);
}

void testCappedSaturatedWake()
{
    TestDomain hw;
    auto &ds = schedState.sched[0];
    ds.maxLevel = 10;
    CHECK(ds.rateLimitAbs == 45);
    clockNow = 100000;
    governor::ThreadLoad load{clockNow, governor::kUtilOne, governor::kUtilOne, governor::kUtilOne, 0};
    perfcontrol_thread_data worker{PERFCONTROL_CLASS_NONUI, &load}, idle{PERFCONTROL_CLASS_IDLE, nullptr};
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &idle, &worker, nullptr, nullptr);
    CHECK(ds.nextLevel == 10 && hw.mmio == 10);
    clockNow += 100;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &worker, &idle, nullptr, nullptr);
    CHECK(ds.nextLevel == 0 && hw.mmio == 0 && ds.lastUpdate == clockNow);
    clockNow += 50;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &idle, &worker, nullptr, nullptr);
    CHECK(ds.nextLevel == 10 && hw.mmio == 10 && ds.lastUpdate == clockNow);
}

void testInputBoostWrap()
{
    constexpr uint64_t start = UINT64_MAX - 10000, duration = 50000;
    constexpr auto floor = governor::kInputBoostFloorPerfKhz;
    governor::Tracker active{}, expired{};
    CHECK(active.boostInput(start, duration) == duration);
    CHECK(active.inputBoostFloorKhz(0, start, 1) == floor);
    CHECK(active.inputBoostFloorKhz(0, start + duration - 1, 1) == floor);
    CHECK(!active.inputBoostFloorKhz(0, start + duration, 1));
    CHECK(expired.boostInput(UINT64_MAX - 100000, duration) == duration);
    CHECK(!expired.inputBoostFloorKhz(0, 1, 1));
    expired.expireInputBoost(1);
    CHECK(!expired.inputBoostDeadline);
    governor::Tracker zero{};
    CHECK(!zero.inputBoostFloorKhz(0, start, 1));
    CHECK(zero.boostInput(UINT64_MAX - duration + 1, duration) == duration);
    CHECK(zero.inputBoostFloorKhz(0, UINT64_MAX, 1) == floor);
    CHECK(!zero.inputBoostFloorKhz(0, 0, 1));
    CHECK(zero.boostInput(start, duration) == start + duration);
    zero.expireInputBoost(0);
    CHECK(zero.inputBoostFloorKhz(0, 1, 1) == floor);
}

void testInputBoost()
{
    TestDomain hw;
    const auto &perf = schedState.domains[0];
    const auto &prime = schedState.domains[1];
    const unsigned wantPerf = scmi::slowestAtLeast(perf, governor::kInputBoostFloorPerfKhz);
    const unsigned wantPrime = scmi::slowestAtLeast(prime, governor::kInputBoostFloorPrimeKhz);
    CHECK(wantPerf > 0 && perf.levels[wantPerf].khz == governor::kInputBoostFloorPerfKhz);
    CHECK(wantPrime > 0 && prime.levels[wantPrime].khz == governor::kInputBoostFloorPrimeKhz);

    // Use the same virtual symbol call as both PianoPerfInput.h producers.
    IOService *service = &hw;
    OSSymbol input{"sm8750-perf-input"}, other{"Sm8750DpuInput"};
    auto notify = [&](uintptr_t source) {
        CHECK(service->callPlatformFunction(&input, false, reinterpret_cast<void *>(source),
                                            nullptr, nullptr, nullptr) == kIOReturnSuccess);
    };
    CHECK(service->callPlatformFunction(&other, true, &input, &other, &hw, service) == -1);
    CHECK(hw.forwarded == &other && hw.waited && hw.args[0] == &input && hw.args[1] == &other &&
          hw.args[2] == &hw && hw.args[3] == service);
    CHECK(service->callPlatformFunction(nullptr, false, nullptr, nullptr, nullptr, nullptr) == -1);
    CHECK(!hw.forwarded && !hw.waited && !schedState.inputBoosts);
    cpuMode = 1;
    notify(1);
    cpuMode = 2;
    schedState.fastSwitchReady = 0;
    notify(2);
    schedState.fastSwitchReady = 1;
    CHECK(!schedState.inputBoosts && !tracker.inputBoostDeadline && !hw.mmio && !hw.mmio1);

    using namespace pianotouch;
    notify(0);
    notify(5);
    notify(UINTPTR_MAX);
    using pianokeyboard::Kind;
    auto cover = [&](Kind kind, const uint8_t *data, unsigned n, bool accepted) {
        pianokeyboard::deliverReport(kind, data, n, [&](const uint8_t *, unsigned, bool active) {
            if (active && accepted) notify(kind == Kind::keyboard ? 2 : 3);
        });
    };
    uint8_t key[9]{5, 0, 1}, pointer[7]{};
    cover(Kind::keyboard, key, sizeof(key), true);  // Reserved byte only
    cover(Kind::pointer, pointer, sizeof(pointer), true);
    key[3] = 4;
    pointer[1] = 1;
    cover(Kind::keyboard, key, sizeof(key), false);
    cover(Kind::pointer, pointer, sizeof(pointer), false);
    ScreenSlot slots[kScreenSlots]{};
    uint8_t report[kScreenReportBytes];
    auto touch = [&](uint8_t flags, bool delivered) {
        slots[2] = ScreenSlot{flags, 3, 10, 20};
        screenReport(slots, report);
        if (delivered && activeScreenReport(report)) notify(1);
    };
    touch(0, true);
    touch(kSlotValid, true);
    touch(kSlotValid | kSlotTip | kSlotUntouch, true);
    touch(kSlotValid | kSlotTip, false);
    MtFinger finger{};
    finger.state = kMtStateLift;
    CHECK(!mtActive(&finger, 0) && !mtActive(&finger, 1));
    finger.state = kMtStateStart;
    CHECK(mtActive(&finger, 1));
    CHECK(!schedState.inputBoosts && !tracker.inputBoostDeadline && !hw.mmio && !hw.mmio1);

    // Only Perf lifts while Prime is idle.
    clockNow = 500000;
    touch(kSlotValid | kSlotTip, true);
    CHECK(hw.mmio == perf.levels[wantPerf].key && !hw.mmio1 && schedState.inputBoosts == 1);
    CHECK(tracker.domainDemandKhz(1, clockNow, kPerfOpps[0], kPerfOpps[15]) == governor::kInputBoostFloorPerfKhz);
    governor::ThreadLoad bg{}, ui{};
    tracker.contextSwitch(6, clockNow, nullptr, &bg, kPrimeOpps[0], kPrimeOpps[15], false);
    cover(Kind::keyboard, key, sizeof(key), true);
    CHECK(!hw.mmio1 && schedState.inputCoverage == 50000);
    clockNow += 25000;
    tracker.contextSwitch(6, clockNow, &bg, nullptr);
    tracker.contextSwitch(6, clockNow, nullptr, &ui, kPrimeOpps[0], kPrimeOpps[15]);
    cover(Kind::pointer, pointer, sizeof(pointer), true);
    CHECK(hw.mmio1 == prime.levels[wantPrime].key && schedState.inputBoosts == 3);
    CHECK(schedState.inputRises[0] == 1 && schedState.inputRises[1] == 1);
    CHECK(schedState.inputCoverage == 75000);
    for (unsigned i = 0; i < 3; ++i) CHECK(schedState.inputAccepted[i] == 1);
    CHECK(schedState.inputArrivals[0] == 2 && schedState.inputArrivals[1] == 2);
    CHECK(tracker.inputBoostFloorKhz(0, clockNow + 49999, 1) == governor::kInputBoostFloorPerfKhz);
    CHECK(!tracker.inputBoostFloorKhz(0, clockNow + 50000, 1));
    CHECK(!tracker.inputBoostFloorKhz(1, clockNow + 50000, 1ULL << 6));

    // Thermal ceiling strictly caps input boost.
    schedState.sched[0].maxLevel = 3;
    schedState.sched[0].nextLevel = 0;
    hw.mmio = 0;
    clockNow += 250000;
    notify(2);
    CHECK(hw.mmio == perf.levels[3].key);
    CHECK(tracker.domainDemandKhz(1, clockNow, kPerfOpps[0], kPerfOpps[15], perf.levels[3].khz, 0) ==
          perf.levels[3].khz);

    // A new input cannot jump the firmware interval, even below the floor.
    auto &ds = schedState.sched[0];
    ds.maxLevel = 15;
    const uint64_t ready = ds.lastUpdate + ds.rateLimitAbs;
    clockNow = ready - 1;
    notify(1);
    CHECK(hw.mmio == perf.levels[3].key && ds.nextLevel == 3);
    clockNow = ready;
    notify(2);
    CHECK(hw.mmio == perf.levels[wantPerf].key && ds.nextLevel == wantPerf);
    unregisterPerfcontrol();
    const auto boosts = schedState.inputBoosts, until = tracker.inputBoostDeadline;
    clockNow += schedState.inputBoostDurationAbs;
    notify(3);
    CHECK(schedState.inputBoosts == boosts && tracker.inputBoostDeadline == until);
    registerPerfcontrol();  // TestDomain unregisters the active callbacks on destruction.
}

void testDropWithoutIdleAndBackgroundFloorExclusion()
{
    TestDomain hw;
    const auto &perf = schedState.domains[0];

    // 1. Dropping demand lowers OPP on a thread->thread switch without an intervening idle.
    const unsigned boostLevel = scmi::slowestAtLeast(perf, governor::kInputBoostFloorPerfKhz);
    schedState.inputBoostDurationAbs = 500;
    schedState.sched[0].rateLimitAbs = 1000;
    governor::ThreadLoad bg1{100000, governor::kUtilOne / 16, governor::kUtilOne / 16, 0, 0};
    governor::ThreadLoad bg2{100000, governor::kUtilOne / 16, governor::kUtilOne / 16, 0, 0};
    perfcontrol_thread_data bgT{PERFCONTROL_CLASS_BACKGROUND, &bg1};
    perfcontrol_thread_data bg2T{PERFCONTROL_CLASS_BACKGROUND, &bg2};
    clockNow = 900000;
    boostInputNow(0);
    CHECK(schedState.sched[0].nextLevel == boostLevel);
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, nullptr, &bgT, nullptr, nullptr);
    clockNow += 1000;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &bgT, &bg2T, nullptr, nullptr);
    CHECK(schedState.sched[0].nextLevel < boostLevel);
    CHECK(hw.mmio == perf.levels[schedState.sched[0].nextLevel].key);

    // 2. BACKGROUND and UTILITY handoffs/rapid wakes never build burst or request the 1.69 GHz interactive floor.
    governor::ThreadLoad bgA{100000, governor::kUtilOne / 32, governor::kUtilOne / 32, 0, 0};
    governor::ThreadLoad bgB{100000, governor::kUtilOne / 32, governor::kUtilOne / 32, 0, 0};
    perfcontrol_thread_data bgAT{PERFCONTROL_CLASS_BACKGROUND, &bgA};
    perfcontrol_thread_data utilBT{PERFCONTROL_CLASS_UTILITY, &bgB};
    perfcontrol_thread_data idleT{PERFCONTROL_CLASS_IDLE, nullptr};
    clockNow += 500000;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &bg2T, &idleT, nullptr, nullptr);
    clockNow += 200;  // rapid wake (< 1 ms)
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &idleT, &bgAT, nullptr, nullptr);
    clockNow += 200;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &bgAT, &utilBT, nullptr, nullptr);
    clockNow += 200;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &utilBT, &bgAT, nullptr, nullptr);
    CHECK(tracker.coreInteractiveFloorKhz(0, clockNow) == 0u);
    CHECK((tracker.cores[0].burstSlot & 2047u) == 0u);

    // 3. Default-priority handoffs neither build a burst nor inherit a UI floor.
    governor::ThreadLoad normalA{clockNow, governor::kUtilOne / 32, governor::kUtilOne / 32, 0, 0};
    governor::ThreadLoad normalB = normalA;
    perfcontrol_thread_data normalAT{PERFCONTROL_CLASS_NONUI, &normalA};
    perfcontrol_thread_data normalBT{PERFCONTROL_CLASS_NONUI, &normalB};
    clockNow += 200;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &bgAT, &normalAT, nullptr, nullptr);
    clockNow += 200;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &normalAT, &normalBT, nullptr, nullptr);
    CHECK(tracker.coreInteractiveFloorKhz(0, clockNow) == 0u);
    CHECK((tracker.cores[0].burstSlot & 2047u) == 0u);

    // UI, kernel and real-time handoffs still request the interactive floor.
    governor::ThreadLoad uiA{100000, governor::kUtilOne / 32, governor::kUtilOne / 32, 0, 0};
    governor::ThreadLoad uiB{100000, governor::kUtilOne / 32, governor::kUtilOne / 32, 0, 0};
    governor::ThreadLoad kernA{100000, governor::kUtilOne / 32, governor::kUtilOne / 32, 0, 0};
    governor::ThreadLoad rtA{100000, governor::kUtilOne / 32, governor::kUtilOne / 32, 0, 0};
    perfcontrol_thread_data uiAT{PERFCONTROL_CLASS_UI, &uiA};
    perfcontrol_thread_data uiBT{PERFCONTROL_CLASS_UI, &uiB};
    perfcontrol_thread_data kernT{PERFCONTROL_CLASS_KERNEL, &kernA};
    perfcontrol_thread_data rtT{PERFCONTROL_CLASS_REALTIME, &rtA};
    clockNow += 200;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &normalBT, &uiAT, nullptr, nullptr);
    clockNow += 200;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &uiAT, &uiBT, nullptr, nullptr);
    CHECK(tracker.coreInteractiveFloorKhz(0, clockNow) == governor::kInteractiveFloorKhz);
    clockNow += 200;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &uiBT, &normalAT, nullptr, nullptr);
    CHECK(tracker.coreInteractiveFloorKhz(0, clockNow) == 0u);
    clockNow += 200;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &normalAT, &kernT, nullptr, nullptr);
    CHECK(tracker.coreInteractiveFloorKhz(0, clockNow) == governor::kInteractiveFloorKhz);
    clockNow += 200;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &kernT, &rtT, nullptr, nullptr);
    CHECK(tracker.coreInteractiveFloorKhz(0, clockNow) == governor::kInteractiveFloorKhz);
    clockNow += 200;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &rtT, &utilBT, nullptr, nullptr);
    CHECK(tracker.coreInteractiveFloorKhz(0, clockNow) == 0u);

    // 4. Preempting a migrated high-util thread on a cold core must not dip below going idle,
    //    and demand must fall cleanly once the low-util preemptor switches out.
    clockNow += 500000;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &utilBT, &idleT, nullptr, nullptr);
    clockNow += 500000;
    governor::ThreadLoad heavy{clockNow, governor::kUtilOne, governor::kUtilOne, 0, 0};
    governor::ThreadLoad lightA{clockNow, governor::kUtilOne / 16, governor::kUtilOne / 16, 0, 0};
    governor::ThreadLoad lightB{clockNow, governor::kUtilOne / 16, governor::kUtilOne / 16, 0, 0};
    perfcontrol_thread_data heavyT{PERFCONTROL_CLASS_NONUI, &heavy};
    perfcontrol_thread_data lightAT{PERFCONTROL_CLASS_BACKGROUND, &lightA};
    perfcontrol_thread_data lightBT{PERFCONTROL_CLASS_BACKGROUND, &lightB};
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &idleT, &heavyT, nullptr, nullptr);
    const uint32_t busyKhz =
        tracker.domainDemandKhz(1, clockNow, kPerfOpps[15], kPerfOpps[15], 0, 0);
    CHECK(busyKhz == kPerfOpps[15]);
    clockNow += 100;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &heavyT, &lightAT, nullptr, nullptr);
    CHECK((tracker.cores[0].slot & 2047u) >= governor::kSlotOne * 9 / 10);
    CHECK((tracker.cores[0].fiSlot & 2047u) >= governor::kSlotOne * 9 / 10);
    CHECK(tracker.domainDemandKhz(1, clockNow, kPerfOpps[15], kPerfOpps[15], 0, 0) == kPerfOpps[15]);
    clockNow += 2000;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &lightAT, &lightBT, nullptr, nullptr);
    CHECK((tracker.cores[0].slot & 2047u) < governor::kSlotOne / 2);
    CHECK(tracker.domainDemandKhz(1, clockNow, kPerfOpps[15], kPerfOpps[15], 0, 0) < kPerfOpps[15] / 2);
}

void testShortBurstIdleDropWithoutStuckClock()
{
    TestDomain hw;
    schedState.coreDomain[6] = 1;
    const auto &perf = schedState.domains[0];
    const auto &prime = schedState.domains[1];
    perfcontrol_thread_data idleT{PERFCONTROL_CLASS_IDLE, nullptr};

    // 1. A 2.5 ms burst raises Prime; once its cores idle, the switch to idle itself must lower the cluster to
    //    OPP 0: no later switch would, and the next poll is up to 100 ms away.
    governor::ThreadLoad warm{10000, governor::kUtilOne / 32, governor::kUtilOne / 32,
                              (governor::kUtilOne * 85) / 100, 0};
    perfcontrol_thread_data warmT{PERFCONTROL_CLASS_NONUI, &warm};
    clockNow = 200000;
    warmT.scheduling_latency_at_same_basepri = clockNow - warm.stamp;
    installed.csw(CONTEXT_SWITCH, 6, clockNow, 0, &idleT, &warmT, nullptr, nullptr);
    CHECK(schedState.sched[1].nextLevel > 0 && hw.mmio1 == prime.levels[schedState.sched[1].nextLevel].key);

    clockNow += 2500;
    installed.csw(CONTEXT_SWITCH, 6, clockNow, 0, &warmT, &idleT, nullptr, nullptr);
    CHECK(schedState.sched[1].nextLevel == 0);
    CHECK(hw.mmio1 == prime.levels[0].key);

    // 2. The same for a 460 us UI hand-off that had raised Perf to kInteractiveFloorKhz.
    governor::ThreadLoad uiA{10000, governor::kUtilOne / 32, governor::kUtilOne / 32, 0, 0};
    governor::ThreadLoad uiB{10000, governor::kUtilOne / 32, governor::kUtilOne / 32, 0, 0};
    perfcontrol_thread_data uiAT{PERFCONTROL_CLASS_UI, &uiA};
    perfcontrol_thread_data uiBT{PERFCONTROL_CLASS_UI, &uiB};
    clockNow = 500000;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &idleT, &uiAT, nullptr, nullptr);
    clockNow += 200;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &uiAT, &uiBT, nullptr, nullptr);
    clockNow += 200;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &uiBT, &uiAT, nullptr, nullptr);
    CHECK(schedState.sched[0].nextLevel > 0 && perf.levels[schedState.sched[0].nextLevel].khz >= governor::kInteractiveFloorKhz);

    clockNow += 60;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &uiAT, &idleT, nullptr, nullptr);
    CHECK(schedState.sched[0].nextLevel == 0);
    CHECK(hw.mmio == perf.levels[0].key);
}

void testEstimateFallsPerSleepNotPerPreemption()
{
    TestDomain hw;
    constexpr uint32_t est = (governor::kUtilOne * 85) / 100, low = governor::kUtilOne / 32;
    governor::ThreadLoad heavy{10000, low, low, est, 0}, other{10000, low, low, 0, 0};
    perfcontrol_thread_data idleT{PERFCONTROL_CLASS_IDLE, nullptr};
    perfcontrol_thread_data heavyT{PERFCONTROL_CLASS_NONUI, &heavy}, otherT{PERFCONTROL_CLASS_KERNEL, &other};
    clockNow = 200000;
    heavyT.scheduling_latency_at_same_basepri = clockNow - heavy.stamp;   // runnable since it left the core
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &idleT, &heavyT, nullptr, nullptr);
    for (unsigned i = 0; i < 4; ++i) {
        clockNow += 100;
        installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &heavyT, &otherT, nullptr, nullptr);
        clockNow += 300;
        heavyT.scheduling_latency_at_same_basepri = 300;
        installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &otherT, &heavyT, nullptr, nullptr);
    }
    CHECK(heavy.fiEst == est);

    clockNow += 100;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &heavyT, &idleT, nullptr, nullptr);
    const uint32_t left = heavy.fiUtil;
    CHECK(left < est / 2);
    clockNow += 10000;
    heavyT.scheduling_latency_at_same_basepri = 10;   // woken 10 us ago
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &idleT, &heavyT, nullptr, nullptr);
    CHECK(heavy.fiEst == governor::fade(est, governor::remains(9990, tracker.halfLife)));
}

void testWakeUnsafeRouting()
{
    TestDomain hw;
    bandwidthWakeCalls = 0;
    bandwidthNowakeCalls = 0;
    bandwidthNotes[0] = {};
    bandwidthNotes[1] = {};
    constexpr uint32_t est = (governor::kUtilOne * 85) / 100;
    governor::ThreadLoad heavy{100000, governor::kUtilOne / 32, governor::kUtilOne / 32, est, 0};
    governor::ThreadLoad idleLoad{};
    perfcontrol_thread_data heavyT{PERFCONTROL_CLASS_NONUI, &heavy};
    perfcontrol_thread_data idleT{PERFCONTROL_CLASS_IDLE, &idleLoad};

    // 1. CONTEXT_SWITCH with PERFCONTROL_CALLOUT_WAKE_UNSAFE must route to sm8750_bandwidth_nowake.
    clockNow = 1000000;
    heavy.stamp = clockNow;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, PERFCONTROL_CALLOUT_WAKE_UNSAFE, &idleT, &heavyT, nullptr, nullptr);
    CHECK(schedState.sched[0].nextLevel > 0);
    CHECK(bandwidthWakeCalls == 0 && bandwidthNowakeCalls == 1 && bandwidthNotes[0].nowake);
    CHECK(!hw.lock.held);

    // 2. Drop to idle via WAKE_UNSAFE, then wake via WAKE_UNSAFE and verify QUANTUM_EXPIRY uses nowake.
    clockNow += 2500;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, PERFCONTROL_CALLOUT_WAKE_UNSAFE, &heavyT, &idleT, nullptr, nullptr);
    CHECK(schedState.sched[0].nextLevel == 0);
    CHECK(bandwidthWakeCalls == 0 && bandwidthNowakeCalls == 2 && bandwidthNotes[0].nowake);
    CHECK(!hw.lock.held);

    // Start a fresh low-level run via WAKE_UNSAFE, then let QUANTUM_EXPIRY raise without WAKE_UNSAFE flag.
    governor::ThreadLoad runner{clockNow, governor::kUtilOne * 25 / 32, governor::kUtilOne / 16, 0, 0};
    perfcontrol_thread_data runnerT{PERFCONTROL_CLASS_NONUI, &runner};
    clockNow += 10000;
    runner.stamp = clockNow;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, PERFCONTROL_CALLOUT_WAKE_UNSAFE, &idleT, &runnerT, nullptr, nullptr);
    const unsigned wakeBeforeQ = bandwidthWakeCalls;
    const unsigned nowakeBeforeQ = bandwidthNowakeCalls;
    schedState.sched[0].maxLevel = 1;
    const uint64_t qTime = clockNow + 10000;
    clockNow = qTime + 1;
    installed.state_update(QUANTUM_EXPIRY, 0, qTime, 0, &runnerT, nullptr);
    const unsigned levelAfterQ = schedState.sched[0].nextLevel;
    CHECK(levelAfterQ > 0);
    CHECK(bandwidthWakeCalls == wakeBeforeQ && bandwidthNowakeCalls == nowakeBeforeQ + 1 && bandwidthNotes[0].nowake);
    CHECK(!hw.lock.held);

    // 3. Normal wake-safe CONTEXT_SWITCH routes to sm8750_bandwidth outside fcLock[0].
    clockNow += 10000;
    schedState.sched[0].maxLevel = 15;
    const unsigned wakeBeforeSafe = bandwidthWakeCalls;
    heavy.stamp = clockNow;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &runnerT, &heavyT, nullptr, nullptr);
    CHECK(schedState.sched[0].nextLevel > levelAfterQ);
    CHECK(bandwidthWakeCalls == wakeBeforeSafe + 1 && !bandwidthNotes[0].nowake);
    CHECK(!hw.lock.held);
    std::printf("PASS: registered callbacks WAKE_UNSAFE / quantum deferral\n");
}

void testBandwidthSerializationAndBoostContinue()
{
    TestDomain hw;
    const auto &perf = schedState.domains[0];
    const auto &prime = schedState.domains[1];

    // THM-1: stale high-frequency publish after a newer low-frequency commit must not overwrite the floor.
    bandwidthWakeCalls = 0;
    bandwidthNotes[0] = {};
    schedState.curKhz[0] = perf.levels[15].khz;
    const uint64_t seqHigh = __atomic_add_fetch(&schedState.bwSeq[0], 1u, __ATOMIC_ACQ_REL);
    schedState.curKhz[0] = perf.levels[0].khz;
    const uint64_t seqLow = __atomic_add_fetch(&schedState.bwSeq[0], 1u, __ATOMIC_ACQ_REL);
    publishBandwidth(0, seqLow, true);
    CHECK(bandwidthWakeCalls == 1 && bandwidthNotes[0].peak == governor::memoryKbps(0, perf.levels[0].khz));
    // Preempted thread resuming with seqHigh must not regress the DRAM bandwidth vote.
    publishBandwidth(0, seqHigh, true);
    CHECK(bandwidthWakeCalls == 1 && bandwidthNotes[0].peak == governor::memoryKbps(0, perf.levels[0].khz));

    // THM-1: if a newer commit arrives while bwBusy[0] is held, the active publisher loops and submits the latest khz.
    schedState.bwBusy[0] = 1u;
    schedState.curKhz[0] = perf.levels[1].khz;
    const uint64_t seqDuringBusy = __atomic_add_fetch(&schedState.bwSeq[0], 1u, __ATOMIC_ACQ_REL);
    publishBandwidth(0, seqDuringBusy, true);
    CHECK(bandwidthWakeCalls == 1);  // non-overlapping contract preserved
    schedState.bwBusy[0] = 0u;
    publishBandwidth(0, seqDuringBusy, true);
    CHECK(bandwidthWakeCalls == 2 && bandwidthNotes[0].peak == governor::memoryKbps(0, perf.levels[1].khz));

    // THM-2: if domain 0 loses readiness between the outer check and fcLock[0], boostInputNow() still boosts domain 1.
    clockNow = 2000000;
    schedState.sched[0].nextLevel = 0;
    schedState.sched[1].nextLevel = 0;
    hw.mmio = 0;
    hw.mmio1 = 0;
    governor::ThreadLoad ui{};
    tracker.contextSwitch(6, clockNow, nullptr, &ui, kPrimeOpps[0], kPrimeOpps[15]);
    onLockHook = [] { schedState.fcSet[0].chan = nullptr; };
    boostInputNow(0);
    const unsigned wantPrime = scmi::slowestAtLeast(prime, governor::kInputBoostFloorPrimeKhz);
    CHECK(!onLockHook && hw.mmio == 0 && hw.mmio1 == prime.levels[wantPrime].key);
    schedState.fcSet[0].chan = &hw.mmio;
    std::printf("PASS: bandwidth serialization and boostInputNow domain continue\n");
}

}  // namespace registered_callbacks
