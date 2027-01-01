// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <thread>
#include <utility>

enum class Transfer { done, failed, uncertain };

// One synchronous owner from packing through readback. A later submit could otherwise hide
// a fault in an earlier job of a split submission. Wait and destroy buffers outside the mutex.
template <class Buffer>
class StagingPool {
public:
    static constexpr size_t limit = 4 * 1024 * 1024; // retain at most one 1024-square RGBA8 image

    template <class Allocate, class Use>
    bool run(size_t bytes, Allocate allocate, Use use) {
        Buffer buffer{}, evicted{};
        size_t capacity = bytes;
        uint64_t generation;
        {
            std::unique_lock lock(_lock);
            if (_owner == std::this_thread::get_id()) return false;
            _available.wait(lock, [&] { return _owner == std::thread::id{}; });
            if (_stopped) return false;
            _owner = std::this_thread::get_id();
            generation = _generation;
            if (bytes <= limit) {
                if (bytes > _capacity) evicted = std::exchange(_idle, Buffer{});
                else if (_idle) {
                    buffer = std::exchange(_idle, Buffer{});
                    capacity = _capacity;
                }
            }
        }
        if (!buffer) buffer = allocate(bytes);
        const auto result = buffer ? use(buffer) : Transfer::failed;
        {
            std::lock_guard lock(_lock);
            if (result == Transfer::uncertain) {
                _stopped = true;
                _quarantine = std::move(buffer);
            } else if (result == Transfer::done && capacity <= limit && generation == _generation) {
                _idle = std::move(buffer);
                _capacity = capacity;
            }
            _owner = {};
        }
        _available.notify_all();
        return result == Transfer::done;
    }

    void drain() {
        Buffer dropped{};
        {
            std::lock_guard lock(_lock);
            ++_generation;
            dropped = std::exchange(_idle, Buffer{});
        }
    }

private:
    std::mutex _lock;
    std::condition_variable _available;
    std::thread::id _owner;
    bool _stopped = false;
    uint64_t _generation = 0;
    size_t _capacity = 0;
    Buffer _idle{}, _quarantine{};
};

// wait retries signal interruptions in the backend. Recheck the timeline on a failed wait
// before quarantining the command buffer and both resources until device teardown.
template <class Ops>
Transfer checkedTransfer(bool upload, Ops &ops) {
    if (ops.lost() || !ops.begin()) return Transfer::failed;
    bool success = false;
    if (ops.recordAndEnd()) {
        const auto job = ops.submit();
        if (job.last > job.previous) {
            if (!ops.wait(job.last) && ops.completed() < job.last) return Transfer::uncertain;
            success = job.accepted && !ops.lost() && ops.fault() <= job.previous;
        }
    }
    ops.recycle();
    if (success && !upload) ops.unpack();
    return success ? Transfer::done : Transfer::failed;
}
