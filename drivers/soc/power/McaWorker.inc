// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included by PianoPower.cpp. Only the worker changes control or policy.
// A transport reset discards evidence, never the obligation to restore ICL/FCC/5V.
static bool domainUp(const Sm8750AdspHealth &h, uint32_t generation) {
    return h.version == SM8750_ADSP_HEALTH_VERSION && h.dsp_up && !h.fatal &&
           h.charger_pd == pdUp && h.charger_generation == generation;
}

static bool liveDomain(const Sm8750AdspHealth &h, uint32_t generation) {
    return domainUp(h, generation) && reviewing();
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

// Worker only. Ingress advances events before queueing a notification,
// so the transport callback needs only the immutable event on its ticket.
static bool sleepSourceCurrentLocked() {
    return runtime.sleepHandover && runtime.events == runtime.sleepEvent && !session.contract.notify_pending;
}

static bool receiveControlLocked(const uint8_t *p, unsigned n, uint64_t now) {
    // A pending LowerHv ACK can clear ownership before the first post-stop pass.
    if (runtime.shutdownPending && control.isHvOwned()) runtime.verifyVbus = true;
    // The final stability review grants both Raise and Verify. floorEvent
    // belongs to rollback reads and may predate this probe by a sleep cycle.
    const bool current = control.probingBus() ?
        runtime.running && !runtime.sleepHandover && runtime.events == control.busRecovery().windowEvent :
        control.isSleepHandover() ? sleepSourceCurrentLocked() : floorEvent == runtime.events;
    const bool quiesced = sleepSourceCurrentLocked() && floorEvent + 1u == runtime.sleepEvent;
    return control.receive(p, n, now, current, quiesced);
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
             domainUp(h,runtime.permitPd) &&
             ((reviewing() && (floor || (raiseOk && runtime.joined &&
               (runtime.running || sleepOk) && !chargeConfig.snapshot().stopRequested()))) ||
              (runtime.rollbackOnly && floor)))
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
        !runtime.joined || !runtime.running || chargeConfig.snapshot().stopRequested())) return 0;
    return mcaPump.permitUntil(now,session.pd,session.contract,busInput.source,pumpStamp(),prop,val);
}

// Serialize publication with receive(). Reliable enqueue copies the frame
// without calling back into the client. A failed enqueue grants no slot.
static int sendMcaGet(const uint8_t *p, unsigned n) {
    const auto prop = pbat_le32(p+12);
    if (!runtime.normalGet.shared(prop)) return sm8750_adsp_send(runtime.channel,p,n);
    IOLockLock(runtime.lock);
    runtime.normalGet = {};
    const int rc = runtime.up && runtime.epoch == session.epoch ? sm8750_adsp_send(runtime.channel,p,n) : -1;
    if (!rc) runtime.normalGet = {session.epoch,session.pd,prop,pbat_le32(p+16),uptimeMs()};
    IOLockUnlock(runtime.lock);
    return rc;
}

