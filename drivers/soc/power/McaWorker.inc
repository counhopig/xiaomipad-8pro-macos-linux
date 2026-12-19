// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included by PianoPower.cpp. Only the worker changes control or policy.
// A transport reset discards evidence, never the obligation to restore ICL/FCC/5V.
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

static bool isFloorWrite(uint32_t prop, uint32_t val) {
    return (prop == kPropIcl && (val == 100 || (cpBootOn && val == 0))) ||
           (prop == kPropFcc && val == 500) ||
           (prop == kPropChgEnable && val == 1) ||
           (prop == kPropPdFixed && val == 5000) ||
           (prop == kPropQcVolt && val == 5000) ||
           (prop == kPropCpState && val == 1) ||
           (prop == kPropOtgCfg && val == 0) ||
           (prop == kPropCidCfg && val == 0x708u) ||
           (prop == 0x21002u && val == 0) ||
           (prop == kPropPdVerified && val == 0);
}

static bool isAllowedWrite(uint32_t prop, uint32_t val) {
    if (prop == kPropIcl) return (cpBootOn && val == 0) || (val >= 100 && val <= 3000);
    if (prop == kPropFcc) return val >= 500 && val <= 4000;
    if (prop == kPropChgEnable) return val <= 1;
    if (prop == kPropPdFixed) return val == 5000 || val == 9000;
    if (prop == kPropQcVolt) return val == 5000 || val == 9000;
    if (prop == kPropQcPulse) return cpBootOn && (val == 0x20u || val == 0x10u);
    if (prop == kPropCpState) return val == 1;
    if (prop == kPropOtgCfg) return val == 0;
    if (prop == kPropCidCfg) return val == 0x708u;
    if (prop == 0x21002u || prop == kPropPdVerified) return cpBootOn && val <= 1;
    if (prop >= 0x21003u && prop <= 0x21007u) return cpBootOn;
    if (prop == 0x21008u || prop == 0x21009u) return cpBootOn && val <= 1;
    if (prop == kPropPps) {
        const uint32_t mv = (val >> 16) * 20u, ma = (val & 0xffffu) * 50u;
        return (mv == 9000 && ma >= 500 && ma <= 3000) ||
               (cpBootOn && mv >= 5000 && mv <= 11000 && ma >= 1000 && ma <= 6000);
    }
    return false;
}

// Runs immediately before GLINK submission and, if blocked, after each
// unsuccessful attempt. Never consult the worker's mutable state here.
static int checkWrite(const uint8_t *p, uint32_t n, int again) {
    if (n != 276 || pbat_le32(p) != PBM_OWNER || pbat_le32(p+4) != PBM_TYPE_REQUEST ||
        pbat_le32(p+8) != 2) return 0;
    const uint32_t prop = pbat_le32(p+12), id = pbat_le32(p+16), val = pbat_le32(p+20);
    if (!isAllowedWrite(prop, val)) return 0;
    const bool floor = isFloorWrite(prop, val);
    Sm8750AdspHealth h{};
    if (!again) sm8750_adsp_health(&h);
    const bool raiseOk = !again && !floor && canIncrease(h) && coolConnectors();
    IOLockLock(runtime.lock);
    bool allow = false;
    if (again) {
        if (id == runtime.ticket.id) runtime.ticket.again(id);
        else if (!floor && prop == kPropIcl) { runtime.unsentRaise = id; signal(); }
    } else if (runtime.up && !runtime.count && runtime.permitEpoch == runtime.epoch &&
             liveDomain(h,runtime.permitPd) && (floor || (raiseOk && runtime.joined &&
             runtime.running && !__atomic_load_n(&pdStop,__ATOMIC_RELAXED) &&
             !__atomic_load_n(&inputSuspend,__ATOMIC_RELAXED))))
        allow = runtime.ticket.allow(id,prop,val,runtime.events,uptimeMs());
    if (!again && !allow && id == runtime.ticket.id) {
        runtime.ticket.until = 0;
        signal();
    }
    IOLockUnlock(runtime.lock);
    return allow;
}

