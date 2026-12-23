// SPDX-License-Identifier: BSD-2-Clause-Patent
// OS4 PD reads use the same serial and UCSI commit point as scalar telemetry.
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include "McaInput.h"

using namespace pianopower;

struct Sink {
    McaInput in;
    Sm8750ChargeContract c{};
    uint64_t now = 100;
    unsigned sent = 0;
    uint8_t reply[280]{};

    Sink(bool os4 = true, bool native = false) {
        sm8750_contract_init(&c);
        sm8750_contract_allow_firmware_pdos(&c, 1);
        sm8750_contract_link(&c, 1);
        c.initialized = 1;
        c.features = native ? 16 : 0;
        c.version = 0x110;
        c.stage = Sm8750ContractStatus;
        in.source.begin(c, now, 4, os4);
        c.stage_connected = c.stage_sink = c.stage_pd = 1;
        c.stage_rdo = 0x7301f42bu;
        c.stage_flags = 11u << 16;
        c.stage = Sm8750ContractVerify;
    }
    bool trace(const char *expected) {
        char text[512]{};
        bool shown = in.source.trace(c, now, text, snprintf);
        return expected ? shown && strstr(text,expected) : !shown;
    }
    bool next() {
        in.source.check(c, now, 4);
        return in.readSource(c, now, [&](const uint8_t *p, unsigned n) {
            assert(n == 276 && pbat_le32(p) == PBM_OWNER && pbat_le32(p+4) == 1 && pbat_le32(p+8) == 1);
            assert(pbat_le32(p+12) == (sent % 2 ? 0x21012u : 0x2100eu));
            ++sent;
            assert(pbat_le32(p+16) == sent);
            for (unsigned i = 20; i < n; ++i) assert(!p[i]);
            memset(reply, 0, sizeof(reply));
            memcpy(reply, p, 16);
            pbat_put32(reply+20, sent);
            if (sent % 2) pbat_put32(reply+24, 2);
            else {
                pbat_put32(reply+24, 5000); pbat_put32(reply+28, 5000); pbat_put32(reply+32, 3000);
                pbat_put32(reply+96, 3300); pbat_put32(reply+100, 11000); pbat_put32(reply+104, 2150);
            }
            return 0;
        });
    }
    void read(unsigned offset = 0, uint32_t overrideValue = 0) {
        assert(next());
        if (offset) pbat_put32(reply+offset, overrideValue);
        in.receive(reply, sizeof(reply), ++now);
    }
    void stage() {
        read(); read(); read(); read();
        assert(!next() && c.stage_pdos == 7 && !c.valid);
    }
    void complete(bool event = false, bool flags = false) {
        const bool ack = c.stage == Sm8750ContractAck;
        uint8_t data[64] = {};
        pbat_put32(data, SM8750_CONTRACT_OWNER);
        pbat_put32(data+4, 2); pbat_put32(data+8, SM8750_CONTRACT_NOTIFY);
        assert(sm8750_contract_receive(&c, now, data, 24) == 1 && c.notify_pending);
        c.in_flight = SM8750_CONTRACT_READ;
        pbat_put32(data+4, 1); pbat_put32(data+8, SM8750_CONTRACT_READ);
        pbat_put32(data+12, c.version);
        pbat_put32(data+16, (ack ? 1u << 29 : (1u << 31) | 9u << 8) | (event ? 2u : 0u));
        pbat_put32(data+28, c.stage_flags | unsigned(flags)); pbat_put32(data+32, c.stage_rdo);
        in.source.check(c, ++now, 4);
        assert(sm8750_contract_receive(&c, now, data, sizeof(data)) == 2 && !c.notify_pending);
    }
};

