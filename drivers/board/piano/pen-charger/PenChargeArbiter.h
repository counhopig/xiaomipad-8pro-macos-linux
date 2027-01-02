// SPDX-License-Identifier: BSD-2-Clause-Patent
// Issue #151 PR4a: simulation only. No driver entry point or transport.
#pragma once
#include "Sc96231Logic.h"

namespace pencharge {

// Feed every boot argument token, without normalization. A duplicate or
// malformed occurrence permanently vetoes that key for this boot.
class PenPolicy {
    enum class Setting { Missing, On, Invalid };
    Setting pen = Setting::Missing;
    Setting power = Setting::Missing;

    static void observe(Setting &setting, const char *key, const char *token)
    {
        while (*key && *key == *token) {
            ++key;
            ++token;
        }
        if (*key || (*token && *token != '=')) return;
        setting = setting == Setting::Missing && *token == '=' && token[1] == '1' && !token[2]
                      ? Setting::On : Setting::Invalid;
    }

public:
    void argument(const char *token)
    {
        observe(pen, "piano-pen-charger", token);
        observe(power, "piano-power-policy", token);
    }

    bool allowed() const { return pen == Setting::On && power == Setting::On; }
};

enum class Gate { Unknown, Normal, Isolated };
enum class Dock { Unknown, Detached, Attached };
enum class Phase { Idle, Isolating, Settling, Enabling, Active, Stopping, Discharging, Restoring, Latched };

// All durations in caller-supplied simulated ticks. No board timing is known.
struct PenTiming {
    uint64_t ack, settle, heartbeat, discharge, cooldown;
};

// Fresh observations only. Missing evidence defaults to denial. Reply events
// must refer to the request issued at replyTo, never a cached status bit.
struct PenSample {
    PenPolicy policy;
    bool piano = false, activePolicy = false, awake = false, lidOpen = false;
    Dock dock = Dock::Unknown;
    uint64_t generation = 0;
    bool sensorsValid = false, busOk = false, irqCleared = false;
    uint32_t irq = 0;
    bool hot = false, overCurrent = false, overVoltage = false;
    bool powerKnown = false, cable = false, otg = false, pump = false;
    bool highVoltage = false, watchdogBusy = false;
    Gate gate = Gate::Unknown;
    bool heartbeat = false, enableAck = false, offAck = false;
    uint64_t replyTo = 0;
    bool noPendingEnable = false, independentOff = false;
    // Dedicated stopped-pump ADC and external USB voltage/delta checks.
    bool adcValid = false, boostSafe = false, externalSafe = false;
    bool reset = false; // one-shot event

    bool healthy() const
    {
        return sensorsValid && busOk && irqCleared
            && !(irq & (pianopencharger::kIrqFod | pianopencharger::kIrqEpt | pianopencharger::kIrqCepTimeout))
            && !hot && !overCurrent && !overVoltage && powerKnown && gate != Gate::Unknown;
    }

    bool uncontested() const
    {
        return !cable && !otg && !pump && !highVoltage && !watchdogBusy;
    }
};

class PenChargeArbiter {
    const PenTiming timing;
    Phase phase = Phase::Idle;
    uint64_t since = 0, last = 0, owner = 0;
    bool fault = false, cooling = false, sampling = false;

    Phase enter(Phase next, uint64_t now)
    {
        since = now;
        return phase = next;
    }

    Phase stop(uint64_t now)
    {
        sampling = false;
        return enter(Phase::Stopping, now);
    }

public:
    explicit PenChargeArbiter(PenTiming ticks) : timing(ticks) {}

    // Ownership blocks forward pump, OTG, competing boost and input changes
    // and retains sleep supervision even after policy withdrawal or detach.
    bool ownsPower() const { return phase != Phase::Idle && phase != Phase::Latched; }
    bool txPermitted() const { return phase == Phase::Active; }
    bool faulted() const { return fault; }
    Phase state() const { return phase; }
    uint64_t issuedAt() const { return since; }

