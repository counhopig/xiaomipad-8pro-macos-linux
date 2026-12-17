// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the actual policy/codec against the OS4 sender ABI. Values on the
// firmware side are independent of the C headers used to build the requests.
#include <array>
#include <cassert>
#include <cstring>
#include "PianoCharging/PianoPower/ChargeContract.h"
#include "PianoCharging/PianoPower/ChargePolicy.h"
#include "PianoCharging/PianoPower/PianoMca.h"
#include "PianoCharging/PianoPower/ChargeLink.h"

using Request = std::array<uint8_t,276>;
using Reply = std::array<uint8_t,280>;

static Reply response(const Request &req) {
    Reply r{};
    assert(piano_contract_u32(req.data()) == 0x800a && piano_contract_u32(req.data()+4) == 1);
    memcpy(r.data(),req.data(),16);
    memcpy(r.data()+20,req.data()+16,4);
    return r;
}

static void readCycle() {
    PianoMca m{};
    piano_mca_init(&m,0,0);
    piano_mca_use_external_policy(&m,0,0,0);
    m.pd_mipps = 1;
    piano_mca_link(&m,1);
    for (unsigned i = 0; i < McaFields; ++i) {
        Request req{};
        assert(piano_mca_next(&m,req.data()) == req.size());
        assert(piano_contract_u32(req.data()+8) == 1);
        auto r = response(req);
        uint32_t v = 0;
        switch (piano_contract_u32(req.data()+12)) {
            case 0x20002: v = 5098000; break;
            case 0x20004: v = 394000; break;
            case 0x2000c: v = 11; break;
            case 0x2100d: v = 1; break;
            case 0x2100e: v = 2; break;
            case 0x21011: v = 1; break; // simulated read only, OS4 getter uses its cache
            case 0x21012: {
                uint32_t words[] = {3300,11000,3000,5000,5000,3000,9000,9000,3000};
                for (unsigned j = 0; j < 9; ++j) piano_contract_put32(r.data()+24+4*j,words[j]);
                v = words[0];
                break;
            }
            case 0x21016: v = 3; break;
            case 0x21021: assert(m.cursor == McaOtgPlugin); v = 0xffabcd01u; break;
            case 0x21022: assert(m.cursor == McaCcToggle); v = 0xffff0001u; break;
            case 0x21023: v = 2; break;
            default: break;
        }
        piano_contract_put32(r.data()+24,v);
        const int result = piano_mca_receive(&m,r.data(),r.size());
        if (result == McaCycleDone) break;
        assert(result == McaAnswer);
    }
    assert(m.cycles == 1 && m.value[McaPdState] == 2 && m.value[McaDataRole] == 1);
    assert(m.pdos == 3 && m.pdo[0][1] == 11000 && m.pdo[1][0] == 5000 && m.pdo[2][0] == 9000);
    assert(!m.pdo[6][0] && m.value[McaTypecMode] == 3 && m.value[McaSnkSrc] == 2);
    assert(m.value[McaPdVerified] == 1 && piano_mca_has(&m,McaCcToggle) && m.value[McaCcToggle] == 1);
    assert(piano_mca_has(&m,McaOtgPlugin) && m.value[McaOtgPlugin] == 1);
    assert(piano_mca_queue(&m,0x2008,500,4) != 0);
}

static void writeWord(uint32_t prop, uint32_t word, uint32_t id, uint32_t expected, bool late) {
    PianoMca m{};
    piano_mca_init(&m,1,1);
    piano_mca_use_external_policy(&m,0,1,0);
    assert(piano_mca_queue(&m,prop,word,4) == 0);
    Request req{}, wire{};
    assert(piano_mca_next(&m,req.data()) == req.size());
    uint32_t header[] = {0x800a,1,2,id,1,expected};
    for (unsigned i = 0; i < 6; ++i) piano_contract_put32(wire.data()+4*i,header[i]);
    assert(req == wire);
    auto r = response(req);
    piano_contract_put32(r.data()+12,id-1);
    assert(piano_mca_receive(&m,r.data(),r.size()) == McaIgnored);
    r = response(req);
    piano_contract_put32(r.data()+20,0); // same property, wrong serial
    assert(piano_mca_receive(&m,r.data(),r.size()) == McaIgnored);
    r = response(req);
    if (late) piano_mca_timeout(&m);
    else piano_contract_put32(r.data()+16,7);
    assert(piano_mca_receive(&m,r.data(),r.size()) == (late ? McaLateWritten : McaWritten));
    assert(m.last_property == id && m.last_value == expected && m.last_result == (late ? 0 : 7));
    assert(piano_mca_receive(&m,r.data(),r.size()) == McaIgnored);
}

