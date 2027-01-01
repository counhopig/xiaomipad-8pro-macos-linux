// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <thread>
#include <utility>

enum class Transfer { done, failed, uncertain };

// FIFO admission. Only the next caller may pack while the owner checks its job.
// A null destination (including every readback) needs exclusive access from the start.
// Nothing outlives the synchronous call except cached or quarantined resources.
template <class Buffer>
class StagingPool {
public:
    static constexpr size_t limit = 4 * 1024 * 1024; // retain one idle buffer even with two active slots

    template <class Allocate, class Use>
    bool run(size_t bytes, Allocate allocate, Use use) {
        return run(bytes, nullptr, allocate, [](const Buffer &) { return true; }, use);
    }

    template <class Use>
    bool direct(Use use) {
        return ordered(nullptr, [] { return true; }, [&] { return use() ? Transfer::done : Transfer::failed; });
    }

    template <class Allocate, class Pack, class Use>
    bool run(size_t bytes, const void *destination, Allocate allocate, Pack pack, Use use) {
        Buffer buffer{}, evicted{};
        size_t capacity = bytes;
        uint64_t generation;
        return ordered(destination, [&] {
            {
                std::lock_guard lock(_lock);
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
            return buffer && pack(buffer);
        }, [&] {
            const auto result = use(buffer);
            std::lock_guard lock(_lock);
            if (result == Transfer::uncertain) {
                _quarantine = std::move(buffer);
            } else if (result == Transfer::done && capacity <= limit && generation == _generation && !_idle) {
                _idle = std::move(buffer);
                _capacity = capacity;
            }
            return result;
        });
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
    template <class Prepare, class Use>
    bool ordered(const void *destination, Prepare prepare, Use use) {
        const auto caller = std::this_thread::get_id();
        std::unique_lock lock(_lock);
        if (caller == _owner || caller == _packer) return false;
        const auto ticket = _next++;
        _available.wait(lock, [&] {
            return _stopped || (ticket == _turn && (!ownerActive() ||
                (destination && _destination && destination != _destination)));
        });
        if (_stopped) return false;
        _packer = caller;
        lock.unlock();
        const bool ready = prepare();
        lock.lock();
        _available.wait(lock, [&] { return !ownerActive(); });
        _packer = {};
        if (_stopped) return false; // discard speculative bytes after an unretired prefix
        ++_turn;
        _owner = caller;
        _destination = destination;
        lock.unlock();
        _available.notify_all();

        const auto result = ready ? use() : Transfer::failed;
        lock.lock();
        _stopped = result == Transfer::uncertain;
        _owner = {};
        _destination = nullptr;
        lock.unlock();
        _available.notify_all();
        return result == Transfer::done;
    }

    bool ownerActive() const { return _owner != std::thread::id{}; }

    std::mutex _lock;
    std::condition_variable _available;
    std::thread::id _owner, _packer;
    const void *_destination = nullptr;
    uint64_t _next = 0, _turn = 0;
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
