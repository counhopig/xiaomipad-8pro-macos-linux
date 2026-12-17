// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026, Leo Zhang. All rights reserved.
// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro, 751a0a12a6169c1af1d1d9f3e2b7ae2a8bd004cb
// Scalar VBUS/IBUS subset of PianoMca.c and PianoMca.h (pins/piano-peripherals.lock.toml).
// The existing power worker owns this reader. No charger policy or write operation.
#pragma once
#include "BatteryWire.h"
#include "ChargeContract.h"

namespace erhaipower {
class McaInput {
    static constexpr uint32_t kVoltage = 0x20002, kCurrent = 0x20004;
    static constexpr uint32_t kRead = 1;
    // xiaomi_mca.c: MCA_REQUEST_TIMEOUT = HZ. Both fields are signed micro-units.
    static constexpr uint64_t kTimeoutMs = 1000;
    static constexpr int32_t kOnlineUv = 4000000; // PianoMca.c ONLINE_UV
    enum Phase : uint8_t { Idle, Voltage, NextCurrent, Current, Complete };
    Phase phase = Idle;
    uint32_t serial = 0, status = 0, generation = 0, drops = 0;
    uint64_t sent = 0;
    int32_t uv = 0, ua = 0;

    bool sameSink(const Sm8750ChargeContract &c, uint64_t now, uint32_t lost) const {
        return status == c.seq && generation == c.generation && drops == lost &&
            c.linked && sm8750_contract_status_fresh(&c, now) && c.connected && c.sink;
    }
public:
    static bool accepts(const uint8_t *p, unsigned n) {
        if (n != 280 || pbat_le32(p) != PBM_OWNER || pbat_le32(p+4) != PBM_TYPE_REQUEST ||
            pbat_le32(p+8) != kRead) return false;
        return pbat_le32(p+12) == kVoltage || pbat_le32(p+12) == kCurrent;
    }
    void cancel(const Sm8750ChargeContract &c) {
        phase = Idle;
        status = c.seq; // Keep the wire serial across link resets.
    }
    template<class Send>
    void poll(const Sm8750ChargeContract &c, uint64_t now, uint32_t lost, Send send) {
        // seq advances on a committed status, even when the PPM lacks GET_PDOS.
        bool begin = status != c.seq;
        if (begin) {
            cancel(c);
            generation = c.generation;
            drops = lost;
        }
        if (!sameSink(c, now, lost)) { cancel(c); return; }
        if (!begin) {
            if ((phase == Voltage || phase == Current) && now - sent >= kTimeoutMs) cancel(c);
            if (phase != NextCurrent) return;
        }
        uint8_t request[276] = {};
        pbat_put32(request, PBM_OWNER);
        pbat_put32(request+4, PBM_TYPE_REQUEST);
        pbat_put32(request+8, kRead);
        pbat_put32(request+12, begin ? kVoltage : kCurrent);
        pbat_put32(request+16, ++serial);
        sent = now;
        phase = begin ? Voltage : Current;
        if (send(request, sizeof(request))) cancel(c);
    }
    void receive(const uint8_t *p, unsigned n, uint64_t now) {
        if ((phase != Voltage && phase != Current) || !accepts(p, n) ||
            pbat_le32(p+20) != serial || pbat_le32(p+12) != (phase == Voltage ? kVoltage : kCurrent)) return;
        const int32_t value = int32_t(pbat_le32(p+24));
        if (pbat_le32(p+16) || now - sent >= kTimeoutMs || value <= 0) { phase = Idle; return; }
        if (phase == Voltage) {
            uv = value;
            phase = uv >= kOnlineUv ? NextCurrent : Idle;
        } else {
            ua = value;
            phase = Complete;
        }
    }
    bool complete() const { return phase == Complete; }
    void take(PbmState &b, const Sm8750ChargeContract &c, uint64_t now, uint32_t lost, bool stable) {
        if (!complete()) return;
        if (stable && sameSink(c, now, lost)) {
            b.value[PbmUsbVoltage] = uv;
            b.value[PbmUsbCurrent] = ua;
            b.valid |= pagani_bm_bit(PbmUsbVoltage) | pagani_bm_bit(PbmUsbCurrent);
        }
        phase = Idle;
    }
};
}
