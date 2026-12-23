// SPDX-License-Identifier: BSD-2-Clause-Patent
// Owned runtime lifecycle state machine for PianoAudio.
// Pure C++17 (no IOKit or STL headers) so host tests verify start rollback,
// stop ordering, double-start guards, deferred exit finalization, and
// retain/release balance under ASan+UBSan.
#pragma once
#include <stdint.h>

namespace piano {

enum class AudioLifecycle : uint8_t {
    Stopped = 0,
    Starting,
    Running,
    Stopping,
};

struct AudioStopPlan {
    bool clearReady = false;
    bool waitWorker = false;
    bool finalizeNow = false;
};

// Lifecycle contract (all transitions serialized under the global, never-freed IOLock):
//   Stopped -> Starting -> Running -> Stopping -> Stopped
// - Global lock is allocated once via atomic CAS and NEVER freed after exposure to
//   ADSP callbacks (linkState/receive), PCM transport callbacks, or sm8750_pcm_dsp().
// - start() retains the IOService BEFORE launching worker() and holds that retain
//   until finalizeStoppedLocked() runs after workerExited_ is true (or before worker
//   launch on early failure/concurrent stop).
// - If waiting for worker exit times out, deferFinalize() leaves service retained and
//   delegates finalization + release to the exiting worker (or a later stop() call).
// - If stop() arrives during Starting before workerStarted_ is set, startPendingFinalize_
//   prevents stop() from resetting to Stopped early; start() observes Stopping before
//   spawning the worker and performs cleanup itself.
class AudioLifecycleController {
public:
    bool beginStart() {
        if (state_ != AudioLifecycle::Stopped) return false;
        ++startToken_;
        state_ = AudioLifecycle::Starting;
        exitRequested_ = false;
        workerStarted_ = false;
        workerExited_ = false;
        retained_ = false;
        deferredFinalize_ = false;
        startPendingFinalize_ = false;
        return true;
    }

    void setWorkerStarted(bool started) {
        workerStarted_ = started;
        if (started) {
            workerExited_ = false;
            startPendingFinalize_ = false;
        }
    }

    void setRetained(bool retained) { retained_ = retained; }

    bool takeRetained() {
        const bool had = retained_;
        retained_ = false;
        return had;
    }

    void markRunning() {
        if (state_ == AudioLifecycle::Starting) state_ = AudioLifecycle::Running;
    }

    void abortStartBeforeWorker() {
        if (state_ != AudioLifecycle::Starting || workerStarted_) return;
        state_ = resetFlags_();
    }

    void beginStartRollback() {
        if (state_ != AudioLifecycle::Starting) return;
        state_ = AudioLifecycle::Stopping;
        exitRequested_ = true;
    }

    AudioStopPlan beginStop() {
        AudioStopPlan plan{};
        if (state_ == AudioLifecycle::Stopped) return plan;
        const bool wasStarting = (state_ == AudioLifecycle::Starting);
        const bool wasStopping = (state_ == AudioLifecycle::Stopping);
        state_ = AudioLifecycle::Stopping;
        if (!wasStopping) plan.clearReady = true;
        if (wasStarting && !workerStarted_) startPendingFinalize_ = true;
        plan.waitWorker = workerStarted_ && !workerExited_;
        plan.finalizeNow = !startPendingFinalize_ && (!workerStarted_ || workerExited_);
        return plan;
    }

    bool canFinalizeStop() const {
        return state_ == AudioLifecycle::Stopping &&
               !startPendingFinalize_ &&
               (!workerStarted_ || workerExited_);
    }

    void requestWorkerExit() {
        if (state_ == AudioLifecycle::Stopping && workerStarted_) exitRequested_ = true;
    }

    void deferFinalize() {
        if (state_ == AudioLifecycle::Stopping && workerStarted_ && !workerExited_) {
            deferredFinalize_ = true;
        }
    }

    void markWorkerExited() {
        if (workerStarted_) workerExited_ = true;
    }

    // Marks the worker exited and returns true when the stopper already timed out
    // and delegated finalization + release to this exiting worker.
    bool finishWorkerExit() {
        if (workerStarted_) workerExited_ = true;
        return state_ == AudioLifecycle::Stopping && deferredFinalize_;
    }

    void finishStop() {
        if (workerStarted_ && !workerExited_) return;
        state_ = resetFlags_();
    }

    bool shouldWaitForWorker() const {
        return state_ == AudioLifecycle::Stopping && workerStarted_ && !workerExited_;
    }

    uint64_t startToken() const { return startToken_; }
    bool isActiveStartSession(uint64_t token) const {
        return token != 0 && token == startToken_ &&
               (state_ == AudioLifecycle::Starting || state_ == AudioLifecycle::Stopping);
    }
    AudioLifecycle state() const { return state_; }
    bool acceptsRequests() const { return state_ == AudioLifecycle::Running; }
    bool acceptsCallbacks() const {
        return state_ == AudioLifecycle::Starting || state_ == AudioLifecycle::Running;
    }
    bool hasActiveTransport(bool outAvailable, bool inAvailable) const {
        return acceptsRequests() && (outAvailable || inAvailable);
    }
    bool exitRequested() const { return exitRequested_; }
    bool workerStarted() const { return workerStarted_; }
    bool workerExited() const { return workerExited_; }
    bool isRetained() const { return retained_; }
    bool deferredFinalize() const { return deferredFinalize_; }
    bool startPendingFinalize() const { return startPendingFinalize_; }

private:
    AudioLifecycle resetFlags_() {
        exitRequested_ = false;
        workerStarted_ = false;
        workerExited_ = false;
        deferredFinalize_ = false;
        startPendingFinalize_ = false;
        return AudioLifecycle::Stopped;
    }

    uint64_t startToken_ = 0;
    AudioLifecycle state_ = AudioLifecycle::Stopped;
    bool exitRequested_ = false;
    bool workerStarted_ = false;
    bool workerExited_ = false;
    bool retained_ = false;
    bool deferredFinalize_ = false;
    bool startPendingFinalize_ = false;
};

}  // namespace piano
