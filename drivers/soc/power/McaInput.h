// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026, Leo Zhang. All rights reserved.
// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro, 751a0a12a6169c1af1d1d9f3e2b7ae2a8bd004cb
// Scalar VBUS, IBUS, ICL and AICL status subset of PianoMca.c and PianoMca.h (pins/piano-peripherals.lock.toml).
// The existing power worker owns this reader. No charger policy or write operation.
#pragma once
#include "BatteryWire.h"
#include "ChargeContract.h"
#include "McaSource.h"
#include "PowerValues.h"

namespace erhaipower {
class McaInput {
    enum Field : uint8_t { Voltage, Current, Limit, Aicl, Count };
    // PianoMca.h: bus voltage/current (uV/uA), ICL request (mA), raw AICL status.
    static constexpr uint32_t properties[Count] = {0x20002, 0x20004, 0x2008, 0x2029};
    static constexpr uint32_t kRead = 1;
    static constexpr uint64_t kTimeoutMs = 1000; // xiaomi_mca.c: MCA_REQUEST_TIMEOUT = HZ
    static constexpr int32_t kOnlineUv = 4000000; // PianoMca.c ONLINE_UV
    unsigned field = Count;
    bool pending = false;
    uint32_t serial = 0, status = 0, generation = 0, drops = 0;
    uint64_t sent = 0;
    int32_t uv = 0, ua = 0;
    InputStatus sample;

    void discard() {
        field = Count;
        pending = false;
        uv = ua = 0;
        sample = {};
    }
    // Only VBUS and IBUS are required. A missed diagnostic reply cannot
    // change an observed pair or a previous field in the same poll.
    void finish(bool ok, uint32_t raw = 0) {
        pending = false;
        const int32_t value = int32_t(raw);
        if (field == Voltage) {
            if (!ok || value < kOnlineUv) { discard(); return; }
            uv = value;
        } else if (field == Current) {
            if (!ok || value <= 0) { discard(); return; }
            ua = value;
        } else if (ok && field == Limit && value >= 0) sample.limitMa = value;
        else if (ok && field == Aicl) sample.aiclRaw = raw;
        ++field;
    }

    bool sameSink(const Sm8750ChargeContract &c, uint64_t now, uint32_t lost) const {
        return status == c.seq && generation == c.generation && drops == lost &&
            c.linked && sm8750_contract_status_fresh(&c, now) && c.connected && c.sink;
    }
    template<class Send>
    bool read(uint32_t prop, Send send) {
        uint8_t request[276] = {};
        pbat_put32(request, PBM_OWNER);
        pbat_put32(request+4, PBM_TYPE_REQUEST);
        pbat_put32(request+8, kRead);
        pbat_put32(request+12, prop);
        pbat_put32(request+16, ++serial);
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
    static bool accepts(const uint8_t *p, unsigned n) {
        if (n != 280 || pbat_le32(p) != PBM_OWNER || pbat_le32(p+4) != PBM_TYPE_REQUEST ||
            pbat_le32(p+8) != kRead) return false;
        if (McaSource::accepts(pbat_le32(p+12))) return true;
        for (uint32_t prop : properties) if (pbat_le32(p+12) == prop) return true;
        return false;
    }
    // Replies queued during gauge I/O carry no port event. Leave them for
    // dispatch and check the entire queue for a change behind the replies.
    template<class Frame, size_t N>
    static bool onlyReplies(const Frame (&queue)[N], unsigned head, unsigned count) {
        for (unsigned i = 0; i < count; ++i) {
            const Frame &f = queue[(head+i) % N];
            if (accepts(f.bytes, f.size)) continue;
            if (f.size != 16 || pbat_le32(f.bytes) != SM8750_CONTRACT_OWNER ||
                pbat_le32(f.bytes+4) != 1 || pbat_le32(f.bytes+8) != SM8750_CONTRACT_WRITE ||
                pbat_le32(f.bytes+12)) return false;
        }
        return true;
    }
    void cancel(const Sm8750ChargeContract &c) {
        discard();
        status = c.seq; // Keep the wire serial across link resets.
    }
    template<class Send>
    void poll(const Sm8750ChargeContract &c, uint64_t now, uint32_t lost, Send send) {
        // seq advances on a committed status, even when the PPM lacks GET_PDOS.
        if (status != c.seq) {
            cancel(c);
            generation = c.generation;
            drops = lost;
            field = Voltage;
        }
        if (!sameSink(c, now, lost)) { cancel(c); return; }
        if (pending && now - sent >= kTimeoutMs) finish(false);
        if (pending || field == Count || source.busy()) return;
        sent = now;
        pending = true;
        if (!read(properties[field], send)) finish(false);
    }
    void receive(const uint8_t *p, unsigned n, uint64_t now) {
        if (!accepts(p, n)) return;
        if (source.busy()) {
            source.receive(pbat_le32(p+12), pbat_le32(p+20), pbat_le32(p+16), p+24);
            return;
        }
        if (!pending || pbat_le32(p+20) != serial ||
            pbat_le32(p+12) != properties[field]) return;
        finish(!pbat_le32(p+16) && now - sent < kTimeoutMs, pbat_le32(p+24));
    }
    bool complete() const { return ua > 0; }
    void take(PbmState &b, InputStatus &input, const Sm8750ChargeContract &c, uint64_t now,
              uint32_t lost, bool stable) {
        if (!complete()) return;
        if (stable && sameSink(c, now, lost)) {
            b.value[PbmUsbVoltage] = uv;
            b.value[PbmUsbCurrent] = ua;
            b.valid |= pagani_bm_bit(PbmUsbVoltage) | pagani_bm_bit(PbmUsbCurrent);
            input = sample;
            input.mode = sm8750_contract_power_mode(&c);
            if (c.pd) input.rdo = c.rdo;
        }
        discard(); // A newer c.seq may already be waiting for poll().
    }
};
}