// Exercise the codec and link with the same pending bits plan_write sets,
// including same-slot replacements after a policy deadline.
struct Serialized {
    PianoMca m{};
    pianopower::ChargeLink link;
    unsigned serial = 0;
    Serialized() {
        piano_mca_init(&m,1,1);
        pianopower::LinkOptions o;
        o.strictContract = true;
        o.hv = 1;
        link.configure(m,o);
    }
    void queue(uint32_t id, uint32_t value) {
        const int slot = piano_charge_write_slot(id);
        assert(slot >= 0);
        assert(piano_mca_queue(&m,id,value,id == 0x2003 ? 1 : 4) == 0);
        link.st.pending |= 1u << slot;
        if (link.st.want[slot] != value) link.st.tries[slot] = 0;
        link.st.want[slot] = value;
        if (id == 0x2003 && !value) link.st.disabled = 1;
    }
    bool pending(int slot) const { return link.st.pending & (1u << slot); }
    Reply send(uint32_t id, uint32_t value) {
        Request req{}, expected{};
        assert(piano_mca_next(&m,req.data()) == req.size());
        uint32_t header[] = {0x800a,1,2,id,++serial,value};
        for (unsigned i = 0; i < 6; ++i) piano_contract_put32(expected.data()+4*i,header[i]);
        assert(req == expected);
        link.sent(m);
        return response(req);
    }
    void answer(Reply r, uint32_t value, bool late = false, int error = 0) {
        piano_contract_put32(r.data()+16,error);
        assert(piano_mca_receive(&m,r.data(),r.size()) == (late ? McaLateWritten : McaWritten));
        assert(m.last_value == value && m.last_result == error);
        link.answered(m,1000+serial,late);
        assert(piano_mca_receive(&m,r.data(),r.size()) == McaIgnored);
    }
};

static void fixedWithdrawal() {
    for (bool late : {false,true}) for (int error : {0,7}) {
        Serialized q;
        q.queue(0x21019,9000);
        auto request = q.send(0x21019,9000);
        q.queue(0x21019,9000);
        assert(q.m.queued == 1);
        q.queue(0x21019,5000);
        assert(q.m.queued == 2 && q.m.queue[0].value == 9000);
        if (late) {
            q.link.timeout(q.m);
            assert(q.m.last_value == 9000 && q.m.late_value == 9000);
        }
        q.answer(request,9000,late,error);
        assert(q.m.queued == 1 && q.pending(PIANO_CHG_S_VOLT));
        assert(!q.link.st.tries[PIANO_CHG_S_VOLT]);
        assert(q.link.st.volt_set_value == (error ? 0u : 9000u));
        q.answer(q.send(0x21019,5000),5000);
        assert(!q.pending(PIANO_CHG_S_VOLT) && q.link.st.volt_set_value == 5000);
    }
    for (bool reverse : {true,false}) for (int error : {0,7}) {
        Serialized q;
        q.queue(0x21019,9000);
        auto request = q.send(0x21019,9000);
        q.queue(0x21019,5000);
        q.link.timeout(q.m);
        auto lower = q.send(0x21019,5000);
        if (reverse) q.answer(lower,5000);
        q.answer(request,9000,true,error);
        assert(q.pending(PIANO_CHG_S_VOLT) == !reverse && !q.link.st.tries[PIANO_CHG_S_VOLT]);
        if (!reverse) q.answer(lower,5000);
        assert(q.link.st.volt_set_value == 5000 && !q.m.queued);
    }
}

