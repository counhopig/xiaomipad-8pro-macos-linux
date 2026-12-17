// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef METAL_PROBE_FP32_H
#define METAL_PROBE_FP32_H

#include <math.h>
#include <stdint.h>

enum {
    FPThreads = 32768, FPWidth = 256, FPSteps = 16384, FPLanes = 32, FPWords = FPThreads * FPLanes,
    FPWarmup = 5, FPRuns = 5, FPTotal = FPWarmup + FPRuns
};

_Static_assert(FPThreads % FPWidth == 0 && FPLanes == 32, "eight float4 values per thread");
_Static_assert(FPTotal * FPWords + FPSteps * FPLanes < (1 << 24), "exact FP32 results");

static inline int fp32TimesValid(double start, double end, uint64_t began, uint64_t done)
{
    return isfinite(start) && isfinite(end) && start > 0 && end > start && done > began;
}

// A round starts at round * FPWords. Lane i adds i + 1 on every iteration.
static inline float fp32Expected(uint32_t index)
{
    return (float)(index + FPSteps * (1 + index % FPLanes));
}

static inline uint32_t fp32FirstMismatch(const float *result)
{
    uint32_t i = 0;
    while (i < FPTotal * FPWords && result[i] == fp32Expected(i)) ++i;
    return i;
}

static inline double fp32Operations(void)
{
    return 2.0 * FPWords * FPSteps;
}

static inline double fp32Gflops(double seconds)
{
    return fp32Operations() * 1e-9 / seconds;
}

#endif