int main() {
    uint8_t fw[][32] = {PIANO_MCA_OS4_METADATA};
    assert(!pianoMcaOs4(nullptr));
    for (auto &digest : fw) {
        assert(pianoMcaOs4(digest));
        for (auto &byte : digest) {
            byte ^= 1;
            assert(!pianoMcaOs4(digest));
            byte ^= 1;
        }
    }
    Sink unknown(false), native(true, true);
    assert(!unknown.next() && !native.next() && !unknown.sent && !native.sent);
    for (bool fixed : {false, true}) {
        Sink s;
        if (fixed) s.c.stage_rdo = 0x1304b12cu;
        s.stage(); s.complete();
        assert(s.trace(nullptr)); // notification and Verify are not a commit
        s.complete();
        assert(s.trace("matched") && s.trace("3300/11000/2150"));
        const auto &c = s.c;
        assert(c.valid && c.pdo_origin == SM8750_CONTRACT_PDO_FIRMWARE && c.mv == 5000);
        assert(c.ma == (fixed ? 3000 : 2150) && c.object == (fixed ? 1 : 7));
        uint32_t index;
        UsbHvcEntry menu[7]{};
        assert(decodeUsbHvcMenu(c.source_pdo, c.pdos, menu, c.object, &index) == 2);
        assert(index == (fixed ? 0 : 1) && menu[index].maxMv == (fixed ? 5000 : 11000));
    }
    for (bool dropped : {false, true}) {
        Sink s;
        s.stage(); s.complete(); s.complete();
        s.in.source.check(s.c, ++s.now, 4);
        assert(s.c.valid);
        if (dropped) s.in.source.check(s.c, ++s.now, 5);
        else s.in.source.changed(s.c);
        assert(!s.c.valid && !s.c.pdos && !s.c.mv && !s.c.ma && !s.c.pdo_origin);
        assert(s.c.status_valid && s.c.rdo && s.c.wanted);
    }
    // The last pending ACK can carry a change even if the RDO did not move.
    for (int fail = 0; fail < 7; ++fail) {
        Sink s;
        s.stage();
        if (!fail) s.in.source.revoke(s.c); // PAN
        if (fail == 1) s.in.source.check(s.c, s.now, 5);
        s.complete(fail == 2, fail == 3);
        if (fail == 4) s.now += 5000;
        if (fail == 5) s.in.source.check(s.c, s.now, 5);
        s.complete(fail == 6);
        assert(s.c.status_valid && !s.c.valid && !s.c.pdos && !s.c.pdo_origin);
    }
    for (unsigned bad : {0u, 2100u, 5001u}) {
        Sink s;
        s.read(); s.read(104, bad); s.read(); s.read(104, bad);
        assert(!s.next() && !s.c.stage_pdos);
    }
    Sink changed;
    changed.read(); changed.read(); changed.read(); changed.read(104, 2151); // same rounded PDO
    assert(!changed.next() && !changed.c.stage_pdos);
    Sink expired;
    expired.read(); expired.read(); expired.read();
    expired.now = 1100;
    assert(!expired.next() && expired.sent == 3);
    Sink down;
    down.read(24, 1); assert(!down.next());
    Sink error;
    error.read(16, 1); assert(!error.next());
    Sink late;
    late.read(20, 0); assert(late.next() && late.sent == 1);
    late.now += 1000;
    assert(!late.next() && !late.c.stage_pdos);
    Sink hole;
    hole.c.stage_rdo = 0x2304b12cu;
    hole.read(); hole.read(); hole.read(); hole.read();
    assert(!hole.next() && !hole.c.stage_pdos);
    for (auto *s : {&changed,&expired,&down,&error,&late,&hole}) {
        s->complete(); s->complete();
        assert(s->trace("7301f42b") || s == &hole);
    }
    assert(changed.trace("different") && expired.trace("timeout") && late.trace("timeout"));
    assert(down.trace("not-ready") && down.trace("state=1"));
    assert(error.trace("error=1") && error.trace("state=unknown"));
    assert(hole.trace("rdo-mismatch"));
    assert(!changed.in.source.unmapped(changed.c,changed.now));
    assert(hole.in.source.unmapped(hole.c,hole.now));
    // The independent source advertises APDO, fixed 5 V, fixed 9 V, no seventh slot.
    for (int fault = 0; fault < 10; ++fault) {
        Sink s;
        auto sample = [&] {
            s.read();
            assert(s.next());
            memset(s.reply+24,0,sizeof(s.reply)-24);
            const uint32_t v[] = {3300,11000,3000,5000,5000,3000,9000,9000,3000};
            for (unsigned i=0; i<9; ++i) pbat_put32(s.reply+24+4*i,v[i]);
            s.in.receive(s.reply,sizeof s.reply,++s.now);
        };
        sample(); sample();
        assert(!s.next() && !s.in.source.unmapped(s.c,s.now));
        if (fault == 1) s.in.source.revoke(s.c);
        s.complete(fault == 2,fault == 3);
        assert(!s.in.source.unmapped(s.c,s.now));
        if (fault == 4) s.in.source.check(s.c,s.now,5);
        s.complete(fault == 5);
        if (fault == 6) s.now += SM8750_CONTRACT_FRESH_MS + 1;
        const auto generation = s.c.generation;
        if (fault == 7) s.in.source.changed(s.c);
        if (fault == 8) sm8750_contract_refresh(&s.c);
        if (fault == 9) s.in.source.check(s.c,s.now,5);
        if (fault == 7 || fault == 9)
            assert(!s.c.unmapped && s.c.wanted && s.c.generation == generation + 1);
        if (fault == 8) assert(s.c.unmapped && s.c.generation == generation);
        uint64_t since = 0;
        auto raw = s.in.source.unmapped(s.c,s.now,&since);
        assert(since == (fault ? 0 : s.now - 6));
        assert(!s.c.valid && !s.c.pdos && !s.c.mv && !s.c.ma && !s.c.pdo_origin);
        if (fault) assert(!raw);
        else assert(raw && raw[0][0] == 3300 && raw[1][0] == 5000 && raw[2][0] == 9000 && !raw[6][0]);
    }
    Sink malformed;
    malformed.read(); malformed.read(104,6000); malformed.read(); malformed.read(104,6000);
    assert(!malformed.next());
    malformed.complete(); malformed.complete();
    // OS4 grouped tuples with vendor PPS current (>5 A) stay available as unmapped offers
    // for McaPolicy/McaPump row-level validation, while strict standard PD decode still rejects them.
    assert(malformed.in.source.unmapped(malformed.c,malformed.now) && !malformed.c.valid && !malformed.c.pdos);
    assert(malformed.trace("invalid-list") && malformed.trace("3300/11000/6000"));
    malformed.in.source.begin(malformed.c,malformed.now,4,true);
    assert(malformed.trace(nullptr));
    malformed.c.stage = Sm8750ContractVerify;
    malformed.read(24,0);
    assert(!malformed.next());
    malformed.complete(); malformed.complete();
    assert(malformed.trace("state=0") && !malformed.trace("3300/11000"));
    malformed.in.source.changed(malformed.c);
    assert(malformed.trace(nullptr));
    uint8_t notification[272]{};
    pbat_put32(notification, PBM_OWNER);
    pbat_put32(notification+4, PBM_TYPE_NOTIFY);
    pbat_put32(notification+12, 4); // liquid warning
    assert(McaInput::notified(notification, sizeof(notification)) && !McaInput::accepts(notification, sizeof(notification)));
    uint32_t pdo[7]{}, outOfOrder[][3] = {{5000,5000,3000},{3300,11000,3000},{9000,9000,2000}};
    assert(!piano_contract_firmware_pdos(outOfOrder, 3, pdo));
    uint32_t pps[][3] = {{5000,5000,3000},{3300,11000,3000},{},{3300,9000,3000}};
    assert(!piano_contract_firmware_pdos(pps, 4, pdo));
    pps[3][1] = 11000;
    assert(!piano_contract_firmware_pdos(pps, 4, pdo));
    pps[3][1] = 12000;
    assert(piano_contract_firmware_pdos(pps, 4, pdo) == 4 && !pdo[2]);
    // Status READ advances c.generation (G -> G+1) on clean rdo!=rdo while entering Ack(Verify).
    {
        auto prep = [&](Sm8750ChargeContract &c, McaInput &in, uint64_t now, uint32_t gen, uint32_t rdo) {
            sm8750_contract_init(&c);
            sm8750_contract_allow_firmware_pdos(&c, 1);
            sm8750_contract_link(&c, 1);
            c.initialized = c.status_valid = c.connected = c.sink = c.pd = c.unmapped = 1;
            c.version = 0x0120;
            c.generation = gen;
            c.seq = 10;
            c.rdo = rdo;
            c.stage = Sm8750ContractStatus;
            c.in_flight = SM8750_CONTRACT_WRITE;
            in.source.begin(c, now, 4, true);
        };
        auto statusAdvance = [&](Sm8750ChargeContract &c, uint32_t newRdo, uint8_t nextStage) {
            c.status_valid = c.valid = c.unmapped = c.pdo_origin = 0;
            c.rdo = 0;
            ++c.generation;
            c.in_flight = 0;
            c.stage_connected = c.stage_sink = c.stage_pd = 1;
            c.stage_rdo = newRdo;
            c.stage_flags = 11u << 16;
            c.stage = nextStage == Sm8750ContractVerify ? Sm8750ContractVerify : Sm8750ContractAck;
            c.next_stage = Sm8750ContractVerify;
        };
        auto sendList = [&](Sink &s, unsigned listMode, uint32_t stateVal = 2, uint32_t err = 0) {
            // listMode: 0=clean CUKTECH grouped, 1=mismatch on second read, 2=empty
            unsigned sent = 0;
            for (int r = 0; r < 4; ++r) {
                uint32_t prop = 0, id = 0;
                bool ok = s.in.source.poll(s.c, ++s.now, [&](uint32_t p, uint32_t &rid) {
                    prop = p; rid = id = ++s.sent; ++sent; return true;
                });
                if (!ok) return sent;
                uint8_t payload[280]{};
                if (prop == 0x2100eu) pbat_put32(payload + 24, stateVal);
                else if (listMode != 2) {
                    const uint32_t rows[7][3] = {{5000, 11000, 5000}, {5000, 5000, 3000}, {9000, 9000, 3000}};
                    for (unsigned i = 0; i < 3; ++i)
                        for (unsigned j = 0; j < 3; ++j)
                            pbat_put32(payload + 24 + 12 * i + 4 * j,
                                       (listMode == 1 && r == 3 && i == 0 && j == 2) ? 4000 : rows[i][j]);
                }
                s.in.source.receive(prop, id, err, payload + 24);
            }
            return sent;
        };
        // Clean generation G->G+1 synced at Ack(Verify) and directly at Verify.
        for (uint8_t stage : {(uint8_t)Sm8750ContractAck, (uint8_t)Sm8750ContractVerify}) {
            Sink s;
            prep(s.c, s.in, s.now, 8, 0x130280a0u);
            statusAdvance(s.c, 0x6303843cu, stage);
            s.in.source.check(s.c, ++s.now, 4);
            s.c.stage = Sm8750ContractVerify;
            assert(sendList(s, 0) == 4);
            assert(!s.in.source.poll(s.c, ++s.now, [](uint32_t, uint32_t &) { return true; }));
            assert(s.c.stage_unmapped && !s.c.wanted);
        }
        // Negatives for check() generation sync: G+2, second bump, connector_event, quarantined,
        // !linked, missing stage fields (incl. stage_rdo=0), Verify failure (stage=Idle), and prior drop/changed().
        for (int neg = 0; neg < 12; ++neg) {
            Sink s;
            prep(s.c, s.in, s.now, 8, 0x130280a0u);
            if (neg == 9) s.in.source.check(s.c, ++s.now, 5); // drop before Status READ
            if (neg == 10) s.in.source.changed(s.c);          // changed() before Status READ
            statusAdvance(s.c, 0x6303843cu, Sm8750ContractAck);
            if (neg == 0) ++s.c.generation; // G+2
            if (neg == 1) { s.in.source.check(s.c, ++s.now, 4); ++s.c.generation; } // second bump
            if (neg == 2) s.c.connector_event = 1;
            if (neg == 3) s.c.quarantined = 1;
            if (neg == 4) s.c.linked = 0;
            if (neg == 5) s.c.stage_connected = 0;
            if (neg == 6) s.c.stage_sink = 0;
            if (neg == 7) s.c.stage_pd = 0;
            if (neg == 8) s.c.stage = Sm8750ContractIdle;
            if (neg == 11) s.c.stage_rdo = 0;
            if (neg == 9 || neg == 10) assert(s.c.wanted);
            s.c.wanted = 0;
            s.in.source.check(s.c, ++s.now, neg == 9 ? 5 : 4);
            s.c.stage = Sm8750ContractVerify;
            assert(!s.in.source.poll(s.c, ++s.now, [](uint32_t, uint32_t &) { return true; }));
            assert(!s.c.stage_unmapped && !s.c.wanted);
        }
        // Secondary midSource path: drop after Status READ (!status_valid), plus post-Complete
        // Verify-ACK drop when armed==false and stage_unmapped==1 (fires at most once per begin()).
        for (int post = 0; post < 2; ++post) {
            Sink s;
            prep(s.c, s.in, s.now, 8, 0x130280a0u);
            statusAdvance(s.c, 0x6303843cu, post ? Sm8750ContractVerify : Sm8750ContractAck);
            if (post) {
                s.in.source.check(s.c, ++s.now, 4);
                assert(sendList(s, 0) == 4);
                assert(!s.in.source.poll(s.c, ++s.now, [](uint32_t, uint32_t &) { return true; }));
                assert(s.c.stage_unmapped);
                s.c.stage = Sm8750ContractAck;
                s.c.next_stage = Sm8750ContractCommit;
            }
            s.in.source.check(s.c, ++s.now, 5);
            assert(s.c.wanted && !s.c.stage_unmapped && s.c.generation == 10);
            s.c.wanted = 0;
            s.in.source.changed(s.c); // second call does not re-trigger
            assert(!s.c.wanted && s.c.generation == 10);
        }
        // Bounded <=1 immediate transient retry (state=1, list mismatch, notify_pending):
        // retry succeeds once -> resets cap; persistent fault (incl. oscillating RDO & 2000 ms refresh)
        // terminates with c.wanted == 0.
        for (int kind = 0; kind < 3; ++kind) {
            Sink s;
            prep(s.c, s.in, s.now, 8, 0x130280a0u);
            statusAdvance(s.c, 0x6303843cu, Sm8750ContractVerify);
            s.in.source.check(s.c, ++s.now, 4);
            if (kind == 2) {
                s.c.notify_pending = 1;
                assert(!s.in.source.poll(s.c, ++s.now, [](uint32_t, uint32_t &) { return true; }));
            } else {
                assert(sendList(s, kind == 1 ? 1 : 0, kind == 0 ? 1 : 2) == (kind == 0 ? 1u : 4u));
                assert(!s.in.source.poll(s.c, ++s.now, [](uint32_t, uint32_t &) { return true; }));
            }
            assert(s.c.wanted && !s.c.stage_unmapped);
            // Publish Attempt 1 (status_valid=1, valid=0, unmapped=0, wanted=1, gen=9, rdo=0x6303843c).
            s.c.notify_pending = 0;
            sm8750_contract_publish(&s.c, ++s.now);
            assert(s.c.wanted && s.c.generation == 9 && s.c.rdo == 0x6303843cu);
            // Attempt 2 begins (self-triggered retry must NOT reset retryUsed).
            s.c.wanted = 0;
            s.c.stage = Sm8750ContractStatus;
            s.c.in_flight = SM8750_CONTRACT_WRITE;
            s.in.source.begin(s.c, ++s.now, 4, true);
            s.c.in_flight = 0;
            s.c.stage = Sm8750ContractVerify;
            if (kind == 2) {
                s.c.notify_pending = 1;
                assert(!s.in.source.poll(s.c, ++s.now, [](uint32_t, uint32_t &) { return true; }));
            } else {
                assert(sendList(s, kind == 1 ? 1 : 0, kind == 0 ? 1 : 2) == (kind == 0 ? 1u : 4u));
                assert(!s.in.source.poll(s.c, ++s.now, [](uint32_t, uint32_t &) { return true; }));
            }
            assert(!s.c.wanted); // strictly bounded to 1 immediate retry!
            // Subsequent 2000 ms periodic refresh with unchanged (generation, rdo) stays wanted==0.
            s.now += 2000;
            s.c.notify_pending = 0;
            sm8750_contract_publish(&s.c, s.now);
            s.c.stage = Sm8750ContractStatus;
            s.c.in_flight = SM8750_CONTRACT_WRITE;
            s.in.source.begin(s.c, ++s.now, 4, true);
            s.c.in_flight = 0;
            s.c.stage = Sm8750ContractVerify;
            if (kind == 2) {
                s.c.notify_pending = 1;
                assert(!s.in.source.poll(s.c, ++s.now, [](uint32_t, uint32_t &) { return true; }));
            } else {
                assert(sendList(s, kind == 1 ? 1 : 0, kind == 0 ? 1 : 2) == (kind == 0 ? 1u : 4u));
                assert(!s.in.source.poll(s.c, ++s.now, [](uint32_t, uint32_t &) { return true; }));
            }
            assert(!s.c.wanted);
            // Recovering on Complete resets the cap for a future transient abort.
            s.c.notify_pending = 0;
            s.c.stage = Sm8750ContractStatus;
            s.c.in_flight = SM8750_CONTRACT_WRITE;
            s.in.source.begin(s.c, ++s.now, 4, true);
            s.c.in_flight = 0;
            s.c.stage = Sm8750ContractVerify;
            assert(sendList(s, 0) == 4);
            assert(!s.in.source.poll(s.c, ++s.now, [](uint32_t, uint32_t &) { return true; }) && s.c.stage_unmapped);
            s.c.stage = Sm8750ContractStatus;
            s.c.in_flight = SM8750_CONTRACT_WRITE;
            s.in.source.begin(s.c, ++s.now, 4, true);
            s.c.in_flight = 0;
            s.c.stage = Sm8750ContractVerify;
            assert(sendList(s, 0, 1) == 1);
            assert(!s.in.source.poll(s.c, ++s.now, [](uint32_t, uint32_t &) { return true; }) && s.c.wanted);
        }
        // Oscillating RDO + persistent state=1 still stops with c.wanted==0 on Attempt 2.
        {
            Sink s;
            prep(s.c, s.in, s.now, 8, 0x130280a0u);
            statusAdvance(s.c, 0x6303843cu, Sm8750ContractVerify);
            s.in.source.check(s.c, ++s.now, 4);
            assert(sendList(s, 0, 1) == 1);
            assert(!s.in.source.poll(s.c, ++s.now, [](uint32_t, uint32_t &) { return true; }) && s.c.wanted);
            sm8750_contract_publish(&s.c, ++s.now);
            s.c.wanted = 0;
            s.c.stage = Sm8750ContractStatus;
            s.c.in_flight = SM8750_CONTRACT_WRITE;
            s.in.source.begin(s.c, ++s.now, 4, true);
            statusAdvance(s.c, 0x130280a0u, Sm8750ContractVerify); // RDO oscillates back & bumps generation!
            s.in.source.check(s.c, ++s.now, 4);
            assert(sendList(s, 0, 1) == 1);
            assert(!s.in.source.poll(s.c, ++s.now, [](uint32_t, uint32_t &) { return true; }) && !s.c.wanted);
        }
        // revoke() (GLINK reset) clears retryPending so a fresh link does not inherit it.
        {
            Sink s;
            prep(s.c, s.in, s.now, 8, 0x130280a0u);
            statusAdvance(s.c, 0x6303843cu, Sm8750ContractVerify);
            s.in.source.check(s.c, ++s.now, 4);
            assert(sendList(s, 0, 1) == 1);
            assert(!s.in.source.poll(s.c, ++s.now, [](uint32_t, uint32_t &) { return true; }) && s.c.wanted);
            s.in.source.revoke(s.c); // GLINK reset
            sm8750_contract_link(&s.c, 1);
            s.c.connected = s.c.sink = s.c.pd = 1;
            s.c.stage = Sm8750ContractStatus;
            s.c.in_flight = SM8750_CONTRACT_WRITE;
            s.in.source.begin(s.c, ++s.now, 4, true);
            s.c.in_flight = 0;
            s.c.stage_connected = s.c.stage_sink = s.c.stage_pd = 1;
            s.c.stage_rdo = 0x6303843cu;
            s.c.stage = Sm8750ContractVerify;
            assert(sendList(s, 0, 1) == 1);
            assert(!s.in.source.poll(s.c, ++s.now, [](uint32_t, uint32_t &) { return true; }) && s.c.wanted);
        }
        // CCI[7:1]=1 or Verify mismatch (status_valid=0, rdo=0, stale connected=1) while
        // retryPending==true must NOT consume retryPending or keep stale retryUsed across replug.
        for (bool connEvent : {false, true}) {
            Sink s;
            prep(s.c, s.in, s.now, 8, 0x130280a0u);
            statusAdvance(s.c, 0x6303843cu, Sm8750ContractVerify);
            s.in.source.check(s.c, ++s.now, 4);
            assert(sendList(s, 0, 1) == 1);
            assert(!s.in.source.poll(s.c, ++s.now, [](uint32_t, uint32_t &) { return true; }) && s.c.wanted);
            s.c.wanted = 0;
            sm8750_contract_invalidate(&s.c, SM8750_CONTRACT_CHANGED, 1);
            if (connEvent) s.c.connector_event = 1;
            assert(!s.c.status_valid && !s.c.rdo && s.c.connected);
            s.c.stage = Sm8750ContractStatus;
            s.c.in_flight = SM8750_CONTRACT_WRITE;
            s.in.source.begin(s.c, ++s.now, 4, true); // clears retryPending and resets retryUsed
            s.c.connector_event = 0;
            s.c.status_valid = 1;
            s.c.rdo = 0x6303843cu;
            s.c.in_flight = 0;
            s.c.stage_connected = s.c.stage_sink = s.c.stage_pd = 1;
            s.c.stage_rdo = 0x6303843cu;
            s.c.stage = Sm8750ContractStatus;
            s.c.in_flight = SM8750_CONTRACT_WRITE;
            // Replugged same-RDO charger gets a fresh single transient retry.
            s.in.source.begin(s.c, ++s.now, 4, true);
            s.c.in_flight = 0;
            s.c.stage = Sm8750ContractVerify;
            assert(sendList(s, 0, 1) == 1);
            assert(!s.in.source.poll(s.c, ++s.now, [](uint32_t, uint32_t &) { return true; }) && s.c.wanted);
        }
        // Non-transient aborts (timeout, errorCode!=0, !read(), empty, connector_event,
        // quarantined, !stage_pd/connected/sink/rdo) never set c.wanted.
        for (int nt = 0; nt < 10; ++nt) {
            Sink s;
            prep(s.c, s.in, s.now, 8, 0x130280a0u);
            statusAdvance(s.c, 0x6303843cu, Sm8750ContractVerify);
            s.in.source.check(s.c, ++s.now, 4);
            if (nt == 0) { // 1000 ms timeout
                uint32_t prop = 0, id = 0;
                assert(s.in.source.poll(s.c, ++s.now, [&](uint32_t p, uint32_t &rid) { prop = p; rid = id = ++s.sent; return true; }));
                s.now += 1000;
                assert(!s.in.source.poll(s.c, s.now, [](uint32_t, uint32_t &) { return true; }));
            } else if (nt == 1) { // errorCode != 0
                assert(sendList(s, 0, 2, 1) == 1);
                assert(!s.in.source.poll(s.c, ++s.now, [](uint32_t, uint32_t &) { return true; }));
            } else if (nt == 2) { // !read()
                assert(!s.in.source.poll(s.c, ++s.now, [](uint32_t, uint32_t &) { return false; }));
            } else if (nt == 3) { // empty list
                assert(sendList(s, 2) == 4);
                assert(!s.in.source.poll(s.c, ++s.now, [](uint32_t, uint32_t &) { return true; }));
            } else {
                if (nt == 4) s.c.connector_event = 1;
                if (nt == 5) s.c.quarantined = 1;
                if (nt == 6) s.c.stage_pd = 0;
                if (nt == 7) s.c.stage_connected = 0;
                if (nt == 8) s.c.stage_sink = 0;
                if (nt == 9) s.c.stage_rdo = 0;
                s.c.notify_pending = 1;
                assert(!s.in.source.poll(s.c, ++s.now, [](uint32_t, uint32_t &) { return true; }));
            }
            assert(!s.c.wanted && !s.c.stage_unmapped);
        }
    }
    // Wave-5J P0-3: routine PBM_OWNER notifyRefresh() preserves a healthy committed source
    // without churning generation, aligns unmapped TTL to SM8750_CONTRACT_FRESH_MS (15 s),
    // and still fails closed on detach/connector_event.
    {
        Sink s;
        s.c.stage_rdo = 0x6303843cu;
        assert(s.next()); s.in.receive(s.reply, sizeof(s.reply), ++s.now);
        assert(s.next());
        pbat_put32(s.reply + 24, 5000); pbat_put32(s.reply + 28, 11000); pbat_put32(s.reply + 32, 5000);
        pbat_put32(s.reply + 36, 5000); pbat_put32(s.reply + 40, 5000);  pbat_put32(s.reply + 44, 3000);
        for (unsigned off = 48; off < 108; off += 4) pbat_put32(s.reply + off, 0);
        s.in.receive(s.reply, sizeof(s.reply), ++s.now);
        assert(s.next()); s.in.receive(s.reply, sizeof(s.reply), ++s.now);
        assert(s.next());
        pbat_put32(s.reply + 24, 5000); pbat_put32(s.reply + 28, 11000); pbat_put32(s.reply + 32, 5000);
        pbat_put32(s.reply + 36, 5000); pbat_put32(s.reply + 40, 5000);  pbat_put32(s.reply + 44, 3000);
        for (unsigned off = 48; off < 108; off += 4) pbat_put32(s.reply + off, 0);
        s.in.receive(s.reply, sizeof(s.reply), ++s.now);
        assert(!s.next() && s.c.stage_unmapped);
        s.complete();
        s.complete();
        const uint32_t genBefore = s.c.generation;
        const uint64_t statusAt = 100;
        assert(s.c.unmapped && !s.c.valid);
        assert(s.in.source.unmapped(s.c, statusAt + 5000) != nullptr);
        assert(s.in.source.unmapped(s.c, statusAt + SM8750_CONTRACT_FRESH_MS) != nullptr);
        assert(s.in.source.unmapped(s.c, statusAt + SM8750_CONTRACT_FRESH_MS + 1) == nullptr);
        s.in.source.notifyRefresh(s.c);
        assert(s.c.generation == genBefore && s.c.unmapped && s.c.wanted);
        // While the refresh is queued (c.wanted=1), unmapped() withholds new admission;
        // once an unchanged refresh completes without changing RDO/generation, it resumes.
        assert(s.in.source.unmapped(s.c, statusAt + 6000) == nullptr);
        s.c.wanted = 0;
        assert(s.in.source.unmapped(s.c, statusAt + 6000) != nullptr);
        s.c.connector_event = 1;
        s.in.source.notifyRefresh(s.c);
        assert(!s.c.unmapped && s.c.generation == genBefore + 1);
    }
}
