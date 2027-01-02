// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "PenChargeArbiter.h"
#include <assert.h>
#include <initializer_list>
#include <stdio.h>

using namespace pianopencharger;
using namespace pencharge;
using P = Phase;

// Synthetic tick counts chosen to exercise distinct boundaries, not hardware limits.
constexpr PenTiming ticks{5, 3, 7, 4, 6};
constexpr auto pen = "piano-pen-charger=1";
constexpr auto power = "piano-power-policy=1";

struct Simulation {
    PenChargeArbiter arb{ticks};
    PenSample s;
    uint64_t now = 0;

    Simulation()
    {
        s.policy.argument(pen);
        s.policy.argument(power);
        s.piano = s.activePolicy = s.awake = s.lidOpen = true;
        s.sensorsValid = s.busOk = s.irqCleared = s.powerKnown = true;
        s.generation = 1;
        s.dock = Dock::Attached;
        s.gate = Gate::Normal;
    }

    void expect(P next, uint64_t delta = 1)
    {
        assert(delta <= UINT64_MAX - now);
        now += delta;
        auto actual = arb.step(now, s);
        if (actual != next) fprintf(stderr, "tick %llu expected %d got %d\n",
                                    (unsigned long long)now, int(next), int(actual));
        assert(actual == next);
        assert(arb.state() == next);
        assert(arb.txPermitted() == (next == P::Active));
        assert(arb.ownsPower() == (next != P::Idle && next != P::Latched));
        s.enableAck = s.offAck = s.heartbeat = s.reset = false;
    }

    void reach(P target)
    {
        expect(P::Isolating);
        if (target == P::Isolating) return;
        s.gate = Gate::Isolated;
        expect(P::Settling);
        if (target == P::Settling) return;
        expect(P::Settling, ticks.settle - 1);
        expect(P::Enabling);
        if (target == P::Enabling) return;
        s.replyTo = arb.issuedAt();
        s.enableAck = true;
        expect(P::Active);
        if (target == P::Active) return;
        s.activePolicy = false;
        expect(P::Stopping);
        if (target == P::Stopping) return;
        confirmOff();
        if (target == P::Discharging) return;
        discharge();
        assert(target == P::Restoring);
    }

    void confirmOff()
    {
        s.gate = Gate::Isolated;
        s.noPendingEnable = s.offAck = true;
        s.replyTo = arb.issuedAt();
        expect(P::Discharging);
    }

    void discharge()
    {
        s.adcValid = s.boostSafe = s.externalSafe = true;
        expect(P::Discharging, ticks.discharge + 1); // first safe sample
        expect(P::Discharging, ticks.discharge - 1);
        expect(P::Restoring);
    }

    void finish(P end)
    {
        confirmOff();
        discharge();
        s.gate = Gate::Normal;
        expect(end);
    }
};

static void admission()
{
    PenChargeArbiter disabled{ticks};
    for (unsigned i = 0; i < 100; ++i)
        assert(disabled.step(i, {}) == P::Idle && !disabled.ownsPower());
    for (auto bad : {"", "piano-pen-charger", "piano-pen-charger=0", "piano-pen-charger=01",
                     "piano-pen-charger=1a", "piano-pen-charger=", "piano-pen-chargerX=1",
                     "piano-power-policy=observe", "piano-power-policy", "piano-power-policy=1="}) {
        for (auto only : {pen, power}) {
            Simulation m;
            m.s.policy = {};
            m.s.policy.argument(only);
            m.s.policy.argument(bad);
            m.expect(P::Idle);
        }
    }
    for (auto duplicate : {pen, power, "piano-pen-charger=0", "piano-power-policy=observe"}) {
        Simulation m;
        m.s.policy.argument(duplicate);
        m.expect(P::Idle);
    }
    for (auto field : {&PenTiming::ack, &PenTiming::settle, &PenTiming::heartbeat,
                       &PenTiming::discharge, &PenTiming::cooldown}) {
        auto invalid = ticks;
        invalid.*field = 0;
        PenChargeArbiter arb{invalid};
        assert(arb.step(0, Simulation{}.s) == P::Idle);
    }
}

