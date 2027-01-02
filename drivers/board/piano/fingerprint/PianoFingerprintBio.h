// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <Sm8750Bio.h>
#include "PianoFingerprintWire.h"

namespace pianofp {

// sessionLock_ serializes the exclusive owner's commands and all invalidations.
struct Bio {
    enum Stage { Idle, Started, Enrolling, Captured, Finished, Identifying, Matched } stage = Idle;
    sm8750bio::Event event = {};
    uint64_t challenge = 0, issued = 0;
    uint32_t generation = 0;

    static bool aks(sm8750bio::Event &);
    // SECURITY.en.md (Route C) allows 10 s for gf_verify cleanup and the
    // unlock request. Monotonic time prevents clock changes from extending
    // the window. Clear the receipt on every attempt to prevent replay.
    static constexpr uint32_t kReceiptMs = 10000;
    static constexpr bool receiptFresh(uint64_t issuedMs, uint64_t nowMs) {
        return nowMs >= issuedMs && (nowMs - issuedMs) < kReceiptMs;
    }
    void clear() { wire::wipe(this, sizeof(*this)); }
    void nativeCancel() { clear(); }

    // The TA mutates an in/out buffer. Clear every field used as evidence before
    // submission, including on subsequent IRQ rounds with a recycled payload.
    void input(uint32_t cmd, uint8_t *p) {
        if (cmd == PianoFpIdentify && stage == Identifying) {
            challenge = wire::get64(p + 0x70);
            if (!challenge) clear();
        }
        if (cmd == PianoFpServiceIrq && (stage == Identifying || stage == Enrolling)) {
            memset(p + 0x6c, 0, 8);
            memset(p + 0x80, 0, 10);
            memset(p + 0x2ac, 0, 0x45);
        }
        if (cmd == PianoFpDbSave && (stage != Finished || wire::get32(p + 0x6c) ||
                                      wire::get32(p + 0x70) != event.fid)) clear();
    }

    // Match the single GF_GROUP = 0 contract and storage namespace in piano_gfpia.c.
    // Revoke an old FID before a mutation, including when the TA outcome is lost.
    template<class Call> bool prepare(uint32_t cmd, uint8_t *p, const char *root, Call call) {
        if (strcmp(root, PIANO_FP_STORAGE_DEFAULT)) return false;
        if (cmd == PianoFpDbLoad && (wire::get32(p + 0x6c) ||
            memcmp(p + 0x70, "/data/vendor_de/0/fpdata", sizeof("/data/vendor_de/0/fpdata")))) return false;
        if (cmd == PianoFpRemoveTemplate || cmd == PianoFpDbSave) {
            const auto fid = wire::get32(p + 0x70);
            sm8750bio::Event revoke{sm8750bio::Action::Remove, 0, fid, 0, 0};
            wire::ScopedWipe<sm8750bio::Event> wipeRevoke{revoke};
            if (wire::get32(p + 0x6c) || !fid || !call(revoke)) return false;
        }
        input(cmd, p);
        return true;
    }

    // GFPIA layout shared with piano_gfpia.c irq_event and challenge_matches.
    void irq(const uint8_t *p, uint64_t nowMs, uint32_t error = 0) {
        if (!(wire::get32(p + 0x6c) & 0x80) || (stage != Enrolling && stage != Identifying)) return;
        const auto op = wire::get32(p + 0x70), fid = wire::get32(p + 0x84);
        // irq_event retries without restarting capture. Only identification
        // operations can report a terminal no-match.
        const bool identify = op == 1 || op == 2;
        if (error) {
            if (stage == Identifying && identify && (error == 1006 || error == 1064)) clear();
            return;
        }
        if (stage == Identifying && identify && !fid) return;
        if (wire::get32(p + 0x80)) return clear();
        if (stage == Enrolling && !op) {
            if (p[0x88] || p[0x89]) return;
            if (!fid) return clear();
            event.fid = fid;
            stage = Captured;
            return;
        }
        const auto type = wire::get32(p + 0x2c5);
        if (stage != Identifying || !identify || !fid || !challenge ||
            p[0x2ac] || wire::get64(p + 0x2ad) != challenge || !wire::get64(p + 0x2bd) ||
            (type && type != 0x02000000)) return clear();
        event.fid = fid;
        event.authenticator = wire::get64(p + 0x2bd);
        issued = nowMs;
        stage = Matched;
    }

    template<class Call> void begin(uint32_t cmd, uint32_t gen, Call call) {
        if (cmd == PianoFpServiceIrq || (cmd == PianoFpCancel && stage == Matched) ||
            (cmd == PianoFpDbSave && stage == Finished)) return;
        if (cmd == PianoFpEnrollStep && stage == Started) { stage = Enrolling; return; }
        if (cmd == PianoFpEnrollFinish && stage == Captured) { stage = Finished; return; }
        clear();
        if ((cmd == PianoFpIdentify || cmd == PianoFpEnrollStart) && call(event)) {
            generation = gen;
            stage = cmd == PianoFpIdentify ? Identifying : Started;
        }
    }

    bool consume(const PianoFpBioRequest &r, uint32_t gen, uint64_t nowMs, sm8750bio::Event &out) {
        const bool ok = stage == Matched && generation == gen && receiptFresh(issued, nowMs) &&
                        challenge == r.challenge && event.fid == r.fid && event.uid == r.uid;
        if (ok) {
            out = event;
            out.action = sm8750bio::Action::Unlock;
        }
        clear();
        return ok;
    }
};
} // namespace pianofp