static void limitReplacement() {
    for (int error : {0,7}) {
        Serialized q;
        q.queue(0x2008,1500);
        auto high = q.send(0x2008,1500);
        q.queue(0x2005,500);
        q.queue(0x2008,500);
        q.queue(0x2008,100);
        assert(q.m.queued == 3);
        q.link.timeout(q.m);
        q.answer(q.send(0x2005,500),500);
        q.answer(q.send(0x2008,100),100);
        q.answer(high,1500,true,error);
        assert(q.m.icl_set == 100 && q.link.st.icl_set == 100);
        assert(q.m.fcc_set == 500 && q.link.st.fcc_set == 500);
        assert(!q.link.st.pending && !q.link.st.tries[PIANO_CHG_S_ICL]);
    }
    Serialized q;
    q.queue(0x2008,500);
    auto high = q.send(0x2008,500);
    q.queue(0x2008,100);
    assert(piano_mca_queue(&q.m,0x201c,1,1) == 0);
    q.link.cancelQueued(q.m);
    assert(q.pending(PIANO_CHG_S_ICL) && q.m.queued == 2);
    q.answer(high,500);
    assert(!q.link.st.pending);
    q.answer(q.send(0x201c,1),1);

    Serialized full;
    full.queue(0x21019,9000);
    auto nine = full.send(0x21019,9000);
    full.queue(0x2008,500);
    full.queue(0x2005,500);
    full.queue(0x2003,1);
    assert(piano_mca_queue(&full.m,0x201c,1,1) == 0);
    assert(piano_mca_queue(&full.m,0x201a,0,16) == 0);
    assert(piano_mca_queue(&full.m,0x201b,0x708,4) == 0);
    full.m.pps_allowed = 1;
    full.queue(0x21018,piano_charge_pps_word(9000,1000));
    assert(full.m.queued == 8 && piano_mca_queue(&full.m,0x21019,5000,4) == -2);
    full.queue(0x2008,100);
    assert(full.m.queued == 8 && full.m.queue[1].value == 100);
    full.link.cancelQueued(full.m);
    assert(full.m.queued == 4 && full.pending(PIANO_CHG_S_VOLT));
    full.answer(nine,9000);
    assert(!full.link.st.pending);
}

static void stopOwnership() {
    for (bool late : {false,true}) for (bool cancel : {false,true}) {
        Serialized q;
        q.queue(0x2003,1);
        auto lift = q.send(0x2003,1);
        q.queue(0x2003,0);
        if (late) q.link.timeout(q.m);
        q.answer(lift,1,late);
        assert(q.pending(PIANO_CHG_S_ENABLE) && q.link.st.disabled);
        if (cancel) {
            q.link.cancelQueued(q.m);
            assert(!q.link.st.pending && !q.link.st.disabled && !q.m.queued);
            Request req{};
            assert(piano_mca_next(&q.m,req.data()) == req.size() && !q.m.sent_write);
        } else {
            q.answer(q.send(0x2003,0),0);
            assert(!q.link.st.pending && q.link.st.disabled && !q.link.st.enable_set);
        }
    }
    for (bool reverse : {false,true}) {
        Serialized q;
        q.queue(0x2003,1);
        auto lift = q.send(0x2003,1);
        q.queue(0x2003,0);
        q.link.timeout(q.m);
        auto stop = q.send(0x2003,0);
        if (reverse) q.answer(stop,0);
        q.answer(lift,1,true);
        assert(q.link.st.disabled && q.pending(PIANO_CHG_S_ENABLE) == !reverse);
        if (!reverse) q.answer(stop,0);
        assert(!q.link.st.pending && !q.link.st.enable_set && q.link.st.disabled);
        q.queue(0x2003,1);
        q.link.cancelQueued(q.m);
        assert(q.link.st.disabled);
    }
}

static void lateScope() {
    // An unrelated success cannot retire ICL. A new timeout and a relink
    // each start with no supersession history from a former request.
    Serialized q;
    q.queue(0x2008,1500);
    auto first = q.send(0x2008,1500);
    q.queue(0x2005,500);
    q.queue(0x2008,500);
    q.link.timeout(q.m);
    q.answer(q.send(0x2005,500),500);
    q.answer(first,1500,true);
    assert(q.pending(PIANO_CHG_S_ICL) && q.link.st.icl_set == 1500 && q.m.icl_set == 1500);
    auto second = q.send(0x2008,500);
    q.queue(0x2008,100);
    q.queue(0x2005,600);
    q.link.timeout(q.m);
    q.answer(q.send(0x2008,100),100);
    q.answer(second,500,true);
    assert(q.m.icl_set == 100 && q.link.st.icl_set == 100);
    auto third = q.send(0x2005,600);
    q.link.timeout(q.m);
    q.answer(third,600,true);
    assert(q.m.fcc_set == 600 && q.link.st.fcc_set == 600);

    Serialized modes;
    modes.m.pps_allowed = 1;
    modes.queue(0x21019,9000);
    auto fixed = modes.send(0x21019,9000);
    const auto pps = piano_charge_pps_word(9000,1000);
    modes.queue(0x21018,pps);
    modes.link.timeout(modes.m);
    modes.answer(modes.send(0x21018,pps),pps);
    modes.answer(fixed,9000,true);
    assert(modes.link.st.volt_set_prop == 0x21018 && modes.link.st.volt_set_value == pps);

    Serialized empty;
    empty.queue(0x21019,9000);
    auto orphan = empty.send(0x21019,9000);
    empty.link.timeout(empty.m);
    piano_mca_link(&empty.m,0);
    piano_mca_link(&empty.m,1);
    assert(piano_mca_receive(&empty.m,orphan.data(),orphan.size()) == McaIgnored);
}