using Injection = void (*)(PenSample &);
static void preemption()
{
    const Injection veto[] = {
        [](PenSample &s) { s.piano = false; }, [](PenSample &s) { s.activePolicy = false; },
        [](PenSample &s) { s.policy = {}; }, [](PenSample &s) { s.awake = false; },
        [](PenSample &s) { s.lidOpen = false; }, [](PenSample &s) { s.dock = Dock::Detached; },
        [](PenSample &s) { s.dock = Dock::Unknown; }, [](PenSample &s) { s.generation = 0; },
        [](PenSample &s) { s.pump = true; }, [](PenSample &s) { s.otg = true; },
        [](PenSample &s) { s.highVoltage = true; }, [](PenSample &s) { s.cable = true; },
        [](PenSample &s) { s.watchdogBusy = true; }
    };
    const Injection faults[] = {
        [](PenSample &s) { s.busOk = false; }, [](PenSample &s) { s.sensorsValid = false; },
        [](PenSample &s) { s.powerKnown = false; }, [](PenSample &s) { s.irqCleared = false; },
        [](PenSample &s) { s.hot = true; }, [](PenSample &s) { s.overCurrent = true; },
        [](PenSample &s) { s.overVoltage = true; }, [](PenSample &s) { s.irq = kIrqFod; },
        [](PenSample &s) { s.irq = kIrqCepTimeout; }, [](PenSample &s) { s.irq = kIrqEpt; },
        [](PenSample &s) { s.gate = Gate::Unknown; }
    };
    for (P p : {P::Idle, P::Isolating, P::Settling, P::Enabling, P::Active}) {
        auto check = [p](Injection inject, bool latch) {
            Simulation m;
            if (p != P::Idle) m.reach(p);
            auto good = m.s;
            inject(m.s);
            m.s.replyTo = m.arb.issuedAt();
            m.s.enableAck = p == P::Enabling;
            m.s.heartbeat = true;
            m.expect(p == P::Idle ? P::Idle : P::Stopping);
            if (p == P::Idle) return;
            assert(m.arb.faulted() == latch);
            m.s = good;
            m.finish(latch ? P::Latched : P::Idle);
            if (latch) {
                inject(m.s);
                if (m.s.healthy()) m.s.gate = Gate::Isolated; // wrong gate for reset
                m.s.reset = true;
                m.expect(P::Latched);
                m.s = good;
                m.s.gate = Gate::Normal;
                m.s.reset = true;
                m.expect(P::Idle);
                assert(!m.arb.faulted());
            }
            m.expect(P::Isolating);
        };
        for (auto inject : veto) check(inject, false);
        for (auto inject : faults) check(inject, true);
        if (p != P::Idle) check([](PenSample &s) { s.generation = UINT64_MAX; }, false);
        if (p == P::Settling || p == P::Enabling || p == P::Active)
            check([](PenSample &s) { s.gate = Gate::Normal; }, true);
    }
}

static void deadlines()
{
    Simulation missing;
    missing.reach(P::Enabling);
    missing.expect(P::Stopping, ticks.ack);
    assert(missing.arb.faulted());

    Simulation normal;
    normal.reach(P::Restoring);
    normal.expect(P::Restoring);
    normal.s.gate = Gate::Normal;
    normal.expect(P::Idle);
    normal.expect(P::Idle); // withdrawn policy does not block shutdown

    Simulation gate;
    gate.reach(P::Isolating);
    gate.expect(P::Isolating, ticks.ack - 1);
    gate.s.gate = Gate::Isolated;
    gate.expect(P::Stopping);
    assert(gate.arb.faulted());

    Simulation m;
    m.reach(P::Enabling);
    m.expect(P::Enabling, ticks.ack - 1);
    m.s.replyTo = m.arb.issuedAt();
    m.s.enableAck = true;
    m.expect(P::Stopping);
    assert(m.arb.faulted());
    m.s.enableAck = true;
    m.s.independentOff = m.s.noPendingEnable = true;
    m.expect(P::Stopping);
    m.s.independentOff = false;
    m.s.replyTo = m.arb.issuedAt();
    m.s.offAck = true;
    m.expect(P::Stopping, ticks.ack - 1);
    m.s.offAck = true; // stale after retry
    m.expect(P::Stopping);
    m.s.independentOff = true;
    m.s.noPendingEnable = false;
    m.expect(P::Stopping);
    m.s.noPendingEnable = true;
    m.expect(P::Discharging);
    m.discharge();
    m.expect(P::Stopping, ticks.ack);
    m.finish(P::Latched);

    Simulation h;
    h.reach(P::Active);
    h.s.heartbeat = true;
    h.expect(P::Active, ticks.heartbeat - 1);
    h.expect(P::Active, ticks.heartbeat - 1);
    h.s.heartbeat = true;
    h.expect(P::Stopping);
    assert(h.arb.faulted());
}