static int sendControl(const uint8_t *p, unsigned n) {
    const bool write = pbat_le32(p+8) == 2;
    const uint32_t prop = pbat_le32(p+12), val = pbat_le32(p+20);
    const bool floor = isFloorWrite(prop, val);
    // A reviewed enable must expire with its grant even though emergency
    // RestoreChg uses the same wire value on the independent floor ticket.
    const bool raise = write && (control.releasingBypass() || !floor);
    IOLockLock(runtime.lock);
    const bool reviewOk = reviewing();
    const bool rollbackOk = !reviewOk && runtime.rollbackOnly && (!write || floor);
    bool valid = runtime.up && runtime.epoch == session.epoch && (reviewOk || rollbackOk);
    // Lower inherits the Inspect window. Only a new Inspect under the
    // quiesce event may authorize floor recovery during sleep withdrawal.
    if (control.syncingFloor()) {
        const bool current = control.sleepFaulted() ? sleepSourceCurrentLocked() :
            runtime.running && !runtime.sleepHandover && runtime.events == reviewedEvent;
        valid = valid && current && runtime.joined && !runtime.pumpBusy && !chargeConfig.snapshot().stopRequested();
    }
    if (write) {
        const bool sleepWrite = control.isSleepHandover() && sleepWriteAllowedLocked(prop, val);
        const bool sleepRaise = control.isSleepHandover() && raise && (prop == kPropIcl || prop == kPropFcc);
        if ((!raise && prop != kPropIcl) || (sleepWrite && !sleepRaise)) {
            floorEvent = runtime.events;
            floorUntil = uptimeMs() + 1000;
        }
        uint32_t event = control.isPumpOp() ? runtime.events : (raise && !sleepWrite ? reviewedEvent : floorEvent);
        const bool guard = control.isPumpOp() && McaPump::guarded(prop,val);
        uint64_t until = guard ? pumpDeadline(uptimeMs(),prop,val) :
                         control.isPumpOp() ? (uptimeMs() + 1000) : (raise && !sleepWrite ? raiseUntil : floorUntil);
        if (sleepRaise) {
            valid = valid && sleepWrite && sleepSourceCurrentLocked();
            event = runtime.sleepEvent;
            until = uptimeMs() + 1000;
        }
        valid = valid && !runtime.count && runtime.events == event && uptimeMs() < until;
        if (rollbackOk) valid = valid && !raise && !control.isSleepHandover();
        if (raise && !sleepWrite) valid = valid && awake && runtime.joined && runtime.running;
        else if (sleepWrite) valid = valid && runtime.joined && !chargeConfig.snapshot().stopRequested();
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
    return sendMcaGet(p,n);
}

// An ACK for a 5 V request does not measure VBUS. Use the existing McaPolicy.h
// sink review and its 4.5-5.5 V band, with the voltage read issued after release.
static void shutdownVoltageLocked(uint64_t issued, uint32_t uv) {
    if (!runtime.shutdownPending || !runtime.releasedAt || issued <= runtime.releasedAt ||
        runtime.supervised || runtime.pumpBusy || runtime.count || uv < 4500000 || uv > 5500000) return;
    runtime.shutdownPending = false;
    IOLockWakeup(runtime.lock, &runtime.supervised, false);
}

static bool needsSupervisionLocked() {
    return control.dirty() || control.pumpUnresolved() || !mcaPump.sleepReady() ||
           (control.recovering() && !control.syncingFloor()) ||
           control.isSleepHandover() || runtime.sleepHandover;
}

static bool needsRollbackLocked() {
    return needsSupervisionLocked() || control.busy() || runtime.pumpBusy ||
           control.sleepHandedOver() || mcaPump.active() || mcaPump.mippsBusy();
}

// True reserves the battery owner for a write, its own readback or a
// recovery check. No other MCA transaction can consume its reply.
static bool serviceControl(uint64_t now, bool ready) {
    const auto inTransition = [](uint64_t at) {
        return control.settlingHv() || control.hvGrace(at) || control.settlingBypass() || control.bypassGrace(at);
    };
    auto discardFailedBypass = [] {
        if (decision.wantBypass && control.isBypassFailed())
            reportPolicy({decision.thermalBypass() ? "temperature" : "hold"});
    };
    discardFailedBypass(); // A reply may have rejected the toggle since the last pass.
    if (busInput.takeInterruption() && !decision.fault && !control.recovering() && !inTransition(now)) {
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
            // Consuming a write clears pumpUnresolved(), even on an offline timeout.
            controlChanged |= pWr;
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
    if (!session.contract.connected && session.contract.linked && !session.contract.quarantined &&
        !session.contract.connector_event && sm8750_contract_status_fresh(&session.contract, now) &&
        !mcaPump.ownsVolt() && !mcaPump.switching()) {
        const bool wasBlocked = control.blocked();
        control.noteDetach();
        if (wasBlocked && !control.blocked()) controlChanged = true;
    }
    Sm8750AdspHealth h{};
    sm8750_adsp_health(&h);
    const bool healthy = canIncrease(h);
    const bool checkCool = control.busRecovery().candidate || control.busRecovery().attempted;
    const bool cool = (!checkCool && ((!control.dirty() && !mcaPump.ownsVolt()) || control.recovering())) || coolConnectors();
    IOLockLock(runtime.lock);
    // Health checks and lock acquisition can cross a grant, grace or settle deadline.
    now = uptimeMs();
    if (runtime.unsentRaise) {
        controlChanged |= control.notSent(runtime.unsentRaise,now);
        runtime.unsentRaise = 0;
    }
    const bool changed = seenControls != runtime.controls;
    seenControls = runtime.controls;
    const ChargeRequestSnapshot req = chargeConfig.snapshot();
    const bool running = runtime.joined && runtime.running && !changed && !req.stopRequested();
    const bool sleepMode = runtime.sleepHandover && !runtime.running;
    const bool wakeReset = runtime.wakeReset;
    runtime.wakeReset = false;
    const bool online = ready && runtime.up && runtime.epoch == session.epoch && liveDomain(h,session.pd);
    const bool rollbackOnline = ready && runtime.up && runtime.epoch == session.epoch &&
                                domainUp(h,session.pd) && runtime.rollbackOnly;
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
    if (runtime.shutdownPending && (control.isHvOwned() || mcaPump.ownsVolt() || runtime.pumpBusy))
        runtime.verifyVbus = true;
    const bool holdForPump = pumpBusy || mcaPump.mayStart() || mcaPump.mippsBusy() || !mcaPump.boardConfigured() ||
                             mcaPump.retryHold();
    const bool floorAllowed = !stale && !runtime.sleepHandover && !runtime.pumpBusy &&
                              decision.floorMismatch && runtime.events == reviewedEvent;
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
        (control.releasingBypass() || !isFloorWrite(control.targetProp(), control.target())) &&
        (!permit || !decision.buckOffered);
    if (invalidVote && possible) runtime.ticket.until = 0;
    const bool pumpFault = mcaPump.hwFaultLatched() || mcaPump.guardStop();
    const bool hard = !healthy || !cool || pumpFault || policy.isThermalHold() ||
                      decision.thermalBypass() || !__builtin_strcmp(decision.reason ? decision.reason : "", "temperature");
    const bool clear = !stale && !hard && !runtime.sleepHandover && !wakeReset && !holdForPump &&
                       !runtime.pumpBusy && !mcaPump.ownsVolt() && !runtime.ticket.id && hasLastMcaReadings &&
                       runtime.events == reviewedEvent && !c.notify_pending && !c.connector_event;
    const bool transientBus = decision.fresh && decision.transientBus &&
                              clear && grant && !revoked && now < raiseUntil &&
                              policy.reviewCurrent(c, reviewedGeneration, reviewedAt, now);
    const bool retryBus = control.reviewBus(decision, lastMcaReadings, c, lastMcaReadingsAt,
                                            reviewedEvent, permit, clear, hard || revoked, transientBus);
    const bool unsafe = (control.blocked() && (control.dirty() || control.probingBus())) ||
                        decision.mustWithdraw(inTransition(now), stale) || (invalidVote && !possible);
    // An incomplete refresh can replace the verdict but keep the last complete sample.
    const bool recoveryPending = control.recovering() || decision.floorMismatch ||
        (hasLastMcaReadings && (lastMcaReadings.icl != control.expected() || lastMcaReadings.aiclOn > 1));
    const bool floorCurrent = !sleepMode ? floorAllowed && !revoked :
        sleepSourceCurrentLocked() && online && healthy && !lostSink && runtime.joined && !runtime.pumpBusy &&
        !req.stopRequested() && mcaPump.sleepReady() && (control.sleepFaulted() ? !revoked : reviewedEvent + 1u == runtime.sleepEvent);
    if (control.syncingFloor() && (holdForPump || !floorCurrent)) {
        control.withdraw(now, possible, false);
        controlChanged = true;
    }
    char sleepMsg[128] = {};
    // Withdraw cleanly on non-fault interruptions (thermal pause, PD contract transition,
    // shutdown). System sleep runs an autonomous 5 V Buck handover instead of 100 mA.
    if (sleepMode && !pumpBusy && mcaPump.sleepReady() &&
        !control.isSleepHandover() && !control.sleepHandedOver() && !control.sleepFaulted()) {
        uint64_t sourceAt = 0;
        auto raw = busInput.source.unmapped(session.contract, now, &sourceAt);
        const bool pStop = req.stopRequested();
        const bool bypass = req.manualBypass;
        const bool healthFresh = sleepSnapshotFresh(hasLastHealth, lastHealthAt, now);
        // Quiesce itself advances events once to revoke awake tickets. Only
        // a sample from that boundary or its immediate predecessor is valid.
        const bool readingFresh = sleepSnapshotFresh(hasLastMcaReadings, lastMcaReadingsAt, now) &&
            sleepSourceCurrentLocked() && (lastMcaReadingsEvent == runtime.sleepEvent ||
                                           lastMcaReadingsEvent + 1u == runtime.sleepEvent);
        const unsigned fixed5 = extractFixed5vMa(session.contract, raw);
        const McaSleepTarget target = computeSleepHandover(
            session.contract, readingFresh ? &lastMcaReadings : nullptr,
            healthFresh ? &lastHealth : nullptr, fixed5,
            online && healthy, cpBootOn && mcaPump.hwFaultLatched(),
            control.blocked() || control.probingBus() || decision.fault || recoveryPending,
            pStop, policy.isLimitHeld(), policy.isThermalHold(), bypass, policy.isManualBypassLow(),
            control.isBypassFailed());
        runtime.sleepAllowCharge = target.allowCharge;
        runtime.sleepIclMa = target.faultWithdraw ? 0u : target.iclMa;
        runtime.sleepFccMa = target.faultWithdraw ? 0u : (target.allowCharge ? target.fccMa : 500u);
        const bool forceSync = cpBootOn && mcaPump.sleepHandover();
        control.beginSleepHandover(target, now, forceSync, possible);
        mcaPump.setSleepHandover(false);
        snprintf(sleepMsg, sizeof(sleepMsg), "sleep-handover reason=%s icl=%u fcc=%u chg=%u",
                 target.reason, target.iclMa, target.allowCharge ? target.fccMa : 500u,
                 target.allowCharge ? 1u : 0u);
        controlChanged = true;
    } else if (sleepMode && (pumpBusy || !mcaPump.sleepReady()) && cpBootOn) {
        mcaPump.setSleepHandover(true);
        directGaugeRefresh = 0;
    } else if (!sleepMode && !pumpBusy && !online && runtime.rollbackOnly && control.isSleepHandover()) {
        control.abortSleepHandover(now,possible,true);
        controlChanged = true;
    } else if (!sleepMode && !pumpBusy && (control.dirty() || control.busy()) &&
        ((!control.recovering() && unsafe) || revoked || (!online && control.waiting()))) {
        if (control.isSleepHandover())
            control.abortSleepHandover(now,possible,decision.fault || revoked || !healthy || !cool || !online);
        else
            control.withdraw(now,possible,decision.fault || revoked || !healthy || !cool || !online,transientBus);
        controlChanged = true;
    } else if (sleepMode && !pumpBusy && control.isSleepHandover() &&
               (control.blocked() || !sleepSourceCurrentLocked() || revoked || lostSink || !healthy || !cool ||
                (!online && (control.waiting() || runtime.rollbackOnly)))) {
        control.abortSleepHandover(now,possible,!online || revoked || !healthy || !cool);
        controlChanged = true;
    } else if (control.isPumpOp() && !possible &&
               (revoked || invalidPump || (!online && !(rollbackOnline && control.writing() &&
                isFloorWrite(control.targetProp(), control.target()))))) {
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
    const bool wasAwake = awake != 0;
    if (rollbackOnline && !online && mcaPump.mippsBusy()) mcaPump.abortMipps();
    if ((mcaPump.enabled() || mcaPump.boardCfgEnabled()) &&
        (online || (rollbackOnline && (mcaPump.active() || !mcaPump.sleepReady() || mcaPump.mippsBusy()))) &&
        !control.busy()) {
        mcaPump.setBoardGeneration(session.pd);
        uint32_t opProp = 0, opVal = 0; bool opWrite = false;
        uint8_t opData[16] = {}; uint8_t opLen = 0;
        const bool wasMippsBusy = mcaPump.mippsBusy();
        if (mcaPump.nextMcaOp(now, opProp, opVal, opWrite, opData, opLen)) {
            keepAwake(true);
            IOLockLock(runtime.lock);
            const bool allowOp = reviewing() || !opWrite || isFloorWrite(opProp, opVal);
            const bool admit = allowOp && (!opWrite || !McaPump::guarded(opProp,opVal) ||
                ((isFloorWrite(opProp,opVal) || !stale) && pumpDeadline(uptimeMs(),opProp,opVal)));
            IOLockUnlock(runtime.lock);
            if (!admit && !isFloorWrite(opProp,opVal)) mcaPump.revokeRaises();
            if (admit && (!opWrite || awake || isFloorWrite(opProp, opVal)) &&
                control.startPumpOp(opProp, opVal, opWrite, opLen ? opData : nullptr, opLen)) controlChanged = true;
            else mcaPump.cancelPendingOp(now);
        } else if (wasMippsBusy && !mcaPump.mippsBusy()) {
            controlChanged = true;
        }
    }
    if (retryBus && !control.busy()) {
        keepAwake(true);
        IOLockLock(runtime.lock);
        if (awake && offerStamp.same(pumpStamp()) && runtime.running && !runtime.sleepHandover &&
            uptimeMs() < raiseUntil && control.retryBus()) {
            policy.invalidate();
            decision = {"bus-retry", 500, 0, true};
            decision.buckOffered = true;
            controlChanged = true;
        }
        IOLockUnlock(runtime.lock);
    }
    if (floorAllowed && grant && now < raiseUntil && hasLastMcaReadings &&
        policy.reviewCurrent(c, reviewedGeneration, reviewedAt, now) && control.syncFloor(now, holdForPump))
        controlChanged = true;
    if (!holdForPump && permit && !control.busy() && !control.blocked() && control.ppsRenewDue(now)) {
        keepAwake(true);
        if (awake && control.startPpsRenew()) {
            decision.buckOffered = true;
            controlChanged = true;
        }
    }
    const bool wantBypassToggle = control.canToggleBypass(decision);
    const bool wantAction = wantBypassToggle || decision.askHv() || decision.next ||
                            (decision.fcc && decision.fcc != control.fccCurrent());
    const bool bypassHoldOverride = !pumpBusy && wantBypassToggle && decision.wantBypass;
    if ((!holdForPump || bypassHoldOverride) &&
        decision.safe && wantAction && !control.busy() && !control.blocked()) {
        if (!permit) reportPolicy({"expired"});
        else {
            keepAwake(true);
            if (!awake) reportPolicy({"assertion"});
            else {
                const McaDecision offerDecision = scopeBypassOverrideOffer(decision, holdForPump, bypassHoldOverride);
                if (control.offer(offerDecision)) {
                    if (offerDecision.askHvKind == HvKind::Qc && hasLastMcaReadings)
                        control.rememberQc(offerStamp, session.pd, c.generation, lastMcaReadings.type);
                    decision.buckOffered = true;
                    // One accepted operation consumes the review's raises,
                    // including when the operation is a bypass toggle.
                    decision.next = 0;
                    decision.askHvKind = HvKind::None;
                    decision.ppsWord = 0;
                    decision.fcc = 0;
                    controlChanged = true;
                }
            }
        }
    }
    if (control.recovering()) policy.invalidate();
    const bool rollbackDue = rollbackOnline &&
        ((control.recovering() && !control.isSleepHandover()) || control.isPumpOp()) &&
        (!control.writing() || isFloorWrite(control.targetProp(), control.target()));
    if ((online || rollbackDue) && control.due(now) && (!pumpBusy || control.isPumpOp() || control.recovering())) {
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
    // A rejected offer or cancelled pump op can acquire the assertion
    // without changing control state. Reconcile that new hold as well.
    if (controlChanged || (!wasAwake && awake)) {
        discardFailedBypass(); // Expiry or synchronous submission failure in this pass.
        controlChanged = false;
        bool sleepOkLog = false;
        McaSleepTarget sp{};
        IOLockLock(runtime.lock);
        runtime.pumpBusy = mcaPump.switching() || mcaPump.ownsVolt();
        const bool sleepDoneNow = control.sleepHandedOver() || control.finishSleepRollback();
        if (sleepDoneNow && runtime.sleepHandover) {
            runtime.sleepHandover = false;
            runtime.sleepIclMa = runtime.sleepFccMa = 0;
            sp = control.sleepPlan();
            sleepOkLog = control.sleepHandedOver();
        }
        const bool supervised = needsSupervisionLocked();
        runtime.supervised = supervised;
        if (!runtime.supervised) IOLockWakeup(runtime.lock,&runtime.supervised,false);
        if (runtime.rollbackOnly && !needsRollbackLocked()) runtime.rollbackOnly = false;
        IOLockUnlock(runtime.lock);
        if (sleepOkLog)
            IOLog("PianoPower: sleep-handover-ok reason=%s icl=%u fcc=%u chg=%u\n",
                  sp.reason, sp.iclMa, sp.allowCharge ? sp.fccMa : 500u, sp.allowCharge ? 1u : 0u);
        keepAwake(supervised);
        reportPolicy(decision);
    } else if (runtime.rollbackOnly) {
        IOLockLock(runtime.lock);
        runtime.pumpBusy = mcaPump.switching() || mcaPump.ownsVolt();
        if (!needsRollbackLocked()) runtime.rollbackOnly = false;
        IOLockUnlock(runtime.lock);
    }
    // Both supervision publishers may still be finishing a pre-stop pass.
    // Only this worker, after observing the stop, may complete shutdown.
    if (req.pdStop) {
        IOLockLock(runtime.lock);
        if (runtime.shutdownPending && seenControls == runtime.controls) {
            if (runtime.supervised || runtime.pumpBusy || control.dirty() || control.pumpUnresolved() ||
                !mcaPump.sleepReady() || mcaPump.switching() || mcaPump.ownsVolt()) {
                runtime.releasedAt = 0;
            } else if (!runtime.verifyVbus || (c.linked && sm8750_contract_status_fresh(&c, now) &&
                       !c.connector_event && !c.quarantined && !runtime.count && (!c.connected || !c.sink))) {
                runtime.shutdownPending = false;
                IOLockWakeup(runtime.lock, &runtime.supervised, false);
            } else if (!runtime.releasedAt) {
                runtime.releasedAt = uptimeMs();
                session.contractRefresh = 0;
            }
        }
        IOLockUnlock(runtime.lock);
    }
    return control.waiting() || (control.pumpUnresolved() && !control.isPumpOp());
}

static void beginQuiesceLocked(bool stop) {
    runtime.sleepHandover = !stop;
    runtime.sleepIclMa = runtime.sleepFccMa = 0;
    if (!stop) runtime.supervised = true;
    runtime.running = false;
    ++runtime.controls;
    runtime.sleepEvent = ++runtime.events;
}

// The worker alone does the I/O. A missed deadline does not release its
// obligation. Sleep handover allows up to 3000 ms with SC8541 active (500 ms stop
// guard + 5 V return + autonomous 5 V Buck writes) or 2500 ms for Buck-only.
// Driver removal keeps its 2 s budget. System shutdown or restart allows
// the upstream 10 s for session teardown and a fresh voltage reading.
enum class Quiesce { Sleep, Remove, Shutdown };
static bool quiesceMca(Quiesce reason) {
    const bool shutdown = reason == Quiesce::Shutdown;
    const bool stop = reason != Quiesce::Sleep;
    if (!active()) return true;
    IOLockLock(runtime.lock);
    const bool cpLive = cpBootOn && (runtime.pumpBusy || runtime.supervised);
    if (shutdown) {
        chargeConfig.setPdStop(true);
        runtime.shutdownPending = true;
        runtime.verifyVbus = runtime.pumpBusy;
        runtime.releasedAt = 0;
    }
    // yzddmr6 commit 34fcef158e, ErhaiPump kSleepWait5VMs.
    const unsigned budgetMs = shutdown ? 10000u : stop ? 2000u : (cpLive ? 3000u : 2500u);
    uint64_t deadline;
    clock_interval_to_deadline(budgetMs, kMillisecondScale, &deadline);
    beginQuiesceLocked(stop);
    signal();
    while (runtime.supervised || runtime.shutdownPending)
        if (IOLockSleepDeadline(runtime.lock,&runtime.supervised,deadline,THREAD_UNINT) == THREAD_TIMED_OUT) break;
    const bool done = !runtime.supervised && !runtime.shutdownPending;
    if (shutdown) runtime.shutdownPending = false;
    if (!done) {
        runtime.sleepHandover = false;
        runtime.sleepIclMa = runtime.sleepFccMa = 0;
    }
    IOLockUnlock(runtime.lock);
    if (!done) runtime.service->setProperty("McaHandoverUnconfirmed",kOSBooleanTrue);
    return done;
}
