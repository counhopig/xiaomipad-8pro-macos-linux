// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "Sm8750AdspContract.h"
#include "QcomGlink.h"

namespace sm8750power {
// Independent of the reliable FIFO. The client supplies bytes only at
// dispatch, so a cancelled or expired request cannot remain at its head.
struct AdspIdleSend {
    Sm8750AdspFill fill;
    uint32_t token, length;

    // Under the client lock. A newer offer supersedes any unserviced one.
    bool offer(unsigned queued, Sm8750AdspFill fn, uint32_t id, uint32_t n) {
        if (queued || !fn || !n || n > SM8750_ADSP_MAX_MESSAGE) return false;
        *this = {fn,id,n};
        return true;
    }
    AdspIdleSend take(unsigned queued) {
        AdspIdleSend job = *this;
        if (queued) job.length = 0; // Report refusal after releasing the lock.
        *this = {};
        return job;
    }

    // DSP thread only, after releasing the client lock. Never request a
    // remote intent or retry on TX backpressure.
    bool attempt(QcomGlink *g, QcomGlinkChannel *c, IOLock *lock, const uint32_t &queued) const {
        if (!fill) return false;
        if (length && submit(g,c,lock,queued)) return true;
        fill(token,nullptr,0);
        return false;
    }

private:
    bool submit(QcomGlink *g, QcomGlinkChannel *c, IOLock *lock, const uint32_t &queued) const {
        if (!c || !c->up || g->broken) return false;
        if (g->retry_pending || qcom_glink_tx_avail(&g->tx) < ((16 + length + 7) & ~7u)) return false;
        for (const auto &intent : c->remote) {
            if (!intent.valid || intent.busy || intent.size < length) continue;
            uint8_t data[SM8750_ADSP_MAX_MESSAGE] = {};
            if (!fill(token,data,length)) return false;
            // Fill can race queueMessage. Keep enqueue excluded from the
            // final priority check through intent consumption and TX.
            IOLockLock(lock);
            const bool sent = !queued && qcom_glink_send(g,c,data,length) == QcomGlinkOk;
            IOLockUnlock(lock);
            return sent;
        }
        return false;
    }
};
}
