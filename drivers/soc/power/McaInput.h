// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026, Leo Zhang. All rights reserved.
// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro, 751a0a12a6169c1af1d1d9f3e2b7ae2a8bd004cb
// Scalar VBUS, IBUS, ICL and AICL status subset of PianoMca.c and PianoMca.h (pins/piano-peripherals.lock.toml).
// The existing power worker owns this reader. No charger policy or write operation.
#pragma once
#include "BatteryWire.h"
#include "ChargeContract.h"
#include "McaSource.h"
#include "McaPolicy.h"
#include "PowerValues.h"

namespace sm8750power { class McaUsbCProbe; }

namespace pianopower {
inline bool directGaugeExternalOnline(const Sm8750ChargeContract &c, uint64_t now) {
    return sm8750_contract_status_fresh(&c, now) && c.connected && c.sink &&
           !c.connector_event && !c.quarantined;
}

inline bool shouldRefreshDirectGauge(bool publishedRating, bool polledOnline,
                                     const Sm8750ChargeContract &c, uint64_t now) {
    if (publishedRating && !c.valid) return true;
    // A command completion can temporarily invalidate the connector snapshot.
    if (c.stage != Sm8750ContractIdle || c.notify_pending) return false;
    return directGaugeExternalOnline(c, now) != polledOnline;
}

class McaInput {
    friend class McaControl; // One sequence for all 0x800a requests, including readback.
    friend class sm8750power::McaUsbCProbe; // Share GET framing and serial without joining a review.
    enum Field : uint8_t { Voltage, Current, Limit, Aicl, Type, Verify, Lpd, Wet,
                           Status, Enable, Suspend, AiclOn, Tbat, Otg, Fv, LpdControl, LpdUart, Count };
    // PianoMca.h: bus voltage/current (uV/uA), ICL request (mA), raw AICL status.
    // On OS4 the one-byte OTG plug status follows the old ID (now CID).
    static constexpr uint32_t properties[Count] = {0x20002,0x20004,0x2008,0x2029,0x2000c,0x21002,
        0x20009,0x2000a,0x2001,0x2003,0x2019,0x2012,0x202a,0x21021,0x2007,
        // qcom_subpmic_get_lpd_control and _uart_control in the pinned OS4 modules.
        0x2024,0x2025};
    uint32_t values[Count] = {};
    bool observeControls = false, controlRead = false, uartRead = false;
    bool inspecting = false, completeFields = false, interrupted = false;
    static constexpr uint32_t kRead = 1;
    static constexpr uint64_t kTimeoutMs = 1000; // xiaomi_mca.c: MCA_REQUEST_TIMEOUT = HZ
    static constexpr int32_t kOnlineUv = 4000000; // PianoMca.c ONLINE_UV
    unsigned field = Count;
    bool pending = false, deferred = false;
    uint32_t serial = 0, status = 0, generation = 0, drops = 0;
    uint64_t sent = 0, pairAt = 0;
    int32_t uv = 0, ua = 0;
    InputStatus sample;

    void discard() {
        field = Count;
        observeControls = controlRead = uartRead = false;
        inspecting = completeFields = false;
        pending = deferred = false;
        uv = ua = 0;
        pairAt = 0;
        sample = {};
    }
    void missingPair() {
        bool due = inspecting;
        discard();
        inspecting = due; // report refusal immediately, including on a missing VBUS
    }
    // Only VBUS and IBUS are required. A missed diagnostic reply cannot
    // change an observed pair or a previous field in the same poll.
    void finish(bool ok, uint32_t raw = 0) {
        pending = false;
        const int32_t value = int32_t(raw);
        if (field == Voltage) {
            if (!ok || value < kOnlineUv) { missingPair(); return; }
            uv = value;
            pairAt = sent; // Voltage precedes Current. The review may finish much later.
        } else if (field == Current) {
            if (!ok || value <= 0) { missingPair(); return; }
            ua = value;
        } else if (ok && field == Limit && value >= 0) sample.limitMa = value;
        else if (ok && field == Aicl) sample.aiclRaw = raw;
        if (field == LpdControl) controlRead = ok;
        else if (field == LpdUart) uartRead = ok;
        else if (!ok) completeFields = false;
        if (inspecting && ok) {
            const bool byte = field == Enable || field == Suspend || field == AiclOn || field == Otg;
            values[field] = byte ? raw & 0xff : raw;
        }
        ++field;
        if (field >= Type && (!completeFields || !inspecting)) field = Count;
        // Reading these words after 0/0 neither changes detector settings
        // nor establishes dryness. Never delay an active review.
        if (field == LpdControl && (!observeControls || values[Lpd] || values[Wet])) field = Count;
    }

