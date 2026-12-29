// SPDX-License-Identifier: BSD-2-Clause-Patent
// DRAM bandwidth by need. Whoever works the DRAM says what it needs now, the GPU excepted: its GMU votes for itself.
// Sm8750Gpu defines these and votes the sum of the averages and the highest peak, as Linux's interconnect does.
#ifndef SM8750_BANDWIDTH_H
#define SM8750_BANDWIDTH_H
#include <stdint.h>

enum {
    SM8750_BANDWIDTH_DISPLAY,
    SM8750_BANDWIDTH_CPU0,
    SM8750_BANDWIDTH_CPU1,
    SM8750_BANDWIDTH_UNDERRUN,
    SM8750_BANDWIDTH_EXTERNAL,
    SM8750_BANDWIDTH_USERS,
};

#ifdef __cplusplus
extern "C" {
#endif
// average: kB/s over all channels together; peak: kB/s of each channel.
// Display and underrun rises count at once; CPU cluster rises count once sustained for 8 ms (vendor qcom,memlat sample_ms).
// Drops wait 64 ms without more (Linux icc-bwmon). From any context that may wake a thread (including scheduler callbacks,
// unless PERFCONTROL_CALLOUT_WAKE_UNSAFE). Calls for one user do not overlap.
void sm8750_bandwidth(unsigned user, uint32_t average_kbps, uint32_t peak_kbps);
// Wake-unsafe variant for PERFCONTROL_CALLOUT_WAKE_UNSAFE / splsched contexts: updates demand state only and defers
// thread_call wake/arm/cancel until the next wake-safe sm8750_bandwidth() or sm8750_bandwidth_flush().
void sm8750_bandwidth_nowake(unsigned user, uint32_t average_kbps, uint32_t peak_kbps);
// Executes any deferred wake or delayed timer arm/cancel recorded by sm8750_bandwidth_nowake(). Wake-safe context only.
void sm8750_bandwidth_flush(void);
// Returns once the DRAM has what was asked for before the call: 0, or an Sm8750Rpmh status. Thread context.
int sm8750_bandwidth_settle(void);
#ifdef __cplusplus
}
#endif
#endif
