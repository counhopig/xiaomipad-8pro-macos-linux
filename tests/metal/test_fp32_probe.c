// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "FP32Probe.h"
#include <assert.h>
#include <stdlib.h>

int main(void)
{
    assert(fp32TimesValid(1, 2, 5, 6));
    assert(!fp32TimesValid(0, 2, 5, 6));
    assert(!fp32TimesValid(1, 1, 5, 6));
    assert(!fp32TimesValid(2, 1, 5, 6));
    assert(!fp32TimesValid(1, 2, 5, 5));
    assert(!fp32TimesValid(1, 2, 6, 5));
    assert(!fp32TimesValid(NAN, 1, 5, 6));
    assert(!fp32TimesValid(1, INFINITY, 5, 6));
    assert(fp32Operations() == 34359738368.0);
    assert(fabs(fp32Gflops(0.5) - 68.719476736) < 1e-10);

    const uint32_t count = FPTotal * FPWords;
    float *result = malloc(count * sizeof(float));
    assert(result);
    for (unsigned round = 0; round < FPTotal; ++round) {
        for (unsigned gid = 0; gid < FPThreads; ++gid) {
            const unsigned first = round * FPWords + gid * 32;
            for (unsigned lane = 0; lane < 32; ++lane) {
                float v = (float)first + lane;
                // Execute the shader recurrence at both ends of every dispatch.
                if (gid == 0 || gid + 1 == FPThreads) {
                    for (unsigned i = 0; i < FPSteps; ++i) v = fmaf(v, 1.0f, lane + 1);
                } else {
                    v += FPSteps * (lane + 1);
                }
                result[first + lane] = v;
            }
        }
    }
    assert(fp32FirstMismatch(result) == count);
    result[count - 1] -= 1;
    assert(fp32FirstMismatch(result) == count - 1);
    result[FPWarmup * FPWords] = result[0];
    assert(fp32FirstMismatch(result) == FPWarmup * FPWords);
    result[0] = NAN;
    assert(fp32FirstMismatch(result) == 0);
    free(result);
    return 0;
}
