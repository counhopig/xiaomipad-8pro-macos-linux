// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 Leo Zhang.
// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro, db63836ae7da5cd70731462f93905010d8fcd364
// PianoMca.c OS4 ICL (0x2008), FCC (0x2005), and Fixed PD Voltage (0x21019) wire controller.
// The power worker owns the controller for the boot, across transport resets.
#pragma once
#include "McaInput.h"

namespace pianopower {
static constexpr uint32_t kPropIcl = 0x2008u;
static constexpr uint32_t kPropFcc = 0x2005u;
static constexpr uint32_t kPropChgEnable = 0x2003u;
static constexpr uint32_t kPropPdFixed = 0x21019u;
static constexpr uint32_t kPropPps = 0x21018u;
static constexpr uint32_t kPropQcVolt = 0x2011u;
static constexpr uint32_t kPropQcPulse = 0x201du;
static constexpr uint32_t kPropOtgCfg = 0x201au;
static constexpr uint32_t kPropCidCfg = 0x201bu;
static constexpr uint32_t kPropCpState = 0x201cu;
static constexpr uint32_t kPropVbus = 0x20002u;
static constexpr uint32_t kPropPdVerified = 0x21011u;

// Stock OS4 board configuration sent once per ADSP charger generation regardless of
// whether the 2:1 charge pump (piano-power-cp=1) is enabled.
struct McaBoardConfig {
    static constexpr uint8_t kAllDone = 7u;
    static constexpr uint8_t kMaxTries = 5u;

    bool enabled = false;
    uint32_t gen = 0;
    uint8_t done = 0;
    uint8_t tries = 0;

    void init(bool on) {
        enabled = on;
        gen = 0;
        done = 0;
        tries = 0;
    }
    void setGeneration(uint32_t serviceGen) {
        if (serviceGen && serviceGen != gen) {
            gen = serviceGen;
            done = 0;
            tries = 0;
        }
    }
    bool configured() const { return !enabled || done == kAllDone || tries >= kMaxTries; }
    bool next(uint32_t &prop, uint32_t &val, bool &isWrite, uint8_t blob[16], uint8_t &blobLen) const {
        blobLen = 0;
        if (!enabled || !gen || done == kAllDone || tries >= kMaxTries) return false;
        if (!(done & 1u)) {
            prop = kPropCpState; val = 1u; isWrite = true;
            return true;
        }
        if (!(done & 2u)) {
            static constexpr uint32_t kOtgCfg[4] = {0u, 1u, 0xffffffffu, 0xffffffffu};
            prop = kPropOtgCfg; val = 0u; isWrite = true;
            for (unsigned i = 0; i < 4; ++i) pbat_put32(blob + 4 * i, kOtgCfg[i]);
            blobLen = 16;
            return true;
        }
        if (!(done & 4u)) {
            prop = kPropCidCfg; val = 0x708u; isWrite = true;
            return true;
        }
        return false;
    }
    bool complete(uint32_t prop, bool isWrite, bool ok) {
        if (!isWrite || (prop != kPropCpState && prop != kPropOtgCfg && prop != kPropCidCfg)) return false;
        if (ok) {
            if (prop == kPropCpState) done |= 1u;
            else if (prop == kPropOtgCfg) done |= 2u;
            else if (prop == kPropCidCfg) done |= 4u;
        } else if (tries < kMaxTries) {
            ++tries;
        }
        return true;
    }
};

// Protected by runtime.lock. The driver can revoke even a queued write.
// A write past this point must be counted as possible until proven otherwise.
struct McaTicket {
    uint32_t id, prop, val, event;
    uint64_t until;
    bool possible;
    void arm(uint32_t seq, uint32_t property, unsigned value, uint32_t version, uint64_t deadline) {
        *this = {seq,property,value,version,deadline,false};
    }
    bool allow(uint32_t seq, uint32_t property, unsigned value, uint32_t version, uint64_t now) {
        if (!id || id != seq || prop != property || val != value || event != version || now >= until || possible) return false;
        possible = true;
        return true;
    }
    void again(uint32_t seq) { if (seq == id) possible = false; }
};

class McaControl {
    enum Phase { Idle, Raise, Verify, RaiseFcc, SetBypass, AskHv, HvSettle, RenewPps, PumpOp, Inspect, Lower, Confirm, RestoreChg, LowerFcc, LowerHv };
    Phase phase = Idle;
    HvKind hvKind = HvKind::None;
    uint32_t id = 0, late = 0, activeProp = kPropIcl, ppsWord = 0;
    uint32_t pumpProp = 0, pumpVal = 0;
    uint8_t pumpData[16] = {}, pumpDoneData[16] = {};
    uint8_t pumpLen = 0, pumpDoneLen = 0;
    bool pumpWriteOp = false, pumpDone = false, pumpDoneOk = false, pumpDoneWrite = false;
    uint32_t pumpDoneProp = 0, pumpDoneVal = 0;
    uint64_t pumpDoneAt = 0;
    unsigned verified = 100, goal = 100;
    unsigned fccSet = 0, fccGoal = 0;
    unsigned hvMv = 5000;
    uint64_t started = 0, dueAt = 0, hvAskedAt = 0, hvConfirmedAt = 0, bypassChangedAt = 0;
    uint64_t ppsRenewAt = 0, ppsExpiresAt = 0;
    bool owned = false, fccOwned = false, hvOwned = false, bypassOwned = false, bypassGoal = false;
    bool hvFailed = false, ppsFailed = false, fccFailed = false, bypassFailed = false, inhibit = false, detached = false;

