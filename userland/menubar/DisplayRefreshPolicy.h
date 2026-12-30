// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>

typedef struct {
    size_t pixelsWide, pixelsHigh, width, height;
    double hz;
    bool usable;
    unsigned flags;
} RefreshMode;

enum { RefreshLimit = 32 };
typedef struct {
    int hz;
    size_t index;
    bool selected;
} RefreshChoice;

typedef struct {
    RefreshChoice choices[RefreshLimit];
    size_t count;
    bool available;
} RefreshPolicy;

static inline int refreshHz(double hz) {
    return isfinite(hz) && hz > 0 && hz <= INT_MAX ? (int)(hz + 0.5) : 0;
}

static inline RefreshPolicy refreshPolicy(RefreshMode active, const RefreshMode *modes, size_t count) {
    RefreshPolicy result = {0};
    if (!active.pixelsWide || !active.pixelsHigh || !active.width || !active.height) return result;
    int current = refreshHz(active.hz);
    for (size_t i = 0; i < count; ++i) {
        RefreshMode m = modes[i];
        int rate = refreshHz(m.hz);
        if (!rate || !m.usable || m.flags != active.flags ||
            m.pixelsWide != active.pixelsWide ||
            m.pixelsHigh != active.pixelsHigh || m.width != active.width || m.height != active.height)
            continue;
        size_t pos = 0;
        while (pos < result.count && result.choices[pos].hz < rate) ++pos;
        if (pos < result.count && result.choices[pos].hz == rate) continue;
        // Retain the lowest rates and always leave room for the active rate.
        if (result.count == RefreshLimit) {
            size_t last = RefreshLimit - 1;
            if (result.choices[last].selected) --last;
            if (pos > last && rate != current) continue;
            for (size_t j = last; j + 1 < result.count; ++j) result.choices[j] = result.choices[j + 1];
            --result.count;
            if (pos > last) --pos;
        }
        for (size_t j = result.count++; j > pos; --j) result.choices[j] = result.choices[j - 1];
        result.choices[pos] = (RefreshChoice){rate, i, rate == current};
    }
    result.available = result.count >= 2;
    return result;
}