static void rejectedTransport() {
    Serialized q;
    q.queue(0x2003,1);
    auto lift = q.send(0x2003,1);
    q.queue(0x2003,0);
    q.link.timeout(q.m);
    // The codec prepares a stop, but GLINK has no space. No link.sent().
    Request stop{};
    assert(piano_mca_next(&q.m,stop.data()) == stop.size());
    assert(piano_contract_u32(stop.data()+12) == 0x2003 && !piano_contract_u32(stop.data()+20));
    q.answer(lift,1,true);
    assert(!q.link.st.disabled && q.pending(PIANO_CHG_S_ENABLE));
    q.link.timeout(q.m);
    assert(!q.link.st.disabled && !q.pending(PIANO_CHG_S_ENABLE));
}

static void coalescedStop() {
    Serialized q;
    q.queue(0x2003,1);
    auto lift = q.send(0x2003,1);
    q.queue(0x2003,0);
    q.answer(lift,1);
    q.queue(0x2003,1);
    q.link.cancelQueued(q.m);
    assert(!q.link.st.disabled && !q.link.st.pending && !q.m.queued);
}

static void refusedHead() {
    for (bool cancel : {false,true}) for (bool timeout : {false,true}) {
        Serialized q;
        q.queue(0x2008,500);
        auto high = q.send(0x2008,500);
        if (cancel) {
            q.queue(0x2008,100);
            q.link.cancelQueued(q.m);
        } else {
            // plan_write updates want before its pending guard.
            q.link.st.want[PIANO_CHG_S_ICL] = 100;
        }
        assert(q.pending(PIANO_CHG_S_ICL));
        if (timeout) q.link.timeout(q.m);
        else q.answer(high,500,false,7);
        assert(!q.link.st.pending && !q.m.queued && !q.link.st.tries[PIANO_CHG_S_ICL]);
        if (timeout) q.answer(high,500,true,7);
        assert(!q.link.st.pending && !q.link.st.tries[PIANO_CHG_S_ICL]);
    }
}

static void refusedReturn() {
    for (int error : {0,7}) {
        Serialized q;
        q.queue(0x21019,9000);
        auto high = q.send(0x21019,9000);
        q.queue(0x21019,5000);
        q.link.timeout(q.m);
        q.answer(q.send(0x21019,5000),5000,false,7);
        assert(q.link.st.tries[PIANO_CHG_S_VOLT] == 1);
        q.answer(high,9000,true,error);
        assert(q.link.st.tries[PIANO_CHG_S_VOLT] == 1 && !q.link.st.pending);
        assert(q.link.st.volt_set_value == (error ? 0u : 9000u));
    }
}

