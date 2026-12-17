// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included by ErhaiPower.cpp. Only the worker changes control or policy.
// A transport reset discards evidence, never the obligation to restore ICL.
static bool liveDomain(const Sm8750AdspHealth &h, uint32_t generation) {
    return h.version == SM8750_ADSP_HEALTH_VERSION && h.dsp_up && !h.fatal &&
           h.charger_pd == pdUp && h.charger_generation == generation && reviewing();
}

static bool canIncrease(const Sm8750AdspHealth &h) {
    return !h.fatal_reports && !h.crash[0] && !h.link_generation && h.charger_generation == 1;
}

static bool coolConnectors() {
    constexpr const char *names[] = {PIANO_MCA_CONNECTORS};
    for (const char *name : names) {
        int32_t mc = 0;
        uint64_t at = 0;
        int rc = sm8750_thermal_connector(name,&mc,&at);
        if (!McaProtection::cool(rc,mc,at,uptimeMs())) return false;
    }
    return true;
}

// Runs immediately before GLINK submission and, if blocked, after each
// unsuccessful attempt. Never consult the worker's mutable state here.
static int checkWrite(const uint8_t *p, uint32_t n, int again) {
    if (n != 276 || pbat_le32(p) != PBM_OWNER || pbat_le32(p+4) != PBM_TYPE_REQUEST ||
        pbat_le32(p+8) != 2 || pbat_le32(p+12) != 0x2008) return 0;
    const uint32_t id = pbat_le32(p+16), ma = pbat_le32(p+20);
    Sm8750AdspHealth h{};
    if (!again) sm8750_adsp_health(&h);
    const bool raiseOk = !again && ma > 100 && canIncrease(h) && coolConnectors();
    IOLockLock(runtime.lock);
    bool allow = false;
    if (again) {
        // Revocation may already have retired the ticket while GLINK
        // was sending. The single DSP sender returned without publishing
        // this request. Resolve exactly that outstanding sequence.
        if (id == runtime.ticket.id) runtime.ticket.again(id);
        else if (ma > 100) { runtime.unsentRaise = id; signal(); }
    } else if (runtime.up && !runtime.count && runtime.permitEpoch == runtime.epoch &&
             liveDomain(h,runtime.permitPd) && (ma == 100 || (raiseOk && runtime.joined &&
             runtime.running && !__atomic_load_n(&pdStop,__ATOMIC_RELAXED) &&
             !__atomic_load_n(&inputSuspend,__ATOMIC_RELAXED))))
        allow = runtime.ticket.allow(id,ma,runtime.events,uptimeMs());
    if (!again && !allow && id == runtime.ticket.id) {
        runtime.ticket.until = 0;
        signal();
    }
    IOLockUnlock(runtime.lock);
    return allow;
}

static int sendControl(const uint8_t *p, unsigned n) {
    const bool write = pbat_le32(p+8) == 2;
    const bool raise = write && pbat_le32(p+20) > 100;
    IOLockLock(runtime.lock);
    bool valid = runtime.up && runtime.epoch == session.epoch;
    if (write) {
        uint32_t event = raise ? reviewedEvent : floorEvent;
        uint64_t until = raise ? raiseUntil : floorUntil;
        valid = valid && !runtime.count && runtime.events == event && uptimeMs() < until;
        if (raise) valid = valid && awake && runtime.joined && runtime.running;
        if (valid) {
            // Mark supervision before releasing the lock to a PM callback.
            runtime.supervised = true;
            runtime.permitEpoch = session.epoch;
            runtime.permitPd = session.pd;
            runtime.ticket.arm(pbat_le32(p+16),pbat_le32(p+20),event,until);
        }
    } else if (control.recovering()) {
        floorEvent = runtime.events;
        floorUntil = uptimeMs()+1000;
    }
    IOLockUnlock(runtime.lock);
    if (!valid) return -1;
    if (write) return sm8750_adsp_send_checked(runtime.channel,p,n,checkWrite);
    return sm8750_adsp_send(runtime.channel,p,n);
}

