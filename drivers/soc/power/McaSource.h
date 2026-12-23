/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Copyright (c) 2026 Leo Zhang. */
// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro, db63836ae7da5cd70731462f93905010d8fcd364
// Strict source order from package/PianoPower/ChargeContract.h and PianoMca.c.
// Reject vendor currents outside standard PD instead of clamping or reordering.
#pragma once
#include "PianoPowerBoard.h"
#include "ChargeContract.h"

namespace pianopower {
inline bool pianoMcaOs4(const uint8_t *digest) {
    static constexpr uint8_t known[][32] = {{}, PIANO_MCA_OS4_METADATA};
    if (!digest) return false;
    for (unsigned i = 1; i < sizeof(known) / sizeof(known[0]); ++i) {
        unsigned j = 0;
        while (j < 32 && digest[j] == known[i][j]) ++j;
        if (j == 32) return true;
    }
    return false;
}

/* One firmware triplet as a standard source PDO word: fixed (min == max) in
 * 50 mV / 10 mA units, else a PPS APDO in 100 mV / 50 mA units, rounded
 * inward. 0 when the triplet is not one the decode below would accept. */
static inline uint32_t piano_contract_firmware_pdo_word(uint32_t min_mv, uint32_t max_mv, uint32_t max_ma) {
    if (min_mv == max_mv) {
        if (min_mv < 3300 || min_mv > 21000 || min_mv % 50 || max_ma < 100 || max_ma > 5000) return 0;
        return (min_mv / 50u) << 10 | (max_ma / 10u);
    }
    if (min_mv > max_mv || min_mv < 3300 || max_mv > 21000 || max_ma < 500 || max_ma > 5000) return 0;
    {
        uint32_t lo = (min_mv + 99u) / 100u, hi = max_mv / 100u;
        if (lo >= hi) return 0;
        return 3u << 30 | hi << 17 | lo << 8 | (max_ma / 50u);
    }
}
/* A complete firmware list in source object order: vSafe5V first, fixed
 * objects strictly ascending, all of them before the APDOs (USB PD's own
 * Source_Capabilities order). Returns the count encoded, 0 for a list that
 * cannot be the source's object list. Object positions are the firmware's
 * (charge/mipps2): an all-zero slot after vSafe5V is an empty position,
 * encoded 0 (it decodes as nothing), and the objects after it keep theirs
 * (a verified MiPPS adapter's vendor objects, MIPPS-RDO.md). */
static inline unsigned piano_contract_firmware_pdos(const uint32_t pdo[][3], unsigned n, uint32_t out[7]) {
    unsigned i; uint32_t last_fixed = 0, apdo = 0;
    if (!pdo || !n || n > 7) return 0;
    if (pdo[0][0] != 5000 || pdo[0][1] != 5000) return 0;
    if (!pdo[n - 1][0] && !pdo[n - 1][1] && !pdo[n - 1][2]) return 0;   /* the count ends at an object */
    for (i = 0; i != n; ++i) {
        uint32_t w;
        if (i && !pdo[i][0] && !pdo[i][1] && !pdo[i][2]) {out[i] = 0; continue;}
        w = piano_contract_firmware_pdo_word(pdo[i][0], pdo[i][1], pdo[i][2]);
        if (!w) return 0;
        if (pdo[i][0] == pdo[i][1]) {
            if (apdo || pdo[i][0] <= last_fixed) return 0;
            last_fixed = pdo[i][0];
        } else {
            // USB PD source order applies across holes. PPS objects are
            // sorted by maximum voltage and adjacent duplicates are invalid.
            if (w == apdo || (w >> 17) < (apdo >> 17)) return 0;
            apdo = w;
        }
        out[i] = w;
    }
    return n;
}

// qcom_adsp_pd_protocol.ko on both OS4 builds. The older MCA state ID
// now reads the data role. Never probe by trying IDs until a value fits.
class McaSource {
    static constexpr uint32_t kPdState = 0x2100e, kPdos = 0x21012, kSinkReady = 2;
    uint32_t generation = 0, lost = 0, seq = 0, request = 0;
    uint64_t statusAt = 0, firstRead = 0;
    enum { FirstState, FirstList, SecondState, SecondList, Complete, Failed };
    unsigned step = FirstState;
    bool armed = false, pending = false;
    bool statusSynced = false, hadSource = false, retryPending = false, retryUsed = false;
    uint32_t retryGen = 0, retryRdo = 0;
    uint32_t offers[7][3] = {};
    // Diagnostic data only. Never supply an unverified list to the contract.
    const char *result = nullptr;
    uint32_t state = 0, errorCode = 0;
    unsigned reads = 0;
    bool haveState = false, haveList = false;