static void relinkStop() {
    for (bool prior : {false,true}) for (bool handedOff : {true,false}) for (bool timed : {false,true}) for (bool shutdown : {true,false}) {
        Serialized q;
        if (prior) {
            q.queue(0x2003,1);
            auto enabled = q.send(0x2003,1);
            q.queue(0x2008,100);
            q.answer(enabled,1);
        }
        q.queue(0x2003,0);
        if (prior) q.answer(q.send(0x2008,100),100);
        Request req{};
        assert(piano_mca_next(&q.m,req.data()) == req.size());
        if (handedOff) q.link.sent(q.m);
        if (timed) q.link.timeout(q.m);
        piano_mca_link(&q.m,0);
        piano_mca_link(&q.m,1);
        q.m.board_allowed = 1;
        pianopower::LinkView v;
        v.chargerPdUp = true;
        pianopower::LinkOutcome out;
        q.link.step(q.m,v,out);
        assert(out.waitingBoard);
        q.m.board_allowed = 0;
        while (!q.m.cycles) {
            assert(piano_mca_next(&q.m,req.data()) == req.size() && !q.m.sent_write);
            auto r = response(req);
            assert(piano_mca_receive(&q.m,r.data(),r.size()) != McaIgnored);
        }
        q.serial = q.m.seq;
        if (shutdown) {
            // Link loss dropped the stop, including any outstanding answer. Shutdown can run
            // before a normal policy generation update and before the old pending deadline.
            v.nowMs = 1000;
            v.shutdown = true;
            q.link.step(q.m,v,out);
            assert(out.decided && q.link.plan.charge);
            assert(q.m.queued == unsigned(handedOff) && q.pending(PIANO_CHG_S_ENABLE) == handedOff);
            if (handedOff) q.answer(q.send(0x2003,1),1);
            assert(!q.link.st.pending && !q.link.st.disabled);
            continue;
        }
        q.queue(0x2003,0);
        q.answer(q.send(0x2003,0),0,false,7);
        assert(bool(q.link.st.disabled) == handedOff);
    }
}

static void stopAndExpiry() {
    for (bool timeout : {false,true}) {
        Serialized q;
        q.queue(0x2003,0);
        auto stop = q.send(0x2003,0);
        q.m.pps_allowed = 1;
        const auto word = piano_charge_pps_word(9000,1000);
        q.queue(0x21018,word);
        q.link.st.volt_want_prop = 0x21018;
        q.link.st.volt_want_value = word;
        q.link.timeout(q.m);
        assert(q.link.st.disabled);
        auto pps = q.send(0x21018,word);
        if (timeout) {
            q.link.timeout(q.m);
            assert(piano_mca_receive(&q.m,stop.data(),stop.size()) == McaIgnored);
            assert(q.link.st.disabled);
        } else {
            // PPS expiry reports the same policy error as a codec timeout.
            assert(piano_mca_receive(&q.m,pps.data(),pps.size()) == McaWritten);
            q.link.answered(q.m,8000);
            assert(q.link.st.pps_failed && q.link.st.disabled);
            q.answer(stop,0,true,7);
            assert(!q.link.st.disabled);
        }
    }
}

static void refusedStop() {
    for (bool initial : {false,true}) for (bool late : {false,true}) {
        Serialized q;
        if (initial) {
            q.queue(0x2003,0);
            auto prior = q.send(0x2003,0);
            q.queue(0x2005,500);
            q.answer(prior,0);
        }
        q.queue(0x2003,0);
        if (initial) q.answer(q.send(0x2005,500),500);
        auto stop = q.send(0x2003,0);
        if (late) {
            q.link.timeout(q.m);
            assert(q.link.st.disabled);
        }
        q.answer(stop,0,late,7);
        assert(bool(q.link.st.disabled) == initial && q.link.st.tries[PIANO_CHG_S_ENABLE] == 1);
    }
}

static void withdrawUnownedLift() {
    for (bool earlier : {false,true}) for (bool late : {false,true}) for (int error : {0,7}) {
        Serialized q;
        if (earlier) {
            q.queue(0x2003,0);
            auto first = q.send(0x2003,0);
            q.queue(0x2005,500);
            q.answer(first,0);
        }
        q.queue(0x2003,0);
        if (earlier) q.answer(q.send(0x2005,500),500);
        auto stop = q.send(0x2003,0);
        q.queue(0x2008,100);
        if (late) q.link.timeout(q.m);
        q.queue(0x2003,1);
        q.queue(0x21019,5000);
        // A stop can be refused after the policy has already queued a lift.
        // Even with a different request ahead, only a surviving stop can justify sending it.
        auto lower = late ? q.send(0x2008,100) : Reply{};
        q.answer(stop,0,late,error);
        const bool owed = earlier || !error;
        assert(q.link.st.disabled == owed && q.pending(PIANO_CHG_S_ENABLE) == owed);
        assert(q.m.queued == 2u + owed && q.pending(PIANO_CHG_S_VOLT) && q.pending(PIANO_CHG_S_ICL));
        q.answer(late ? lower : q.send(0x2008,100),100);
        if (owed) q.answer(q.send(0x2003,1),1);
        q.answer(q.send(0x21019,5000),5000);
        assert(!q.link.st.disabled && !q.m.queued && !q.link.st.pending);
    }
}

