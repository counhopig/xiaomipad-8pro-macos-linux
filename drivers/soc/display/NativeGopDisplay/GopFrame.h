// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "GopCompose.h"
#include "GopRefresh.h"
#include "GpuFrame.h"

namespace gopcompose {
// The GPU waits only for producers of the two surfaces the compositor actually reads.
// A refresh gets a nonblocking poll. A new swap waits for completion, even past its desired vblank.
inline GpuFrame frameForJob(const Job &job, uint64_t now, uint64_t lastVsync, uint64_t period, uint64_t margin)
{
    return {{job.base, job.overlay}, job.refresh ? now : UINT64_MAX,
            goprefresh::fenceDeadlineAbs(now, lastVsync, period, margin), period, 0, 0};
}
}
