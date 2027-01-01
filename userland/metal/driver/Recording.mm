// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "Recording.h"
#import "Events.h"
#import "MeshDraws.h"

#include <algorithm>
#include <mach/mach_time.h>

NSError *commandBufferError(MTLCommandBufferError code, NSString *text) {
    return [NSError errorWithDomain:MTLCommandBufferErrorDomain code:code userInfo:@{NSLocalizedDescriptionKey: text}];
}

Recording::Recording(AdrenoDevice *device, Timing timing) : device(device), _timing(timing) { upkeep.begin(device); }
Recording::~Recording() = default;

VkCommandBuffer Recording::commands() {
    if (_segments.empty() || !_segments.back().signals.empty()) _segments.emplace_back();
    VkCommandBuffer &commands = _segments.back().commands;
    if (commands) return commands;
    commands = adreno::begin(device->_gpu, VK_COMMAND_BUFFER_LEVEL_PRIMARY, nullptr);
    upkeep.retain(commands);
    if (_timing == Timing::Classic && !_times.contents) {
        _times = upkeep.allocate(sizeof(Times));
        adreno::writeTimestamp(commands, _times.address, false);
    }
    return commands;
}

// Metal 4 can encode the entire buffer before preCommit tells us whether anyone needs the times.
// Put the start read before the first primary, after its call and waits, in the same submission.
// Signals stay with the work. No primary means finish uses its usual host-time fallback.
void Recording::requestFeedback() {
    for (auto it = _segments.begin(); it != _segments.end(); ++it) {
        if (!it->commands) continue;
        Segment start = {};
        start.call = it->call;
        it->call = nil;
        start.waits.swap(it->waits);
        start.commands = adreno::begin(device->_gpu, VK_COMMAND_BUFFER_LEVEL_PRIMARY, nullptr);
        upkeep.retain(start.commands);
        _times = upkeep.allocate(sizeof(Times));
        adreno::writeTimestamp(start.commands, _times.address, false);
        _segments.insert(it, std::move(start));
        return;
    }
}

void Recording::step(adreno::Step step, uint64_t record, uint32_t width, uint32_t height, std::initializer_list<AdrenoMemory *> read,
                     AdrenoMemory *written) {
    for (AdrenoMemory *memory : read)
        if (memory) hazards.access(memory, bit(UnitCompute), 0);
    if (written) hazards.access(written, 0, bit(UnitCompute));
    recordBarrier();
    this->step(step, record, {.threadsPerGrid = {width, height, 1}});
}
void Recording::step(adreno::Step step, uint64_t record, const adreno::Dispatch &grid) {
    steps++;
    if (!adreno::step(device->_gpu, commands(), step, record, grid)) failWithoutMemoryFor(@"a pipeline");
}

void Recording::failWith(NSError *error) {
    logRefusal(error.localizedDescription);
    os_unfair_lock_lock(&_lock);
    _failure = _failure ?: error;
    os_unfair_lock_unlock(&_lock);
}
void Recording::fail(NSString *reason) { failWith(commandBufferError(MTLCommandBufferErrorInvalidResource, reason)); }
void Recording::failWithoutMemoryFor(NSString *what) {
    const bool lost = adreno::lost(device->_gpu);      // which gives nobody memory
    failWith(commandBufferError(lost ? MTLCommandBufferErrorDeviceRemoved : MTLCommandBufferErrorOutOfMemory,
                                [@"out of memory for " stringByAppendingString:what]));
}

void Recording::use(AdrenoResidencySet *set) {
    if (!set) return;                                  // see Submissions::add
    os_unfair_lock_lock(&_lock);
    _residencySets.push_back(set);
    os_unfair_lock_unlock(&_lock);
}

void Recording::waitForEvent(AdrenoEvent *event, uint64_t value) {
    if (_segments.empty() || _segments.back().commands || !_segments.back().signals.empty()) _segments.emplace_back();
    _segments.back().waits.push_back({event->_event, value});
    upkeep.retain(event);
}
void Recording::waitBeforeAll(AdrenoEvent *event, uint64_t value) {
    if (_segments.empty()) _segments.emplace_back();
    _segments.front().waits.push_back({event->_event, value});
    upkeep.retain(event);
}
void Recording::signalEvent(AdrenoEvent *event, uint64_t value) {
    if (_segments.empty()) _segments.emplace_back();
    _segments.back().signals.push_back({event->_event, value});
    upkeep.retain(event);
}

void Recording::call(QueueCall call) {
    if (!_segments.empty()) {
        const Segment &last = _segments.back();
        if (last.call || last.commands || !last.waits.empty() || !last.signals.empty()) _segments.emplace_back();
    } else {
        _segments.emplace_back();
    }
    _segments.back().call = [call copy];
}

void Recording::updateFence(AdrenoFence *fence, Units after) {
    const auto known = std::ranges::find(_updatedFences, fence, &std::pair<AdrenoFence *, Units>::first);
    if (known == _updatedFences.end()) _updatedFences.push_back({fence, after});
    else known->second |= after;
}
void Recording::waitForFence(AdrenoFence *fence, Units before) {
    for (const auto &[updated, by] : _updatedFences)
        if (updated == fence) hazards.wait(by, before);
}

void Recording::close() {
    VkCommandBuffer last = VK_NULL_HANDLE;
    for (const Segment &segment : _segments)
        if (segment.commands) last = segment.commands;
    if (last && _times.contents) adreno::writeTimestamp(last, _times.address + offsetof(Times, end), true);
    else if (_segments.empty()) _segments.emplace_back();
    // What later command buffers find in memory is what this one left there, so no hazard reaches from one into the next.
    Barrier everything;
    everything.add(everyUnit, everyUnit);
    for (const Segment &segment : _segments) {
        if (!segment.commands) continue;
        record(segment.commands, everything);
        if (vkEndCommandBuffer(segment.commands) != VK_SUCCESS) failWithoutMemoryFor(@"commands");
    }
    if (upkeep.lacksMemory()) failWithoutMemoryFor(@"arguments");
    hazards.forEach([&](AdrenoMemory *memory, bool) { if (memory->_givenUp) failWithoutMemoryFor(@"a resource that was purgeable"); });
    // From here until it is done, and no longer, or their owners would find no surface free for the next frame.
    hazards.forEach([](AdrenoMemory *memory, bool) { if (memory->_surface) IOSurfaceIncrementUseCount(memory->_surface); });
}

Recording::Times Recording::finish(bool ran) {
    const uint64_t now = mach_absolute_time();
    Times times = {now, now};
    if (ran && !_failure && _times.contents) {
        Times ticks;
        memcpy(&ticks, _times.contents, sizeof ticks);
        times = {adreno::hostTime(device->_gpu, ticks.start), adreno::hostTime(device->_gpu, ticks.end)};
    }
    if (meshMemory && ran && !_failure)
        if (NSString *shortage = meshMemory->shortage()) failWith(commandBufferError(MTLCommandBufferErrorOutOfMemory, shortage));
    meshMemory.reset();
    // A client may keep the command buffer long after; what it used is free from here on.
    hazards.forEach([](AdrenoMemory *memory, bool) { if (memory->_surface) IOSurfaceDecrementUseCount(memory->_surface); });
    upkeep.release();
    hazards.clear();
    _segments.clear();
    _updatedFences.clear();
    _residencySets.clear();
    _times = {};
    return times;
}