static void expiredUnsentStop() {
    for (bool prior : {false,true}) for (bool pps : {true,false}) {
        Serialized q;
        Reply earlier{};
        if (prior) {
            q.queue(0x2003,1);
            earlier = q.send(0x2003,1);
        }
        q.queue(0x2008,100);
        if (prior) {
            q.queue(0x2003,0);
            q.answer(earlier,1);
        }
        auto lower = q.send(0x2008,100);
        if (!prior) q.queue(0x2003,0);
        // The unsent stop outlives the policy deadline. During PPS handover another
        // cancellation can run after planning and before the new writes go into the codec.
        if (pps) {
            q.link.st.volt_want_prop = PIANO_CHG_PPS;
            q.link.st.volt_want_value = piano_charge_pps_word(9000,1000);
        }
        pianopower::LinkView v;
        v.nowMs = 10000;
        v.shutdown = v.chargerPdUp = true;
        pianopower::LinkOutcome out;
        q.link.step(q.m,v,out);
        assert(out.decided && q.link.plan.charge && q.m.sent_write);
        assert(q.m.queued == 1u + pps && !q.pending(PIANO_CHG_S_ENABLE) && !q.link.st.disabled);
        assert(!out.handoverReady);
        q.answer(lower,100);
        if (pps) q.answer(q.send(0x2005,500),500);
        assert(!q.m.queued && !q.link.st.pending);
    }
}

static void expiredHandover() {
    for (bool pd : {true,false}) {
        Serialized q;
        q.queue(0x2008,100);
        auto lower = q.send(0x2008,100);
        pianopower::LinkView v;
        v.nowMs = 10000;
        v.shutdown = v.chargerPdUp = true;
        pianopower::LinkOutcome out;
        q.link.step(q.m,v,out);
        if (!pd) {
            v.chargerPdUp = false;
            q.link.step(q.m,v,out);
        }
        assert(!out.handoverReady);
        q.answer(lower,100);
    }
}

static void expiredSentStop() {
    for (bool late : {false,true}) {
        Serialized q;
        q.queue(0x2003,1);
        auto lift = q.send(0x2003,1);
        q.queue(0x2003,0);
        if (late) q.link.timeout(q.m);
        else q.answer(lift,1);
        auto stop = q.send(0x2003,0);
        if (late) q.answer(lift,1,true);
        q.queue(0x2008,100);
        q.link.timeout(q.m);
        assert(q.link.st.disabled);
        pianopower::LinkView v;
        v.nowMs = 1000;
        v.shutdown = v.chargerPdUp = true;
        pianopower::LinkOutcome out;
        q.link.step(q.m,v,out);
        assert(out.decided && q.link.plan.charge && q.pending(PIANO_CHG_S_ENABLE));
        q.answer(q.send(0x2008,100),100);
        q.answer(stop,0,true);
        q.answer(q.send(0x2003,1),1);
        assert(!q.m.queued && !q.link.st.pending && !q.link.st.disabled);
    }
}

static void refusedStopRefresh() {
    for (bool reading : {false,true}) {
        Serialized q;
        q.queue(0x2008,100);
        auto lower = q.send(0x2008,100);
        q.queue(0x2003,0);
        q.answer(lower,100);
        auto stop = q.send(0x2003,0);
        q.queue(0x2003,1);
        Request req{};
        if (reading) {
            q.link.timeout(q.m);
            piano_mca_refresh(&q.m);
            assert(piano_mca_next(&q.m,req.data()) == req.size());
        }
        q.answer(stop,0,reading,7);
        assert(!q.m.queued && !q.link.st.pending && !q.link.st.disabled);
        if (!reading) assert(piano_mca_next(&q.m,req.data()) == req.size());
        assert(q.m.in_flight && !q.m.sent_write && !q.m.refresh_wanted);
        auto r = response(req);
        assert(piano_mca_receive(&q.m,r.data(),r.size()) == McaAnswer);
    }
}

static void handoverAfterAnswer() {
    for (uint32_t enabled : {0u,1u}) for (uint64_t now : {1000u,10000u}) {
        Serialized q;
        q.queue(0x2003,enabled);
        auto head = q.send(0x2003,enabled);
        q.queue(0x2003,!enabled);
        q.answer(head,enabled);
        pianopower::LinkView v;
        v.nowMs = now;
        v.shutdown = v.chargerPdUp = v.safetyFresh = true;
        v.dtpt = !enabled;  // alert: an unsent lift must not override the stop
        pianopower::LinkOutcome out;
        q.link.step(q.m,v,out);
        assert(out.decided && q.link.plan.charge == enabled);
        assert(!q.m.queued && !q.pending(PIANO_CHG_S_ENABLE) && q.link.st.disabled == !enabled);
        Request req{};
        assert(piano_mca_next(&q.m,req.data()) == req.size() && !q.m.sent_write);
    }
}