    bool sameSink(const Sm8750ChargeContract &c, uint64_t now, uint32_t lost) const {
        return status == c.seq && generation == c.generation && drops == lost &&
            c.linked && sm8750_contract_status_fresh(&c, now) && c.connected && c.sink;
    }
    // Keep masked diagnostics outside the normal range even across wrap.
    // Bit 31 routes probes, bit 30 survives loss of the sign bit.
    static constexpr uint32_t normalLimit = 1u << 30;
    static constexpr uint32_t probeBit = 1u << 31;
    uint32_t nextSerial() {
        if (++serial >= normalLimit) serial = 1;
        return serial;
    }
    template<class Send>
    bool read(uint32_t prop, Send send, bool diagnostic = false) {
        uint8_t request[276] = {};
        pbat_put32(request, PBM_OWNER);
        pbat_put32(request+4, PBM_TYPE_REQUEST);
        pbat_put32(request+8, kRead);
        pbat_put32(request+12, prop);
        pbat_put32(request+16, nextSerial() | (diagnostic ? (probeBit | normalLimit) : 0u));
        return send(request, sizeof(request)) == 0;
    }
public:
    McaSource source;

    template<class Send>
    bool readSource(Sm8750ChargeContract &c, uint64_t now, Send send) {
        return source.poll(c, now, [&](uint32_t prop, uint32_t &id) {
            if (pending || !read(prop, send)) return false;
            id = serial;
            return true;
        });
    }
    // The firmware can report liquid, boost and source changes separately
    // from PAN and UCSI. The event ID is in the payload, not the opcode.
    // Refresh on any such indication without interpreting private fields.
    static bool notified(const uint8_t *p, unsigned n) {
        return n >= 12 && pbat_le32(p) == PBM_OWNER && pbat_le32(p+4) == PBM_TYPE_NOTIFY;
    }
    static bool accepts(const uint8_t *p, unsigned n, bool inspect = false) {
        if (n != 280 || pbat_le32(p) != PBM_OWNER || pbat_le32(p+4) != PBM_TYPE_REQUEST ||
            pbat_le32(p+8) != kRead) return false;
        if (McaSource::accepts(pbat_le32(p+12))) return true;
        for (unsigned i = 0; i < (inspect ? Count : Type); ++i)
            if (pbat_le32(p+12) == properties[i]) return true;
        return false;
    }
    // Replies queued during gauge I/O carry no port event. Leave them for
    // dispatch and check the entire queue for a change behind the replies.
    template<class Frame, size_t N>
    static bool onlyReplies(const Frame (&queue)[N], unsigned head, unsigned count, const McaInput *train = nullptr) {
        for (unsigned i = 0; i < count; ++i) {
            const Frame &f = queue[(head+i) % N];
            if (accepts(f.bytes, f.size)) continue;
            // During GPIO sampling, the next reply may already be queued.
            // A matching reply preserves the train, but is not consumed here.
            if (train && train->inspecting && train->pending && train->field < Count &&
                accepts(f.bytes, f.size, true) && pbat_le32(f.bytes+20) == train->serial &&
                pbat_le32(f.bytes+12) == properties[train->field]) continue;
            if (f.size != 16 || pbat_le32(f.bytes) != SM8750_CONTRACT_OWNER ||
                pbat_le32(f.bytes+4) != 1 || pbat_le32(f.bytes+8) != SM8750_CONTRACT_WRITE ||
                pbat_le32(f.bytes+12)) return false;
        }
        return true;
    }
    // Snapshot just the pending protection read. A gauge poll can consume
    // the pair before a reply arrives during converter I/O.
    struct GuardRead {
        uint32_t prop, id, seq, generation, drops;
        uint64_t sent;
        enum Result { Other, Terminal, Stop, Source };
        template<class Frame>
        Result check(const Frame &f, const Sm8750ChargeContract &c) const {
            const auto p = f.bytes;
            if (!prop || !accepts(p, f.size, true) || pbat_le32(p+12) != prop || pbat_le32(p+20) != id)
                return Other;
            // Only the first answer counts. A later drop or slow I2C must
            // not erase a successful reply already in the queue.
            if (pbat_le32(p+16) || drops != f.drops || seq != c.seq || generation != c.generation ||
                !c.linked || !c.connected || !c.sink || c.connector_event || c.quarantined ||
                !sm8750_contract_status_fresh(&c, f.at) || !timely(c, f.at) ||
                f.at < sent || f.at-sent >= kTimeoutMs) return Terminal;
            const uint32_t raw = pbat_le32(p+24);
            if (!(prop == properties[Wet] ? raw : raw & 0xff)) return Terminal;
            return prop == properties[Otg] ? Source : Stop;
        }
    };
    GuardRead guardRead() const {
        if (!inspecting || !completeFields || !pending || source.busy() ||
            (field != Wet && field != Suspend && field != Otg)) return {};
        return {properties[field],serial,status,generation,drops,sent};
    }
    // A notification can follow an unsafe scalar in the same inbox drain.
    // Drop the partial data, but keep the failed review until the worker
    // has withdrawn the old permission. Idle CCI traffic has no such effect.
    bool takeInterruption() {
        bool lost = interrupted;
        interrupted = false;
        return lost;
    }
    void cancel(const Sm8750ChargeContract &c) {
        interrupted |= inspecting;
        discard();
        status = c.seq; // Keep the wire serial across link resets.
    }
    // Intentional local reset (sleep, wake, control change, recovery): discard
    // any in-flight read without recording a bus interruption fault.
    void reset(const Sm8750ChargeContract &c) {
        interrupted = false;
        discard();
        status = c.seq;
    }
    // Retire the old read under the inbox lock. A transport submission
    // can take another lock, so the worker issues the next read outside.
    void preparePoll(const Sm8750ChargeContract &c, uint64_t now, uint32_t lost, bool inspect, bool observe) {
        // seq advances on a committed status, even when the PPM lacks GET_PDOS.
        if (status != c.seq) {
            cancel(c);
            generation = c.generation;
            drops = lost;
            field = Voltage;
            // The firmware may return fewer tuples than the selected wire
            // position. Collect guards for diagnosis only. No new grant.
            bool unmapped = inspect && c.pd && !c.valid && c.rdo && c.last_error == SM8750_CONTRACT_RDO &&
                            !c.connector_event && !c.quarantined;
            bool nonPd = inspect && !c.pd && c.connected && c.sink && !c.connector_event && !c.quarantined;
            observeControls = observe;
            inspecting = completeFields = inspect && (nonPd || (c.pd && (unmapped ||
                (c.valid && c.pdo_origin == SM8750_CONTRACT_PDO_FIRMWARE))));
        }
        if (!sameSink(c, now, lost)) { cancel(c); return; }
        if (inspecting && now - c.updated_ms >= kTimeoutMs) {
            completeFields = false;
            if (field >= Type) { field = Count; pending = false; }
        }
        if (pending && now - sent >= kTimeoutMs) finish(false);
    }
    template<class Send>
    void sendPoll(uint64_t now, Send send) {
        if (pending || field == Count || source.busy()) return;
        sent = now;
        pending = true;
        if (!read(properties[field], send)) finish(false);
    }
    template<class Send>
    void poll(const Sm8750ChargeContract &c, uint64_t now, uint32_t lost, Send send, bool inspect = false, bool observe = false) {
        preparePoll(c,now,lost,inspect,observe);
        sendPoll(now,send);
    }
    void receive(const uint8_t *p, unsigned n, uint64_t now) {
        if (!accepts(p, n, inspecting)) return;
        if (source.busy()) {
            source.receive(pbat_le32(p+12), pbat_le32(p+20), pbat_le32(p+16), p+24);
            return;
        }
        if (!pending || pbat_le32(p+20) != serial ||
            pbat_le32(p+12) != properties[field]) return;
        finish(!pbat_le32(p+16) && now - sent < kTimeoutMs, pbat_le32(p+24));
    }
    bool complete() const { return ua > 0; }
    static bool timely(const Sm8750ChargeContract &c, uint64_t now) {
        return now >= c.updated_ms && now - c.updated_ms < kTimeoutMs;
    }
    bool inReview() const { return inspecting; }
    bool reviewDue() const { return inspecting && field == Count; }
    bool take(PbmState &b, InputStatus &input, const Sm8750ChargeContract &c, uint64_t now,
              uint32_t lost, bool stable, McaReadings *review = nullptr, uint64_t *issued = nullptr) {
        if (issued) *issued = 0;
        if (!complete()) { if (reviewDue()) discard(); return false; }
        bool ready = false;
        if (stable && sameSink(c, now, lost)) {
            // A protection tick can land between IBUS and the last guard.
            // Keep the original serial and timestamps. Publish once only.
            if (deferred || (inspecting && !reviewDue())) {
                if (!completeFields || !timely(c,now) || c.notify_pending || c.connector_event || c.quarantined) {
                    discard();
                    return false;
                }
                if (!reviewDue()) {
                    deferred = true;
                    return false;
                }
            }
            b.value[PbmUsbVoltage] = uv;
            b.value[PbmUsbCurrent] = ua;
            b.valid |= pagani_bm_bit(PbmUsbVoltage) | pagani_bm_bit(PbmUsbCurrent);
            input = sample;
            input.mode = sm8750_contract_power_mode(&c);
            if (c.pd) input.rdo = c.rdo;
            if (review && reviewDue() && completeFields && timely(c,now)) {
                *review = {values[Voltage],values[Current],values[Limit],values[Aicl],values[Type],
                           values[Verify],values[Lpd],values[Wet],values[Status],values[Enable],
                           values[Suspend],values[AiclOn],values[Tbat],values[Otg],values[Fv]};
                if (controlRead) { review->lpdControl = values[LpdControl]; review->hasLpdControl = true; }
                if (uartRead) { review->lpdUart = values[LpdUart]; review->hasLpdUart = true; }
                if (issued) *issued = pairAt;
                ready = true;
            }
        }
        discard(); // A newer c.seq may already be waiting for poll().
        return ready;
    }
};
}