    uint32_t property() const { return step == FirstList || step == SecondList ? kPdos : kPdState; }
    void abort(Sm8750ChargeContract &c, bool transient) {
        const bool canRetry = transient && !retryUsed && !c.connector_event && !c.quarantined &&
            c.linked && c.stage_pd && c.stage_connected && c.stage_sink && c.stage_rdo;
        revoke(c);
        if (canRetry) {
            retryUsed = retryPending = true;
            retryGen = c.generation;
            retryRdo = c.stage_rdo;
            sm8750_contract_refresh(&c);
        }
    }

public:
    static bool accepts(uint32_t prop) { return prop == kPdState || prop == kPdos; }

    void begin(const Sm8750ChargeContract &c, uint64_t now, uint32_t dropped, bool os4) {
        armed = os4 && c.pdo_fallback && !(c.features & 16u) && !c.connector_event;
        result = armed ? "interrupted" : !os4 ? "firmware" : (c.features & 16u) ? "ucsi" : "not-armed";
        reads = errorCode = state = 0;
        haveState = haveList = false;
        step = FirstState;
        pending = false;
        statusSynced = false;
        hadSource = c.pdo_origin == SM8750_CONTRACT_PDO_FIRMWARE || c.unmapped;
        if (retryPending && armed && c.linked && c.connected && c.status_valid) {
            retryPending = false;
            retryGen = c.generation;
            if (c.rdo) retryRdo = c.rdo;
        } else {
            retryPending = false;
            if (!c.connected || !c.linked || !c.status_valid || c.connector_event ||
                c.rdo != retryRdo || c.generation != retryGen) retryUsed = false;
        }
        statusAt = now;
        generation = c.generation;
        lost = dropped;
        seq = c.seq;
    }
    void revoke(Sm8750ChargeContract &c) {
        if (armed || c.stage_unmapped) sm8750_contract_clear_pdos(&c);
        armed = pending = retryPending = false;
    }
    // Routine PBM_OWNER notifications (e.g. our own PPS/ICL/FCC ACKs) must not churn
    // contract generation or wipe a committed healthy source; refresh UCSI instead.
    // Real detach, PAN, ring overflow, and wake events still call changed() directly.
    void notifyRefresh(Sm8750ChargeContract &c) {
        if (!c.linked || !c.connected || !c.sink || c.connector_event || c.quarantined) {
            changed(c);
            return;
        }
        if (armed && pending) {
            result = c.seq == seq ? "changed" : nullptr;
            revoke(c);
        }
        sm8750_contract_refresh(&c);
    }
    void changed(Sm8750ChargeContract &c) {
        const bool midSource = (armed || c.stage_unmapped) && hadSource && !c.status_valid &&
            !c.connector_event && !c.quarantined && c.linked &&
            c.stage_connected && c.stage_sink && c.stage_pd && c.stage_rdo &&
            ((c.stage == Sm8750ContractAck &&
              (c.next_stage == Sm8750ContractVerify || c.next_stage == Sm8750ContractCommit)) ||
             c.stage == Sm8750ContractVerify);
        result = c.seq == seq ? "changed" : nullptr;
        revoke(c);
        if (c.pdo_origin == SM8750_CONTRACT_PDO_FIRMWARE || c.unmapped || midSource) {
            sm8750_contract_clear_source(&c);
            ++c.generation;
            sm8750_contract_refresh(&c);
        }
    }
    // Local budgets. Finish from Status through Verify ACK inside the
    // worker's 5 s refresh period. All four reads share the wait
    // xiaomi_mca.c allows one request (HZ), so Verify never waits 4 s.
    void check(Sm8750ChargeContract &c, uint64_t now, uint32_t dropped) {
        if (dropped != lost) changed(c);
        if (!armed) return;
        // Status READ invalidates the old snapshot before Verify runs.
        // Permit that single generation step while still in Ack(Verify) or Verify.
        if (c.seq == seq && c.generation == generation + 1 && !statusSynced &&
            !c.status_valid && c.linked && !c.quarantined && !c.connector_event &&
            c.stage_connected && c.stage_sink && c.stage_pd && c.stage_rdo &&
            ((c.stage == Sm8750ContractAck && c.next_stage == Sm8750ContractVerify) ||
             c.stage == Sm8750ContractVerify)) {
            generation = c.generation;
            statusSynced = true;
        }
        if (c.seq != seq || c.generation != generation || !c.linked || c.quarantined ||
            c.connector_event || now - statusAt >= 5000) revoke(c);
    }
    template<class Read>
    bool poll(Sm8750ChargeContract &c, uint64_t now, Read read) {
        if (!armed || c.stage != Sm8750ContractVerify || c.in_flight || c.wire) return false;
        if (step == FirstState && !pending) firstRead = now;
        const bool expired = now - firstRead >= 1000;
        if (expired || c.notify_pending || !c.stage_pd ||
            !c.stage_connected || !c.stage_sink || !c.stage_rdo) {
            result = expired ? "timeout" : "status";
            abort(c, !expired && c.notify_pending);
            return false;
        }
        if (pending) return true;
        if (step == Complete) {
            unsigned n = 7;
            while (n && !(offers[n-1][0] | offers[n-1][1] | offers[n-1][2])) --n;
            if (n) {
                retryUsed = retryPending = false;
                retryGen = retryRdo = 0;
            }
            c.stage_pdos = (uint8_t)piano_contract_firmware_pdos(offers, n, c.stage_pdo);
            Sm8750ContractDecoded selected;
            if (!sm8750_contract_decode(c.stage_pdo, c.stage_pdos, c.stage_rdo, &selected)) {
                result = !n ? "empty" : !c.stage_pdos ? "invalid-list" : "rdo-mismatch";
                revoke(c);
                // Two equal lists and two SNK_Ready reads. Keep non-empty OS4 grouped tuples
                // so McaPolicy can inspect validated 5 V / 9 V fixed rows even alongside vendor PPS rows.
                c.stage_unmapped = n != 0;
            } else result = "decoded";
            return false;
        }
        if (step == Failed || !read(property(), request)) {
            if (step != Failed) result = "not-submitted";
            abort(c, step == Failed && !errorCode);
            return false;
        }
        ++reads;
        pending = true;
        return true;
    }
    // Only the commit advances seq. A CCI notification can return the
    // same dispatch code as a commit without publishing a new snapshot.
    bool current(const Sm8750ChargeContract &c, uint64_t now) const {
        return result && c.seq == seq+1 && c.linked && c.connected && c.pd && c.sink &&
               !c.connector_event && sm8750_contract_status_fresh(&c,now);
    }
    using Triplet = uint32_t[3];
    const Triplet *unmapped(const Sm8750ChargeContract &c, uint64_t now, uint64_t *since = nullptr) const {
        unsigned object = c.rdo >> 28;
        const bool valid = current(c,now) && !c.valid && c.unmapped && c.last_error == SM8750_CONTRACT_RDO && object && object <= 7 &&
               step == Complete && c.stage == Sm8750ContractIdle && !c.wanted &&
               !c.wire && !c.in_flight && now >= statusAt && now-statusAt <= SM8750_CONTRACT_FRESH_MS;
        if (since) *since = valid ? statusAt : 0;
        return valid ? offers : nullptr;
    }
    template<class Format>
    bool trace(const Sm8750ChargeContract &c, uint64_t now, char (&out)[512], Format format) const {
        if (!current(c,now)) return false;
        const char *why = step == Complete && armed ? (c.valid ? "matched" : "discarded") : result;
        int used = format(out,sizeof out,"seq=%u rdo=%08x %s reads=%u error=%u state=%s%u",
                          c.seq,c.rdo,why,reads,errorCode,haveState ? "" : "unknown/",state);
        if (used < 0 || unsigned(used) >= sizeof out) return false;
        if (haveList) for (const auto &p : offers) {
            int n = format(out+used,sizeof out-used," %u/%u/%u",p[0],p[1],p[2]);
            if (n < 0 || unsigned(n) >= sizeof out-used) return false;
            used += n;
        }
        return true;
    }
    bool busy() const { return pending; }
    void receive(uint32_t prop, uint32_t serial, uint32_t error, const uint8_t *payload) {
        if (!pending || request != serial || prop != property()) return;
        pending = false;
        errorCode = error;
        if (!error && prop == kPdState) {
            state = sm8750_contract_u32(payload);
            haveState = true;
        }
        if (error || (prop == kPdState && state != kSinkReady)) {
            result = error ? "refused" : "not-ready";
            step = Failed;
            return;
        }
        if (prop == kPdos) {
            for (unsigned i = 0; i < 7; ++i) for (unsigned j = 0; j < 3; ++j) {
                const uint32_t v = sm8750_contract_u32(payload + 12*i + 4*j);
                if (step == SecondList && offers[i][j] != v) { result = "different"; step = Failed; return; }
                offers[i][j] = v;
            }
        }
        if (prop == kPdos) haveList = true;
        ++step;
    }
};
}
