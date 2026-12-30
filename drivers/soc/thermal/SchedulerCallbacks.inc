// SPDX-License-Identifier: BSD-2-Clause-Patent
// The thread-load snapshots advance only on real context switches.
governor::Tracker tracker;
// Shared by scheduler callbacks and the thermal work loop.
struct SchedState {
    scmi::Domain domains[2]{};
    scmi::FastChannel fcSet[2]{};
    int8_t coreDomain[governor::Tracker::kCores]{};
    uint64_t domainMask[2]{};
    uint32_t maxKhz[2]{};
    uint32_t curKhz[2]{};
    governor::SchedutilDomain sched[2]{};
    IOSimpleLock *fcLock[2]{};
    uint64_t levelChanges[2]{};
    uint64_t cswUpdates[2]{};
    uint64_t bwSeq[2]{};         // incremented under fcLock[d] on every commit
    uint64_t bwReportedSeq[2]{}; // latest seq already submitted to sm8750_bandwidth*
    uint32_t bwBusy[2]{};        // non-overlapping drain ownership for domain d
    uint64_t inputBoostDurationAbs = 0;
    uint64_t inputBoosts = 0, inputCoverage = 0;
    uint64_t inputArrivals[4]{}, inputAccepted[4]{}, inputRises[2]{};
    uint32_t callbackState = 0;  // bit 0 admits callbacks, the upper bits count users
    uint32_t fastSwitchReady = 0;
} schedState;
// Admission and counting share one atomic operation so stop cannot see zero
// between an entrant observing the open gate and acquiring its reference.
constexpr uint32_t kOpen = 1, kUser = 2;
struct CallbackScope {
    const bool admitted = (__atomic_fetch_add(&schedState.callbackState, kUser, __ATOMIC_ACQUIRE) & kOpen) != 0;
    ~CallbackScope() { __atomic_fetch_sub(&schedState.callbackState, kUser, __ATOMIC_RELEASE); }
    bool accepts(uint64_t timestamp) const {
        // XNU samples the event before it loads the function pointer. A saved
        // pointer invoked after restart still carries the previous run's time.
        return admitted && timestamp > tracker.base;
    }
};
// Serialises a domain's fast-channel writers (Linux sugov_update_shared's update_lock): the scheduler
// callbacks on its cores and the thermal poll. Allocated once and never freed.
struct FcGuard {
    IOSimpleLock *lock;
    IOInterruptState state;
    explicit FcGuard(IOSimpleLock *l) : lock(l), state(IOSimpleLockLockDisableInterrupt(l)) {}
    ~FcGuard() { IOSimpleLockUnlockEnableInterrupt(lock, state); }
    FcGuard(const FcGuard &) = delete;
    FcGuard &operator=(const FcGuard &) = delete;
};
// The scheduler keeps 64 bytes per thread for the controller (osfmk/arm/thread.h perfcontrol_state).
static_assert(sizeof(governor::ThreadLoad) <= 64, "perfcontrol state");
void reportFrequency(unsigned d, uint32_t khz, bool mayWake = true) {
    const uint32_t peak = governor::memoryKbps(d, khz);
    if (mayWake) sm8750_bandwidth(SM8750_BANDWIDTH_CPU0 + d, 0u, peak);
    else sm8750_bandwidth_nowake(SM8750_BANDWIDTH_CPU0 + d, 0u, peak);
}
// Serialize per-domain bandwidth reports outside fcLock[d] so stale commits cannot overwrite
// a newer frequency floor and calls for one domain never overlap (Sm8750Bandwidth.h).
void publishBandwidth(unsigned d, uint64_t seq, bool mayWake = true) {
    if (__atomic_load_n(&schedState.bwReportedSeq[d], __ATOMIC_ACQUIRE) >= seq) return;
    for (;;) {
        // Pair SEQ_CST with bwBusy=0 and the bwSeq re-read below so ARM64 cannot lose a wakeup.
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (__atomic_exchange_n(&schedState.bwBusy[d], 1u, __ATOMIC_SEQ_CST) != 0u) return;
        const uint64_t curSeq = __atomic_load_n(&schedState.bwSeq[d], __ATOMIC_ACQUIRE);
        const uint64_t repSeq = __atomic_load_n(&schedState.bwReportedSeq[d], __ATOMIC_ACQUIRE);
        if (curSeq > repSeq) {
            const uint32_t latestKhz = __atomic_load_n(&schedState.curKhz[d], __ATOMIC_ACQUIRE);
            reportFrequency(d, latestKhz, mayWake);
            __atomic_store_n(&schedState.bwReportedSeq[d], curSeq, __ATOMIC_RELEASE);
        }
        __atomic_store_n(&schedState.bwBusy[d], 0u, __ATOMIC_SEQ_CST);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (__atomic_load_n(&schedState.bwSeq[d], __ATOMIC_SEQ_CST) <=
            __atomic_load_n(&schedState.bwReportedSeq[d], __ATOMIC_ACQUIRE)) {
            return;
        }
    }
}
inline void setFrequency(unsigned d, uint32_t khz, bool mayWake = true) {
    __atomic_store_n(&schedState.curKhz[d], khz, __ATOMIC_RELEASE);
    const uint64_t seq = __atomic_add_fetch(&schedState.bwSeq[d], 1u, __ATOMIC_SEQ_CST);
    publishBandwidth(d, seq, mayWake);
}
governor::ThreadLoad *threadLoad(struct perfcontrol_thread_data *thread) {
    return thread && thread->perfctl_class != PERFCONTROL_CLASS_IDLE ?
        static_cast<governor::ThreadLoad *>(thread->perfctl_state) : nullptr;
}
bool interactiveFloorEligible(const struct perfcontrol_thread_data *thread) {
    return thread &&
           thread->perfctl_class != PERFCONTROL_CLASS_IDLE &&
           thread->perfctl_class != PERFCONTROL_CLASS_BACKGROUND &&
           thread->perfctl_class != PERFCONTROL_CLASS_UTILITY &&
           thread->perfctl_class != PERFCONTROL_CLASS_NONUI;
}
void updateFrequency(perfcontrol_event event, uint32_t cpu, uint64_t timestamp,
                     governor::ThreadLoad *off, governor::ThreadLoad *on, bool floorEligible, uint64_t onWait,
                     bool wakeUnsafe = false) {
    const int8_t d = cpu < governor::Tracker::kCores ? schedState.coreDomain[cpu] : -1;
    const uint32_t curKhz = d >= 0 ? __atomic_load_n(&schedState.curKhz[d], __ATOMIC_RELAXED) : 0;
    const uint32_t maxKhz = d >= 0 ? schedState.maxKhz[d] : 0;
    const bool quantum = event == QUANTUM_EXPIRY;
    // A quantum continues the same run. liveKhz() projects it from the last real switch.
    if (!quantum) tracker.contextSwitch(cpu, timestamp, off, on, curKhz, maxKhz, floorEligible, onWait);
    if (d < 0 || !schedState.domains[d].count ||
        !__atomic_load_n(&schedState.fastSwitchReady, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&cpuMode, __ATOMIC_RELAXED) != 2) return;
    auto &ds = schedState.sched[d];
    if (!ds.shouldUpdate(mach_absolute_time())) return;
    // Keep saturation visible to the dwell check. clampLevel and commitFast enforce the ceiling.
    const uint32_t reqKhz =
        tracker.domainDemandKhz(schedState.domainMask[d], timestamp, curKhz, maxKhz, 0, unsigned(d));
    unsigned target = scmi::slowestAtLeast(schedState.domains[d], reqKhz);
    const uint32_t curTarget = __atomic_load_n(&ds.nextLevel, __ATOMIC_RELAXED);
    target = ds.clampLevel(target);
    if (target == curTarget || (quantum && target < curTarget)) return;
    uint64_t committedSeq = 0;
    auto commit = [&] {
        if (!(__atomic_load_n(&schedState.callbackState, __ATOMIC_RELAXED) & kOpen) ||
            !__atomic_load_n(&schedState.fastSwitchReady, __ATOMIC_ACQUIRE) ||
            __atomic_load_n(&cpuMode, __ATOMIC_RELAXED) != 2 ||
            !schedState.fcSet[d].ready()) return;
        if (!quantum && reqKhz && reqKhz < maxKhz &&
            !ds.allowSwitch(target, mach_absolute_time(), tracker.halfLife)) return;
        const auto request = quantum ? governor::FastRequest::RiseOnly : governor::FastRequest::Demand;
        const int appliedTarget = ds.commitFast(schedState.fcSet[d], schedState.domains[d], target,
                                                mach_absolute_time, request);
        if (appliedTarget >= 0) {
            __atomic_store_n(&schedState.curKhz[d], schedState.domains[d].levels[appliedTarget].khz, __ATOMIC_RELEASE);
            committedSeq = __atomic_add_fetch(&schedState.bwSeq[d], 1u, __ATOMIC_SEQ_CST);
            __atomic_fetch_add(&schedState.levelChanges[d], 1u, __ATOMIC_RELAXED);
            if (!quantum) __atomic_fetch_add(&schedState.cswUpdates[d], 1u, __ATOMIC_RELAXED);
        }
    };
    if (quantum) {
        // XNU thread_quantum_expire runs at splsched. Never wait on another domain writer here.
        if (!IOSimpleLockTryLock(schedState.fcLock[d])) return;
        commit();
        IOSimpleLockUnlock(schedState.fcLock[d]);
    } else {
        FcGuard guard(schedState.fcLock[d]);
        commit();
    }
    if (committedSeq) {
        // Call outside fcLock[d], and defer thread_call operations when wake-unsafe or at splsched (quantum).
        publishBandwidth(unsigned(d), committedSeq, !wakeUnsafe && !quantum);
    }
}
void contextSwitch(perfcontrol_event event, uint32_t cpu, uint64_t timestamp, uint32_t flags,
                   struct perfcontrol_thread_data *offcore, struct perfcontrol_thread_data *oncore,
                   struct perfcontrol_cpu_counters *, uint64_t *) {
    CallbackScope scope;
    if (!scope.accepts(timestamp)) return;
    updateFrequency(event, cpu, timestamp, threadLoad(offcore), threadLoad(oncore),
                    interactiveFloorEligible(oncore), oncore ? oncore->scheduling_latency_at_same_basepri : 0,
                    (flags & PERFCONTROL_CALLOUT_WAKE_UNSAFE) != 0);
}
void stateUpdate(perfcontrol_event event, uint32_t cpu, uint64_t timestamp, uint32_t flags,
                 struct perfcontrol_thread_data *thread, uint64_t *) {
    CallbackScope scope;
    if (!scope.accepts(timestamp)) return;
    if (event == QUANTUM_EXPIRY && threadLoad(thread))
        updateFrequency(event, cpu, timestamp, nullptr, nullptr, false, 0,
                        (flags & PERFCONTROL_CALLOUT_WAKE_UNSAFE) != 0);
}
void boostInputNow(unsigned source) {
    CallbackScope scope;
    if (!scope.admitted) return;
    __atomic_fetch_add(&schedState.inputArrivals[source], 1u, __ATOMIC_RELAXED);
    if (!__atomic_load_n(&schedState.fastSwitchReady, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&cpuMode, __ATOMIC_RELAXED) != 2) return;
    const uint64_t duration = __atomic_load_n(&schedState.inputBoostDurationAbs, __ATOMIC_RELAXED);
    if (!duration) return;
    const uint64_t now = mach_absolute_time();
    const uint64_t added = tracker.boostInput(now, duration);
    __atomic_fetch_add(&schedState.inputCoverage, added, __ATOMIC_RELAXED);
    __atomic_fetch_add(&schedState.inputAccepted[source], 1u, __ATOMIC_RELAXED);
    __atomic_fetch_add(&schedState.inputBoosts, 1u, __ATOMIC_RELAXED);
    for (unsigned d = 0; d < 2; ++d) {
        const auto &dom = schedState.domains[d];
        if (!dom.count || !schedState.fcSet[d].ready() || !schedState.fcLock[d]) continue;
        auto &ds = schedState.sched[d];
        const uint32_t floor = tracker.inputBoostFloorKhz(d, now, schedState.domainMask[d]);
        if (!floor) continue;
        const unsigned target = ds.clampLevel(scmi::slowestAtLeast(dom, floor));
        if (target <= __atomic_load_n(&ds.nextLevel, __ATOMIC_RELAXED)) continue;
        if (!ds.shouldUpdate(now)) continue;
        uint64_t committedSeq = 0;
        {
            FcGuard guard(schedState.fcLock[d]);
            if (!(__atomic_load_n(&schedState.callbackState, __ATOMIC_RELAXED) & kOpen) ||
                !__atomic_load_n(&schedState.fastSwitchReady, __ATOMIC_ACQUIRE) ||
                __atomic_load_n(&cpuMode, __ATOMIC_RELAXED) != 2) return;
            if (!schedState.fcSet[d].ready() ||
                !tracker.inputBoostFloorKhz(d, mach_absolute_time(), schedState.domainMask[d])) continue;
            const int appliedTarget = ds.commitFast(schedState.fcSet[d], dom, target,
                                                    mach_absolute_time, governor::FastRequest::RiseOnly);
            if (appliedTarget >= 0) {
                __atomic_store_n(&schedState.curKhz[d], dom.levels[appliedTarget].khz, __ATOMIC_RELEASE);
                __atomic_fetch_add(&schedState.inputRises[d], 1u, __ATOMIC_RELAXED);
                committedSeq = __atomic_add_fetch(&schedState.bwSeq[d], 1u, __ATOMIC_SEQ_CST);
                __atomic_fetch_add(&schedState.levelChanges[d], 1u, __ATOMIC_RELAXED);
            }
        }
        if (committedSeq)
            publishBandwidth(d, committedSeq, true);
    }
}
struct sched_perfcontrol_callbacks callbacks;

void registerPerfcontrol() {
    callbacks = {};
    callbacks.version = SCHED_PERFCONTROL_CALLBACKS_VERSION_5;
    callbacks.csw = contextSwitch;
    callbacks.state_update = stateUpdate;
    __atomic_fetch_or(&schedState.callbackState, kOpen, __ATOMIC_RELEASE);
    sched_perfcontrol_register_callbacks(&callbacks, sizeof(governor::ThreadLoad));
}

void unregisterPerfcontrol() {
    __atomic_fetch_and(&schedState.callbackState, ~kOpen, __ATOMIC_ACQ_REL);
    sched_perfcontrol_register_callbacks(nullptr, 0);
    // XNU dispatches at splsched. Cross the IRQ-masked pointer load and return
    // on CPUs accepting IPIs. A secondary can schedule before its first IPI
    // (kern/startup.c, processor_start_thread), so also drain admitted users.
    cpu_broadcast_xcall_simple(FALSE, [](void *) {}, nullptr);
    while (__atomic_load_n(&schedState.callbackState, __ATOMIC_ACQUIRE) != 0)
        IOSleep(1);
}
