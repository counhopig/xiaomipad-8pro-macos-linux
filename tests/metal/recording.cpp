// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <span>
#include <vector>

enum Packet { Start, Work, Wfi, CpBarrier, Payload, Sample, End, Release, Closed };
using Stream = std::vector<Packet>;
struct tu_cs : Stream {
    void reg_to_mem(uint64_t address, int) {
        assert(address == 8 || address == 16 || address == 80);
        push_back(address == 8 ? Start : address == 16 ? End : Sample);
    }
};
struct tu_cmd_buffer {
    struct { bool pass = false; } state;
    tu_cs draw_cs, cs;
};
using VkCommandBuffer = tu_cmd_buffer *;
auto tu_cmd_buffer_from_handle(VkCommandBuffer cmd) { return cmd; }
void tu_cs_emit_wfi(tu_cs *cs) { cs->push_back(Wfi); }
void tu_cs_emit_pkt7(tu_cs *cs, int, int count) { assert(count == 1); cs->push_back(CpBarrier); }
void tu_cs_emit(tu_cs *cs, int value) { assert(value == 1); cs->push_back(Payload); }
constexpr int CP_BARRIER = 1, VK_COMMAND_BUFFER_LEVEL_PRIMARY = 0, VK_SUCCESS = 0;
#define CP_ALWAYS_ON_COUNTER(x) 0
#define VK_NULL_HANDLE nullptr
#define _Nullable
#define __unsafe_unretained
#define nil nullptr
using QueueCall = int *;
using Units = unsigned;
using NSString = const char;
using NSError = int;
using SEL = NSString *;
using os_unfair_lock = int;
constexpr int OS_UNFAIR_LOCK_INIT = 0, MTLCommandBufferErrorOutOfMemory = 1;
struct AdrenoEvent { int _event; };
namespace adreno {
struct tu_darwin_closes { ~tu_darwin_closes() {} };
struct PoolMutex {
    int acquisitions = 0;
    bool held = false;
    void lock() { assert(!held); held = true; ++acquisitions; }
    void unlock() { assert(held); held = false; }
};
struct Device {
    PoolMutex commandsMutex;
    Device *handle = this;
    int commands = 2;
    int frees = 0;
    size_t returned = 0;
};
Device &state(Device *gpu) { return *gpu; }
}
struct AdrenoDevice {
    adreno::Device gpu;
    adreno::Device *_gpu = &gpu;
};
struct AdrenoMemory { bool _givenUp = false; int _surface = 1; };
struct AdrenoFence {};
struct AdrenoResidencySet {};
struct MeshMemory { NSString *shortage() { return "mesh"; } };
int uses, conversions, error;
void IOSurfaceIncrementUseCount(int) { ++uses; }
void IOSurfaceDecrementUseCount(int) { --uses; }
NSError *commandBufferError(int, NSString *) { return &error; }
NSString *NSStringFromSelector(SEL s) { return s; }
uint64_t mach_absolute_time() { return 99; }
namespace adreno {
struct EventPoint { int event; uint64_t value; };
struct Step {};
struct Dispatch {};
VkCommandBuffer begin(Device *, int, void *) { return new tu_cmd_buffer; }
uint64_t hostTime(Device *, uint64_t t) { ++conversions; return t + 1; }
}
int vkEndCommandBuffer(VkCommandBuffer cmd) { cmd->cs.push_back(Closed); return VK_SUCCESS; }
constexpr Units everyUnit = 255;
struct Barrier {
    Units src = 0, dst = 0;
    void add(Units a, Units b) { src = a; dst = b; }
};
void record(VkCommandBuffer cmd, Barrier b) {
    assert(b.src == everyUnit && b.dst == everyUnit);
    cmd->cs.push_back(Release);
}
struct Hazards {
    AdrenoMemory memory;
    bool cleared = false;
    Barrier take() { return {}; }
    void forEach(auto f) { f(&memory, true); }
    void clear() { cleared = true; }
};
struct Slice { void *contents; uint64_t address; };
struct Upkeep {
    uint64_t ticks[2] = {11, 22};
    int allocations = 0;
    bool released = false;
    AdrenoDevice *_device;
    std::vector<VkCommandBuffer> _commands;
    void begin(AdrenoDevice *device) { _device = device; }
    void retain(AdrenoEvent *) {}
    void retain(VkCommandBuffer cmd) { _commands.push_back(cmd); }
    Slice allocate(size_t bytes) { assert(bytes == sizeof ticks); ++allocations; return {ticks, 8}; }
    bool lacksMemory() { return false; }
    void release();
    void finishRelease() {
        const auto &gpu = *_device->_gpu;
        assert(!gpu.commandsMutex.held);
        assert(gpu.commandsMutex.acquisitions == int(!_commands.empty()));
        assert(gpu.frees == int(!_commands.empty()) && gpu.returned == _commands.size());
        _commands.clear();
        released = true;
    }
};
struct Commit {
    void finish(NSError *);
    bool _feedback;
    std::vector<std::unique_ptr<class Recording>> _recordings;
    struct Interval { uint64_t start, end; };
    Interval reported = {};
};
void vkFreeCommandBuffers(adreno::Device *retiring, int pool, uint32_t count, const VkCommandBuffer *commands) {
    assert(retiring->commandsMutex.held && count && pool == retiring->commands);
    ++retiring->frees;
    retiring->returned += count;
    for (uint32_t i = 0; i < count; ++i) delete commands[i];
}
// Driver definitions
void Recording::failWith(NSError *e) { _failure = e; }
void Recording::failWithoutMemoryFor(NSString *) { failWith(&error); }

