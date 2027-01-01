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
    assert(!strcmp(t.ctl.pumpStartBlock(false), "inhibited"));
    assert(!t.ctl.offer({"step",500,500,true}));
}
static void floorSync() {
    for (unsigned ma : {0, 500, 1500, 3000}) {
        Supply s;
        assert(s.ctl.syncFloor(s.now) && s.ctl.syncingFloor() && s.ctl.recovering());
        assert(!s.ctl.syncFloor(s.now) && !s.ctl.offer({"step", 3000, 500, true}));
        assert(s.issue(0) && s.reply(ma));
        assert(!s.ctl.dirty() && s.ctl.expected() == 100 && s.issue(100) && s.reply());
        assert(s.ctl.syncingFloor() && !s.ctl.writing() && s.issue(0) && s.reply(100));
        assert(!s.ctl.syncingFloor() && !s.ctl.busy() && !s.ctl.dirty() && !s.ctl.blocked());
        assert(s.writes == 1 && s.ctl.expected() == 100);
        s.follow(500);
        assert(!s.ctl.syncFloor(s.now + 3000)); // Ordinary owned votes still require withdraw.
    }
    for (int failure = 0; failure < 5; ++failure) {
        Supply s;
        assert(s.ctl.syncFloor(s.now) && s.issue(0));
        if (failure == 0) assert(s.reply(500, 0, 0, 0, false)); // Changed event invalidates inspection.
        else {
            assert(s.reply(500) && s.issue(100, failure != 1));
            if (failure == 2) assert(s.reply(0, 1)); // Firmware refused.
            if (failure == 3) assert(s.reply() && s.issue(0) && s.reply(500)); // ACK without effect.
            if (failure == 4) { s.now += 3000; s.ctl.expire(s.now, true); }
        }
        assert(!s.ctl.busy() && !s.ctl.dirty() && !s.ctl.blocked() && !s.ctl.due(s.now + 5000));
        assert(!s.ctl.syncFloor(s.now + 1999));
        s.now += 2000;
        assert(s.ctl.syncFloor(s.now) && s.issue(0) && s.reply(100));
        assert(!s.ctl.busy() && s.writes == (failure ? 1u : 0u));
    }
    Supply s;
    assert(!s.ctl.syncFloor(s.now, true)); // Pump admission/board hold without an active operation.
    assert(s.ctl.startPumpOp(kPropVbus, 0, false) && !s.ctl.syncFloor(s.now));
    Supply d;
    assert(d.ctl.syncFloor(d.now) && d.issue(0) && d.reply(0) && d.issue(100));
    d.ctl.noteDetach();
    assert(!d.ctl.busy() && !d.ctl.syncingFloor() && !d.reply());
    assert(d.ctl.syncFloor(d.now) && d.issue(0));
    d.ctl.resetAttach();
    assert(!d.ctl.busy() && !d.reply(500));
    assert(d.ctl.syncFloor(d.now) && d.issue(0));
    d.ctl.withdraw(d.now, false, true);
    assert(d.ctl.blocked() && !d.ctl.busy() && !d.ctl.syncFloor(d.now + 3000));
    Supply sleep;
    assert(sleep.ctl.syncFloor(sleep.now) && sleep.issue(0));
    sleep.ctl.beginSleepHandover({true, false, 1500, 1500, "sleep-pd-5v"}, sleep.now);
    assert(sleep.ctl.syncingFloor() && !sleep.reply(500) && !sleep.ctl.isSleepHandover());
    assert(sleep.ctl.sleepPlan().faultWithdraw && !sleep.ctl.finishSleepRollback());
    assert(sleep.issue(0) && sleep.reply(500) && sleep.issue(100) && sleep.reply());
    assert(sleep.issue(0) && sleep.reply(100) && sleep.ctl.finishSleepRollback());
    assert(!sleep.ctl.syncingFloor() && !sleep.ctl.dirty() && !sleep.ctl.busy());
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
    t.arm(10,kPropQcPulse,0x20,80,17000,true);
    t.pausePump();
    assert(!t.allow(10,kPropQcPulse,0x20,80,16000));
    t.paused = false;
    assert(t.allow(10,kPropQcPulse,0x20,80,16999));
    t.pausePump();
    t.until = 0;
    assert(t.possible);
    t.again(10);
    t.paused = false;
    assert(!t.possible && !t.allow(10,kPropQcPulse,0x20,80,16999));
    t.arm(11,kPropPdFixed,9000,81,18000);
    t.pausePump();
    assert(t.allow(11,kPropPdFixed,9000,81,17000));
    for (bool staged : {false,true}) {
        Supply pending;
        auto &ctl = pending.ctl;
        assert(ctl.startPumpOp(kPropQcPulse,0x20,true));
        if (staged) ctl.send(pending.in,1000,[](const uint8_t *,unsigned) { return 0; });
        assert(ctl.waiting() == staged);
        ctl.cancelPump(1007);
        uint32_t p, v;
        bool w, ok;
        uint64_t at;
        assert(ctl.takePumpOpDone(p,v,w,ok,at) && p == kPropQcPulse && v == 0x20 && w && !ok && at == 1007);
        assert(!ctl.takePumpOpDone(p,v,w,ok,at) && !ctl.busy());
    }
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
    // A normal fault handback restores 100 mA ICL, then fresh policy and readback own each raise.
    Supply resumed;
    resumed.ctl.syncAfterPump();
    McaDecision resume{"step", 1500, 0, true};
    resume.fcc = 1500;
    assert(!resumed.ctl.offer(resume));
    resumed.follow(500);
    assert(resumed.ctl.offer(resume));
    sendProp(resumed, kPropFcc, 1500);
    assert(resumed.reply() && resumed.ctl.fccCurrent() == 1500);
    resumed.follow(1000);
    Supply thermal;
    McaDecision hold{"step", 1500, 500, true};
    hold.wantBypass = true;
    hold.bypassReason = "thermal";
    assert(thermal.ctl.canToggleBypass(hold) && thermal.ctl.offer(hold));
    sendProp(thermal, kPropChgEnable, 0);
    assert(thermal.reply() && thermal.ctl.isBypassOwned() && thermal.ctl.expected() == 100);
    auto paused = [&](unsigned fcc) {
        Supply t;
        t.follow(500);
        McaDecision charge{"charge", 1500, 0, true};
        charge.fcc = fcc;
        assert(t.ctl.offer(charge));
        sendProp(t, kPropFcc, fcc);
        assert(t.reply() && t.ctl.fccCurrent() == fcc);
        charge.wantBypass = true;
        charge.bypassReason = "thermal";
        charge.fcc = 0;
        assert(t.ctl.offer(charge));
        sendProp(t, kPropChgEnable, 0);
        assert(t.reply() && t.ctl.isBypassOwned());
        return t;
    };
    McaDecision warm{"warm", 1500, 0, true};
    warm.fcc = 1500;
    auto consumed = warm;
    consumed.fcc = 0;
    consumed.buckOffered = true;
    for (unsigned target : {1500u, 4000u}) {
        auto t = paused(1500);
        auto resume = warm;
        resume.fcc = target;
        assert(t.ctl.offer(resume));
        sendProp(t, kPropChgEnable, 1);
        assert(t.reply() && !t.ctl.isBypassOwned());
    }
    {
        auto t = paused(4000);
        t.ctl.beginSleepHandover({true, false, 500, 1500, "sleep-pd-5v"}, t.now);
        sendProp(t, kPropFcc, 1500);
        assert(t.reply() && t.ctl.isBypassOwned());
        sendProp(t, kPropChgEnable, 1);
        assert(t.reply() && t.ctl.sleepHandedOver());
    }
    enum Case { Ack, Nack, Timeout, Expired, Reheat, Unplug, Critical, Sleep, SleepNack };
    for (auto test : {Ack, Nack, Timeout, Expired, Reheat, Unplug, Critical, Sleep, SleepNack}) {
        auto t = paused(4000);
        assert(t.ctl.offer(warm));
        sendProp(t, kPropFcc, 1500);
        assert(t.ctl.isBypassOwned() && t.ctl.fccCurrent() == 4000 && !t.ctl.offer(warm));
        if (test == Sleep || test == SleepNack) {
            t.ctl.beginSleepHandover({false, false, 500, 500, "sleep-thermal-bypass"}, t.now);
            assert(t.reply(0, test == SleepNack));
            if (test == Sleep) {
                sendProp(t, kPropFcc, 500);
                assert(t.reply() && t.ctl.sleepHandedOver());
                t.ctl.noteWake();
                assert(t.ctl.isBypassOwned());
                continue;
            }
            assert(t.ctl.sleepFaulted());
        } else if (test == Unplug || test == Critical || test == Expired) {
            if (test == Unplug) t.ctl.noteDetach();
            t.ctl.withdraw(t.now, test != Expired, test == Unplug);
            assert(!t.reply());
        }
        if (test == SleepNack || test == Unplug || test == Critical || test == Expired) {
            t.restore(500);
            assert(t.ctl.isBypassOwned());
            sendProp(t, kPropFcc, 500);
            assert(t.reply());
            sendProp(t, kPropChgEnable, 1);
            assert(t.reply() && !t.ctl.dirty());
            continue;
        }
        if (test == Timeout) {
            t.now += 3000;
            t.ctl.expire(t.now, true);
            assert(!t.reply());
        } else assert(t.reply(0, test == Nack));
        assert(!t.ctl.busy() && t.ctl.isBypassOwned() && !t.ctl.offer(consumed));
        if (test == Nack || test == Timeout) {
            assert(t.ctl.fccCurrent() == 4000 && t.ctl.offer(warm));
            sendProp(t, kPropFcc, 1500);
            assert(t.reply() && !t.ctl.offer(consumed));
        }
        assert(t.ctl.fccCurrent() == 1500 && !t.ctl.due(t.now));
        if (test == Reheat) {
            auto hot = hold;
            hot.next = 0;
            assert(!t.ctl.offer(hot) && t.ctl.isBypassOwned());
        }
        assert(t.ctl.offer(warm));
        sendProp(t, kPropChgEnable, 1);
        assert(t.reply() && !t.ctl.isBypassOwned());
    }
    Supply nack;
    assert(nack.ctl.offer(hold));
    sendProp(nack, kPropChgEnable, 0);
    assert(nack.reply(0, 1) && nack.ctl.isBypassFailed());
    assert(!nack.ctl.offer(hold) && !nack.ctl.dirty() && !nack.ctl.busy());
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
    assert(!strcmp(s.ctl.pumpStartBlock(false), "bypass"));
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
    // PWR-1: under holdForPump, bypassHoldOverride only allows SetBypass (never AskHv/Raise/RaiseFcc).
    {
        Supply bo;
        bo.follow(500);
        McaDecision mixed = hvd;
        mixed.next = 1000;
        mixed.fcc = 2500;
        const McaDecision scoped = scopeBypassOverrideOffer(mixed, true, true);
        assert(scoped.askHvKind == HvKind::None && scoped.ppsWord == 0 && scoped.next == 0 && scoped.fcc == 0);
        assert(scoped.wantBypass);
        assert(bo.ctl.offer(scoped) && !strcmp(bo.ctl.state(), "entering-bypass"));
    }
    // PWR-2: sleep handover snapshots expire after 3000 ms (matching McaProtection::cool).
    {
        assert(sleepSnapshotFresh(true, 1000u, 4000u));
        assert(!sleepSnapshotFresh(true, 1000u, 5000u));
        assert(!sleepSnapshotFresh(false, 1000u, 1500u));
        assert(!sleepSnapshotFresh(true, 5000u, 4000u));
        Sm8750ChargeContract staleC{};
        staleC.linked = staleC.connected = staleC.sink = 1;
        staleC.pd = 1;
        McaReadings staleM{};
        staleM.tbat = 25;
        McaProtection staleH{};
        staleH.pumpOff = true;
        staleH.alertsClear[0] = staleH.alertsClear[1] = true;
        staleH.connectorCool[0] = staleH.connectorCool[1] = true;
        for (auto &p : staleH.pack) { p.ok = true; p.tempDeciC = 250; p.voltageMv = 4000; }
        const bool mFresh = sleepSnapshotFresh(true, 1000u, 5000u);
        const bool hFresh = sleepSnapshotFresh(true, 1000u, 5000u);
        const McaSleepTarget st = computeSleepHandover(
            staleC, mFresh ? &staleM : nullptr, hFresh ? &staleH : nullptr,
            3000u, true, false, false, false, false, false, false, false, false);
        assert(!st.allowCharge && st.faultWithdraw);
    }
    // At 1000 mA, PD PPS and Fixed PD HV asks are accepted (hub/cable sag recovery), while QC stays gated at 500 mA.
    Supply hv1000;
    hv1000.follow(1000);
    McaDecision qcd{"qc-ask", 1500, 0, true, false};
    qcd.askHvKind = HvKind::Qc;
    assert(!hv1000.ctl.offer(qcd));
    for (unsigned type : {PIANO_CHG_T_HVDCP3_B, PIANO_CHG_T_HVDCP3P5}) {
        Supply q;
        q.follow(500);
        McaPumpStamp stamp{1, 2, 0, 3, true};
        Sm8750ChargeContract link{};
        link.generation = 4;
        McaReadings m{};
        m.icl = 500;
        m.type = type;
        McaDecision high{"sample", 1600, 0, true};
        high.hvActive = true;
        auto allow = [&] { return q.ctl.canYieldQc(stamp, 5, link, m, high); };
        assert(q.ctl.offer(qcd));
        q.ctl.rememberQc(stamp, 5, link.generation, type);
        sendProp(q, kPropQcVolt, 9000);
        assert(!allow() && q.reply() && !allow());
        q.ctl.confirmHv(q.now);
        assert(allow() && q.ctl.hvGrace(q.now));
        ++stamp.events;
        assert(!allow());
        --stamp.events;
        ++link.generation;
        assert(!allow());
        --link.generation;
        m.icl = 1000;
        assert(!allow());
        m.icl = 500;
        high.wantBypass = true;
        assert(!allow());
        high.wantBypass = false;
        assert(allow() && !q.ctl.canYieldQc(stamp, 6, link, m, high));
        McaControl replacement = q.ctl;
        replacement.observeQc(PIANO_CHG_T_SDP);
        replacement.observeQc(type);
        assert(!replacement.canYieldQc(stamp, 5, link, m, high));
        q.ctl.yieldQc();
        assert(!allow() && !q.ctl.isHvOwned() && !q.ctl.hvGrace(q.now));
        assert(q.ctl.expected() == 500 && q.ctl.hvVoltage() == 9000);
    }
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
    assert(rej.ctl.isBypassFailed() && !rej.ctl.isBypassOwned() && rej.ctl.recovering());
    rej.restore(500);
    assert(!rej.ctl.dirty() && !rej.ctl.blocked() && rej.ctl.expected() == 100);
    // A 9 V PPS session must give up ICL, FCC and HV even during transition grace.
    Supply pps;
    pps.follow(500);
    assert(pps.ctl.offer(hvd));
    sendProp(pps, kPropPps, hvd.ppsWord);
    assert(pps.reply());
    pps.ctl.confirmHv(pps.now);
    McaDecision prior{"sample", 2500, 0, true};
    prior.fcc = 1500;
    assert(pps.ctl.offer(prior));
    sendProp(pps, kPropFcc, 1500);
    assert(pps.reply());
    hold.fcc = 4000;
    assert(pps.ctl.offer(hold));
    sendProp(pps, kPropChgEnable, 0);
    assert(pps.reply(0, 1) && pps.ctl.recovering() && !pps.ctl.offer(hold));
    pps.restore(500);
    sendProp(pps, kPropFcc, 500);
    assert(pps.reply());
    sendProp(pps, kPropPdFixed, 5000);
    assert(pps.reply() && !pps.ctl.dirty() && !pps.ctl.offer(hold));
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
static void pumpFaultLatch() {
    McaPumpFaultLatch l;
    l.setGeneration(1);
    assert(!l.latched && !l.detachedTimerActive);

    // Non-HW faults do not latch.
    uint8_t stat[McaPumpFaultLatch::kStatBytes] = {0x00, 0x00, 0x22, 0x20, 0x00, 0x00, 0x20, 0x00, 0x00, 0x08};
    assert(!l.recordHwFault(0x01u, stat));
    assert(!l.latched);

    // First PIANO_CP_FAULT_HW (0x40) latches and snapshots the raw 10-byte status/flag dump.
    assert(l.recordHwFault(McaPumpFaultLatch::kHwFaultBit, stat));
    assert(l.latched && l.lastFaults == 0x40u);
    assert(l.lastStat[1] == 0x00 && l.lastStat[2] == 0x22 && l.lastStat[3] == 0x20 &&
           l.lastStat[6] == 0x20 && l.lastStat[9] == 0x08);
    // Repeated HW fault while latched keeps latch and returns newly=false.
    assert(!l.recordHwFault(0x40u, stat));
    assert(l.latched);

    // Brief unplug (500 ms at VBUS < 4000 mV) followed by reconnect must keep the latch set.
    assert(!l.observeLink(false, 0, 1000));
    assert(l.latched && l.detachedTimerActive);
    assert(!l.observeLink(false, 3500, 1500));
    assert(l.latched);
    assert(!l.observeLink(true, 5000, 1600));
    assert(l.latched && !l.detachedTimerActive);

    // Unplugged with VBUS still >= 4000 mV must not advance or clear the unplug timer.
    assert(!l.observeLink(false, 4500, 2000));
    assert(l.latched && !l.detachedTimerActive);
    assert(!l.observeLink(false, 4000, 6000));
    assert(l.latched && !l.detachedTimerActive);

    // Connected with VBUS < 4000 mV also must not clear the latch.
    assert(!l.observeLink(true, 0, 7000));
    assert(!l.observeLink(true, 0, 12000));
    assert(l.latched && !l.detachedTimerActive);

    // Split unplugs (< 3000 ms each) separated by a brief reconnect do not accumulate.
    assert(!l.observeLink(false, 0, 13000));
    assert(!l.observeLink(false, 0, 15500)); // 2500 ms
    assert(!l.observeLink(true, 5000, 15600));
    assert(l.latched && !l.detachedTimerActive);

    // Fresh fault while disconnected resets any running unplug timer.
    assert(!l.observeLink(false, 0, 16000));
    assert(!l.observeLink(false, 0, 18500)); // 2500 ms
    assert(!l.recordHwFault(0x40u, stat));
    assert(l.latched && !l.detachedTimerActive);
    assert(!l.observeLink(false, 0, 19000)); // starts fresh at 19000
    assert(!l.observeLink(false, 0, 21999)); // 2999 ms
    assert(l.latched);
    // Sustained unplug >= 3000 ms with VBUS < 4000 mV clears the latch.
    assert(l.observeLink(false, 0, 22000));
    assert(!l.latched && !l.detachedTimerActive);
    // While unlatched, continuing unplugged does not emit spurious clear transitions.
    assert(!l.observeLink(false, 0, 30000));
    assert(!l.latched);

    // Edge case: now == 0 works with detachedTimerActive.
    assert(l.recordHwFault(0x40u, stat));
    assert(!l.observeLink(false, 0, 0));
    assert(l.latched && l.detachedTimerActive);
    assert(!l.observeLink(false, 0, 2999));
    assert(l.latched);
    assert(l.observeLink(false, 0, 3000));
    assert(!l.latched);

    // A new ADSP charger generation clears the latch while keeping last fault bytes for diag.
    assert(l.recordHwFault(0x40u, stat));
    l.setGeneration(1);
    assert(l.latched);
    l.setGeneration(2);
    assert(!l.latched && l.lastStat[6] == 0x20 && l.lastStat[9] == 0x08);

    // Sleep/wake handling:
    // (a) Short sleep (< 3000 ms) does not arm wokeFromSleep.
    assert(l.recordHwFault(0x40u, stat, true, true));
    l.noteSleepWake(2999);
    assert(!l.wokeFromSleep);
    assert(!l.observeLink(true, 4957, 1000, true, false));
    assert(l.latched);
    // (b) Long sleep (>= 3000 ms) waking on the SAME PD adapter stays latched.
    l.noteSleepWake(7200000);
    assert(!l.observeLink(true, 9000, 2000, true, true));
    assert(l.latched && !l.wokeFromSleep);
    // (c) Long sleep (>= 3000 ms) waking unplugged clears immediately.
    l.noteSleepWake(7200000);
    assert(l.observeLink(false, 0, 3000, false, false));
    assert(!l.latched && !l.wokeFromSleep);
    // (d) Long sleep (>= 3000 ms) waking on PC USB SDP (non-PD) after PD fault clears immediately.
    assert(l.recordHwFault(0x40u, stat, true, true, 8111, 4055, 4040, 3990, 3001, 4587));
    assert(l.lastFaultMs == 3001 && l.lastIbusMa == 4587);
    assert(l.lastVbusMv == 8111 && l.lastVoutMv == 4055 && l.lastVbatMv == 4040 && l.lastSysVbatMv == 3990);
    l.noteSleepWake(7200000);
    assert(l.observeLink(true, 4957, 4000, true, false));
    assert(!l.latched && !l.wokeFromSleep);
    // Fault ADC snapshot preserved across unplug/wake for ioreg inspection.
    assert(l.lastVbusMv == 8111 && l.lastVoutMv == 4055 && l.lastVbatMv == 4040 && l.lastSysVbatMv == 3990);

    // Phase 3 unplug signature filter (real Cuktech 10 mini unplug during CV):
    // VBUS=341 mV, stat[2]=0x22 (VAC1/VAC2/VBUS_PRESENT 0x1c cleared), only 0x19=0x20 & 0x1c=0x08.
    uint8_t unplug[McaPumpFaultLatch::kStatBytes] = {0x00, 0x00, 0x22, 0x20, 0x00, 0x00, 0x20, 0x00, 0x00, 0x08};
    assert(McaPumpFaultLatch::isDetachSignature(0x40u, unplug, true, 341));
    assert(McaPumpFaultLatch::isDetachSignature(0x40u, unplug, true, 0));
    assert(McaPumpFaultLatch::isDetachSignature(0x40u, unplug, true, 1999));
    // Must STILL latch if VBUS >= 2000 mV, ADC invalid, presence bits set, combined faults, or extra protection bit.
    assert(!McaPumpFaultLatch::isDetachSignature(0x40u, unplug, true, 2000));
    assert(!McaPumpFaultLatch::isDetachSignature(0x40u, unplug, true, 8100));
    assert(!McaPumpFaultLatch::isDetachSignature(0x40u, unplug, true, -1));
    assert(!McaPumpFaultLatch::isDetachSignature(0x40u, unplug, false, 341));
    assert(!McaPumpFaultLatch::isDetachSignature(0x40u | 0x01u, unplug, true, 341));
    assert(!McaPumpFaultLatch::isDetachSignature(0x01u, unplug, true, 341));
    assert(!McaPumpFaultLatch::isDetachSignature(0x40u, nullptr, true, 341));
    uint8_t present = unplug[2] | 0x1cu; // 0x3e online
    uint8_t bad[McaPumpFaultLatch::kStatBytes];
    // Losing CHG_EN with no protection flags is a real fault, even on a low bus.
    memset(bad, 0, sizeof(bad));
    assert(!McaPumpFaultLatch::isDetachSignature(0x40u, bad, true, 341));
    assert(!McaPumpFaultLatch::isDetachSignature(0x40u, bad, true, 165));
    // Single-flag subsets of kDetachAllow (e.g. Cuktech 47 W unplug: st=0000222000, fl=0000000008, VBUS=165 mV)
    // match only while offline below 2000 mV and with zero extra protection bits.
    uint8_t singleVbus[McaPumpFaultLatch::kStatBytes] = {0x00, 0x00, 0x22, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08};
    uint8_t singleUcp[McaPumpFaultLatch::kStatBytes]  = {0x00, 0x00, 0x22, 0x20, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00};
    assert(McaPumpFaultLatch::isDetachSignature(0x40u, singleVbus, true, 165));
    assert(McaPumpFaultLatch::isDetachSignature(0x40u, singleUcp, true, 165));
    assert(!McaPumpFaultLatch::isDetachSignature(0x40u, singleVbus, true, 2000));
    assert(!McaPumpFaultLatch::isDetachSignature(0x40u, singleUcp, true, 2000));
    assert(!McaPumpFaultLatch::isDetachSignature(0x40u, singleVbus, false, 165));
    memcpy(bad, singleVbus, sizeof(bad)); bad[2] = present;
    assert(!McaPumpFaultLatch::isDetachSignature(0x40u, bad, true, 165));
    memcpy(bad, singleUcp, sizeof(bad)); bad[2] = present;
    assert(!McaPumpFaultLatch::isDetachSignature(0x40u, bad, true, 165));
    memcpy(bad, singleVbus, sizeof(bad)); bad[6] |= 0x80; // BUS_OCP alongside VBUS_ERRORLO
    assert(!McaPumpFaultLatch::isDetachSignature(0x40u, bad, true, 165));
    memcpy(bad, singleVbus, sizeof(bad)); bad[0] |= 0x80; // BAT_OVP STAT alongside VBUS_ERRORLO
    assert(!McaPumpFaultLatch::isDetachSignature(0x40u, bad, true, 165));
    assert(l.lastStatValid && l.lastAdcValid);
    assert(l.recordHwFault(0x40u, nullptr, true, true, -1, 0, 0, 0, 4001));
    assert(l.lastFaultMs == 4001 && !l.lastIbusMa);
    assert(!l.lastStatValid && !l.lastAdcValid && !l.lastVbusMv && !l.lastVbatMv && !l.lastSysVbatMv);
    for (auto v : l.lastStat) assert(!v);
    memcpy(bad, unplug, sizeof(bad)); bad[2] = present;
    assert(!McaPumpFaultLatch::isDetachSignature(0x40u, bad, true, 341));
    memcpy(bad, unplug, sizeof(bad)); bad[2] = 0x26; // only one presence bit still set
    assert(!McaPumpFaultLatch::isDetachSignature(0x40u, bad, true, 341));
    // Any extra protection bit in STAT or FLAG rejects detach classification.
    const unsigned extraIdx[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    const uint8_t extraBit[]  = {0x02, 0x04, 0x80, 0x01, 0x10, 0x10, 0x80, 0x40, 0x40, 0x10};
    for (unsigned i = 0; i < 10; ++i) {
        memcpy(bad, unplug, sizeof(bad));
        bad[extraIdx[i]] |= extraBit[i];
        assert(!McaPumpFaultLatch::isDetachSignature(0x40u, bad, true, 341));
    }
}
static void admission() {
    Supply s;
    assert(!s.ctl.pumpStartBlock(false));
    assert(!strcmp(s.ctl.pumpStartBlock(true), "bypass"));
    s.start();
    assert(!strcmp(s.ctl.pumpStartBlock(false), "control-busy"));

    McaPumpAdmission a;
    Sm8750ChargeContract c{};
    const uint64_t t = (1ULL << 32) + 42;
    c.updated_ms = t;
    c.linked = c.connected = c.sink = c.status_valid = c.pd = 1;
    c.generation = 7; c.seq = 42; c.rdo = 0x6303843cu;
    McaProtection h{};
    h.pack[0].ok = h.pack[1].ok = true;
    h.pack[0].socPct = 90; h.pack[1].socPct = 91;
    h.pack[0].tempDeciC = 412; h.pack[1].tempDeciC = 392;
    McaReadings m{};
    m.type = PIANO_CHG_T_PPS; m.uv = 9060000;
    a.note("soc", true, false, t, c, &m, h);
    assert(a.evaluated && !strcmp(a.current, "soc") && !a.skipped.reason);
    assert(a.checked.atMs == t && a.checked.seq == 42 && a.checked.generation == 7 && a.checked.rdo == c.rdo);
    assert(a.checked.socA == 90 && a.checked.socB == 91 && a.checked.tempA == 412 && a.checked.tempB == 392);
    ++c.seq;
    a.note("hv-owned", false, true, t+1, c, &m, h);
    assert(!a.evaluated && a.skipped.atMs == t+1 && a.skipped.seq == 43 && a.skipped.busMv == 9060);

    // An active step, skipped disconnect, stale RDO on PC and incomplete reads cannot erase either record.
    a.note("active", false, false, t+2, c, &m, h);
    c.connected = 0;
    a.note("control-busy", false, true, t+3, c, &m, h);
    ++c.generation; ++c.seq; c.connected = 1; c.pd = 0;
    a.note("source", true, false, t+4, c, &m, h);
    m.type = 1; m.uv = 4953000;
    a.note("bypass", false, true, t+5, c, &m, h);
    c.pd = 1;
    a.note("contract", true, false, t+6, c, &m, h);
    m.type = PIANO_CHG_T_PD;
    a.note("soc", true, false, t+7, c, nullptr, h);
    a.note("hv-owned", false, true, t+8, c, nullptr, h);
    c.connector_event = 1;
    a.note("gauges", true, false, t+9, c, &m, h);
    c.connector_event = 0;
    a.note("hv-owned", false, true, t+60000, c, &m, h);
    assert(a.checked.atMs == t && a.skipped.atMs == t+1);

    c.updated_ms += 60001; ++c.generation; ++c.seq; c.rdo = 0x3303843cu;
    a.note("none", true, false, c.updated_ms, c, &m, h);
    assert(a.checked.generation == 9 && a.checked.rdo == c.rdo && a.checked.seq == 45);
    assert(!strcmp(a.checked.reason, "none") && a.skipped.atMs == t+1);
    m.type = PIANO_CHG_T_HVDCP3P5; c.pd = 0;
    a.note("qc-bus", true, false, c.updated_ms+1, c, &m, h);
    assert(a.checked.type == m.type && !a.checked.rdo && a.checked.atMs == c.updated_ms+1);
}
static void fixedPd12() {
    auto sendProp = [](Supply &s, uint32_t wantProp, uint32_t wantVal) {
        assert(s.ctl.due(s.now));
        bool sent = false;
        s.ctl.send(s.in, s.now, [&](const uint8_t *p, unsigned n) {
            sent = true;
            assert(n == sizeof(s.packet) && pbat_le32(p + 8) == 2);
            assert(pbat_le32(p + 12) == wantProp && pbat_le32(p + 16) == ++s.id && pbat_le32(p + 20) == wantVal);
            memcpy(s.packet, p, n);
            return 0;
        });
        assert(sent);
    };
    Supply s;
    s.follow(500);
    McaDecision d12{"hv12-ask", 1500, 0, true, false};
    d12.askHvKind = HvKind::FixedPd12;
    assert(s.ctl.offer(d12) && !strcmp(s.ctl.state(), "asking-12v"));
    sendProp(s, kPropPdFixed, 12000u);
    assert(s.reply() && !strcmp(s.ctl.state(), "settling-12v"));
    s.ctl.confirmHv(s.now);
    assert(s.ctl.hvVoltage() == 12000u && !strcmp(s.ctl.state(), "supervising-12v") && s.ctl.hvGrace(s.now));
    assert(!strcmp(s.ctl.pumpStartBlock(false), "hv-owned"));
    assert(!s.ctl.hvGrace(s.now + 6000u));
    // Withdraw / detach always lowers back to safe 5000 mV.
    s.ctl.withdraw(s.now, false, false);
    s.restore(500);
    assert(!strcmp(s.ctl.state(), "restoring-5v"));
    sendProp(s, kPropPdFixed, 5000u);
    assert(s.reply() && s.ctl.hvVoltage() == 5000u && !s.ctl.isHvOwned());

    // Firmware rejection of 12 V marks hv12Failed ONLY (not hvFailed), allowing 9 V Fixed PD fallback.
    Supply rej;
    rej.follow(500);
    assert(rej.ctl.offer(d12));
    sendProp(rej, kPropPdFixed, 12000u);
    assert(rej.reply(0, 1));
    assert(rej.ctl.isHv12Failed() && !rej.ctl.isHvFailed() && rej.ctl.hvVoltage() == 5000u);
    McaDecision d9{"hv-ask", 1600, 0, true, false};
    d9.askHvKind = HvKind::FixedPd;
    assert(rej.ctl.offer(d9) && !strcmp(rej.ctl.state(), "asking-9v"));
    sendProp(rej, kPropPdFixed, 9000u);
    assert(rej.reply() && !strcmp(rej.ctl.state(), "settling-9v"));
    rej.ctl.withdraw(rej.now, false, false);
    rej.restore(500);
    sendProp(rej, kPropPdFixed, 5000u);
    assert(rej.reply());
    rej.ctl.noteDetach();
    assert(!rej.ctl.isHv12Failed() && !rej.ctl.isHvFailed());
}
static void sourceOffer() {
    const uint64_t base = (1ull << 32) + 19;
    Sm8750ChargeContract c{};
    c.linked = c.status_valid = c.connected = c.pd = c.sink = c.unmapped = 1;
    c.last_error = SM8750_CONTRACT_RDO;
    c.updated_ms = base + 8;
    c.generation = 3; c.seq = 7; c.rdo = 0x6303843cu;
    McaPumpOffer a{5, 3, 7, c.rdo, 5000, 11000, 5000, base, true};
    assert(a.same(base+SM8750_CONTRACT_FRESH_MS,5,c));
    assert(!a.same(base+SM8750_CONTRACT_FRESH_MS+1,5,c) && !a.same(base+SM8750_CONTRACT_FRESH_MS,6,c));
    assert(!a.same(base+7,5,c));
    assert(McaInput::timely(c,base+1007) && !McaInput::timely(c,base+1008));
    McaReadings m{}; m.type = PIANO_CHG_T_PPS;
    assert(McaPumpAdmission::adapter(base+8,c,&m));
    c.notify_pending = 1;
    assert(a.same(base+100,5,c) && !McaPumpAdmission::adapter(base+100,c,&m));
    c.notify_pending = 0;
    for (unsigned field=0; field<11; ++field) {
        auto q = c;
        switch(field) {
        case 0: q.linked = 0; break;
        case 1: q.connected = 0; break;
        case 2: q.sink = 0; break;
        case 3: q.pd = 0; break;
        case 4: q.seq++; break;
        case 5: q.generation++; break;
        case 6: q.rdo++; break;
        case 7: q.status_valid = 0; break;
        case 8: q.connector_event = 1; break;
        case 9: q.quarantined = 1; break;
        case 10: q.unmapped = 0; break;
        }
        assert(!a.same(base+100,5,q));
    }
    c.unmapped = 0; c.valid = 1; c.pdos = 2; c.pdo_origin = SM8750_CONTRACT_PDO_FIRMWARE;
    a.grouped = false; a.observed = c.updated_ms;
    assert(a.same(c.updated_ms+15000,5,c) && !a.same(c.updated_ms+15001,5,c));
    c.pdo_origin = SM8750_CONTRACT_PDO_UCSI;
    assert(!a.same(c.updated_ms,5,c));
}

// Periodic I2C protection polls can land between any two MCA scalars.
static void interruptedSamples() {
    constexpr uint64_t t = (1ull << 32) + 100;
    Sm8750ChargeContract c{};
    c.linked = c.status_valid = c.connected = c.sink = 1;
    c.generation = 7; c.seq = 44; c.updated_ms = t;
    struct Frame {
        unsigned size = 280;
        uint8_t bytes[280]{};
    };
    const unsigned data[] = {9000000,491000,500,500,PIANO_CHG_T_HVDCP3P5,0,0,0,2,1,0,0,33,0,5200,1,1};
    auto request = [&](McaInput &in, unsigned i, bool observe = false) {
        Frame f;
        in.poll(c,t+10+i*3,4,[&](const uint8_t *p,unsigned n) {
            assert(n == 276);
            memcpy(f.bytes,p,16);
            pbat_put32(f.bytes+20,pbat_le32(p+16));
            pbat_put32(f.bytes+24,data[i]);
            return 0;
        },true,observe);
        assert(pbat_le32(f.bytes+20));
        return f;
    };
    auto take = [&](McaInput &in, const Sm8750ChargeContract &src, uint64_t at, bool ready,
                    unsigned drops = 4, bool stable = true) {
        PbmState b{};
        InputStatus status{};
        McaReadings m{};
        uint64_t issued = 123;
        assert(in.take(b,status,src,at,drops,stable,&m,&issued) == ready);
        assert(issued == (ready ? t+10 : 0));
        assert(b.value[PbmUsbVoltage] == (ready ? 9000000 : 0));
        assert(b.value[PbmUsbCurrent] == (ready ? 491000 : 0));
        assert(m.type == (ready ? data[4] : 0));
        if (ready) assert(m.icl == 500 && m.fv == 5200);
    };
    for (unsigned n : {15u,17u}) {
        McaInput in;
        for (unsigned i = 0; i != n; ++i) {
            auto f = request(in,i,n == 17);
            const auto at = t+10+i*3;
            Frame q[3]{};
            q[2] = f;
            if (i >= 4) {
                assert(!McaInput::onlyReplies(q,2,1));
                assert(McaInput::onlyReplies(q,2,1,&in));
                pbat_put32(q[2].bytes+20,999);
                assert(!McaInput::onlyReplies(q,2,1,&in));
                in.receive(q[2].bytes,f.size,at);
                q[2] = f;
                q[0] = f;
                pbat_put32(q[0].bytes+4,PBM_TYPE_NOTIFY);
                assert(!McaInput::onlyReplies(q,2,2,&in));
                pbat_put32(q[2].bytes+12,i == 4 ? 0x2019u : 0x2000cu);
                assert(!McaInput::onlyReplies(q,2,1,&in));
            }
            take(in,c,at,false);
            in.receive(f.bytes,f.size,at+1);
            in.receive(f.bytes,f.size,at+1); // duplicate
            if (i+1 < n) {
                take(in,c,at+2,false);
                assert(in.inReview() && !in.reviewDue());
            } else {
                assert(in.reviewDue());
                auto late = in;
                take(late,c,t+1000,false);
                assert(!late.inReview());
                take(in,c,t+999,true);
                take(in,c,t+999,false);
            }
        }
    }
    McaInput pair;
    for (unsigned i : {0u,1u}) {
        auto f = request(pair,i);
        if (i) {
            auto zero = pair;
            auto reply = f;
            pbat_put32(reply.bytes+24,0);
            zero.receive(reply.bytes,reply.size,t+15);
            take(zero,c,t+16,false);
            assert(!zero.inReview());
        }
        pair.receive(f.bytes,f.size,t+11+i*3);
    }
    {
        auto late = pair;
        take(late,c,t+999,false);
        assert(late.inReview());
        take(late,c,t+1000,false);
        assert(!late.inReview());
    }
    take(pair,c,t+15,false);
    auto limit = request(pair,2);
    for (unsigned change = 0; change < 10; ++change) {
        auto in = pair;
        auto src = c;
        switch (change) {
            case 0: ++src.seq; break;
            case 1: ++src.generation; break;
            case 2: src.notify_pending = 1; break;
            case 3: src.connector_event = 1; break;
            case 4: src.quarantined = 1; break;
            case 5: src.sink = 0; break;
            case 6: in.cancel(src); assert(in.takeInterruption()); break;
            case 7: in.reset(src); assert(!in.takeInterruption()); break;
        }
        take(in,src,t+17,false,change == 8 ? 5 : 4,change != 9);
        in.receive(limit.bytes,limit.size,t+18);
        assert(!in.inReview());
        take(in,c,t+19,false);
    }
    pbat_put32(limit.bytes+16,1);
    pair.receive(limit.bytes,limit.size,t+17);
    auto aicl = request(pair,3);
    take(pair,c,t+20,false);
    pair.receive(aicl.bytes,aicl.size,t+21);
    assert(!pair.inReview());
    take(pair,c,t+22,false);
}

static void measurements() {
    const uint64_t t = (1ull << 32) + 71;
    Sm8750ChargeContract c{};
    c.linked = c.status_valid = c.connected = c.sink = c.pd = c.unmapped = 1;
    c.rdo = 0x6303843c; c.last_error = SM8750_CONTRACT_RDO;
    c.generation = 7; c.seq = 44; c.updated_ms = t;
    McaReadings m{};
    for (int fault : {0,1,2,3,4}) {
        McaInput in;
        const uint32_t v[] = {5100000,491000,100,100,11,0,1,0,2,1,0,0,33,0,5200};
        unsigned i = 0;
        for (uint32_t val : v) {
            uint8_t reply[280]{};
            const auto at = t+2+3*i;
            in.poll(c,at,4,[&](const uint8_t *p,unsigned n) {
                assert(n == 276);
                memcpy(reply,p,16);
                pbat_put32(reply+16,fault == 1 && !i);
                pbat_put32(reply+20,pbat_le32(p+16));
                pbat_put32(reply+24,val);
                return 0;
            },true);
            in.receive(reply,sizeof reply,at+2);
            ++i;
        }
        uint64_t issued = 123;
        InputStatus status{};
        PbmState battery{};
        bool ok = in.take(battery,status,c,t+(fault == 2 ? 1000 : 999),fault == 3 ? 5 : 4,fault != 4,&m,&issued);
        assert(ok == !fault && issued == (ok ? t+2 : 0));
    }
    McaPumpBus b{};
    m.type = PIANO_CHG_T_HVDCP3_B;
    b.pair(t,m);
    assert(!b.classAt);
    b.observe(t,3,c);
    b.pair(t+2,m);
    assert(b.type == PIANO_CHG_T_HVDCP3_B && b.classAt == t+2 && b.recent(t+5002,b.classAt) && !b.recent(t+5003,b.classAt));
    m.type = PIANO_CHG_T_TYPEC;
    b.pair(0,m);
    b.pair(t+1,m);
    b.pair(t+2,m);
    assert(b.type == PIANO_CHG_T_HVDCP3_B && b.classAt == t+2);
    assert(b.current(t+1) == 0 && b.current(t+2) == 491000 && b.voltage(t+2) == t+2);
    assert(b.voltage(t+5002) && !b.voltage(t+5003) && b.current(t+5002) && !b.current(t+5003));
    b.written(t+4,kPropIcl);
    assert(b.type == PIANO_CHG_T_HVDCP3_B && b.classAt == t+2 && !b.currentAt);
    b.pair(t+4,m);
    assert(b.type == PIANO_CHG_T_TYPEC && b.classAt == t+4);
    assert(!b.current(t+4) && b.voltage(t+4) == t+4);
    b.pair(t+5,m);
    assert(b.current(t+5));
    b.written(t+6,kPropFcc);
    b.pair(t+5,m);
    assert(!b.current(t+6));
    b.pair(t+7,m);
    assert(b.current(t+7));
    for (auto prop : {kPropPps,kPropQcPulse}) {
        b.written(t+8,prop);
        b.pair(t+8,m);
        assert(!b.voltage(t+8) && !b.current(t+8));
        b.reading = true;
        b.direct(t+8,true,8300000);
        ++c.seq;
        b.observe(t+8,3,c);
        b.pair(t+8,m);
        assert(b.voltage(t+8) == t+8 && b.mv == 8300 && !b.current(t+8));
        b.written(t+8,prop);
        assert(!b.voltage(t+8));
        b.reading = true;
        b.direct(t+9,false,8320000);
        assert(!b.voltage(t+9));
        b.direct(t+10,true,8320000);
        assert(!b.voltage(t+10));
        b.pair(t+11,m);
        assert(b.voltage(t+11) == t+11 && b.current(t+11));
        b.reading = true;
        b.direct(t+12,true,8420000);
        b.pair(t+11,m);
        assert(b.mv == 8420 && b.classAt == t+11);
    }
    for (int edge = 0; edge < 9; ++edge) {
        auto x = c;
        if (edge == 0) ++x.generation;
        if (edge == 1) x.sink = 0;
        if (edge == 2) x.connected = 0;
        if (edge == 3) x.pd = 0;
        if (edge == 4) x.quarantined = 1;
        if (edge == 5) x.connector_event = 1;
        if (edge == 6) x.status_valid = 0;
        if (edge == 7) ++x.rdo;
        b.observe(t+14,3,c);
        b.pair(t+14,m);
        b.reading = true;
        b.observe(t+15,edge == 8 ? 4 : 3,x);
        b.observe(t+16,3,c);
        b.direct(t+17,true,8320000);
        assert(!b.voltage(t+17) && !b.current(t+17) && !b.type && !b.classAt);
    }
    // The wire owner filters the old response even if the property is reissued.
    Supply s;
    s.now = t;
    auto send = [&] {
        assert(s.ctl.startPumpOp(kPropVbus,0,false));
        s.ctl.send(s.in,s.now,[&](const uint8_t *p, unsigned n) {
            assert(n == sizeof s.packet && pbat_le32(p+12) == kPropVbus && pbat_le32(p+16) == ++s.id);
            memcpy(s.packet,p,n);
            return 0;
        });
    };
    uint32_t prop, val;
    uint64_t at;
    bool wr, ok;
    send();
    s.now += 1000;
    s.ctl.expire(s.now,false);
    assert(s.ctl.takePumpOpDone(prop,val,wr,ok,at) && !ok);
    s.in.reset(c);
    assert(!s.reply(8300000,0,1));
    send();
    assert(!s.reply(8300000,0,1) && s.ctl.waiting());
    assert(s.reply(5000000) && s.ctl.takePumpOpDone(prop,val,wr,ok,at));
    assert(ok && !wr && val == 5000000 && prop == kPropVbus && at == s.now);
}

static void pumpDelivery() {
    Supply s;
    auto send = [&](bool write) {
        assert(!s.ctl.pumpUnresolved());
        assert(s.ctl.startPumpOp(write ? kPropFcc : kPropVbus,write ? 1000 : 0,write));
        s.ctl.send(s.in,s.now,[&](const uint8_t *p, unsigned n) {
            assert(n == sizeof s.packet && pbat_le32(p+16) == ++s.id);
            memcpy(s.packet,p,n);
            return 0;
        });
        assert(s.ctl.waiting() && s.ctl.pumpUnresolved() == write);
    };
    auto take = [&](bool write, bool success, bool uncertain) {
        uint32_t prop, val;
        uint64_t at;
        bool wr, ok, unknown = !uncertain;
        assert(!s.ctl.waiting() && s.ctl.pumpUnresolved() == write);
        assert(!s.ctl.startPumpOp(kPropIcl,0,true));
        assert(s.ctl.takePumpOpDone(prop,val,wr,ok,at,nullptr,nullptr,&unknown));
        assert(prop == (write ? kPropFcc : kPropVbus) && val == (write ? 1000u : 0u));
        assert(wr == write && ok == success && unknown == uncertain && at == s.now);
        assert(!s.ctl.pumpUnresolved() && !s.ctl.takePumpOpDone(prop,val,wr,ok,at));
    };
    send(true);
    s.now += 2999;
    s.ctl.expire(s.now,true);
    assert(s.ctl.waiting());
    s.ctl.expire(++s.now,true);
    take(true,false,true);
    send(true);
    assert(!s.reply(0,0,s.id-1) && !s.reply(0,0,s.id,1));
    assert(s.ctl.waiting() && s.reply(0,5));
    take(true,false,false);
    send(true);
    assert(s.reply());
    take(true,true,false);
    assert(!s.reply());
    send(true);
    s.now += 2999;
    assert(s.reply());
    take(true,false,true);
    send(true);
    s.ctl.cancelPump(++s.now);
    take(true,false,false);
    send(false);
    s.now += 1000;
    s.ctl.expire(s.now,false);
    take(false,false,false);
}

static void sleepHandoverPolicy() {
    auto mkContract = [](bool pd) {
        Sm8750ChargeContract c{};
        c.linked = c.connected = c.sink = c.status_valid = 1;
        c.pd = pd ? 1 : 0;
        c.generation = 1;
        return c;
    };
    auto mkReadings = [](uint32_t type, int32_t tbat = 30) {
        McaReadings m{};
        m.type = type;
        m.enable = 1;
        m.status = 1;
        m.tbat = tbat;
        m.fv = 5200;
        return m;
    };
    auto mkHealth = [](int32_t tdc = 300, uint16_t st = 0) {
        McaProtection h{};
        h.pumpOff = true;
        for (unsigned i = 0; i < 2; ++i) {
            h.pack[i].ok = true;
            h.pack[i].tempDeciC = tdc;
            h.pack[i].voltageMv = 3900;
            h.pack[i].socPct = 45;
            h.pack[i].status = st;
            h.alertsClear[i] = true;
            h.connectorCool[i] = true;
        }
        return h;
    };
    auto sendOp = [](Supply &s, uint32_t &prop, uint32_t &val) {
        assert(s.ctl.due(s.now));
        s.ctl.send(s.in, s.now, [&](const uint8_t *p, unsigned n) {
            assert(n == sizeof(s.packet));
            prop = pbat_le32(p + 12);
            val = pbat_le32(p + 20);
            ++s.id;
            memcpy(s.packet, p, n);
            return 0;
        });
    };

    // 1. Source classification: PD 5V/3A (mapped & unmapped), DCP, QC3, QC2, CDP/Type-C, SDP.
    auto pdC = mkContract(true);
    pdC.valid = 1; pdC.pdo_origin = SM8750_CONTRACT_PDO_FIRMWARE; pdC.pdos = 1;
    pdC.source_pdo[0] = ((5000u / 50u) << 10) | (3000u / 10u);
    assert(extractFixed5vMa(pdC, nullptr) == 3000u);
    auto pdM = mkReadings(PIANO_CHG_T_PPS);
    auto h = mkHealth();
    auto t = computeSleepHandover(pdC, &pdM, &h, 3000u, true, false, false, false, false, false, false, false, false);
    assert(t.allowCharge && !t.faultWithdraw && t.iclMa == 3000u && t.fccMa == 3000u);
    // A 5 V / 1 A PD supply is already at its ceiling after sleep. A
    // fresh zero FCC vote must still allow thermal bypass to end.
    {
        Supply s;
        McaPolicy policy;
        UsbcPanState port{};
        port.subscribed = 1;
        auto c = pdC;
        c.initialized = 1;
        c.enabled = 0xd8050000;
        c.status_flags = 11u << 16;
        c.source_pdo[0] = piano_contract_firmware_pdo_word(5000, 5000, 1000);
        c.rdo = (1u << 28) | (100u << 10) | 100u;
        c.protocol = SM8750_CONTRACT_FIXED;
        c.object = 1;
        c.mv = 5000;
        c.ma = c.source_ma = 1000;
        auto m = pdM;
        m.uv = 5000000;
        m.icl = m.aicl = 1000;
        m.ua = 600000;
        auto packs = h;
        auto plan = computeSleepHandover(c, &m, &packs, extractFixed5vMa(c, nullptr),
                                         true, false, false, false, false, false, false, false, false);
        assert(plan.allowCharge && plan.fccMa == 1000 && plan.iclMa == 1000);
        s.ctl.beginSleepHandover(plan, s.now);
        auto ack = [&](uint32_t property, uint32_t value) {
            uint32_t prop, val;
            sendOp(s, prop, val);
            assert(prop == property && val == value && s.reply(value));
        };
        ack(kPropFcc, 1000);
        ack(kPropIcl, 1000);
        assert(s.ctl.sleepHandedOver());
        s.ctl.noteWake();
        assert(s.ctl.expected() == 1000 && s.ctl.fccCurrent() == 1000);
        auto review = [&](int temp) {
            packs.pack[0].tempDeciC = temp;
            s.now += 2000;
            c.updated_ms = s.now;
            ++c.seq;
            return policy.evaluate(c, port, m, packs, s.now, s.ctl.expected(), 0, false,
                                   nullptr, false, false, false, HvKind::None, false, s.ctl.isBypassOwned());
        };
        auto hot = review(460);
        assert(hot.thermalBypass() && s.ctl.offer(hot));
        ack(kPropChgEnable, 0);
        m.enable = 0;
        m.status = 6;
        auto cool = review(430);
        assert(cool.safe && !cool.wantBypass && !cool.fcc && !cool.next && !cool.buckOffered);
        assert(s.ctl.offer(cool));
        ack(kPropChgEnable, 1);
        assert(!s.ctl.isBypassOwned() && s.ctl.fccCurrent() == 1000);
    }
    // A fresh sleep snapshot can precede the next active policy review.
    auto reduced = pdM;
    reduced.fv = 4520;
    auto high = h;
    high.pack[1].voltageMv = 4031;
    t = computeSleepHandover(pdC, &reduced, &high, 3000u, true, false, false, false, false, false, false, false, false);
    assert(!t.allowCharge && !t.faultWithdraw && !strcmp(t.reason, "sleep-thermal-bypass"));
    high.pack[1].voltageMv = 4081;
    t = computeSleepHandover(pdC, &reduced, &high, 3000u, true, false, false, false, false, false, false, false, false);
    assert(!t.allowCharge && t.faultWithdraw);
    // Unmapped OS4 PD list extraction.
    Sm8750ChargeContract unm = mkContract(true);
    unm.unmapped = 1;
    const uint32_t rows[7][3] = {{5000, 11000, 4100}, {5000, 5000, 3000}};
    assert(extractFixed5vMa(unm, rows) == 3000u);
    // Unknown 5 V PDO rating falls back conservatively to 1500 mA.
    t = computeSleepHandover(pdC, &pdM, &h, 0u, true, false, false, false, false, false, false, false, false);
    assert(t.allowCharge && !t.faultWithdraw && t.iclMa == 1500u && t.fccMa == 1500u);
    // DCP/OCP, QC3, QC2, CDP/Type-C, SDP.
    auto nonPd = mkContract(false);
    auto dcp = mkReadings(PIANO_CHG_T_DCP);
    t = computeSleepHandover(nonPd, &dcp, &h, 0, true, false, false, false, false, false, false, false, false);
    assert(t.allowCharge && !t.faultWithdraw && t.iclMa == 2000u && t.fccMa == 2000u);
    auto qc3 = mkReadings(PIANO_CHG_T_HVDCP3P5);
    t = computeSleepHandover(nonPd, &qc3, &h, 0, true, false, false, false, false, false, false, false, false);
    assert(t.allowCharge && !t.faultWithdraw && t.iclMa == 1500u && t.fccMa == 1500u);
    auto qc2 = mkReadings(PIANO_CHG_T_HVDCP);
    t = computeSleepHandover(nonPd, &qc2, &h, 0, true, false, false, false, false, false, false, false, false);
    assert(t.allowCharge && !t.faultWithdraw && t.iclMa == 1200u && t.fccMa == 1200u);
    auto cdp = mkReadings(PIANO_CHG_T_CDP);
    t = computeSleepHandover(nonPd, &cdp, &h, 0, true, false, false, false, false, false, false, false, false);
    assert(t.allowCharge && !t.faultWithdraw && t.iclMa == 1500u && t.fccMa == 1500u);
    auto sdp = mkReadings(PIANO_CHG_T_SDP);
    t = computeSleepHandover(nonPd, &sdp, &h, 0, true, false, false, false, false, false, false, false, false);
    assert(t.allowCharge && !t.faultWithdraw && t.iclMa == 500u && t.fccMa == 500u);

    // 2. Warm band (42..44.9 C) tapers FCC to 1500 mA; out-of-range JEITA & CHLS 80% enter bypass (0x2003=0).
    auto warmH = mkHealth(430);
    auto warmM = mkReadings(PIANO_CHG_T_PPS, 43);
    t = computeSleepHandover(pdC, &warmM, &warmH, 3000u, true, false, false, false, false, false, false, false, false);
    assert(t.allowCharge && !t.faultWithdraw && t.iclMa == 3000u && t.fccMa == 1500u);
    auto hotH = mkHealth(460);
    t = computeSleepHandover(pdC, &pdM, &hotH, 3000u, true, false, false, false, false, false, false, false, false);
    assert(!t.allowCharge && !t.faultWithdraw && t.iclMa == 1500u && t.fccMa == 500u);
    // CHLS 80% limit reached on PD and on PC USB (SDP capped at 500 mA).
    t = computeSleepHandover(pdC, &pdM, &h, 3000u, true, false, false, false, true, false, false, false, false);
    assert(!t.allowCharge && !t.faultWithdraw && t.iclMa == 1500u && t.fccMa == 500u);
    t = computeSleepHandover(nonPd, &sdp, &h, 0, true, false, false, false, true, false, false, false, false);
    assert(!t.allowCharge && !t.faultWithdraw && t.iclMa == 500u && t.fccMa == 500u);
    // If bypass failed, CHLS/thermal fails closed to withdraw().
    t = computeSleepHandover(pdC, &pdM, &h, 3000u, true, false, false, false, true, false, false, false, true);
    assert(!t.allowCharge && t.faultWithdraw && t.iclMa == 100u && t.fccMa == 500u);

    // 3. Safety vetoes fail closed to 5 V / 500 mA FCC / 100 mA ICL.
    auto emergH = mkHealth(520);
    assert(computeSleepHandover(pdC, &pdM, &emergH, 3000u, true, false, false, false, false, false, false, false, false).faultWithdraw);
    auto connHot = mkHealth(); connHot.connectorCool[0] = false;
    assert(computeSleepHandover(pdC, &pdM, &connHot, 3000u, true, false, false, false, false, false, false, false, false).faultWithdraw);
    auto wetM = pdM; wetM.wet = 1;
    assert(computeSleepHandover(pdC, &wetM, &h, 3000u, true, false, false, false, false, false, false, false, false).faultWithdraw);
    assert(computeSleepHandover(pdC, &pdM, &h, 3000u, true, true, false, false, false, false, false, false, false).faultWithdraw);
    assert(computeSleepHandover(pdC, nullptr, &h, 3000u, true, false, false, false, false, false, false, false, false).faultWithdraw);
    auto off = pdC; off.connected = 0;
    assert(computeSleepHandover(off, &pdM, &h, 3000u, true, false, false, false, false, false, false, false, false).faultWithdraw);

    // 4. McaControl handover from 9 V PPS strictly orders LowerHv (5000 mV) -> SleepFcc (3000) -> SleepIcl (3000).
    {
        Supply s;
        uint32_t prop = 0, val = 0;
        s.follow(500);
        McaDecision ask{"pps-ask"}; ask.safe = true; ask.askHvKind = HvKind::Pps; ask.ppsWord = encodePpsWord(9000u, 3000u);
        assert(s.ctl.offer(ask));
        sendOp(s, prop, val); assert(prop == kPropPps && val == ask.ppsWord); s.reply(ask.ppsWord);
        s.ctl.confirmHv(s.now);
        assert(s.ctl.isHvOwned() && s.ctl.hvVoltage() == 9000u);
        McaSleepTarget target{true, false, 3000u, 3000u, "sleep-pd-5v"};
        s.ctl.beginSleepHandover(target, s.now, false);
        assert(s.ctl.isSleepHandover());
        assert(s.ctl.allowSleepWrite(kPropPdFixed, 5000u));
        assert(s.ctl.allowSleepWrite(kPropFcc, 3000u));
        assert(s.ctl.allowSleepWrite(kPropIcl, 3000u));
        assert(!s.ctl.allowSleepWrite(kPropIcl, 100u));
        assert(!s.ctl.allowSleepWrite(kPropPdFixed, 9000u));
        sendOp(s, prop, val); assert(prop == kPropPdFixed && val == 5000u); s.reply(5000u);
        sendOp(s, prop, val); assert(prop == kPropFcc && val == 3000u); s.reply(3000u);
        sendOp(s, prop, val); assert(prop == kPropIcl && val == 3000u); s.reply(3000u);
        assert(s.ctl.sleepHandedOver() && !s.ctl.isSleepHandover() && !s.ctl.dirty());
        assert(s.ctl.expected() == 3000u && s.ctl.fccCurrent() == 3000u && !s.ctl.isHvOwned());
        // Wake in CP mode keeps 3000 mA until pump takes over; wake in Buck-only lowers to re-ask 9 V PPS.
        s.ctl.noteWake(false);
        assert(s.ctl.dirty() && s.ctl.expected() == 3000u && !s.ctl.busy());
        s.ctl.beginSleepHandover(target, s.now, true);
        sendOp(s, prop, val); assert(prop == kPropFcc && val == 3000u); s.reply(3000u);
        sendOp(s, prop, val); assert(prop == kPropIcl && val == 3000u); s.reply(3000u);
        assert(s.ctl.sleepHandedOver() && !s.ctl.dirty());
        s.ctl.noteWake(true);
        assert(s.ctl.dirty() && s.ctl.recovering() && s.ctl.targetProp() == kPropIcl && s.ctl.target() == 100u);
    }

    // 5. CHLS 80% sleep handover from 9 V Fixed: LowerHv -> SleepFcc(500) -> SleepChg(0) -> SleepIcl(1500).
    {
        Supply s;
        uint32_t prop = 0, val = 0;
        s.follow(500);
        McaDecision ask{"hv-ask"}; ask.safe = true; ask.askHvKind = HvKind::FixedPd;
        assert(s.ctl.offer(ask));
        sendOp(s, prop, val); assert(prop == kPropPdFixed && val == 9000u); s.reply(9000u);
        s.ctl.confirmHv(s.now);
        McaSleepTarget bypass{false, false, 1500u, 500u, "sleep-limit-bypass"};
        s.ctl.beginSleepHandover(bypass, s.now, false);
        sendOp(s, prop, val); assert(prop == kPropPdFixed && val == 5000u); s.reply(5000u);
        sendOp(s, prop, val); assert(prop == kPropFcc && val == 500u); s.reply(500u);
        sendOp(s, prop, val); assert(prop == kPropChgEnable && val == 0u); s.reply(0u);
        assert(s.ctl.dirty() && s.ctl.isBypassOwned());
        sendOp(s, prop, val); assert(prop == kPropIcl && val == 1500u); s.reply(1500u);
        assert(s.ctl.sleepHandedOver() && !s.ctl.dirty());
        s.ctl.noteWake(false);
        assert(s.ctl.isBypassOwned() && s.ctl.dirty());
    }

    // A refused bypass from idle must never leave ICL above the floor.
    const McaSleepTarget hold{false, false, 1500, 500, "sleep-thermal-bypass"};
    for (bool rejectChg : {true, false}) {
        Supply s;
        uint32_t prop, val;
        s.ctl.beginSleepHandover(hold, s.now);
        sendOp(s, prop, val); assert(prop == kPropFcc && val == 500 && s.reply());
        sendOp(s, prop, val); assert(prop == kPropChgEnable && !val && s.reply(0, rejectChg));
        if (!rejectChg) {
            assert(s.ctl.dirty() && s.ctl.isBypassOwned());
            sendOp(s, prop, val); assert(prop == kPropIcl && val == 1500 && s.reply(0, 1));
            assert(s.ctl.dirty() && s.ctl.recovering());
            sendOp(s, prop, val); assert(prop == kPropChgEnable && val == 1 && s.reply());
        }
        assert(s.ctl.sleepFaulted() && !s.ctl.busy() && !s.ctl.dirty() && s.ctl.expected() == 100);
        if (rejectChg) s.ctl.noteDetach();
        else s.ctl.resetAttach();
        assert(!s.ctl.sleepFaulted() && s.ctl.syncFloor(s.now));
    }
    // Acknowledged FCC and a possibly delivered ICL need rollback on abort.
    for (bool possible : {false, true}) {
        Supply s;
        uint32_t prop, val;
        s.ctl.beginSleepHandover({true, false, 3000, 3000, "sleep-pd-5v"}, s.now);
        sendOp(s, prop, val); assert(prop == kPropFcc && val == 3000 && s.reply());
        assert(s.ctl.dirty() && s.ctl.fccCurrent() == 3000);
        sendOp(s, prop, val); assert(prop == kPropIcl && val == 3000);
        s.ctl.abortSleepHandover(s.now, possible, false);
        if (possible) s.restore(3000);
        assert(s.ctl.dirty() && s.ctl.recovering());
        sendOp(s, prop, val); assert(prop == kPropFcc && val == 500 && s.reply());
        assert(s.ctl.sleepFaulted() && !s.ctl.dirty() && !s.ctl.busy() && s.ctl.expected() == 100);
    }
    // The awake Raise can be ACKed during sleep without Verify. On a
    // SleepIcl timeout any of the three host votes may still be on the wire.
    struct Votes { unsigned verified, pending, actual; };
    for (auto votes : {Votes{100, 500, 500}, Votes{100, 500, 3000},
                       Votes{1000, 1200, 1000}, Votes{1000, 1200, 1500}}) {
        Supply s;
        uint32_t prop, val;
        if (votes.verified > 100) s.follow(votes.verified);
        s.start(votes.pending);
        s.ctl.beginSleepHandover({true, false, 3000, 3000, "sleep-pd-5v"}, s.now);
        assert(s.reply());
        sendOp(s, prop, val); assert(prop == kPropFcc && val == 3000 && s.reply());
        assert(s.issue(3000));
        s.now += 3000;
        s.ctl.expire(s.now, true);
        assert(s.ctl.sleepFaulted() && s.ctl.dirty() && s.issue(0) && s.reply(votes.actual));
        if (votes.actual == 1500) {
            // An unrelated firmware vote is still outside our ownership.
            assert(!s.ctl.due(s.now) && s.ctl.due(s.now + 2000));
            s.now += 2000;
            assert(s.issue(0) && s.reply(votes.pending));
        }
        assert(s.ctl.due(s.now) && s.ctl.writing() && s.ctl.target() == 100);
        assert(s.issue(100) && s.reply() && s.issue(0) && s.reply(100));
        sendOp(s, prop, val); assert(prop == kPropFcc && val == 500 && s.reply());
        assert(!s.ctl.dirty() && !s.ctl.busy() && s.ctl.expected() == 100);
    }
    // Only a ticket that passed the transport check can still produce an
    // ACK. Preserve its obligation through fault withdrawal and late reply.
    for (bool possible : {false, true}) {
        Supply s;
        s.start(500);
        s.ctl.beginSleepHandover({false, true, 100, 500, "sleep-fault"}, s.now, false, possible);
        assert(s.ctl.unanswered() == possible && s.ctl.dirty() == possible);
        if (possible) {
            assert(!s.ctl.finishSleepRollback() && s.reply());
            s.restore(500);
        }
        assert(!s.ctl.unanswered() && s.ctl.finishSleepRollback() && !s.ctl.sleepFaulted());
    }
    // Wake can land before SleepFcc, between FCC and SleepChg, or just
    // before SleepIcl. Roll back only the writes that actually completed.
    for (unsigned completed : {0u, 1u, 2u}) {
        Supply s;
        uint32_t prop, val;
        s.ctl.beginSleepHandover({false, false, 1500, 500, "sleep-thermal-bypass"}, s.now);
        if (completed >= 1) { sendOp(s, prop, val); assert(prop == kPropFcc && val == 500 && s.reply()); }
        if (completed == 2) { sendOp(s, prop, val); assert(prop == kPropChgEnable && !val && s.reply()); }
        assert(!s.ctl.waiting() && s.ctl.due(s.now));
        s.ctl.noteWake();
        if (completed == 2) {
            sendOp(s, prop, val); assert(prop == kPropChgEnable && val == 1 && s.reply());
        }
        assert(!s.ctl.busy() && !s.ctl.dirty() && !s.ctl.sleepFaulted());
    }
    {
        Supply s;
        uint32_t prop, val;
        s.ctl.beginSleepHandover({true, false, 2000, 2000, "sleep-dcp-5v"}, s.now);
        sendOp(s, prop, val); assert(prop == kPropFcc && val == 2000 && s.reply());
        assert(!s.ctl.waiting() && s.ctl.targetProp() == kPropIcl);
        s.ctl.noteWake();
        sendOp(s, prop, val); assert(prop == kPropFcc && val == 500 && s.reply());
        assert(!s.ctl.busy() && !s.ctl.dirty() && s.ctl.expected() == 100);
    }
    // Even a valid replacement must not take over a retired sleep write
    // or the recovery it started. Keep the original request ID and vote.
    for (bool pending : {false, true}) {
        Supply s;
        uint32_t prop, val;
        s.ctl.beginSleepHandover({true, false, 3000, 3000, "sleep-pd-5v"}, s.now);
        sendOp(s, prop, val); assert(prop == kPropFcc && val == 3000 && s.reply());
        assert(s.issue(3000));
        s.ctl.noteWake();
        if (!pending) assert(s.reply() && s.issue(0));
        s.ctl.beginSleepHandover(hold, s.now, false, pending);
        assert(s.ctl.sleepFaulted() && !s.ctl.isSleepHandover() && s.ctl.request() == s.id);
        if (pending) assert(s.reply() && s.ctl.expected() == 3000 && s.issue(0));
        assert(s.reply(3000) && s.issue(100) && s.reply() && s.issue(0) && s.reply(100));
        sendOp(s, prop, val); assert(prop == kPropFcc && val == 500 && s.reply());
        assert(s.ctl.finishSleepRollback() && !s.ctl.dirty() && !s.ctl.busy());
    }
    // Buck sleep can time out at 2500 ms, before the 3000 ms wire timeout.
    // After wake the pending write still needs rollback, but no sleep latch.
    for (bool detach : {false, true}) {
        Supply s;
        uint32_t prop, val;
        s.ctl.beginSleepHandover({true, false, 2000, 2000, "sleep-dcp-5v"}, s.now);
        sendOp(s, prop, val); assert(prop == kPropFcc && val == 2000 && s.reply());
        assert(s.issue(2000));
        s.now += 2500;
        s.ctl.noteWake();
        assert(s.ctl.waiting() && !s.ctl.isSleepHandover());
        s.now += 500;
        s.ctl.expire(s.now, true);
        s.restore(2000);
        sendOp(s, prop, val); assert(prop == kPropFcc && val == 500 && s.reply());
        if (detach) { s.ctl.noteDetach(); s.ctl.resetAttach(); }
        assert(!s.ctl.dirty() && !s.ctl.busy() && s.ctl.syncFloor(s.now));
        assert(!s.ctl.sleepFaulted() && s.issue(0) && s.reply(1500));
        assert(s.issue(100) && s.reply() && s.issue(0) && s.reply(100));
    }
    // 6. Failure during sleep handover fails closed to withdraw() (100 mA).
    {
        Supply s;
        uint32_t prop = 0, val = 0;
        s.ctl.beginSleepHandover({true, false, 3000u, 3000u, "sleep-pd-5v"}, s.now, true);
        sendOp(s, prop, val); assert(prop == kPropFcc && val == 3000u);
        s.ctl.expire(s.now + 3001u, false);
        assert(s.ctl.sleepFaulted() && !s.ctl.isSleepHandover());
    }
    // 7. Fault-withdraw while dirty marks sleepFaulted so worker clears pendingSleep after withdraw completes.
    {
        Supply s;
        assert(s.ctl.offer({"step", 3000u, 500u, true}));
        uint32_t prop = 0, val = 0;
        sendOp(s, prop, val); s.reply(500u);
        sendOp(s, prop, val); s.reply(500u);
        assert(s.ctl.dirty() && !s.ctl.busy());
        s.ctl.beginSleepHandover({false, true, 100u, 500u, "sleep-fault"}, s.now, false);
        assert(s.ctl.sleepFaulted() && !s.ctl.isSleepHandover() && s.ctl.recovering());
    }
    // 8. Mid-handover veto (lostSink / !cool) via abortSleepHandover() clears sleepActive so
    //    LowerHv completion never re-enters SleepFcc/SleepIcl/SleepChg and finishes straight to Idle.
    {
        Supply s;
        uint32_t prop = 0, val = 0;
        assert(s.ctl.offer({"step", 3000u, 500u, true}));
        sendOp(s, prop, val); s.reply(500u);
        sendOp(s, prop, val); s.reply(500u);
        McaDecision ask{"pps-ask"};
        ask.safe = true; ask.askHvKind = HvKind::Pps; ask.ppsWord = encodePpsWord(9000u, 3000u);
        assert(s.ctl.offer(ask));
        sendOp(s, prop, val); s.reply(ask.ppsWord);
        s.ctl.confirmHv(s.now);
        assert(s.ctl.isHvOwned());
        s.ctl.beginSleepHandover({true, false, 3000u, 3000u, "sleep-pd-5v"}, s.now, true);
        assert(s.ctl.isSleepHandover() && s.ctl.targetProp() == kPropPdFixed);
        s.ctl.abortSleepHandover(s.now, false, true);
        assert(!s.ctl.isSleepHandover() && s.ctl.sleepFaulted() && s.ctl.sleepPlan().faultWithdraw);
        // Drain recovery to Idle; must never emit SleepFcc/SleepIcl/SleepChg (3000 mA).
        for (unsigned i = 0; i < 6 && (s.ctl.dirty() || s.ctl.busy()); ++i) {
            sendOp(s, prop, val);
            assert(!(prop == kPropIcl && val == 3000u) && !(prop == kPropFcc && val == 3000u));
            s.reply(prop == kPropIcl ? 100u : val);
            if (prop == kPropIcl && !s.ctl.waiting()) {
                // Verify/Confirm readback when Inspect/Lower asks ICL=100.
                if (s.ctl.busy()) { sendOp(s, prop, val); s.reply(100u); }
            }
        }
        assert(!s.ctl.dirty() && !s.ctl.busy() && !s.ctl.isSleepHandover() && s.ctl.sleepFaulted());
        assert(s.ctl.expected() == 100u && !s.ctl.isHvOwned());
    }
}

int main() { interruptedSamples(); pumpDelivery(); measurements(); sourceOffer(); standby(); stages(); floorSync(); rollback(); boundaries(); rejected(); gate(); bypass(); boardConfig(); pumpFaultLatch(); admission(); fixedPd12(); sleepHandoverPolicy(); }