static void lateEnable()
{
    for (bool conflict : {false, true}) {
        Simulation stale;
        stale.reach(P::Enabling);
        stale.s.enableAck = true;
        stale.s.offAck = conflict;
        stale.s.replyTo = conflict ? stale.arb.issuedAt() : 0;
        stale.expect(P::Stopping);
        assert(stale.arb.faulted());
    }

    Simulation idle;
    idle.reach(P::Restoring);
    idle.s.gate = Gate::Normal;
    idle.expect(P::Idle);
    idle.s.activePolicy = idle.s.enableAck = true;
    idle.expect(P::Stopping);
    assert(idle.arb.faulted());

    for (bool reset : {false, true}) {
        Simulation m;
        m.reach(P::Enabling);
        const auto enable = m.arb.issuedAt();
        m.expect(P::Stopping, ticks.ack);
        m.finish(P::Latched);
        if (!reset) {
            m.s.dock = Dock::Detached;
            m.expect(P::Latched);
        }
        m.s.replyTo = enable;
        m.s.enableAck = true;
        m.s.noPendingEnable = m.s.boostSafe = false;
        m.s.reset = reset;
        m.expect(P::Stopping, ticks.cooldown);
        m.s.reset = reset;
        m.expect(P::Stopping, ticks.cooldown);
        m.s.dock = Dock::Attached;
        m.expect(P::Stopping);
        assert(m.arb.faulted());
        m.finish(P::Latched);
        if (!reset) {
            m.s.dock = Dock::Detached;
            m.expect(P::Latched);
            m.expect(P::Latched, ticks.cooldown - 1);
        }
        m.s.reset = reset;
        m.expect(P::Idle);
        m.s.dock = Dock::Attached;
        m.reach(P::Active);
    }
}

static void readmission(bool reset, P arrival)
{
    Simulation m;
    m.reach(P::Enabling);
    const auto old = m.arb.issuedAt();
    m.expect(P::Stopping, ticks.ack);
    m.finish(P::Latched);
    if (reset) {
        m.s.reset = true;
        m.expect(P::Idle);
    } else {
        m.s.dock = Dock::Detached;
        m.expect(P::Latched);
        m.expect(P::Idle, ticks.cooldown);
        m.s.dock = Dock::Attached;
    }

    ++m.s.generation;
    m.reach(arrival);
    const auto current = m.arb.issuedAt();
    m.s.noPendingEnable = m.s.boostSafe = false;
    m.s.replyTo = old;
    m.s.enableAck = true;
    m.expect(P::Stopping);
    assert(m.arb.faulted());

    // Even a reply to the interrupted request cannot restore TX.
    m.s.gate = Gate::Isolated;
    m.s.replyTo = current;
    m.s.enableAck = true;
    m.expect(P::Stopping);
    m.s.replyTo = m.arb.issuedAt();
    m.s.offAck = true;
    m.expect(P::Stopping); // enable still pending
    m.s.noPendingEnable = true;
    m.expect(P::Stopping); // missing fresh off proof
    m.finish(P::Latched);
    m.s.reset = true;
    m.expect(P::Idle);
    m.reach(P::Active);
    printf("%s %s passed: stopped, reverified off and recovered\n",
           reset ? "reset" : "cooldown", arrival == P::Isolating ? "Isolating" :
           arrival == P::Settling ? "Settling" : "Enabling");
}

static void shutdownEvidence()
{
    Simulation late;
    late.reach(P::Stopping);
    assert(!late.arb.faulted());
    late.s.enableAck = true;
    late.expect(P::Stopping);
    assert(late.arb.faulted());

    Simulation gate;
    gate.reach(P::Stopping);
    gate.s.gate = Gate::Normal;
    gate.s.noPendingEnable = gate.s.independentOff = true;
    gate.expect(P::Stopping);

    for (auto p : {P::Discharging, P::Restoring}) {
        Simulation bus;
        bus.reach(p);
        bus.s.adcValid = bus.s.boostSafe = bus.s.externalSafe = true;
        bus.s.busOk = false;
        bus.expect(P::Stopping);
        assert(bus.arb.faulted());
    }
}