static int sendControl(const uint8_t *p, unsigned n) {
    const bool write = pbat_le32(p+8) == 2;
    const uint32_t prop = pbat_le32(p+12), val = pbat_le32(p+20);
    const bool raise = write && !isFloorWrite(prop, val);
    IOLockLock(runtime.lock);
    bool valid = runtime.up && runtime.epoch == session.epoch;
    if (write) {
        if (!raise && prop != kPropIcl) {
            // FCC=500 and vSafe5V=5000 are unconditional safe recovery floors.
            floorEvent = runtime.events;
            floorUntil = uptimeMs() + 1000;
        }
        uint32_t event = control.isPumpOp() ? runtime.events : (raise ? reviewedEvent : floorEvent);
        uint64_t until = control.isPumpOp() ? (uptimeMs() + 1000) : (raise ? raiseUntil : floorUntil);
        valid = valid && !runtime.count && runtime.events == event && uptimeMs() < until;
        if (raise) valid = valid && awake && runtime.joined && runtime.running;
        if (valid) {
            runtime.supervised = true;
            runtime.permitEpoch = session.epoch;
            runtime.permitPd = session.pd;
            runtime.ticket.arm(pbat_le32(p+16),prop,val,event,until);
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
    const bool transitionIgnore = control.settlingHv() || control.hvGrace(now) ||
                                  control.settlingBypass() || control.bypassGrace(now);
    if (busInput.takeInterruption() && !control.recovering() && !transitionIgnore) {
        if (!session.contract.connected || !session.contract.sink) reportPolicy({"detach"});
        else reportPolicy({"readings"});
    }
    if (!active()) return false;
    {
        uint32_t pProp = 0, pVal = 0; bool pWr = false, pOk = false; uint64_t pAt = 0;
        uint8_t pData[16] = {}; uint8_t pLen = 0;
        if (control.takePumpOpDone(pProp, pVal, pWr, pOk, pAt, pData, &pLen)) {
            const bool wasOwning = mcaPump.ownsVolt();
            const bool wasBoardDone = mcaPump.boardConfigured();
            mcaPump.onMcaOpDone(pProp, pVal, pWr, pOk, pAt, pData, pLen);
            if (!wasBoardDone && mcaPump.boardConfigured()) {
                IOLog("PianoPower: board-cfg gen=%u done=0x%x tries=%u\n",
                      session.pd, mcaPump.boardDone(), mcaPump.boardTries());
                controlChanged = true;
            }
            if (mcaPump.takePdoRefresh()) {
                busInput.source.changed(session.contract);
                busInput.cancel(session.contract);
                sm8750_contract_refresh(&session.contract);
                session.contractRefresh = 0;
                directGaugeRefresh = 0;
            }
            if (wasOwning && !mcaPump.ownsVolt()) {
                control.syncAfterPump(100, 500);
                policy.invalidate();
                controlChanged = true;
            }
        }
    }
    if (!session.contract.connected) {
        const bool wasBlocked = control.blocked();
        control.noteDetach();
        if (wasBlocked && !control.blocked()) controlChanged = true;
    }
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
    // During 5 V -> 9 V settle, post-9V UCSI RDO grace, and 0x2003 bypass toggle grace,
    // ADSP/UCSI notifications advance c.generation or send PBM_TYPE_NOTIFY for our own state change.
    // Only withdraw on hard faults, detach, stop/sleep/offline, or settle timeout.
    const bool pumpBusy = mcaPump.ownsVolt() || control.isPumpOp();
    const bool linkedSink = session.contract.connected && session.contract.sink;
    const bool hvWindow = control.settlingHv() ||
                          ((control.hvGrace(now) || control.settlingBypass() || control.bypassGrace(now)) && linkedSink);
    const bool tempStop = !decision.safe && decision.reason && !__builtin_strcmp(decision.reason, "temperature");
    const bool unsafe = hvWindow ? (decision.fault || tempStop || stale) : (!decision.safe || stale);
    // Withdraw cleanly on non-fault interruptions (sleep, thermal pause, PD contract
    // transition); only hard faults, revocation, health, connector heat, or offline latch inhibit.
    if (!pumpBusy && (control.dirty() || control.busy()) &&
        ((!control.recovering() && unsafe) || revoked || (!online && control.waiting()))) {
        control.withdraw(now,possible,decision.fault || revoked || !healthy || !cool || !online);
        controlChanged = true;
    } else if (control.isPumpOp() && (revoked || (!online && control.waiting()))) {
        control.expire(now + 10000u, possible);
        controlChanged = true;
    }
    uint32_t before = control.request();
    const char *beforeState = control.state();
    control.expire(now,possible);
    if (before != control.request() || beforeState != control.state()) controlChanged = true;
    if (runtime.ticket.id != control.request()) runtime.ticket = {};
    IOLockUnlock(runtime.lock);

    if (changed) {
        busInput.source.changed(session.contract);
        busInput.reset(session.contract);
        session.contractRefresh = directGaugeRefresh = 0;
        policy.invalidate();
    }
    if (stale) reportPolicy({!online ? "offline" : !running ? "stop" : !cool ? "connector" : "health"});
    if (decision.safe && decision.hvActive && control.settlingHv()) {
        control.confirmHv(now);
        session.contractRefresh = 0;
        controlChanged = true;
    }
    if ((mcaPump.enabled() || mcaPump.boardCfgEnabled()) && online && !control.busy()) {
        mcaPump.setBoardGeneration(session.pd);
        uint32_t opProp = 0, opVal = 0; bool opWrite = false;
        uint8_t opData[16] = {}; uint8_t opLen = 0;
        if (mcaPump.nextMcaOp(now, opProp, opVal, opWrite, opData, opLen)) {
            keepAwake(true);
            if ((!opWrite || awake || isFloorWrite(opProp, opVal)) &&
                control.startPumpOp(opProp, opVal, opWrite, opLen ? opData : nullptr, opLen)) controlChanged = true;
            else mcaPump.cancelPendingOp();
        }
    }
    const bool holdForPump = mcaPump.ownsVolt() || mcaPump.mayStart() || mcaPump.mippsBusy() || !mcaPump.boardConfigured();
    if (!holdForPump &&
        decision.safe && !control.busy() && !control.blocked() && control.ppsRenewDue(now)) {
        if (grant && now < raiseUntil) {
            keepAwake(true);
            if (awake && control.startPpsRenew()) controlChanged = true;
        }
    }
    const bool wantBypassToggle = decision.wantBypass != control.isBypassOwned() &&
                                  !control.isBypassFailed() && (!decision.wantBypass || control.expected() >= 500);
    const bool wantAction = wantBypassToggle || decision.askHv() || decision.next ||
                            (decision.fcc && decision.fcc != control.fccCurrent());
    if (!holdForPump &&
        decision.safe && wantAction && !control.busy() && !control.blocked()) {
        if (!grant || now >= raiseUntil) reportPolicy({"expired"});
        else {
            keepAwake(true);
            if (!awake) reportPolicy({"assertion"});
            else if (control.offer(decision)) {
                if (!wantBypassToggle) {
                    decision.next = 0;
                    decision.askHvKind = HvKind::None;
                    decision.ppsWord = 0;
                    decision.fcc = 0;
                }
                controlChanged = true;
            }
        }
    }
    if (control.recovering()) policy.invalidate();
    if (online && control.due(now)) {
        if (control.recovering()) {
            busInput.source.revoke(session.contract);
            busInput.reset(session.contract);
        }
        control.send(busInput,now,sendControl);
        controlChanged = true;
    }
    if (controlChanged) {
        controlChanged = false;
        IOLockLock(runtime.lock);
        runtime.supervised = control.dirty() || !mcaPump.sleepReady();
        if (!runtime.supervised) IOLockWakeup(runtime.lock,&runtime.supervised,false);
        IOLockUnlock(runtime.lock);
        keepAwake(control.dirty() || mcaPump.active());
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
