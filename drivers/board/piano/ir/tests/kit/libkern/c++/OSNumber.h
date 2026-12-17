// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <cassert>
#include <cstdint>

struct OSNumber {
    uint32_t value;
    static inline int live = 0, failAt = 0, calls = 0;
    static OSNumber *withNumber(uint32_t value, unsigned bits) {
        assert(bits == 32);
        if (++calls == failAt) return nullptr;
        ++live;
        return new OSNumber{value};
    }
    void release() { --live; delete this; }
};
