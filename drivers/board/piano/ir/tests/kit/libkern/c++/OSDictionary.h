// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "OSNumber.h"
#include <map>
#include <string>

struct OSDictionary {
    static inline bool fail = false;
    static inline int live = 0, failInsert = 0;
    std::map<std::string, uint32_t> values;
    static OSDictionary *withCapacity(unsigned) {
        if (fail) return nullptr;
        ++live;
        return new OSDictionary{};
    }
    bool setObject(const char *key, OSNumber *n) {
        if (int(values.size()) + 1 == failInsert) return false;
        return values.emplace(key, n->value).second;
    }
    void release() { --live; delete this; }
};
