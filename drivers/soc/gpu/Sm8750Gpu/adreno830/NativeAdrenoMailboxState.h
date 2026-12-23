// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure state machine coordinating NativeAdrenoPublish mailbox ownership handoff,
// poller in-flight exclusion, and shared-page reset serialization under g.lock.
#pragma once
#include <stdint.h>

namespace adreno830 {

template<typename Owner>
struct MailboxState {
    Owner *owner = nullptr;
    bool mapped = false;
    bool resetting = false;
    bool inFlight = false;
    uint32_t epoch = 0;

    bool hasWordsReady(bool wordsPresent) const {
        return owner != nullptr && mapped && wordsPresent && !resetting;
    }

    Owner *beginPoller(bool wordsPresent) {
        if (!hasWordsReady(wordsPresent) || inFlight) return nullptr;
        inFlight = true;
        return owner;
    }

    // Returns true if a reset waiter is waiting for inFlight to drain.
    bool endPoller() {
        inFlight = false;
        return resetting;
    }

    bool canStartReset() const {
        return !resetting;
    }

    // Caller must already retain nextOwner and must release the returned old owner
    // strictly AFTER releasing g.lock so free() cannot self-deadlock on g.lock.
    Owner *beginReset(Owner *nextOwner) {
        Owner *old = owner;
        owner = nextOwner;
        mapped = false;
        resetting = true;
        return old;
    }

    bool canFinishReset() const {
        return resetting && !inFlight;
    }

    void endReset() {
        resetting = false;
        ++epoch;
    }

    // Resets the poller's last-served sequence number whenever a mailbox reset
    // advances epoch so the next owner's first request is never masked by stale state.
    bool syncEpoch(uint32_t &seenEpoch, uint32_t &last) const {
        if (epoch == seenEpoch) return false;
        seenEpoch = epoch;
        last = 0;
        return true;
    }

    // Clears ownership only when expected still holds the mailbox; caller releases
    // the returned pointer strictly AFTER releasing g.lock.
    Owner *clearOwner(Owner *expected) {
        if (owner != expected) return nullptr;
        Owner *old = owner;
        owner = nullptr;
        mapped = false;
        return old;
    }
};

} // namespace adreno830