void emptyCommit(bool feedback) {
    AdrenoDevice device{};
    Commit batch{feedback, {}};
    std::vector<std::unique_ptr<Recorded>> all;
    commit(&batch, all, &device);
    assert(batch._recordings.size() == 1);
    auto &r = *batch._recordings.front();
    r.close();
    assert(r.segments().size() == 1 && !r.segments().front().commands);
    batch.finish(nullptr);
    assert(r.upkeep.released && !uses && r.segments().empty());
    assert(batch.reported.start == (feedback ? 99 : 0));
}

enum Mode { Classic, Feedback, Silent };
void check(Mode mode, int count, bool sample, bool ran, bool mesh) {
    AdrenoDevice device{};
    AdrenoEvent event{3};
    Commit batch{mode == Feedback, {}};
    std::vector<std::unique_ptr<Recorded>> all;
    if (mode == Classic) batch._recordings.push_back(std::make_unique<Recording>(&device));
    else all.push_back(std::make_unique<Recorded>(&device));
    Recording &r = mode == Classic ? *batch._recordings.front() : *all.front()->recording;
    for (int i = 0; i < count; ++i) {
        r.call(&error);
        r.waitForEvent(&event, i);
        r.commands()->cs.push_back(Work);
        if (sample) explicitSample(r);
        r.signalEvent(&event, i + 1);
    }
    if (count > 1) { r.call(&error); r.waitForEvent(&event, 42); }
    if (mode != Classic) commit(&batch, all, &device);
    if (mesh) r.meshMemory = std::make_unique<MeshMemory>();
    r.close();
    assert(!r.segments().empty());
    const bool timed = count && mode != Silent;
    assert(r.upkeep.allocations == int(timed) && uses == 1);
    Stream actual, expected;
    int calls = 0, signals = 0;
    for (const Segment &s : r.segments()) {
        if (s.call) {
            assert(calls == signals);
            if (!calls) assert(actual.empty());
            assert(s.waits.size() == 1 && s.waits.front().value == uint64_t(calls == count ? 42 : calls));
            ++calls;
        }
        if (s.commands) {
            auto &cs = s.commands->cs;
            actual.insert(actual.end(), cs.begin(), cs.end());
        }
        if (!s.signals.empty()) {
            assert(s.commands && std::ranges::count(s.commands->cs, Work) == 1);
            ++signals;
            assert(s.signals.front().value == uint64_t(signals) && actual.back() == Closed);
        }
    }
    assert(calls == count + (count > 1) && signals == count);
    if (timed) expected.push_back(Start);
    if (timed && mode == Feedback) expected.insert(expected.end(), {Release, Closed});
    for (int i = 0; i < count; ++i) {
        expected.push_back(Work);
        if (sample) expected.insert(expected.end(), {Wfi, CpBarrier, Payload, Sample});
        if (timed && i + 1 == count) expected.insert(expected.end(), {Wfi, CpBarrier, Payload, End});
        expected.insert(expected.end(), {Release, Closed});
    }
    assert(actual == expected);
    conversions = 0;
    Recording::Times times = {};
    if (mode == Classic) times = r.finish(ran);
    else {
        batch.finish(ran ? nullptr : &error);
        times = {batch.reported.start, batch.reported.end};
    }
    assert(conversions == (ran && timed ? 2 : 0));
    if (mode == Silent) assert(!times.start && !times.end);
    else assert(times.start == (ran && timed ? 12 : 99) && times.end == (ran && timed ? 23 : 99));
    assert(bool(r.failure()) == (ran && mesh));
    assert(!uses && !r.meshMemory && r.upkeep.released && r.hazards.cleared && r.segments().empty());
}
// Mirror the long-stream backend batch. finishRelease checks the guard and free counts.
static void mixedBatch() {
    AdrenoDevice device;
    Upkeep upkeep;
    upkeep.begin(&device);
    upkeep._commands = {new tu_cmd_buffer, nullptr, new tu_cmd_buffer, new tu_cmd_buffer, nullptr, new tu_cmd_buffer};
    upkeep.release();
    assert(upkeep.released);
}

int main() {
    mixedBatch();
    emptyCommit(false);
    emptyCommit(true);
    for (Mode mode : {Classic, Silent, Feedback})
        for (int count : {0, 1, 4})
            for (bool sample : {false, true})
                for (bool ran : {true, false})
                    for (bool mesh : {false, true}) check(mode, count, sample, ran, mesh);
}