    void finishRecovery() {
        id = 0;
        if (bypassOwned) { phase = RestoreChg; dueAt = 0; }
        else if (fccOwned) { phase = LowerFcc; dueAt = 0; }
        else if (hvOwned) { phase = LowerHv; dueAt = 0; }
        else { phase = Idle; dueAt = 0; if (detached) resetAttach(); }
    }
    // Linux xiaomi_mca_restore_icl: the ADSP preserves ICL across
    // disconnect. Recheck on the next poll if recovery is inconclusive.
    void inspect(uint64_t at) {
        id = 0;
        if (owned) { phase = Inspect; dueAt = at; }
        else finishRecovery();
    }
    void dropGoal() {
        goal = verified;
        owned = verified > 100;
    }
    void retry(uint64_t now) {
        id = 0;
        if (phase == RestoreChg || phase == LowerFcc || phase == LowerHv) { dueAt = now + 2000; return; }
        inspect(now + 2000);
    }
    void failure(uint64_t now, bool possible) {
        if (phase == RaiseFcc) {
            id = 0;
            fccFailed = true;
            phase = Idle;
            return;
        }
        if (phase == SetBypass) {
            id = 0;
            if (bypassGoal) {
                bypassFailed = true;
                if (possible) { phase = RestoreChg; dueAt = now; }
                else { bypassOwned = false; phase = Idle; }
            } else {
                bypassOwned = true;
                phase = RestoreChg;
                dueAt = now + 2000;
            }
            return;
        }
        if (phase == AskHv) {
            id = 0;
            if (hvKind == HvKind::Pps) ppsFailed = true;
            else hvFailed = true;
            ppsRenewAt = ppsExpiresAt = 0;
            if (possible) { phase = LowerHv; dueAt = now; }
            else { hvOwned = false; hvMv = 5000; hvKind = HvKind::None; ppsWord = 0; phase = Idle; }
            return;
        }
        if (phase == RenewPps) {
            id = 0;
            ppsFailed = true;
            ppsRenewAt = ppsExpiresAt = 0;
            inspect(now);
            return;
        }
        if (phase == PumpOp) {
            id = 0;
            pumpDone = true;
            pumpDoneOk = false;
            pumpDoneProp = pumpProp;
            pumpDoneVal = pumpVal;
            pumpDoneLen = 0;
            pumpDoneWrite = pumpWriteOp;
            pumpDoneAt = now;
            phase = Idle;
            return;
        }
        if (recovering()) retry(now);
        else withdraw(now, possible, true);
    }
public:
    bool dirty() const { return owned || fccOwned || hvOwned || bypassOwned; }
    bool blocked() const { return inhibit; }
    bool unanswered() const { return late != 0; }
    bool waiting() const { return id != 0; }
    bool busy() const { return phase != Idle; }
    bool isPumpOp() const { return phase == PumpOp; }
    bool settlingHv() const { return phase == AskHv || phase == HvSettle; }
    bool settlingBypass() const { return phase == SetBypass || phase == RestoreChg; }
    bool hvGrace(uint64_t now) const { return hvMv == 9000 && hvConfirmedAt && now >= hvConfirmedAt && now - hvConfirmedAt < 6000u; }
    bool bypassGrace(uint64_t now) const { return bypassChangedAt && now >= bypassChangedAt && now - bypassChangedAt < 4000u; }
    bool ppsRenewDue(uint64_t now) const { return hvKind == HvKind::Pps && hvMv == 9000 && phase == Idle && ppsRenewAt && now >= ppsRenewAt; }
    bool recovering() const { return phase == Inspect || phase == Lower || phase == Confirm || phase == RestoreChg || phase == LowerFcc || phase == LowerHv; }
    bool writing() const { return phase == Raise || phase == RaiseFcc || phase == SetBypass || phase == AskHv || phase == RenewPps || (phase == PumpOp && pumpWriteOp) || phase == Lower || phase == RestoreChg || phase == LowerFcc || phase == LowerHv; }
    bool due(uint64_t now) const { return busy() && phase != HvSettle && !waiting() && now >= dueAt; }
    unsigned expected() const { return verified; }
    unsigned hvVoltage() const { return hvMv; }
    unsigned fccCurrent() const { return fccSet; }
    HvKind activeHvKind() const { return hvKind; }
    bool isHvOwned() const { return hvOwned; }
    bool isHvFailed() const { return hvFailed; }
    bool isPpsFailed() const { return ppsFailed; }
    bool isBypassOwned() const { return bypassOwned; }
    bool isBypassFailed() const { return bypassFailed; }
    uint32_t targetProp() const {
        if (phase == PumpOp) return pumpProp;
        if (phase == SetBypass || phase == RestoreChg) return kPropChgEnable;
        if (phase == RaiseFcc || phase == LowerFcc) return kPropFcc;
        if (phase == RenewPps) return kPropPps;
        if (phase == AskHv) return hvKind == HvKind::Pps ? kPropPps : hvKind == HvKind::Qc ? kPropQcVolt : kPropPdFixed;
        if (phase == LowerHv) return hvKind == HvKind::Qc ? kPropQcVolt : kPropPdFixed;
        return kPropIcl;
    }
    unsigned target() const {
        switch (phase) {
            case PumpOp: return pumpVal;
            case Raise: case Verify: return goal;
            case RaiseFcc: return fccGoal;
            case SetBypass: return bypassGoal ? 0u : 1u;
            case RestoreChg: return 1u;
            case AskHv: return hvKind == HvKind::Pps ? ppsWord : 9000u;
            case RenewPps: return ppsWord;
            case LowerFcc: return 500;
            case LowerHv: return 5000;
            case Inspect: case Lower: case Confirm: return 100;
            default: return 0;
        }
    }
    uint32_t request() const { return id; }
    const char *state() const {
        switch (phase) {
            case PumpOp: return "pump-io";
            case Raise: return "raising";
            case Verify: return "verifying";
            case RaiseFcc: return "raising-fcc";
            case SetBypass: return bypassGoal ? "entering-bypass" : "leaving-bypass";
            case AskHv: return hvKind == HvKind::Pps ? "asking-pps" : hvKind == HvKind::Qc ? "asking-qc" : "asking-9v";
            case HvSettle: return hvKind == HvKind::Pps ? "settling-pps" : hvKind == HvKind::Qc ? "settling-qc" : "settling-9v";
            case RenewPps: return "renewing-pps";
            case Inspect: return late ? "unanswered" : "checking";
            case Lower: return "restoring";
            case Confirm: return "confirming";
            case RestoreChg: return "restoring-chg";
            case LowerFcc: return "restoring-fcc";
            case LowerHv: return "restoring-5v";
            default:
                if (!dirty()) return inhibit ? "inhibited" : "idle";
                if (bypassOwned) return "bypass";
                if (hvMv != 9000) return "supervising";
                return hvKind == HvKind::Pps ? "supervising-pps" : hvKind == HvKind::Qc ? "supervising-qc" : "supervising-9v";
        }
    }

