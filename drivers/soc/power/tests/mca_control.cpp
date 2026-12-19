// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <cstring>
#include <initializer_list>
#include "McaControl.h"
using namespace pianopower;

struct Supply {
    McaInput in;
    McaControl ctl;
    uint8_t packet[276]{};
    uint64_t now = 70;
    uint32_t id = 0;
    unsigned writes = 0;
    bool issue(unsigned value, bool accept = true) {
        assert(ctl.due(now));
        bool called = false;
        ctl.send(in,now,[&](const uint8_t *p, unsigned n) {
            called = true;
            assert(n == sizeof(packet) && pbat_le32(p) == 0x800a && pbat_le32(p+4) == 1);
            assert(pbat_le32(p+8) == (value ? 2u : 1u) && pbat_le32(p+12) == 0x2008);
            assert(pbat_le32(p+16) == ++id && pbat_le32(p+20) == value);
            for (unsigned i=24; i<n; ++i) assert(!p[i]);
            if (value) ++writes;
            memcpy(packet,p,n);
            return accept ? 0 : -1;
        });
        return called;
    }
    bool reply(unsigned value=0, unsigned error=0, unsigned order=0, unsigned operation=0, bool sameEvent=true) {
        uint8_t p[280]{};
        memcpy(p,packet,16);
        if (operation) pbat_put32(p+8,operation);
        pbat_put32(p+16,error); pbat_put32(p+20,order ? order : id); pbat_put32(p+24,value);
        return ctl.receive(p,sizeof p,++now,sameEvent);
    }
    void start(unsigned value=500) {
        assert(ctl.offer({"step",3000,value,true}));
        assert(issue(value));
        assert(ctl.dirty() && ctl.waiting() && ctl.writing() && !ctl.due(now));
    }
    void follow(unsigned ma) {
        unsigned before = ctl.expected();
        start(ma);
        assert(ctl.expected()==before && reply());
        assert(ctl.expected()==before && issue(0) && reply(ma));
        assert(ctl.expected()==ma && !ctl.busy() && ctl.dirty());
    }
    void masked() {
        assert(ctl.recovering() && issue(0) && reply(100));
        assert(ctl.dirty() && issue(100) && reply());
        assert(ctl.dirty() && issue(0) && reply(100));
        assert(!ctl.dirty() && ctl.expected()==100);
    }
    void restore(unsigned owned) {
        assert(ctl.recovering() && issue(0) && reply(owned));
        if (owned > 100) {
            assert(issue(100) && reply());
            assert(ctl.dirty() && issue(0) && reply(100));
        }
    }
};
static void stages() {
    assert(mcaMode("piano-power-policy=1") == McaMode::Active);
    for (auto arg: {"piano-power-policy", "piano-power-policy=true", "piano-power-policy=01",
                   "piano-power-policy=1 piano-power-policy=observe",
                   "piano-power-policy=observe piano-power-policy=1",
                   "piano-power-policy=1 piano-power-policy=1"}) assert(mcaMode(arg)==McaMode::Off);
    Supply t;
    for (unsigned ma : {0u, 100u, 3001u, 5000u})
        assert(!t.ctl.offer({"step",5000,ma,true}));
    assert(!t.ctl.offer({"step",450,500,true}) && !t.ctl.offer({"source",1500,500,false}));
    for (unsigned step : {500,1000,1500,2000,2500,3000}) t.follow(step);
    assert(!t.ctl.offer({"step",3500,3500,true}));
    t.ctl.withdraw(t.now,false,false);
    t.restore(3000);
    assert(!t.ctl.dirty() && t.ctl.expected()==100 && !t.ctl.blocked());
    t.follow(500);
    t.ctl.withdraw(t.now,false,true);
    t.restore(500);
    assert(t.ctl.blocked() && !t.ctl.dirty());
    assert(!t.ctl.offer({"step",500,500,true}));
}
static void rollback() {
    for (unsigned fault=0; fault<6; ++fault) {
        Supply s;
        s.start();
        if (fault==0) {
            assert(s.reply(0,5));
            assert(s.ctl.blocked() && !s.ctl.dirty() && !s.ctl.busy());
            continue; // firmware explicitly declined this first vote
        }
        else if (fault==1) {
            assert(s.reply() && s.issue(0) && s.reply(0xffffffff));
        } else if (fault==2) {
            assert(s.reply() && s.issue(0));
            s.now+=1000;
            s.ctl.expire(s.now,true);
        } else if (fault==3) {
            assert(s.reply());
            s.ctl.withdraw(s.now,true,false);
        } else if (fault==4) {
            assert(s.reply() && s.issue(0) && s.reply(500,1));
        } else {
            assert(!s.reply(0,0,300) && !s.reply(0,0,1,1));
            s.now+=3000; s.ctl.expire(s.now,true);
            assert(s.ctl.unanswered());
            assert(s.reply(0,0,1,2));
        }
        assert(s.ctl.dirty() && s.ctl.recovering());
        s.restore(500);
        assert(!s.ctl.dirty() && s.ctl.expected()==100);
        if (fault!=3) assert(s.ctl.blocked());
    }
    Supply lost;
    lost.start();
    lost.now+=3000;
    lost.ctl.expire(lost.now,true);
    // Initial floor read, then a late application, no reply even after a reset.
    assert(lost.ctl.unanswered());
    lost.restore(100);
    assert(lost.ctl.dirty() && !lost.ctl.due(lost.now));
    lost.now+=2000;
    lost.restore(500);
    lost.ctl.withdraw(lost.now,false,true);
    assert(lost.ctl.dirty() && lost.ctl.blocked());
    lost.now+=2000;
    lost.restore(100);
    assert(lost.ctl.dirty() && lost.ctl.unanswered());
    assert(lost.reply(0,0,1,2));
    assert(!lost.ctl.unanswered() && lost.ctl.dirty());
    lost.masked();
    assert(!lost.ctl.dirty() && lost.ctl.blocked());
    // A second proposal times out. Restore the previous 500 mA vote.
    // If the late answer is a refusal, that first vote is no longer ours.
    Supply second;
    second.follow(500);
    second.start(1000);
    const uint32_t lateStep = second.id;
    second.now+=3000;
    second.ctl.expire(second.now,true);
    second.restore(500);
    assert(second.ctl.dirty() && second.ctl.unanswered() && second.ctl.expected()==100);
    assert(second.reply(0,1,lateStep,2));
    assert(!second.ctl.dirty() && !second.ctl.busy() && second.ctl.blocked());

    Supply zero;
    zero.follow(500);
    zero.ctl.withdraw(zero.now,false,false);
    assert(zero.issue(0) && zero.reply(0));
    assert(zero.ctl.dirty() && zero.writes==1 && !zero.ctl.due(zero.now));
    zero.now+=2000;
    zero.restore(500);
    assert(!zero.ctl.dirty());
    Supply retry;
    retry.follow(500);
    retry.ctl.withdraw(retry.now,false,false);
    assert(retry.issue(0) && retry.reply(500) && retry.issue(100) && retry.reply(0,1));
    assert(retry.ctl.dirty() && !retry.ctl.due(retry.now));
    retry.now+=2000;
    retry.restore(500);
    assert(!retry.ctl.dirty());
}
static void boundaries() {
    Supply expired;
    expired.start();
    expired.now += 2999;
    assert(expired.reply()); // matched, but too late for an uplift
    assert(expired.ctl.recovering() && expired.ctl.blocked() && !expired.ctl.unanswered());
    expired.restore(500);
    assert(!expired.ctl.dirty());

    Supply protectedInput;
    protectedInput.follow(500);
    protectedInput.ctl.withdraw(protectedInput.now,false,false);
    for (unsigned ma : {0u,1u,99u,750u,3000u,0xffffffffu}) {
        assert(protectedInput.issue(0) && protectedInput.reply(ma));
        assert(protectedInput.writes==1 && protectedInput.ctl.dirty());
        protectedInput.now+=2000;
    }
    protectedInput.masked();
    assert(!protectedInput.ctl.dirty());

    Supply change;
    change.follow(500);
    change.start(1000);
    change.ctl.withdraw(change.now,false,false); // queued step never left
    assert(change.ctl.dirty() && !change.ctl.unanswered());
    // The rejected step did not set the other client's 1000 mA vote.
    assert(change.issue(0) && change.reply(1000));
    assert(change.ctl.dirty() && !change.ctl.due(change.now) && !change.ctl.writing());
    change.now+=2000;
    change.restore(500);
    assert(!change.ctl.dirty());

    Supply link;
    link.start();
    link.ctl.withdraw(link.now,true,false); // the message may have left
    assert(link.ctl.unanswered() && link.ctl.blocked());
    assert(link.issue(0));
    assert(link.reply(0,0,1,2)); // late write after a floor check started
    assert(!link.reply(100)); // the earlier check cannot clear the obligation
    assert(link.ctl.dirty() && !link.ctl.unanswered());
    link.restore(500);
    assert(!link.ctl.dirty());

    for (bool confirm : {false,true}) {
        Supply event;
        event.follow(500);
        event.ctl.withdraw(event.now,false,false);
        if (confirm) assert(event.issue(0) && event.reply(500) && event.issue(100) && event.reply());
        // Neither the pre-write check nor final confirmation can outlive
        // unplug, PM, a lost message or a new battery event.
        assert(event.issue(0) && event.reply(100,0,0,0,false));
        assert(event.ctl.dirty() && event.ctl.due(event.now) && !event.ctl.writing());
        assert(event.issue(0) && event.reply(500,0,0,0,false));
        assert(event.ctl.dirty() && event.ctl.due(event.now) && !event.ctl.writing());
        event.restore(500);
        assert(!event.ctl.dirty());
    }

    Supply ignored;
    ignored.start();
    uint8_t ack[280]{};
    memcpy(ack,ignored.packet,16);
    pbat_put32(ack+20,ignored.id);
    for (unsigned offset : {0,4,8,12,20}) {
        ack[offset] ^= 1;
        assert(!ignored.ctl.receive(ack,sizeof ack,ignored.now,true));
        ack[offset] ^= 1;
    }
    assert(!ignored.ctl.receive(ack,sizeof(ack)-1,ignored.now,true) && ignored.ctl.expected()==100);
    assert(ignored.ctl.receive(ack,sizeof ack,ignored.now,true));
    assert(!ignored.ctl.receive(ack,sizeof ack,ignored.now,true));
}
static void rejected() {
    for (unsigned kind : {0u,1u,2u}) {
        for (bool previous : {false,true}) {
            Supply s;
            if (previous) s.follow(500);
            const unsigned goal = previous ? 1000 : 500;
            s.start(goal);
            const uint32_t step = s.id;
            if (kind == 0) assert(s.reply(0,1));
            else {
                // Revocation races with GLINK or the reply arrives after
                // the worker has already started a recovery read.
                s.ctl.withdraw(s.now,true,false);
                assert(s.ctl.unanswered() && s.issue(0));
                assert(!s.ctl.notSent(step+1,s.now) && s.ctl.unanswered());
                if (kind == 1) assert(s.ctl.notSent(step,s.now));
                else assert(s.reply(0,1,step,2));
                assert(!s.reply(100) && !s.ctl.notSent(step,s.now));
            }
            assert(s.ctl.blocked() && !s.ctl.unanswered() && s.ctl.dirty()==previous);
            if (previous) {
                assert(s.issue(0) && s.reply(goal));
                assert(!s.ctl.writing() && !s.ctl.due(s.now) && s.ctl.dirty());
                s.now+=2000;
                s.restore(500);
            }
            assert(!s.ctl.dirty() && !s.ctl.busy());
        }
    }
}
static void gate() {
    Supply unsent;
    unsent.start();
    unsent.now+=1000;
    unsent.ctl.expire(unsent.now,false);
    assert(!unsent.ctl.unanswered() && !unsent.ctl.dirty() && unsent.ctl.blocked());
    Supply full;
    assert(full.ctl.offer({"step",1500,500,true}) && full.issue(500,false));
    assert(!full.ctl.dirty() && full.ctl.blocked());
    Supply refused;
    refused.follow(500);
    assert(refused.ctl.offer({"step",1500,1000,true}) && refused.issue(1000,false));
    assert(refused.issue(0) && refused.reply(1000) && !refused.ctl.writing());
    assert(refused.ctl.dirty() && !refused.ctl.due(refused.now));
    McaTicket t{};
    constexpr uint32_t kIcl = 0x2008u;
    t.arm(8,kIcl,500,77,11000);
    assert(!t.allow(7,kIcl,500,77,10000) && !t.allow(8,kIcl,1000,77,10000));
    assert(t.allow(8,kIcl,500,77,10999) && t.possible);
    t.again(8);
    assert(!t.possible && !t.allow(8,kIcl,500,77,11000));
    assert(!t.allow(8,kIcl,500,78,10999));
    t.arm(9,kIcl,100,79,16000);
    assert(!t.allow(9,kIcl,100,80,15001));
    assert(t.allow(9,kIcl,100,79,15001));
    t.again(8);
    assert(t.possible);
}
// The OS4 getter returns the minimum of active voters. A temporary 100 mA
// standby request masks a larger HLOS vote without replacing it.
static void standby() {
    for (unsigned goal : {500u,1000u,1500u}) {
        for (unsigned timing : {0u,1u,2u}) {
            Supply s;
            for (unsigned level=500; level<goal; level+=500) s.follow(level);
            s.start(goal);
            unsigned hlos = pbat_le32(s.packet+20);
            auto aggregate = [&](unsigned other) { return other < hlos ? other : hlos; };
            if (timing==2) {
                s.ctl.withdraw(s.now,true,true);
                assert(s.reply(0,0,s.id,2)); // delayed acceptance
            } else {
                assert(s.reply() && s.issue(0));
                assert(s.reply(aggregate(timing ? 100 : 1500))); // masked before or after verification
                if (!timing) s.ctl.withdraw(s.now,false,true);
            }
            assert(s.issue(0) && s.reply(aggregate(100)));
            assert(s.ctl.dirty() && s.ctl.writing() && s.issue(100));
            hlos = pbat_le32(s.packet+20);
            assert(s.reply() && s.ctl.dirty() && s.issue(0));
            assert(s.reply(aggregate(100)) && !s.ctl.dirty() && s.ctl.blocked());
            assert(aggregate(1500) == 100 && s.writes == goal/500+1); // release standby
        }
    }

    for (bool rejected : {false,true}) {
        for (unsigned when : {0u,1u,2u,3u}) {
            Supply s;
            s.follow(500);
            s.start(1000);
            const auto pending = s.id;
            s.ctl.withdraw(s.now,true,true);
            assert(s.issue(0) && s.reply(100) && s.issue(100));
            if (when) assert(s.reply() && s.issue(0));
            if (when==2) assert(s.reply(100,0,0,0,false)); // confirmation crosses a port event
            if (when==3) assert(s.reply(100));
            assert(s.ctl.unanswered() && s.ctl.dirty() && s.ctl.expected()==(when==3 ? 100u : 500u));
            assert(s.reply(0,rejected,pending,2));
            assert(!s.reply(100)); // stale Lower or Confirm
            assert(!s.ctl.unanswered() && s.ctl.blocked());
            if (when==3 && rejected) assert(!s.ctl.dirty());
            else s.masked();
            assert(!s.ctl.busy() && s.writes==(when==3 && rejected ? 3u : 4u));
        }
    }

    for (int error : {0,1,2,3}) {
        Supply s;
        s.follow(500);
        s.ctl.withdraw(s.now,true,false);
        assert(s.issue(0) && s.reply(100) && s.issue(100,error!=0));
        if (error==1) assert(s.reply(0,1)); // rejected withdrawal
        if (error==2) { s.now+=3000; s.ctl.expire(s.now,true); }
        if (error==3) assert(s.reply() && s.issue(0) && s.reply(100,0,0,0,false));
        assert(s.ctl.dirty() && s.ctl.expected()==500);
        s.now+=2000;
        s.masked();
        assert(s.writes==3);
    }
}
static void bypass() {
    auto sendProp = [](Supply &s, uint32_t wantProp, uint32_t wantVal) {
        assert(s.ctl.due(s.now));
        bool sent = false;
        s.ctl.send(s.in, s.now, [&](const uint8_t *p, unsigned n) {
            sent = true;
            assert(n == sizeof(s.packet) && pbat_le32(p+8) == 2);
            assert(pbat_le32(p+12) == wantProp && pbat_le32(p+16) == ++s.id && pbat_le32(p+20) == wantVal);
            memcpy(s.packet, p, n);
            return 0;
        });
        assert(sent);
    };
    // Enter bypass at 500 mA, verify state, then withdraw (sleep/shutdown) must restore 0x2003=1.
    Supply s;
    s.follow(500);
    McaDecision d{"ceiling", 1500, 0, true, false};
    d.wantBypass = true; d.bypassReason = "limit";
    assert(s.ctl.offer(d));
    assert(!strcmp(s.ctl.state(), "entering-bypass"));
    sendProp(s, kPropChgEnable, 0);
    assert(s.reply());
    assert(s.ctl.isBypassOwned() && !s.ctl.busy() && !strcmp(s.ctl.state(), "bypass") && s.ctl.bypassGrace(s.now));
    // Sleep / withdraw restores ICL=100 AND restores 0x2003=1 before clearing dirty(), keeping bypassGrace active for 4 s.
    s.ctl.withdraw(s.now, false, false);
    s.restore(500);
    assert(s.ctl.dirty() && !strcmp(s.ctl.state(), "restoring-chg"));
    sendProp(s, kPropChgEnable, 1);
    assert(s.reply());
    assert(!s.ctl.isBypassOwned() && !s.ctl.dirty() && !s.ctl.blocked() && s.ctl.bypassGrace(s.now));
    assert(!s.ctl.bypassGrace(s.now + 4000));
    // At 500 mA with both 9 V HV and bypass requested, negotiate 9 V HV before entering bypass.
    Supply hvFirst;
    hvFirst.follow(500);
    McaDecision hvd{"pps-ask", 2500, 0, true, false};
    hvd.askHvKind = HvKind::Pps;
    hvd.ppsWord = ((9000u / 20u) << 16) | (3000u / 50u);
    hvd.wantBypass = true;
    hvd.bypassReason = "manual";
    assert(hvFirst.ctl.offer(hvd) && !strcmp(hvFirst.ctl.state(), "asking-pps"));
    // At 1000 mA, PD PPS and Fixed PD HV asks are accepted (hub/cable sag recovery), while QC stays gated at 500 mA.
    Supply hv1000;
    hv1000.follow(1000);
    McaDecision qcd{"qc-ask", 1500, 0, true, false};
    qcd.askHvKind = HvKind::Qc;
    assert(!hv1000.ctl.offer(qcd));
    assert(hv1000.ctl.offer(hvd) && !strcmp(hv1000.ctl.state(), "asking-pps"));
    Supply hvFixed1000;
    hvFixed1000.follow(1000);
    McaDecision fxd{"hv-ask", 1600, 0, true, false};
    fxd.askHvKind = HvKind::FixedPd;
    assert(hvFixed1000.ctl.offer(fxd) && !strcmp(hvFixed1000.ctl.state(), "asking-9v"));
    // Normal exit from bypass restores 0x2003=1 without dropping ICL.
    s.follow(500);
    assert(s.ctl.offer(d));
    sendProp(s, kPropChgEnable, 0);
    assert(s.reply() && s.ctl.isBypassOwned());
    d.wantBypass = false;
    assert(s.ctl.offer(d) && !strcmp(s.ctl.state(), "leaving-bypass"));
    sendProp(s, kPropChgEnable, 1);
    assert(s.reply() && !s.ctl.isBypassOwned() && s.ctl.expected() == 500 && s.ctl.dirty());
    // Firmware rejection of 0x2003=0 marks bypassFailed without bricking charging.
    Supply rej;
    rej.follow(500);
    d.wantBypass = true;
    assert(rej.ctl.offer(d));
    sendProp(rej, kPropChgEnable, 0);
    assert(rej.reply(0, 1)); // rejected
    assert(rej.ctl.isBypassFailed() && !rej.ctl.isBypassOwned() && !rej.ctl.busy() && rej.ctl.expected() == 500);
}
static void boardConfig() {
    // Stock OS4 board config (0x201c=1, 0x201a=OTG_CFG, 0x201b=0x708) runs per ADSP
    // charger generation even with the 2:1 charge pump disabled (cpBootOn=false).
    McaBoardConfig disabled;
    disabled.init(false);
    disabled.setGeneration(1);
    uint32_t prop = 0, val = 0;
    bool isWrite = false;
    uint8_t blob[16]{};
    uint8_t blobLen = 0;
    assert(disabled.configured());
    assert(!disabled.next(prop, val, isWrite, blob, blobLen));

    McaBoardConfig cfg;
    cfg.init(true);
    assert(!cfg.configured());
    assert(!cfg.next(prop, val, isWrite, blob, blobLen)); // wait until service generation is non-zero

    auto runOp = [&](Supply &s, uint32_t expectProp, uint32_t expectVal, uint8_t expectLen, bool ok) {
        assert(cfg.next(prop, val, isWrite, blob, blobLen));
        assert(prop == expectProp && val == expectVal && isWrite && blobLen == expectLen);
        if (expectLen == 16) {
            assert(pbat_le32(blob) == 0u && pbat_le32(blob + 4) == 1u &&
                   pbat_le32(blob + 8) == 0xffffffffu && pbat_le32(blob + 12) == 0xffffffffu);
        }
        assert(s.ctl.startPumpOp(prop, val, isWrite, blobLen ? blob : nullptr, blobLen));
        assert(s.ctl.isPumpOp() && !s.ctl.dirty());
        bool called = false;
        s.ctl.send(s.in, s.now, [&](const uint8_t *p, unsigned n) {
            called = true;
            assert(n == 276 && pbat_le32(p) == PBM_OWNER && pbat_le32(p + 4) == PBM_TYPE_REQUEST);
            assert(pbat_le32(p + 8) == 2u && pbat_le32(p + 12) == expectProp);
            assert(pbat_le32(p + 16) == ++s.id);
            if (expectLen == 16) {
                assert(pbat_le32(p + 20) == 0u && pbat_le32(p + 24) == 1u &&
                       pbat_le32(p + 28) == 0xffffffffu && pbat_le32(p + 32) == 0xffffffffu);
                for (unsigned i = 36; i < n; ++i) assert(!p[i]);
            } else {
                assert(pbat_le32(p + 20) == expectVal);
                for (unsigned i = 24; i < n; ++i) assert(!p[i]);
            }
            memcpy(s.packet, p, n);
            return 0;
        });
        assert(called && s.reply(0, ok ? 0 : 1));
        uint32_t dProp = 0, dVal = 0; bool dWr = false, dOk = false; uint64_t dAt = 0;
        assert(s.ctl.takePumpOpDone(dProp, dVal, dWr, dOk, dAt));
        assert(dProp == expectProp && dWr && dOk == ok && !s.ctl.busy() && !s.ctl.blocked());
        assert(cfg.complete(dProp, dWr, dOk));
    };

    Supply s;
    cfg.setGeneration(1);
    assert(!cfg.configured());
    runOp(s, kPropCpState, 1u, 0, true);
    assert(cfg.done == 1u && !cfg.configured());
    runOp(s, kPropOtgCfg, 0u, 16, true);
    assert(cfg.done == 3u && !cfg.configured());
    runOp(s, kPropCidCfg, 0x708u, 0, true);
    assert(cfg.done == 7u && cfg.tries == 0u && cfg.configured());
    assert(!cfg.next(prop, val, isWrite, blob, blobLen)); // no charge-pump or extra writes

    // Same generation stays complete; a new ADSP charger generation re-sends all three.
    cfg.setGeneration(1);
    assert(cfg.done == 7u && cfg.configured());
    cfg.setGeneration(2);
    assert(cfg.done == 0u && cfg.tries == 0u && !cfg.configured());
    runOp(s, kPropCpState, 1u, 0, true);
    runOp(s, kPropOtgCfg, 0u, 16, true);
    runOp(s, kPropCidCfg, 0x708u, 0, true);
    assert(cfg.done == 7u && cfg.configured());

    // Repeated firmware refusals cap at kMaxTries without wedging or inhibiting policy.
    cfg.setGeneration(3);
    for (unsigned i = 0; i < McaBoardConfig::kMaxTries; ++i) {
        assert(!cfg.configured());
        runOp(s, kPropCpState, 1u, 0, false);
    }
    assert(cfg.tries == McaBoardConfig::kMaxTries && cfg.configured());
    assert(!cfg.next(prop, val, isWrite, blob, blobLen));
    assert(!s.ctl.blocked() && !s.ctl.dirty());
}
int main() { standby(); stages(); rollback(); boundaries(); rejected(); gate(); bypass(); boardConfig(); }
