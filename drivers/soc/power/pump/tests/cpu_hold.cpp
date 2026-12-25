// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for SUPERVOOC CPU idle exit-latency hold symmetry and TLMM wakeup_enable.
#include "PianoPumpCpuHold.h"
#include "PumpSleep.h"
#include <Sm8750TlmmIrq.h>
#include <assert.h>
#include <stdint.h>

namespace {

struct FakeLatencyPort {
    bool slots[8] = {};
    int activeSlots = 0;
    int failNext = 0;
    uint32_t lastLimitUs = 0;

    int hold(uint32_t limitUs)
    {
        lastLimitUs = limitUs;
        if (failNext > 0) {
            --failNext;
            return -1;
        }
        for (int i = 0; i < 8; ++i) {
            if (!slots[i]) {
                slots[i] = true;
                ++activeSlots;
                return i;
            }
        }
        return -1;
    }

    void release(int handle)
    {
        assert(handle >= 0 && handle < 8);
        assert(slots[handle]);
        slots[handle] = false;
        --activeSlots;
    }
};

}  // namespace

int main()
{
    using pianopower::PumpStatus;
    using pianopower::PumpWant;
    using pianopump::CpuLatencyHold;

    // 1. Normal completion: pre-step open -> handshake -> fast-charge -> Tail.
    {
        FakeLatencyPort port;
        CpuLatencyHold hold;
        PumpStatus st{};
        st.end = PumpStatus::Idle;

        assert(!CpuLatencyHold::shouldHold(true, false, st, PumpWant::Svooc, false));
        hold.sync(port, CpuLatencyHold::shouldHold(true, false, st, PumpWant::Svooc, true));
        assert(hold.active() && port.activeSlots == 1 && port.lastLimitUs == pianopump::kSvoocCpuLatencyLimitUs);

        // Running across handshake and delivery never double-acquires.
        st.end = PumpStatus::Running;
        for (int tick = 0; tick < 10; ++tick) {
            hold.sync(port, CpuLatencyHold::shouldHold(true, false, st, PumpWant::Svooc, false));
            assert(hold.active() && port.activeSlots == 1 && hold.holds == 1 && hold.releases == 0);
        }

        // Normal completion into buck tail releases immediately.
        st.end = PumpStatus::Tail;
        hold.sync(port, CpuLatencyHold::shouldHold(true, false, st, PumpWant::Svooc, false));
        assert(!hold.active() && port.activeSlots == 0 && hold.holds == 1 && hold.releases == 1);
    }

    // 2. Abort/fault, adapter decline, unplug, system sleep, and driver stop() symmetry.
    const PumpStatus::End terminals[] = {PumpStatus::Failed, PumpStatus::Declined, PumpStatus::Idle};
    for (PumpStatus::End terminal : terminals) {
        FakeLatencyPort port;
        CpuLatencyHold hold;
        PumpStatus st{};
        st.end = PumpStatus::Running;

        hold.sync(port, CpuLatencyHold::shouldHold(true, false, st, PumpWant::Svooc, false));
        assert(hold.active() && port.activeSlots == 1);

        st.end = terminal;
        hold.sync(port, CpuLatencyHold::shouldHold(true, false, st, PumpWant::Svooc, false));
        assert(!hold.active() && port.activeSlots == 0 && hold.holds == 1 && hold.releases == 1);
        // Idempotent extra release on driver stop()/tearDown().
        hold.release(port);
        assert(!hold.active() && port.activeSlots == 0 && hold.holds == 1 && hold.releases == 1);
    }

    // 3. System sleep (sleepHeld) releases immediately even if status had not yet updated,
    // and blocks re-acquisition until resumed.
    {
        FakeLatencyPort port;
        CpuLatencyHold hold;
        PumpStatus st{};
        st.end = PumpStatus::Running;

        hold.sync(port, CpuLatencyHold::shouldHold(true, false, st, PumpWant::Svooc));
        assert(hold.active() && port.activeSlots == 1);

        hold.sync(port, CpuLatencyHold::shouldHold(true, true, st, PumpWant::Svooc, true));
        assert(!hold.active() && port.activeSlots == 0 && hold.holds == 1 && hold.releases == 1);

        // Slot exhaustion (-1) never leaks or releases an invalid handle.
        port.failNext = 1;
        hold.sync(port, CpuLatencyHold::shouldHold(true, false, st, PumpWant::Svooc));
        assert(!hold.active() && port.activeSlots == 0 && hold.holds == 1 && hold.releases == 1);
        hold.sync(port, CpuLatencyHold::shouldHold(true, false, st, PumpWant::Svooc));
        assert(hold.active() && port.activeSlots == 1 && hold.holds == 2 && hold.releases == 1);
        hold.release(port);
        assert(!hold.active() && port.activeSlots == 0 && hold.holds == 2 && hold.releases == 2);
    }

    // 4. PPS running session does not hold SUPERVOOC VOOC-frame CPU latency vote.
    {
        FakeLatencyPort port;
        CpuLatencyHold hold;
        PumpStatus st{};
        st.end = PumpStatus::Running;
        hold.sync(port, CpuLatencyHold::shouldHold(true, false, st, PumpWant::Pps, false));
        assert(!hold.active() && port.activeSlots == 0);
    }

    // 5. TLMM INTR_CFG wakeupEnable (bit 7 -> PDC, gated on hardware bit 6 wakeup_present).
    {
        using sm8750irq::tlmm::kCfgEnable;
        using sm8750irq::tlmm::kCfgWakeupEnable;
        using sm8750irq::tlmm::kCfgWakeupPresent;
        using sm8750irq::tlmm::Trigger;

        const uint32_t withWake = kCfgWakeupPresent;
        const uint32_t maskedWake = sm8750tlmm::intrCfg(withWake, Trigger::falling, false, true);
        const uint32_t armedWake = sm8750tlmm::intrCfg(withWake, Trigger::falling, true, true);
        const uint32_t armedNoOpt = sm8750tlmm::intrCfg(withWake, Trigger::falling, true, false);
        assert(!(maskedWake & kCfgEnable) && !(maskedWake & kCfgWakeupEnable));
        assert((armedWake & kCfgEnable) && (armedWake & kCfgWakeupEnable));
        assert((armedNoOpt & kCfgEnable) && !(armedNoOpt & kCfgWakeupEnable));

        const uint32_t withoutWake = 0;
        const uint32_t armedAbsent = sm8750tlmm::intrCfg(withoutWake, Trigger::falling, true, true);
        assert((armedAbsent & kCfgEnable) && !(armedAbsent & kCfgWakeupEnable));
    }

    // The Xiaomi board protects GPIO48..51 even when the optional DT property omits them.
    for (unsigned pin = 0; pin < sm8750irq::tlmm::kGpios; ++pin) {
        const bool reserved = (pin >= 36 && pin <= 39) || (pin >= 48 && pin <= 51) || pin == 74;
        assert(sm8750tlmm::isReservedGpio(pin) == reserved);
    }
    // An extra two-pin exclusion is additive for either DT cell byte order.
    const uint8_t extra[][8] = {{0, 0, 0, 90, 0, 0, 0, 2}, {90, 0, 0, 0, 2, 0, 0, 0}};
    for (const auto &cells : extra) {
        sm8750tlmm::ReservedRanges ranges{};
        assert(sm8750tlmm::ReservedRanges::parseDtProperty(cells, sizeof cells, ranges));
        assert(ranges.contains(48) && ranges.contains(51) && !ranges.contains(52));
        assert(!ranges.contains(89) && ranges.contains(90) && ranges.contains(91) && !ranges.contains(92));
    }

    // 6. SleepState retry budget and kOn-during-sleepPending cancellation.
    {
        using sm8750pump::SleepState;
        using sm8750pump::kSleepAckUs;
        using sm8750pump::kSleepRetryMs;
        static_assert(kSleepAckUs > 5001000u, "sleep ack timeout must cover 5 s PPS fence");

        // PPS watchdog fence keeps retrying past 1100 ms until fenceMs drops to 0.
        uint64_t retryAt = 0;
        assert(SleepState::shouldRetry(-11, 1000, 5001, retryAt) && retryAt == 6001);
        assert(SleepState::shouldRetry(-11, 2100, 3901, retryAt) && retryAt == 6001);
        assert(SleepState::shouldRetry(-11, 6000, 1, retryAt) && retryAt == 6001);
        assert(!SleepState::shouldRetry(0, 6001, 0, retryAt) && retryAt == 0);

        // Non-fenced failure retries once after kSleepRetryMs, then finalizes.
        assert(SleepState::shouldRetry(-5, 1000, 0, retryAt) && retryAt == 1000 + kSleepRetryMs);
        assert(!SleepState::shouldRetry(-5, 1000 + kSleepRetryMs, 0, retryAt) && retryAt == 0);

        // kOn while sleepPending=true (held=false, e.g., during retry wait) cancels sleep and acks once.
        SleepState s{};
        bool ack = false, resume = false, stepDue = false;
        assert(!s.onPowerOff(false));  // pre-kOn kOff ignored
        s.onPowerOn(ack);
        assert(!ack && s.powerSeenOn && !s.held && !s.sleepPending);
        assert(s.onPowerOff(false) && s.sleepPending);
        s.onPowerOn(ack);
        assert(ack && !s.sleepPending && !s.held);
        s.beginTick(resume, stepDue);
        assert(!resume && stepDue && !s.held);
        assert(!s.commitSleep(ack) && !ack && !s.held);

        // kOn after commitSleep() (held=true) un-holds on next beginTick().
        assert(s.onPowerOff(false) && s.sleepPending);
        assert(s.commitSleep(ack) && ack && s.held && !s.sleepPending);
        s.onPowerOn(ack);
        assert(!ack && s.held && s.resumed);
        s.beginTick(resume, stepDue);
        assert(resume && stepDue && !s.held && !s.resumed);

        // stop() takes pending ack exactly once.
        assert(s.onPowerOff(false) && s.sleepPending);
        assert(s.takePendingAck() && !s.sleepPending);
        assert(!s.takePendingAck());
    }

    return 0;
}