static void detachAfterStop() {
    for (bool alert : {false,true}) {
        Serialized q;
        q.queue(0x2003,0);
        q.answer(q.send(0x2003,0),0);
        assert(q.link.st.disabled);
        pianopower::PortState port{};
        port.ok = true;
        pianopower::LinkView v;
        v.nowMs = 1000;
        v.chargerPdUp = v.safetyFresh = true;
        v.dtpt = alert;
        v.port = &port;
        pianopower::GaugeReading packs[2]{};
        for (auto &pack : packs) {
            pack.ok = true;
            pack.socPct = 35;
            pack.tempDeciC = 300;
            pack.voltageMv = 3900;
        }
        v.packs = packs;
        v.packsFresh = true;
        v.packsMs = v.nowMs;
        Request req{};
        auto settle = [&](bool enabled) {
            const auto before = q.m.cycles;
            while (before == q.m.cycles) {
                assert(piano_mca_next(&q.m,req.data()) == req.size() && !q.m.sent_write);
                auto r = response(req);
                if (piano_contract_u32(req.data()+12) == 0x2003) r[24] = enabled;
                assert(piano_mca_receive(&q.m,r.data(),r.size()) != McaIgnored);
            }
            q.serial = q.m.seq;
        };
        settle(false);
        pianopower::LinkOutcome out;
        q.link.step(q.m,v,out);
        assert(out.decided && q.link.in.physical_detach && !q.link.plan.charge);
        // With no source there is no charge, but the owned stop is still ours to lift unless a protection votes no.
        assert(q.pending(PIANO_CHG_S_ENABLE) && q.m.queued == 1);
        q.answer(q.send(0x2003,!alert),!alert);
        assert(bool(q.link.st.disabled) == alert && !q.link.st.pending && !q.m.queued);
        settle(!alert);
        v.nowMs += 100;
        q.link.step(q.m,v,out);
        assert(out.decided && !q.m.queued && !piano_mca_next(&q.m,req.data()));
    }
}

static void noUnsentReadback() {
    Serialized q;
    q.queue(0x2003,0);
    q.link.cancelQueued(q.m);
    Request req{};
    assert(!q.m.queued && !q.link.st.pending && !piano_mca_next(&q.m,req.data()));
}

static void idleHandover() {
    for (bool shutdown : {true,false}) for (uint64_t now : {1000u,10000u}) {
        Serialized q;
        q.queue(0x2003,0);
        pianopower::GaugeReading packs[2]{};
        for (auto &pack : packs) {
            pack.ok = true;
            pack.socPct = 35;
            pack.tempDeciC = 300;
            pack.voltageMv = 3900;
        }
        pianopower::PortState port{};
        port.ok = true;
        pianopower::LinkView v;
        v.nowMs = v.packsMs = now;
        v.packs = packs;
        v.packsFresh = v.chargerPdUp = v.safetyFresh = true;
        v.port = &port;
        v.shutdown = shutdown;
        v.willSleep = !shutdown;
        pianopower::LinkOutcome out;
        q.link.step(q.m,v,out);
        Request req{};
        assert(out.decided && !q.m.queued && !q.link.st.pending && !q.link.st.disabled);
        assert(!piano_mca_next(&q.m,req.data()));
        if (!out.handoverReady) q.link.step(q.m,v,out);
        assert(out.handoverReady && !q.m.queued && !piano_mca_next(&q.m,req.data()));
        q.link.step(q.m,v,out);
        assert(!out.decided && out.handoverReady);
    }
}