    void confirmHv(uint64_t now) {
        if (phase == HvSettle) {
            hvMv = 9000;
            hvConfirmedAt = now ? now : 1;
            phase = Idle;
        }
    }
    bool startPpsRenew() {
        if (phase != Idle || hvKind != HvKind::Pps || hvMv != 9000 || !ppsWord) return false;
        phase = RenewPps;
        dueAt = 0;
        return true;
    }
    bool startPumpOp(uint32_t prop, uint32_t val, bool isWrite, const uint8_t *blob = nullptr, uint8_t blobLen = 0) {
        if (phase != Idle || waiting()) return false;
        phase = PumpOp;
        pumpProp = prop;
        pumpVal = val;
        pumpLen = (blob && blobLen <= 16) ? blobLen : 0;
        if (pumpLen) {
            for (unsigned i = 0; i < pumpLen; ++i) pumpData[i] = blob[i];
            if (pumpLen >= 4) pumpVal = pbat_le32(pumpData);
        }
        pumpWriteOp = isWrite;
        dueAt = 0;
        return true;
    }
    bool takePumpOpDone(uint32_t &prop, uint32_t &val, bool &isWrite, bool &ok, uint64_t &at,
                        uint8_t outData[16] = nullptr, uint8_t *outLen = nullptr) {
        if (!pumpDone) return false;
        pumpDone = false;
        prop = pumpDoneProp; val = pumpDoneVal; isWrite = pumpDoneWrite; ok = pumpDoneOk; at = pumpDoneAt;
        if (outData && pumpDoneLen) for (unsigned i = 0; i < pumpDoneLen; ++i) outData[i] = pumpDoneData[i];
        if (outLen) *outLen = pumpDoneLen;
        return true;
    }
    void syncAfterPump(unsigned iclMa = 100, unsigned fccMa = 500) {
        if (phase == Idle) {
            verified = goal = iclMa;
            owned = iclMa > 100;
            fccSet = fccMa > 500 ? fccMa : 0;
            fccOwned = fccSet != 0;
            hvOwned = false;
            hvMv = 5000;
            hvKind = HvKind::None;
            ppsWord = 0;
            hvConfirmedAt = ppsRenewAt = ppsExpiresAt = 0;
        }
    }
    void noteDetach() {
        detached = true;
        resetAttach();
    }
    void resetAttach() {
        if (!dirty() && !busy()) {
            detached = false;
            hvFailed = false;
            ppsFailed = false;
            fccFailed = false;
            bypassFailed = false;
            bypassOwned = false;
            bypassGoal = false;
            if (!unanswered()) inhibit = false;
            hvKind = HvKind::None;
            ppsWord = 0;
            hvMv = 5000;
            hvConfirmedAt = 0;
            bypassChangedAt = 0;
            ppsRenewAt = ppsExpiresAt = 0;
        }
    }
    bool offer(const McaDecision &d) {
        if (busy() || inhibit || !d.safe) return false;
        if (d.askHv() && verified >= 500 && verified <= 1500 && !hvOwned &&
            (d.askHvKind != HvKind::Qc || verified == 500)) {
            if (d.askHvKind == HvKind::Pps && !ppsFailed && d.ppsWord) {
                hvKind = HvKind::Pps;
                ppsWord = d.ppsWord;
                phase = AskHv;
                dueAt = 0;
                return true;
            }
            if ((d.askHvKind == HvKind::FixedPd || d.askHvKind == HvKind::Qc) && !hvFailed) {
                hvKind = d.askHvKind;
                ppsWord = 0;
                phase = AskHv;
                dueAt = 0;
                return true;
            }
        }
        if (d.wantBypass != bypassOwned && !bypassFailed && (!d.wantBypass || verified >= 500)) {
            bypassGoal = d.wantBypass;
            phase = SetBypass;
            dueAt = 0;
            return true;
        }
        if (d.fcc && d.fcc != fccSet && !fccFailed && verified >= 500 && d.fcc >= 500 && d.fcc <= 4000) {
            fccGoal = d.fcc;
            phase = RaiseFcc;
            dueAt = 0;
            return true;
        }
        if (d.next > verified && d.next <= 3000 && d.next <= d.ceiling) {
            goal = d.next;
            phase = Raise;
            dueAt = 0;
            return true;
        }
        return false;
    }
    void withdraw(uint64_t now, bool possible, bool fault) {
        if (phase == Raise) {
            if (!possible) dropGoal();
            else if (id) late = id;
        } else if (phase == AskHv) {
            if (hvKind == HvKind::Pps) ppsFailed = true;
            else hvFailed = true;
            ppsRenewAt = ppsExpiresAt = 0;
            if (!possible) { hvOwned = false; hvMv = 5000; hvKind = HvKind::None; ppsWord = 0; }
        } else if (phase == HvSettle) {
            if (hvKind == HvKind::Pps) ppsFailed = true;
            else hvFailed = true;
            ppsRenewAt = ppsExpiresAt = 0;
        } else if (phase == RenewPps) {
            ppsFailed = true;
            ppsRenewAt = ppsExpiresAt = 0;
        } else if (phase == SetBypass) {
            if (bypassGoal && !possible) bypassOwned = false;
            else bypassOwned = true;
        }
        inhibit |= fault || unanswered();
        inspect(now);
    }
    bool notSent(uint32_t seq, uint64_t now) {
        if (!late || late != seq) return false;
        late = 0;
        dropGoal();
        inspect(now);
        return true;
    }
    void expire(uint64_t now, bool possible) {
        if (phase == HvSettle && now - hvAskedAt >= 8000u) {
            if (hvKind == HvKind::Pps) ppsFailed = true;
            else hvFailed = true;
            ppsRenewAt = ppsExpiresAt = 0;
            phase = LowerHv;
            dueAt = now;
            return;
        }
        if (hvKind == HvKind::Pps && hvMv == 9000 && !recovering() && phase != AskHv && phase != HvSettle &&
            ppsExpiresAt && now >= ppsExpiresAt) {
            ppsFailed = true;
            ppsRenewAt = ppsExpiresAt = 0;
            withdraw(now, true, false);
            return;
        }
        if (id && now-started >= (writing() && possible ? 3000u : 1000u)) failure(now, possible);
    }
    template<class Send>
    void send(McaInput &in, uint64_t now, Send submit) {
        if (!due(now) || in.pending || in.source.busy()) return;
        uint8_t p[276]{};
        const uint32_t prop = targetProp();
        activeProp = prop;
        pbat_put32(p, PBM_OWNER);
        pbat_put32(p+4, PBM_TYPE_REQUEST);
        pbat_put32(p+8, writing() ? 2 : 1);
        pbat_put32(p+12, prop);
        if (!++in.serial) ++in.serial;
        id = in.serial;
        pbat_put32(p+16, id);
        if (writing()) {
            if (phase == PumpOp && pumpLen) {
                for (unsigned i = 0; i < pumpLen; ++i) p[20 + i] = pumpData[i];
            } else {
                pbat_put32(p+20, target());
            }
        }
        if (phase == Raise) owned = true;
        else if (phase == RaiseFcc) fccOwned = true;
        else if (phase == SetBypass) { if (bypassGoal) bypassOwned = true; bypassChangedAt = now ? now : 1; }
        else if (phase == RestoreChg) bypassChangedAt = now ? now : 1;
        else if (phase == AskHv) hvOwned = true;
        started = now;
        if (submit(p, sizeof p)) failure(now, false);
    }
    static bool answer(const uint8_t *p, unsigned n) {
        if (n != 280 || pbat_le32(p) != PBM_OWNER || pbat_le32(p+4) != PBM_TYPE_REQUEST)
            return false;
        const uint32_t op = pbat_le32(p+8), prop = pbat_le32(p+12);
        if (op == 2) {
            return prop == kPropIcl || prop == kPropFcc || prop == kPropChgEnable || prop == kPropPdFixed ||
                   prop == kPropPps || prop == kPropQcVolt || prop == kPropQcPulse ||
                   prop == kPropCpState || prop == kPropOtgCfg || prop == kPropCidCfg ||
                   (prop >= 0x21002u && prop <= 0x21009u) || prop == kPropPdVerified;
        }
        if (op == 1) {
            return prop == 0x21003u || prop == 0x21007u || prop == 0x2100fu ||
                   prop == kPropPdVerified || prop == 0x21013u;
        }
        return false;
    }
    bool receive(const uint8_t *p, unsigned n, uint64_t now, bool sameFloorEvent) {
        if (n != 280 || pbat_le32(p) != PBM_OWNER || pbat_le32(p+4) != PBM_TYPE_REQUEST) return false;
        const uint32_t prop = pbat_le32(p+12), op = pbat_le32(p+8), seq = pbat_le32(p+20);
        const bool rejected = pbat_le32(p+16) != 0;
        if (late && prop == kPropIcl && op == 2 && seq == late) {
            if (rejected) return notSent(seq, now);
            late = 0;
            inspect(now);
            return true;
        }
        if (!id || seq != id || prop != activeProp || op != (writing() ? 2u : 1u)) return false;
        id = 0;
        if (rejected || now-started >= (writing() ? 3000u : 1000u)) {
            failure(now, !rejected);
            return true;
        }
        const uint32_t ma = pbat_le32(p+24);
        if (phase == PumpOp) {
            pumpDone = true;
            pumpDoneOk = true;
            pumpDoneProp = pumpProp;
            pumpDoneVal = pumpWriteOp ? pumpVal : ma;
            pumpDoneLen = pumpWriteOp ? 0 : 16;
            if (!pumpWriteOp) for (unsigned i = 0; i < 16; ++i) pumpDoneData[i] = p[24 + i];
            pumpDoneWrite = pumpWriteOp;
            pumpDoneAt = now;
            phase = Idle;
            return true;
        }
        if (phase == Raise) phase = Verify;
        else if (phase == RaiseFcc) { fccSet = fccGoal; phase = Idle; }
        else if (phase == SetBypass) { bypassOwned = bypassGoal; bypassChangedAt = now ? now : 1; phase = Idle; }
        else if (phase == AskHv) {
            hvAskedAt = now;
            if (hvKind == HvKind::Pps) { ppsRenewAt = now + 3500u; ppsExpiresAt = now + 8500u; }
            phase = HvSettle;
        } else if (phase == RenewPps) {
            ppsRenewAt = now + 3500u;
            ppsExpiresAt = now + 8500u;
            phase = Idle;
        }
        else if (phase == Lower) phase = Confirm;
        else if (phase == RestoreChg) { bypassOwned = false; bypassChangedAt = now ? now : 1; finishRecovery(); }
        else if (phase == LowerFcc) { fccOwned = false; fccSet = 0; finishRecovery(); }
        else if (phase == LowerHv) {
            hvOwned = false; hvMv = 5000; hvKind = HvKind::None; ppsWord = 0;
            hvConfirmedAt = 0; ppsRenewAt = ppsExpiresAt = 0;
            phase = Idle;
            if (detached) resetAttach();
        }
        else if (phase == Verify) {
            if (ma != goal) withdraw(now, true, true);
            else { verified = goal; phase = Idle; }
        } else if (!sameFloorEvent) {
            inspect(now);
        } else if (phase == Inspect && ma == 100 && (verified > 100 || !late)) {
            phase = Lower;
        } else if (ma == 100) {
            verified = 100;
            if (late) retry(now);
            else { goal = 100; owned = false; finishRecovery(); }
        } else if (phase == Inspect && ma > 100 && (ma == verified || ma == goal)) {
            phase = Lower;
        } else {
            retry(now);
        }
        return true;
    }
};
}