static void recovery()
{
    const Injection unsafe[] = {
        [](PenSample &s) { s.adcValid = false; }, [](PenSample &s) { s.boostSafe = false; },
        [](PenSample &s) { s.externalSafe = false; }, [](PenSample &s) { s.noPendingEnable = false; },
        [](PenSample &s) { s.gate = Gate::Unknown; }, [](PenSample &s) { s.enableAck = true; },
        [](PenSample &s) { s.pump = true; }, [](PenSample &s) { s.otg = true; },
        [](PenSample &s) { s.highVoltage = true; }, [](PenSample &s) { s.powerKnown = false; }
    };
    for (auto p : {P::Stopping, P::Discharging, P::Restoring}) {
        for (unsigned count : {1u, 100u}) {
            Simulation m;
            m.reach(p);
            m.s.busOk = false;
            m.s.noPendingEnable = m.s.independentOff = true;
            for (unsigned i = 0; i < count; ++i) {
                m.s.reset = true;
                m.expect(P::Stopping, ticks.ack);
                assert(m.arb.faulted());
            }
            m.s.busOk = true;
            m.finish(P::Latched);
        }
        // A new client, port event or sleep request cannot cancel a pending
        // shutdown. Clean evidence must still allow the old owner to finish.
        const Injection interruptions[] = {
            [](PenSample &s) { s.cable = true; }, [](PenSample &s) { s.awake = false; },
            [](PenSample &s) { s.lidOpen = false; }, [](PenSample &s) { s.generation++; },
            [](PenSample &s) { s.dock = Dock::Detached; }, [](PenSample &s) { s.policy = {}; }
        };
        for (auto interrupt : interruptions) {
            Simulation clean;
            clean.reach(p);
            interrupt(clean.s);
            if (p == P::Stopping) clean.confirmOff();
            if (p != P::Restoring) clean.discharge();
            clean.s.gate = Gate::Normal;
            clean.expect(P::Idle);
        }
        Simulation m;
        m.reach(p);
        m.s.cable = m.s.hot = true;
        m.s.generation++;
        m.s.dock = Dock::Detached;
        m.s.awake = false;
        if (p == P::Stopping) m.confirmOff();
        if (p != P::Restoring) m.discharge();
        m.s.gate = Gate::Normal;
        m.expect(P::Latched);
        m.expect(P::Latched, ticks.cooldown);
        if (p == P::Stopping) continue;
        for (auto inject : unsafe) {
            Simulation bad;
            bad.reach(p);
            bad.s.adcValid = bad.s.boostSafe = bad.s.externalSafe = true;
            if (p == P::Discharging) bad.expect(P::Discharging);
            inject(bad.s);
            bad.expect(P::Stopping, ticks.discharge);
            assert(bad.arb.faulted());
        }
    }

    Simulation lostGate;
    lostGate.reach(P::Discharging);
    lostGate.s.gate = Gate::Normal;
    lostGate.s.adcValid = lostGate.s.boostSafe = lostGate.s.externalSafe = true;
    lostGate.expect(P::Stopping);
    assert(lostGate.arb.faulted());

    Simulation m;
    m.reach(P::Stopping);
    m.expect(P::Stopping, ticks.ack); // missing off ACK alone latches
    assert(m.arb.faulted());
    m.finish(P::Latched);
    m.s.activePolicy = true;
    m.expect(P::Latched, ticks.cooldown);
    for (auto dock : {Dock::Unknown, Dock::Attached, Dock::Detached}) {
        m.s.dock = Dock::Detached;
        m.expect(P::Latched);
        m.s.dock = dock;
        m.s.hot = dock == Dock::Detached;
        m.expect(P::Latched, ticks.cooldown);
        m.s.hot = false;
    }
    m.expect(P::Latched);
    m.expect(P::Latched, ticks.cooldown - 1);
    m.expect(P::Idle);
    m.expect(P::Idle);
    m.s.dock = Dock::Attached;
    m.expect(P::Isolating);
}

static void clockEdges()
{
    Simulation m;
    m.now = UINT64_MAX - 6;
    m.reach(P::Active);
    m.expect(P::Active, 0);
    assert(m.arb.step(0, m.s) == P::Stopping);
    assert(m.arb.faulted() && m.arb.ownsPower() && !m.arb.txPermitted());
    Simulation jump;
    jump.reach(P::Active);
    jump.expect(P::Stopping, UINT64_MAX - jump.now);
    assert(jump.arb.faulted());
    Simulation idle;
    idle.s.piano = false;
    idle.expect(P::Idle);
    assert(idle.arb.step(0, idle.s) == P::Latched);
    Simulation settle;
    settle.reach(P::Settling);
    settle.expect(P::Settling, 0);
    settle.expect(P::Settling, ticks.settle - 1);
}

int main()
{
    admission();
    preemption();
    deadlines();
    lateEnable();
    for (bool reset : {true, false})
        for (P arrival : {P::Isolating, P::Settling, P::Enabling})
            readmission(reset, arrival);
    shutdownEvidence();
    recovery();
    clockEdges();
    puts("Pen charge arbitration and shutdown matrix passed");
}
