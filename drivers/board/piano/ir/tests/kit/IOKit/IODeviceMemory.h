// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <cassert>
#include <cstdint>
#include <map>
#include <vector>

constexpr unsigned kIOMapAnywhere = 1, kIOMapInhibitCache = 2, kIOMapReadOnly = 4;
inline std::map<uint64_t, uint32_t> words;
inline std::vector<uint64_t> requests;
inline unsigned failMemory, failMap, failAddress;
struct IOMemoryMap {
    uint64_t pa;
    static inline int live = 0;
    uintptr_t getVirtualAddress() {
        if (requests.size() == failAddress) return 0;
        return reinterpret_cast<uintptr_t>(&words.at(pa));
    }
    void release() { --live; delete this; }
};
struct IODeviceMemory {
    uint64_t pa;
    static inline int live = 0;
    static IODeviceMemory *withRange(uint64_t addr, uint64_t size) {
        assert(size == 4 && words.count(addr));
        requests.push_back(addr);
        if (requests.size() == failMemory) return nullptr;
        ++live;
        return new IODeviceMemory{addr};
    }
    IOMemoryMap *map(unsigned flags) {
        assert(flags == (kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly));
        if (requests.size() == failMap) return nullptr;
        ++IOMemoryMap::live;
        return new IOMemoryMap{pa};
    }
    void release() { --live; delete this; }
};