    Phase step(uint64_t now, const PenSample &s)
    {
        // Never add deadlines. Reject rollback/wrap and keep the high-water
        // mark so request timestamps cannot be reused after a clock failure.
        const bool rollback = now < last;
        if (!rollback) last = now;
        // After a session, a late enable ACK invalidates completed shutdown
        // even if reset or cooldown would release the latch on this sample.
        const bool lateEnable = owner && !ownsPower() && s.enableAck;
        if (rollback || lateEnable) {
            fault = true;
            cooling = false;
            return (ownsPower() || lateEnable) ? stop(last) : enter(Phase::Latched, last);
        }
        const uint64_t age = now - since;
        const bool safe = s.healthy() && s.uncontested() && s.awake && s.lidOpen;
        const bool admit = safe && s.piano && s.activePolicy && s.policy.allowed()
                        && s.dock == Dock::Attached && s.generation != 0;
        const bool expired = age >= timing.ack;
        const bool reply = age && s.replyTo == since;
        const bool isolated = s.gate == Gate::Isolated;

        if (phase == Phase::Idle) {
            if (!admit || s.gate != Gate::Normal || !timing.ack || !timing.settle
                || !timing.heartbeat || !timing.discharge || !timing.cooldown) return phase;
            owner = s.generation;
            return enter(Phase::Isolating, now);
        }
        if (phase == Phase::Latched) {
            if (!safe || s.gate != Gate::Normal || s.dock == Dock::Unknown) {
                cooling = false;
                return phase;
            }
            if (!s.reset) {
                if (s.dock != Dock::Detached) {
                    cooling = false;
                    return phase;
                }
                if (!cooling) {
                    cooling = true;
                    since = now;
                    return phase;
                }
                if (age < timing.cooldown) return phase;
            }
            fault = cooling = false;
            return enter(Phase::Idle, now);
        }

        // Cut before considering any success event, even a simultaneous ACK.
        if (!s.healthy()) fault = true;
        // Only Enabling has an outstanding enable request. Its issue tick
        // identifies it across readmission, even if the generation is reused.
        const bool expectedEnable = phase == Phase::Enabling && reply && !s.offAck;
        if (s.enableAck && !expectedEnable) fault = true;
        switch (phase) {
        case Phase::Isolating:
            if (expired) fault = true;
            if (fault || !admit || owner != s.generation) return stop(now);
            return isolated && age ? enter(Phase::Settling, now) : phase;
        case Phase::Settling:
        case Phase::Enabling:
        case Phase::Active:
            if (!isolated || (phase == Phase::Enabling && expired)
                || (phase == Phase::Active && age >= timing.heartbeat)) fault = true;
            if (fault || !admit || owner != s.generation) return stop(now);
            if (phase == Phase::Settling && age >= timing.settle) return enter(Phase::Enabling, now);
            if (expectedEnable && s.enableAck) return enter(Phase::Active, now);
            if (phase == Phase::Active && s.heartbeat) since = now;
            return phase;

        case Phase::Stopping:
            // TX denied unconditionally. Retry off on timeout, never release
            // on silence, a late ACK, or an offline port.
            if (expired) fault = true;
            if (!s.enableAck && age && isolated && s.busOk && s.noPendingEnable
                && (s.independentOff || (!expired && reply && s.offAck)))
                return enter(Phase::Discharging, now);
            return expired ? stop(now) : phase;

        case Phase::Discharging:
        case Phase::Restoring:
            // Require uninterrupted safe samples while isolated. Recheck
            // through restoration. No admission gate can mask shutdown.
            if (s.enableAck || !s.busOk || !s.powerKnown || !s.noPendingEnable || !s.adcValid
                || !s.boostSafe || !s.externalSafe || s.pump || s.otg || s.highVoltage
                || s.gate == Gate::Unknown || (phase == Phase::Discharging && !isolated)
                || (phase == Phase::Restoring && expired)) {
                fault = true;
                return stop(now);
            }
            if (phase == Phase::Discharging && !sampling) {
                sampling = true;
                since = now;
                return phase;
            }
            if (phase == Phase::Discharging && age >= timing.discharge)
                return enter(Phase::Restoring, now);
            if (phase == Phase::Restoring && age && s.gate == Gate::Normal)
                return enter(fault ? Phase::Latched : Phase::Idle, now);
            return phase;
        case Phase::Idle:
        case Phase::Latched:
            return phase;
        }
        fault = true;
        return stop(now);
    }
};

} // namespace pencharge