// True reserves the battery owner for a write, its own readback or a
// recovery check. No other MCA transaction can consume its reply.
static bool serviceControl(uint64_t now, bool ready) {
    if (busInput.takeInterruption() && !control.recovering())
        reportPolicy(McaDecision::inhibit("readings"));
    if (!active()) return false;
    Sm8750AdspHealth h{};
    sm8750_adsp_health(&h);
    const bool healthy = canIncrease(h);
    const bool cool = !control.dirty() || control.recovering() || coolConnectors();
    IOLockLock(runtime.lock);
    if (runtime.unsentRaise) {
        controlChanged |= control.notSent(runtime.unsentRaise,now);
        runtime.unsentRaise = 0;
    }
    const bool changed = seenControls != runtime.controls;
    seenControls = runtime.controls;
    const bool running = runtime.joined && runtime.running && !changed &&
        !__atomic_load_n(&pdStop,__ATOMIC_RELAXED) && !__atomic_load_n(&inputSuspend,__ATOMIC_RELAXED);
    const bool online = ready && runtime.up && runtime.epoch == session.epoch && liveDomain(h,session.pd);
    const bool grant = runtime.events == reviewedEvent && !runtime.count && runtime.dropped == reviewedDrops;
    const bool ticket = control.writing() && control.waiting() && runtime.ticket.id == control.request();
    const bool possible = ticket && runtime.ticket.possible;
    const bool revoked = ticket && !possible && (runtime.ticket.event != runtime.events || now >= runtime.ticket.until);
    const bool stale = decision.safe && (!online || !healthy || !running || !cool || reviewedDrops != runtime.dropped);
    const bool unsafe = !decision.safe || stale;
    // Cancel under the same lock the DSP takes to mark a possible send.
    if ((control.dirty() || control.busy()) &&
        ((!control.recovering() && unsafe) || revoked || (!online && control.waiting()))) {
        // A PM or control change below cancels any live scalar review
        // before the next pass. Account for that loss before withdrawing.
        control.withdraw(now,possible,decision.fault || busInput.inReview() || revoked || !healthy || !cool || !online);
        controlChanged = true;
    }
    uint32_t before = control.request();
    control.expire(now,possible);
    if (before != control.request()) controlChanged = true;
    if (runtime.ticket.id != control.request()) runtime.ticket = {};
    IOLockUnlock(runtime.lock);

    if (changed) {
        busInput.source.changed(session.contract);
        busInput.cancel(session.contract);
        session.contractRefresh = directGaugeRefresh = 0;
        policy.invalidate();
    }
    if (stale) reportPolicy({!online ? "offline" : !running ? "stop" : !cool ? "connector" : "health"});
    if (decision.safe && decision.next && !control.busy() && !control.blocked()) {
        if (!grant || now >= raiseUntil) reportPolicy({"expired"});
        else {
            keepAwake(true);
            if (!awake) reportPolicy({"assertion"});
            else if (control.offer(decision)) {
                decision.next = 0;
                controlChanged = true;
            }
        }
    }
    if (control.recovering()) policy.invalidate();
    if (online && control.due(now)) {
        if (control.recovering()) {
            busInput.source.revoke(session.contract);
            busInput.cancel(session.contract);
        }
        control.send(busInput,now,sendControl);
        controlChanged = true;
    }
    if (controlChanged) {
        controlChanged = false;
        IOLockLock(runtime.lock);
        runtime.supervised = control.dirty();
        if (!runtime.supervised) IOLockWakeup(runtime.lock,&runtime.supervised,false);
        IOLockUnlock(runtime.lock);
        keepAwake(control.dirty());
        reportPolicy(decision);
    }
    return control.waiting();
}

// The worker alone does the I/O. A missed deadline does not release its
// obligation. Reserve 100 ms locally for scheduling and PM cancellation
// within the 1 s synchronous budget. Shutdown uses 2 s like PianoPower.
static bool quiesceMca(bool stop) {
    if (!active()) return true;
    uint64_t deadline;
    clock_interval_to_deadline(stop ? 2000 : 1000-100,kMillisecondScale,&deadline);
    IOLockLock(runtime.lock);
    runtime.running = false;
    ++runtime.controls;
    ++runtime.events;
    signal();
    while (runtime.supervised)
        if (IOLockSleepDeadline(runtime.lock,&runtime.supervised,deadline,THREAD_UNINT) == THREAD_TIMED_OUT) break;
    const bool done = !runtime.supervised;
    IOLockUnlock(runtime.lock);
    if (!done) runtime.service->setProperty("McaHandoverUnconfirmed",kOSBooleanTrue);
    return done;
}
