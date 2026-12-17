// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 Leo Zhang.
// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro, db63836ae7da5cd70731462f93905010d8fcd364
// PianoMca.c ICL-only wire format, late-answer tracking and detach floor.
// The power worker owns the controller for the boot, across transport resets.
#pragma once
#include "McaInput.h"

namespace erhaipower {
// Protected by runtime.lock. The driver can revoke even a queued write.
// A write past this point must be counted as possible until proven otherwise.
struct McaTicket {
    uint32_t id, ma, event;
    uint64_t until;
    bool possible;
    void arm(uint32_t seq, unsigned value, uint32_t version, uint64_t deadline) {
        *this = {seq,value,version,deadline,false};
    }
    bool allow(uint32_t seq, unsigned value, uint32_t version, uint64_t now) {
        if (!id || id != seq || ma != value || event != version || now >= until || possible) return false;
        possible = true;
        return true;
    }
    void again(uint32_t seq) { if (seq == id) possible = false; }
};

class McaControl {
    enum Phase { Idle, Raise, Verify, Inspect, Lower, Confirm };
    Phase phase = Idle;
    uint32_t id = 0, late = 0;
    unsigned verified = 100, goal = 100;
    uint64_t started = 0, dueAt = 0;
    bool owned = false, inhibit = false;

    // Linux xiaomi_mca_restore_icl: the ADSP preserves ICL across
    // disconnect. Recheck on the next poll if recovery is inconclusive.
    void inspect(uint64_t at) {
        id = 0;
        phase = owned ? Inspect : Idle;
        dueAt = at;
    }
    void dropGoal() {
        // A refusal or revocation cannot confer ownership of a matching
        // value set independently by the firmware or another client.
        goal = verified;
        owned = verified > 100;
    }
    void retry(uint64_t now) { inspect(now+2000); }
    void failure(uint64_t now, bool possible) {
        if (recovering()) retry(now);
        else withdraw(now,possible,true);
    }
public:
    bool dirty() const { return owned; }
    bool blocked() const { return inhibit; }
    bool unanswered() const { return late != 0; }
    bool waiting() const { return id != 0; }
    bool busy() const { return phase != Idle; }
    bool recovering() const { return phase == Inspect || phase == Lower || phase == Confirm; }
    bool writing() const { return phase == Raise || phase == Lower; }
    bool due(uint64_t now) const { return busy() && !waiting() && now >= dueAt; }
    unsigned expected() const { return verified; }
    unsigned target() const { return phase == Raise || phase == Verify ? goal : recovering() ? 100 : 0; }
    uint32_t request() const { return id; }
    const char *state() const {
        switch (phase) {
            case Raise: return "raising";
            case Verify: return "verifying";
            case Inspect: return late ? "unanswered" : "checking";
            case Lower: return "restoring";
            case Confirm: return "confirming";
            default: return owned ? "supervising" : inhibit ? "inhibited" : "idle";
        }
    }

    bool offer(const McaDecision &d) {
        const unsigned next = verified == 100 ? 500 : verified+500;
        if (busy() || inhibit || !d.safe || next != d.next || next > 1500 || next > d.ceiling) return false;
        goal = next;
        phase = Raise;
        dueAt = 0;
        return true;
    }
    void withdraw(uint64_t now, bool possible, bool fault) {
        if (phase == Raise) {
            if (!possible) dropGoal();
            else if (id) late = id;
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
        // PianoPower.cpp: the firmware can answer a write after 1 s.
        // Queue eligibility is checked separately and never lasts 3 s.
        if (id && now-started >= (writing() && possible ? 3000u : 1000u)) failure(now,possible);
    }
    template<class Send>
    void send(McaInput &in, uint64_t now, Send submit) {
        if (!due(now) || in.pending || in.source.busy()) return;
        uint8_t p[276]{};
        pbat_put32(p,PBM_OWNER);
        pbat_put32(p+4,PBM_TYPE_REQUEST);
        pbat_put32(p+8,writing() ? 2 : 1);
        pbat_put32(p+12,0x2008);
        if (!++in.serial) ++in.serial; // zero denotes no outstanding request
        id = in.serial;
        pbat_put32(p+16,id);
        if (writing()) pbat_put32(p+20,target());
        if (phase == Raise) owned = true;
        started = now;
        if (submit(p,sizeof p)) failure(now,false);
    }
    static bool answer(const uint8_t *p, unsigned n) {
        return n == 280 && pbat_le32(p) == PBM_OWNER && pbat_le32(p+4) == PBM_TYPE_REQUEST &&
               pbat_le32(p+8) == 2 && pbat_le32(p+12) == 0x2008;
    }
    bool receive(const uint8_t *p, unsigned n, uint64_t now, bool sameFloorEvent) {
        if (n != 280 || pbat_le32(p) != PBM_OWNER || pbat_le32(p+4) != PBM_TYPE_REQUEST ||
            pbat_le32(p+12) != 0x2008) return false;
        const uint32_t op = pbat_le32(p+8), seq = pbat_le32(p+20);
        const bool rejected = pbat_le32(p+16) != 0;
        if (late && op == 2 && seq == late) {
            if (rejected) return notSent(seq,now);
            // The first 100 mA reading may predate a late application.
            // Only another read *after* the missing answer can settle it.
            late = 0;
            inspect(now);
            return true;
        }
        if (!id || seq != id || op != (writing() ? 2u : 1u)) return false;
        id = 0;
        // PianoMca.c only accepts a write with retcode == 0. A delayed
        // success may have applied, a matched refusal did not take the vote.
        if (rejected || now-started >= (writing() ? 3000u : 1000u)) {
            failure(now,!rejected);
            return true;
        }
        const uint32_t ma = pbat_le32(p+24);
        if (phase == Raise) phase = Verify;
        else if (phase == Lower) phase = Confirm;
        else if (phase == Verify) {
            if (ma != goal) withdraw(now,true,true);
            else { verified = goal; phase = Idle; }
        } else if (!sameFloorEvent) {
            // A reply from before a port or PM event cannot authorize a
            // write or prove that supervision can end. Read again.
            inspect(now);
        } else if (phase == Inspect && ma == 100 && (verified > 100 || !late)) {
            // OS4 0x2008 reads the aggregate. A standby voter can mask
            // an accepted HLOS increase. Withdraw it explicitly, as in
            // xiaomi_mca_restore_icl, then require a fresh confirmation.
            phase = Lower;
        } else if (ma == 100) {
            // Confirm follows an acknowledged withdrawal. During Inspect
            // only an unanswered proposal remains here, with no prior step.
            verified = 100;
            if (late) retry(now);
            else { goal = 100; owned = false; phase = Idle; }
        } else if (phase == Inspect && ma > 100 && (ma == verified || ma == goal)) {
            phase = Lower;
        } else {
            // Do not increase a zero/suspended input or replace an unowned vote.
            retry(now);
        }
        return true;
    }
};
}