static void relinkSafety() {
    Serialized q;
    q.queue(0x2003,0);
    q.answer(q.send(0x2003,0),0);
    piano_mca_link(&q.m,0);
    piano_mca_link(&q.m,1);
    pianopower::LinkView v;
    v.chargerPdUp = true;
    v.nowMs = 1000;
    pianopower::PortState port{};
    port.ok = true;
    // The owner populates the port and safety inputs only when due() says to.
    assert(q.link.due(q.m,v));
    v.port = &port;
    v.dtpt = v.safetyFresh = true;
    pianopower::LinkOutcome out;
    q.link.step(q.m,v,out);
    assert(out.decided && q.link.st.disabled && q.link.plan.why_off == PIANO_CHG_OFF_FAULT);
    assert(q.m.queued == 1 && q.m.queue[0].property == 0x2003 && !q.m.queue[0].value);
    assert(!q.link.due(q.m,v));
}

static void boardAnswerDuringHandover() {
    for (bool policy : {false,true}) for (bool late : {true,false}) {
        Serialized q;
        const uint32_t prop = policy ? 0x2008 : 0x201b;
        const uint32_t value = policy ? 100 : 0x708;
        if (policy) q.queue(prop,value);
        else assert(piano_mca_queue(&q.m,prop,value,4) == 0);
        auto word = q.send(prop,value);
        if (late) q.link.timeout(q.m);
        q.link.st.sleeping = 1;
        q.answer(word,value,late,7);
        assert(bool(q.link.st.handover_fault) == policy);
    }
}

static void replacePulseWithStop() {
    // A recharge pulse can be queued without lifting an owned stop (ChargePolicy.c recharge == 5).
    Serialized q;
    q.link.cfg.hv_caps = 1;
    q.queue(0x2003,1);
    piano_mca_refresh(&q.m);
    Request req{};
    assert(piano_mca_next(&q.m,req.data()) == req.size() && !q.m.sent_write);
    pianopower::GaugeReading packs[2]{};
    for (auto &pack : packs) {
        pack.ok = true;
        pack.socPct = 35;
        pack.tempDeciC = 300;
        pack.voltageMv = 3900;
    }
    pianopower::LinkView v;
    v.nowMs = v.packsMs = 10000;
    v.packs = packs;
    v.packsFresh = v.shutdown = v.chargerPdUp = v.safetyFresh = v.dtpt = true;
    pianopower::LinkOutcome out;
    q.link.step(q.m,v,out);
    assert(out.decided && q.m.queued == 1 && q.m.queue[0].property == 0x2003 && !q.m.queue[0].value);
    assert(q.pending(PIANO_CHG_S_ENABLE) && q.link.st.disabled);
    v.dtpt = false;
    q.link.step(q.m,v,out);
    assert(out.decided && !out.handoverReady && !q.m.queued && !q.pending(PIANO_CHG_S_ENABLE) && !q.link.st.disabled);
    assert(q.link.due(q.m,v));
    q.link.step(q.m,v,out);
    assert(out.decided && out.handoverReady && !q.m.queued && !q.link.st.disabled);
    assert(q.m.in_flight && !q.m.sent_write);
}

int main() {
    replacePulseWithStop();
    boardAnswerDuringHandover();
    relinkSafety();
    idleHandover();
    noUnsentReadback();
    detachAfterStop();
    handoverAfterAnswer();
    refusedStopRefresh();
    expiredSentStop();
    relinkStop();
    expiredHandover();
    expiredUnsentStop();
    withdrawUnownedLift();
    rejectedTransport();
    coalescedStop();
    refusedHead();
    refusedReturn();
    refusedStop();
    stopAndExpiry();
    lateScope();
    fixedWithdrawal();
    limitReplacement();
    stopOwnership();
    readCycle();
    writeWord(PIANO_CHG_ICL,1500,0x2008,1500,false);
    writeWord(PIANO_CHG_FCC,500,0x2005,500,true);
    writeWord(PIANO_CHG_PD_FIXED,9000,0x21019,9000,true);
    writeWord(PIANO_CHG_PD_FIXED,5000,0x21019,5000,false);
    writeWord(PIANO_CHG_PPS,piano_charge_pps_word(9000,2000),0x21018,450u<<16|40u,false);
    uint8_t flag[] = {1,0,0,0};
    for (unsigned id : {0x2100e,0x21012}) assert(!piano_mca_aux_allowed(0,id,nullptr,4));
    for (unsigned id : {0x2100f,0x21013}) assert(piano_mca_aux_allowed(0,id,nullptr,4));
    assert(!piano_mca_aux_allowed(1,0x21010,flag,4));
    assert(piano_mca_aux_allowed(1,0x21011,flag,4));
    assert(!piano_mca_write_allowed(0x21018,9000,4));
}
