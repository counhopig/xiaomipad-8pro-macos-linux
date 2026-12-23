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

static bool isAllowedWrite(uint32_t prop, uint32_t val, bool pumpBusy) {
    if (prop == kPropIcl) return (cpBootOn && val == 0) || (val >= 100 && val <= 3000);
    if (prop == kPropFcc) return val >= 500 && val <= 4000;
    if (prop == kPropChgEnable) return val <= 1;
    if (prop == kPropPdFixed) return val == 5000 || val == 9000 || (val == 12000 && !pumpBusy);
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

static bool sleepWriteAllowedLocked(uint32_t prop, uint32_t val) {
    return runtime.sleepHandover && runtime.sleepIclMa &&
        ((prop == kPropIcl && val == runtime.sleepIclMa) ||
         (prop == kPropFcc && val == runtime.sleepFccMa) ||
         (prop == kPropChgEnable && val == (runtime.sleepAllowCharge ? 1u : 0u)) ||
         ((prop == kPropPdFixed || prop == kPropQcVolt) && val == 5000u));
}

// Runs immediately before GLINK submission and, if blocked, after each
// unsuccessful attempt. Never consult the worker's mutable state here.
static int checkWrite(const uint8_t *p, uint32_t n, int again) {
    if (n != 276 || pbat_le32(p) != PBM_OWNER || pbat_le32(p+4) != PBM_TYPE_REQUEST ||
        pbat_le32(p+8) != 2) return 0;
    const uint32_t prop = pbat_le32(p+12), id = pbat_le32(p+16), val = pbat_le32(p+20);
    const bool floor = isFloorWrite(prop, val);
    Sm8750AdspHealth h{};
    if (!again) sm8750_adsp_health(&h);
    const bool raiseOk = !again && !floor && canIncrease(h) && coolConnectors();
    IOLockLock(runtime.lock);
    bool allow = false;
    const bool sleepOk = sleepWriteAllowedLocked(prop, val);
    if (!isAllowedWrite(prop, val, runtime.pumpBusy)) {
        if (!again && id == runtime.ticket.id) {
            runtime.ticket.until = 0;
            signal();
        }
        IOLockUnlock(runtime.lock);
        return 0;
    }
    if (again) {
        if (id == runtime.ticket.id) runtime.ticket.again(id);
        else if (!floor && prop == kPropIcl) { runtime.unsentRaise = id; signal(); }
    } else if (runtime.up && !runtime.count && runtime.permitEpoch == runtime.epoch &&
             liveDomain(h,runtime.permitPd) && (floor || (raiseOk && runtime.joined &&
             (runtime.running || sleepOk) && !__atomic_load_n(&pdStop,__ATOMIC_RELAXED) &&
             !__atomic_load_n(&inputSuspend,__ATOMIC_RELAXED))))
        allow = runtime.ticket.allow(id,prop,val,runtime.events,uptimeMs());
    if (!again && !allow && id == runtime.ticket.id) {
        runtime.ticket.until = 0;
        signal();
    }
    IOLockUnlock(runtime.lock);
    return allow;
}

// Worker only, under runtime.lock. The asynchronous callback needs just
// the immutable ticket and the pause while the worker parses new evidence.
static McaPumpStamp pumpStamp() {
    return {runtime.epoch,runtime.events,runtime.dropped,runtime.controls,
            runtime.up && runtime.epoch == session.epoch && !runtime.count};
}
static uint64_t pumpDeadline(uint64_t now, uint32_t prop, uint32_t val) {
    if (hasLastMcaReadings && lastMcaReadings.otg) return 0;
    if (!isFloorWrite(prop,val) && (!hasLastMcaReadings || lastMcaReadings.wet || lastMcaReadings.suspend ||
        !runtime.joined || !runtime.running || __atomic_load_n(&pdStop,__ATOMIC_RELAXED) ||
        __atomic_load_n(&inputSuspend,__ATOMIC_RELAXED))) return 0;
    return mcaPump.permitUntil(now,session.pd,session.contract,busInput.source,pumpStamp(),prop,val);
}

static int sendControl(const uint8_t *p, unsigned n) {
    const bool write = pbat_le32(p+8) == 2;
    const uint32_t prop = pbat_le32(p+12), val = pbat_le32(p+20);
    const bool raise = write && !isFloorWrite(prop, val);
    IOLockLock(runtime.lock);
    bool valid = runtime.up && runtime.epoch == session.epoch;
    if (write) {
        const bool sleepWrite = sleepWriteAllowedLocked(prop, val);
        if ((!raise && prop != kPropIcl) || sleepWrite) {
            // Pump handback and autonomous sleep handover also require continuity with the original source.
            floorEvent = runtime.events;
            floorUntil = uptimeMs() + 1000;
        }
        uint32_t event = control.isPumpOp() ? runtime.events : (raise && !sleepWrite ? reviewedEvent : floorEvent);
        const bool guard = control.isPumpOp() && McaPump::guarded(prop,val);
        uint64_t until = guard ? pumpDeadline(uptimeMs(),prop,val) :
                         control.isPumpOp() ? (uptimeMs() + 1000) : (raise && !sleepWrite ? raiseUntil : floorUntil);
        valid = valid && !runtime.count && runtime.events == event && uptimeMs() < until;
        if (raise && !sleepWrite) valid = valid && awake && runtime.joined && runtime.running;
        else if (sleepWrite) valid = valid && runtime.joined &&
            !__atomic_load_n(&pdStop,__ATOMIC_RELAXED) && !__atomic_load_n(&inputSuspend,__ATOMIC_RELAXED);
        if (valid) {
            runtime.supervised = true;
            runtime.permitEpoch = session.epoch;
            runtime.permitPd = session.pd;
            runtime.ticket.arm(pbat_le32(p+16),prop,val,event,until,guard);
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
    const auto inTransition = [](uint64_t at) {
        return control.settlingHv() || control.hvGrace(at) || control.settlingBypass() || control.bypassGrace(at);
    };
    if (busInput.takeInterruption() && !control.recovering() && !inTransition(now)) {
        if (!session.contract.connected || !session.contract.sink) reportPolicy({"detach"});
        else reportPolicy({"readings"});
    }
    if (!active()) return false;
    mcaPump.observeSource(session.contract);
    {
        uint32_t pProp = 0, pVal = 0; bool pWr = false, pOk = false; uint64_t pAt = 0;
        uint8_t pData[16] = {}; uint8_t pLen = 0;
        bool unknown = false;
        if (control.takePumpOpDone(pProp, pVal, pWr, pOk, pAt, pData, &pLen, &unknown)) {
            const bool wasOwning = mcaPump.ownsVolt();
            const bool wasBoardDone = mcaPump.boardConfigured();
            if (pOk && pWr) {
                IOLockLock(runtime.lock);
                // An old reply can account for delivery, never for recovery on a replacement link.
                if (!ready || !runtime.up || runtime.permitEpoch != runtime.epoch ||
                    runtime.epoch != session.epoch || runtime.permitPd != session.pd) {
                    pOk = false;
                    unknown = true;
                } else if (McaPump::guarded(pProp,pVal) && !pumpDeadline(uptimeMs(),pProp,pVal)) {
                    if (isFloorWrite(pProp,pVal)) pOk = false;
                    else mcaPump.revokeRaises();
                }
                IOLockUnlock(runtime.lock);
            }
            mcaPump.onMcaOpDone(pProp, pVal, pWr, pOk, pAt, pData, pLen, unknown);
            if (!wasBoardDone && mcaPump.boardConfigured()) {
                IOLog("PianoPower: board-cfg gen=%u done=0x%x tries=%u\n",
                      session.pd, mcaPump.boardDone(), mcaPump.boardTries());
                controlChanged = true;
            }
            if (mcaPump.takePdoRefresh()) {
                IOLockLock(runtime.lock);
                inspectGuardLocked(busInput.guardRead(),runtime.count);
                busInput.source.changed(session.contract);
                busInput.cancel(session.contract);
                IOLockUnlock(runtime.lock);
                sm8750_contract_refresh(&session.contract);
                session.contractRefresh = 0;
                directGaugeRefresh = 0;
            }
            if (wasOwning && !mcaPump.ownsVolt()) {
                const bool sleepHand = mcaPump.sleepHandover();
                control.syncAfterPump(sleepHand ? mcaPump.setIclMa() : 100u,
                                      sleepHand ? mcaPump.setFccMa() : 500u);
                policy.invalidate();
                controlChanged = true;
            }
            IOLockLock(runtime.lock);
            runtime.pumpBusy = mcaPump.switching() || mcaPump.ownsVolt();
            IOLockUnlock(runtime.lock);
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
    const bool cool = (!control.dirty() && !mcaPump.ownsVolt()) || control.recovering() || coolConnectors();
    IOLockLock(runtime.lock);
    // Health checks and lock acquisition can cross a grant, grace or settle deadline.
    now = uptimeMs();
    if (runtime.unsentRaise) {
        controlChanged |= control.notSent(runtime.unsentRaise,now);
        runtime.unsentRaise = 0;
    }
    const bool changed = seenControls != runtime.controls;
    seenControls = runtime.controls;
    const bool running = runtime.joined && runtime.running && !changed &&
        !__atomic_load_n(&pdStop,__ATOMIC_RELAXED) && !__atomic_load_n(&inputSuspend,__ATOMIC_RELAXED);
    const bool sleepMode = runtime.sleepHandover && !runtime.running;
    const bool wakeReset = runtime.wakeReset;
    runtime.wakeReset = false;
    const bool online = ready && runtime.up && runtime.epoch == session.epoch && liveDomain(h,session.pd);
    const bool grant = runtime.events == reviewedEvent && !runtime.count && runtime.dropped == reviewedDrops;
    const bool ticket = control.writing() && control.waiting() && runtime.ticket.id == control.request();
    const bool possible = ticket && runtime.ticket.possible;
    const bool revoked = ticket && !possible && (runtime.ticket.event != runtime.events || now >= runtime.ticket.until);
    // RDO changes can be our own transition. Stop and sink loss still require handback
    // even between an AskHv ACK and the first eligible high-voltage sample.
    const auto &c = session.contract;
    const bool lostSink = !c.linked || !c.connected || !c.sink || (hasLastMcaReadings && lastMcaReadings.otg);
    const bool stale = !online || !healthy || !running || !cool || reviewedDrops != runtime.dropped || lostSink;
    const bool pumpBusy = mcaPump.active() || mcaPump.switching() || control.isPumpOp();
    const bool guarded = control.isPumpOp() && control.writing() && McaPump::guarded(control.targetProp(),control.target());
    const bool invalidPump = !mcaPump.sameOpService(session.pd) || (guarded &&
        ((!isFloorWrite(control.targetProp(),control.target()) && stale) || !pumpDeadline(now,control.targetProp(),control.target())));
    if (pumpBusy && (stale || (invalidPump && !isFloorWrite(control.targetProp(),control.target()))))
        mcaPump.revokeRaises();
    if (ticket && runtime.ticket.pump) {
        if (invalidPump || !online || runtime.ticket.event != runtime.events) runtime.ticket.until = 0;
        runtime.ticket.paused = false;
    }
    const auto offerStamp = pumpStamp();
    const bool permit = !pumpBusy && !stale && decision.safe && !decision.fault && grant && now < raiseUntil &&
                        policy.reviewCurrent(c, reviewedGeneration, reviewedAt, now);
    // A fresh grant cannot authorize a previous decision's deferred write. If a send
    // was already possible, keep its accounting but bar retry after an 'again' callback.
    const bool invalidVote = !sleepMode && !control.isPumpOp() && control.writing() &&
        !isFloorWrite(control.targetProp(), control.target()) && (!permit || !decision.buckOffered);
    if (invalidVote && possible) runtime.ticket.until = 0;
    const bool sleepKeep = sleepMode && !control.sleepHandedOver() && !control.sleepFaulted();
    const bool unsafe = decision.mustWithdraw(inTransition(now), stale) || (invalidVote && !possible);
    char sleepMsg[128] = {};
    // Withdraw cleanly on non-fault interruptions (thermal pause, PD contract transition,
    // shutdown). System sleep runs an autonomous 5 V Buck handover instead of 100 mA.
    if (sleepMode && !pumpBusy && mcaPump.sleepReady() &&
        !control.isSleepHandover() && !control.sleepHandedOver() && !control.sleepFaulted()) {
        uint64_t sourceAt = 0;
        auto raw = busInput.source.unmapped(session.contract, now, &sourceAt);
        const bool pStop = __atomic_load_n(&pdStop, __ATOMIC_RELAXED) || __atomic_load_n(&inputSuspend, __ATOMIC_RELAXED);
        const bool bypass = __atomic_load_n(&manualBypass, __ATOMIC_RELAXED);
        const bool healthFresh = hasLastHealth && now >= lastHealthAt && now - lastHealthAt <= 15000u;
        const bool readingFresh = hasLastMcaReadings && now >= lastMcaReadingsAt && now - lastMcaReadingsAt <= 15000u;
        const unsigned fixed5 = extractFixed5vMa(session.contract, raw);
        const McaSleepTarget target = computeSleepHandover(
            session.contract, readingFresh ? &lastMcaReadings : nullptr,
            healthFresh ? &lastHealth : nullptr, fixed5,
            online && healthy, cpBootOn && mcaPump.hwFaultLatched(), control.blocked(),
            pStop, policy.isLimitHeld(), policy.isThermalHold(), bypass, policy.isManualBypassLow(),
            control.isBypassFailed());
        runtime.sleepAllowCharge = target.allowCharge;
        runtime.sleepIclMa = target.faultWithdraw ? 0u : target.iclMa;
        runtime.sleepFccMa = target.faultWithdraw ? 0u : (target.allowCharge ? target.fccMa : 500u);
        const bool forceSync = cpBootOn && mcaPump.sleepHandover();
        control.beginSleepHandover(target, now, forceSync);
        mcaPump.setSleepHandover(false);
        snprintf(sleepMsg, sizeof(sleepMsg), "sleep-handover reason=%s icl=%u fcc=%u chg=%u",
                 target.reason, target.iclMa, target.allowCharge ? target.fccMa : 500u,
                 target.allowCharge ? 1u : 0u);
        controlChanged = true;
    } else if (sleepMode && (pumpBusy || !mcaPump.sleepReady()) && cpBootOn) {
        mcaPump.setSleepHandover(true);
        directGaugeRefresh = 0;
    } else if (!sleepMode && !pumpBusy && (control.dirty() || control.busy()) &&
        ((!control.recovering() && unsafe) || revoked || (!online && control.waiting()))) {
        control.withdraw(now,possible,decision.fault || revoked || !healthy || !cool || !online);
        controlChanged = true;
    } else if (sleepMode && !pumpBusy && (revoked || lostSink || !healthy || !cool || (!online && control.waiting())) && control.isSleepHandover()) {
        control.abortSleepHandover(now,possible,!online || revoked || !healthy || !cool);
        controlChanged = true;
    } else if (control.isPumpOp() && !possible && (revoked || invalidPump || !online)) {
        control.cancelPump(now);
        controlChanged = true;
    }
    uint32_t before = control.request();
    const char *beforeState = control.state();
    control.expire(now,possible);
    if (before != control.request() || beforeState != control.state()) controlChanged = true;
    if (runtime.ticket.id != control.request()) runtime.ticket = {};
    if (permit && decision.hvActive && control.settlingHv() && control.isHvOwned() && !control.waiting()) {
        control.confirmHv(now);
        session.contractRefresh = 0;
        controlChanged = true;
    }
    if (changed) {
        inspectGuardLocked(busInput.guardRead(),runtime.count);
        busInput.source.changed(session.contract);
        busInput.reset(session.contract);
    }
    IOLockUnlock(runtime.lock);

    if (sleepMsg[0]) {
        if (runtime.service) runtime.service->setProperty("McaSleepHandover", sleepMsg);
        IOLog("PianoPower: %s\n", sleepMsg);
    }

    if (wakeReset) {
        mcaPump.setSleepHandover(false);
        control.noteWake(!cpBootOn);
        session.contractRefresh = directGaugeRefresh = 0;
        policy.invalidate();
        controlChanged = true;
    }
    if (changed) {
        session.contractRefresh = directGaugeRefresh = 0;
        clearLastMcaReadings();
        policy.invalidate();
    }
    if (stale && decision.safe)
        reportPolicy({!online ? "offline" : !running ? "stop" : !cool ? "connector" : lostSink ? "detach" : "health"});
    if ((mcaPump.enabled() || mcaPump.boardCfgEnabled()) && online && !control.busy()) {
        mcaPump.setBoardGeneration(session.pd);
        uint32_t opProp = 0, opVal = 0; bool opWrite = false;
        uint8_t opData[16] = {}; uint8_t opLen = 0;
        if (mcaPump.nextMcaOp(now, opProp, opVal, opWrite, opData, opLen)) {
            keepAwake(true);
            IOLockLock(runtime.lock);
            const bool admit = !opWrite || !McaPump::guarded(opProp,opVal) ||
                ((isFloorWrite(opProp,opVal) || !stale) && pumpDeadline(uptimeMs(),opProp,opVal));
            IOLockUnlock(runtime.lock);
            if (!admit && !isFloorWrite(opProp,opVal)) mcaPump.revokeRaises();
            if (admit && (!opWrite || awake || isFloorWrite(opProp, opVal)) &&
                control.startPumpOp(opProp, opVal, opWrite, opLen ? opData : nullptr, opLen)) controlChanged = true;
            else mcaPump.cancelPendingOp();
        }
    }
    const bool holdForPump = pumpBusy || mcaPump.mayStart() || mcaPump.mippsBusy() || !mcaPump.boardConfigured() ||
                             mcaPump.retryHold();
    if (!holdForPump && permit && !control.busy() && !control.blocked() && control.ppsRenewDue(now)) {
        keepAwake(true);
        if (awake && control.startPpsRenew()) {
            decision.buckOffered = true;
            controlChanged = true;
        }
    }
    const bool wantBypassToggle = decision.wantBypass != control.isBypassOwned() &&
                                  !control.isBypassFailed() && (!decision.wantBypass || control.expected() >= 500);
    const bool wantAction = wantBypassToggle || decision.askHv() || decision.next ||
                            (decision.fcc && decision.fcc != control.fccCurrent());
    const bool bypassHoldOverride = !pumpBusy && wantBypassToggle && decision.wantBypass;
    if ((!holdForPump || bypassHoldOverride) &&
        decision.safe && wantAction && !control.busy() && !control.blocked()) {
        if (!permit) reportPolicy({"expired"});
        else {
            keepAwake(true);
            if (!awake) reportPolicy({"assertion"});
            else if (control.offer(decision)) {
                if (decision.askHvKind == HvKind::Qc && hasLastMcaReadings)
                    control.rememberQc(offerStamp, session.pd, c.generation, lastMcaReadings.type);
                decision.buckOffered = true;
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
    if (online && control.due(now) && (!pumpBusy || control.isPumpOp() || control.recovering())) {
        if (control.recovering()) {
            IOLockLock(runtime.lock);
            inspectGuardLocked(busInput.guardRead(),runtime.count);
            busInput.source.revoke(session.contract);
            busInput.reset(session.contract);
            IOLockUnlock(runtime.lock);
        }
        control.send(busInput,now,sendControl);
        controlChanged = true;
    }
    if (controlChanged) {
        controlChanged = false;
        bool sleepOkLog = false;
        McaSleepTarget sp{};
        IOLockLock(runtime.lock);
        runtime.pumpBusy = mcaPump.switching() || mcaPump.ownsVolt();
        const bool pendingSleep = runtime.sleepHandover && !control.sleepHandedOver() && !control.sleepFaulted();
        runtime.supervised = control.dirty() || control.pumpUnresolved() || !mcaPump.sleepReady() ||
                             control.isSleepHandover() || pendingSleep;
        const bool sleepDoneNow = control.sleepHandedOver() || (control.sleepFaulted() && !control.dirty() && !control.busy());
        if (sleepDoneNow && runtime.sleepHandover) {
            runtime.sleepHandover = false;
            runtime.sleepIclMa = runtime.sleepFccMa = 0;
            runtime.supervised = control.dirty() || control.pumpUnresolved() || !mcaPump.sleepReady();
            sp = control.sleepPlan();
            sleepOkLog = control.sleepHandedOver();
        }
        if (!runtime.supervised) IOLockWakeup(runtime.lock,&runtime.supervised,false);
        IOLockUnlock(runtime.lock);
        if (sleepOkLog)
            IOLog("PianoPower: sleep-handover-ok reason=%s icl=%u fcc=%u chg=%u\n",
                  sp.reason, sp.iclMa, sp.allowCharge ? sp.fccMa : 500u, sp.allowCharge ? 1u : 0u);
        keepAwake(control.dirty() || control.pumpUnresolved() || !mcaPump.sleepReady() ||
                  (sleepKeep && !control.sleepHandedOver() && !control.sleepFaulted()));
        reportPolicy(decision);
    }
    return control.waiting() || (control.pumpUnresolved() && !control.isPumpOp());
}

// The worker alone does the I/O. A missed deadline does not release its
// obligation. Sleep handover allows up to 3000 ms with SC8541 active (500 ms stop
// guard + 5 V return + autonomous 5 V Buck writes) or 2500 ms for Buck-only.
// Shutdown uses 2 s like PianoPower.
static bool quiesceMca(bool stop) {
    if (!active()) return true;
    IOLockLock(runtime.lock);
    const bool cpLive = cpBootOn && (runtime.pumpBusy || runtime.supervised);
    const unsigned budgetMs = stop ? 2000u : (cpLive ? 3000u : 2500u);
    uint64_t deadline;
    clock_interval_to_deadline(budgetMs, kMillisecondScale, &deadline);
    runtime.sleepHandover = !stop;
    runtime.sleepIclMa = runtime.sleepFccMa = 0;
    if (!stop) runtime.supervised = true;
    runtime.running = false;
    ++runtime.controls;
    ++runtime.events;
    signal();
    while (runtime.supervised)
        if (IOLockSleepDeadline(runtime.lock,&runtime.supervised,deadline,THREAD_UNINT) == THREAD_TIMED_OUT) break;
    const bool done = !runtime.supervised;
    if (!done) {
        runtime.sleepHandover = false;
        runtime.sleepIclMa = runtime.sleepFccMa = 0;
    }
    IOLockUnlock(runtime.lock);
    if (!done) runtime.service->setProperty("McaHandoverUnconfirmed",kOSBooleanTrue);
    return done;
}
