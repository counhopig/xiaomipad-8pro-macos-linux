// SPDX-License-Identifier: BSD-2-Clause-Patent
// Sleep/wake handshake and watchdog-fence retry policy for charge pumps.
#pragma once
#include <stdint.h>

namespace sm8750pump {

// Covers SC8547A PPS watchdog kPpsWatchdogMs (5000 ms in PumpSession.h) plus I2C/PMIC settle slack.
static constexpr uint32_t kSleepAckUs = 8000000u;
// Fallback retry interval after SC8547A SUPERVOOC watchdog kWatchdogMs (1000 ms in PumpSession.h).
static constexpr uint64_t kSleepRetryMs = 1100u;

struct SleepState {
    bool powerSeenOn = false;   // first setPowerState(kOn) arrived (pre-kOn kOff is not a sleep)
    bool sleepPending = false;  // setPowerState(kOff) waiting for acknowledgeSetPowerState()
    bool held = false;          // worker is parked for sleep (IRQ masked, DP requests refused)
    bool resumed = false;       // setPowerState(kOn) woke the driver while held
    bool modelWoke = false;     // charge model changed its want or kOn cancelled a pending sleep

    // Call under lock on setPowerState(kOn). If ackOut is true, call acknowledgeSetPowerState() after unlock.
    void onPowerOn(bool &ackOut)
    {
        powerSeenOn = true;
        ackOut = false;
        if (sleepPending) {
            sleepPending = false;
            modelWoke = true;
            ackOut = true;
        }
        if (held) resumed = true;
    }

    // Call under lock on setPowerState(kOff). Returns true if caller must return kSleepAckUs and kick().
    bool onPowerOff(bool stopping)
    {
        if (!powerSeenOn || stopping) return false;
        sleepPending = true;
        return true;
    }

    // Call under lock at the top of the worker loop.
    void beginTick(bool &resumeOut, bool &stepDueOut)
    {
        resumeOut = resumed && held;
        resumed = false;
        if (resumeOut) held = false;
        stepDueOut = resumeOut || modelWoke;
        modelWoke = false;
    }

    // Call under lock when sleepRequest() is ready to park the worker and ack kOff.
    // Returns false if kOn already cancelled the pending sleep.
    bool commitSleep(bool &ackOut)
    {
        if (!sleepPending) {
            ackOut = false;
            return false;
        }
        held = true;
        sleepPending = false;
        ackOut = true;
        return true;
    }

    // Call under lock on stop() after the worker exited.
    bool takePendingAck()
    {
        const bool ack = sleepPending;
        sleepPending = false;
        return ack;
    }

    // Decides whether sleepRequest() must keep retrying after suspend() returned `ret`.
    // Never allows finalizing while an active hardware watchdog fence (`fenceMs > 0`) remains.
    static bool shouldRetry(int ret, uint64_t now, uint64_t fenceMs, uint64_t &retryAt)
    {
        if (!ret) {
            retryAt = 0;
            return false;
        }
        if (fenceMs > 0) {
            retryAt = now + fenceMs;
            return true;
        }
        if (!retryAt) {
            retryAt = now + kSleepRetryMs;
            return true;
        }
        retryAt = 0;
        return false;
    }
};

}  // namespace sm8750pump
