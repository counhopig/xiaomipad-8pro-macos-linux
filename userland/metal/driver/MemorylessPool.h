// SPDX-License-Identifier: BSD-2-Clause-Patent
// Idle memoryless allocations waiting for the next texture: kept across brief pauses so backed buffers do not pay kernel page
// allocation and zeroing on resume, and drained at once under memory pressure. Evicted, expired and drained handles are released
// outside the pool lock. MEMORY is a strong handle (an object pointer under ARC, or a handle type in tests/metal/memoryless_pool.cpp).
#pragma once
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

template <typename Memory, typename Clock = std::chrono::steady_clock>
class MemorylessPool {
public:
    using Duration = typename Clock::duration;
    using TimePoint = typename Clock::time_point;

    // A screen of RGBA16F is 65 MB, and a pass that renders outside tile memory has the kernel find and clear that.
    // Keeping idle buffers for 15 s avoids re-allocating and zeroing them across brief reading pauses, while memory-pressure
    // notifications drain the pool at once.
    static constexpr size_t defaultKept = 4;
    static constexpr std::chrono::seconds defaultIdle{15};

    explicit MemorylessPool(size_t kept = defaultKept, Duration idle = defaultIdle) : _kept(kept), _idle(idle) {}

    // Best-fit idle memory whose size lies in [wanted, 2 * wanted], or empty when none matches.
    Memory take(uint64_t wanted) {
        std::lock_guard lock(_lock);
        auto best = _idleEntries.end();
        for (auto one = _idleEntries.begin(); one != _idleEntries.end(); ++one) {
            if (one->bytes >= wanted && one->bytes - wanted <= wanted &&
                (best == _idleEntries.end() || one->bytes < best->bytes))
                best = one;
        }
        if (best == _idleEntries.end()) return Memory{};
        Memory memory = std::move(best->memory);
        _idleEntries.erase(best);
        return memory;
    }

    // Returns the delay until the next trim when the caller should arm a timer, or nothing when one is already armed.
    // Any evicted entry is destroyed after unlocking so freeing memory cannot contend with another take or give.
    std::optional<Duration> give(Memory memory, uint64_t bytes, TimePoint now = Clock::now()) {
        Memory evicted{};
        std::optional<Duration> armAfter;
        {
            std::lock_guard lock(_lock);
            if (_kept == 0) {
                evicted = std::move(memory);
            } else {
                // Concurrent callers can sample the clock in a different order from acquiring the lock.
                const auto position = std::upper_bound(_idleEntries.begin(), _idleEntries.end(), now,
                    [](TimePoint time, const Idle &entry) { return time < entry.since; });
                _idleEntries.insert(position, Idle{std::move(memory), bytes, now});
                if (_idleEntries.size() > _kept) {
                    evicted = std::move(_idleEntries.front().memory);
                    _idleEntries.erase(_idleEntries.begin());
                }
                if (!_trimming && !_idleEntries.empty()) {
                    _trimming = true;
                    armAfter = nextDelayLocked(now);
                }
            }
        }
        evicted = Memory{};
        return armAfter;
    }

    // Drops entries idle for at least _idle, releasing them after unlocking.
    // Returns the delay until the oldest remaining entry expires, or nothing when the pool is now empty.
    std::optional<Duration> trim(TimePoint now = Clock::now()) {
        std::vector<Idle> expired;
        std::optional<Duration> armAfter;
        {
            std::lock_guard lock(_lock);
            for (auto it = _idleEntries.begin(); it != _idleEntries.end();) {
                if (now >= it->since && now - it->since >= _idle) {
                    expired.push_back(std::move(*it));
                    it = _idleEntries.erase(it);
                } else {
                    ++it;
                }
            }
            if (_idleEntries.empty()) {
                _trimming = false;
            } else {
                _trimming = true;
                armAfter = nextDelayLocked(now);
            }
        }
        expired.clear();
        return armAfter;
    }

    // Immediately drops every idle entry, releasing them after unlocking.
    size_t drain() {
        std::vector<Idle> dropped;
        {
            std::lock_guard lock(_lock);
            dropped.swap(_idleEntries);
        }
        const size_t count = dropped.size();
        dropped.clear();
        return count;
    }

    size_t size() const {
        std::lock_guard lock(_lock);
        return _idleEntries.size();
    }

private:
    struct Idle {
        Memory memory;
        uint64_t bytes;
        TimePoint since;
    };

    Duration nextDelayLocked(TimePoint now) const {
        if (now <= _idleEntries.front().since) return _idle;
        const auto elapsed = now - _idleEntries.front().since;
        return elapsed >= _idle ? Duration::zero() : (_idle - elapsed);
    }

    size_t _kept;
    Duration _idle;
    mutable std::mutex _lock;
    std::vector<Idle> _idleEntries;                    // that no texture has, oldest first
    bool _trimming = false;
};
