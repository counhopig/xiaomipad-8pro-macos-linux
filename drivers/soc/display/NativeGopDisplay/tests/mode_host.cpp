// SPDX-License-Identifier: BSD-2-Clause-Patent
// run-host.sh appends the actual mode methods. The port can only publish
// while it holds this same recursive work-loop gate.
#include "DpOutput.h"
#include "GopExternal.h"
#include "GopCompose.h"
#include <functional>
#include <cassert>
#include <cstring>
#include <atomic>
#include <chrono>
#include <future>
#include <mutex>

using namespace std::chrono_literals;
using IOReturn = int;
inline constexpr int kIOReturnSuccess = 0, kIOReturnBadArgument = -1, kIOReturnNoResources = -2,
              kIOReturnNoDevice = -3, kIOReturnNotReady = -4, kIOReturnTimeout = -5,
              kIOReturnAborted = -6, kIOReturnIOError = -7;
constexpr unsigned kColorID = 10, kTimingID = 1000;
class OSObject {};
struct Loop {
    std::recursive_mutex lock;
    static inline thread_local unsigned depth;
    bool worker = false;
    bool inGate() { return depth != 0; }
    bool onThread() { return worker; }
    template<class Action>
    int runAction(Action action, OSObject *owner, void *a = nullptr, void *b = nullptr, void *c = nullptr, void *d = nullptr)
    {
        std::lock_guard guard(lock);
        ++depth;
        int result = action(owner, a, b, c, d);
        --depth;
        return result;
    }
};
struct IOService {
    std::atomic<int> refs{1};
    std::function<int(Sm8750DpModeRequest &)> select;
    void retain() { ++refs; }
    void release() { --refs; }
    int callPlatformFunction(const char *name, bool, void *r, void *, void *, void *)
    {
        assert(!std::strcmp(name, kSm8750DpModeFunction));
        return select(*static_cast<Sm8750DpModeRequest *>(r));
    }
};

using Job = gopcompose::Job;
constexpr int THREAD_UNINT = 1;
void IOLockLock(std::mutex *lock) { lock->lock(); }
void IOLockUnlock(std::mutex *lock) { lock->unlock(); }
void IOLockSleep(std::mutex *, void *, int) { std::abort(); }
struct NativeGopDisplay : OSObject {
    Loop loop;
    Loop *getWorkLoop() { return &loop; }
    bool isExternal() { return true; }
    IOService service, *fDisplayPort = &service;
    Sm8750DpDisplay fExternal = gopexternal::nothing(kTimingID);
    bool fPlugged = false, fResting = false, fUnfinished = false, refuse = false;
    std::mutex lock, *fCopyLock = &lock;
    gopcompose::Pipeline fPipe;
    gopcompose::Connector fConnector;
    unsigned starts = 0, plugs = 0, drains = 0;
    void queueRefresh(Job &) { assert(!fResting); }
    void swap_begin_gated() { ++starts; }
    void hotPlug_notify(unsigned value) { plugs += value; }
    void unplug_gated() { fPlugged = false; }
    bool createDisplayAttributes() { return !publishMode(fExternal.modes[fExternal.current].id); }
    int plug_gated(uint64_t, const Sm8750DpDisplay &, Sm8750DpState);
    static int plugged(void *, uint64_t, const Sm8750DpDisplay *, Sm8750DpState);
    static void unplugged(void *, uint64_t);
    static void quiesce(void *, uint64_t);
    uint64_t fEpoch = 0, fModeSequence = 0;
    unsigned published = kTimingID, width = 1920, height = 1080;
    int set_digital_out_mode(unsigned, unsigned);
    void stripExternal_gated(bool) { assert(fConnector.frozen); ++drains; }
    void setExternalMode_gated(const Sm8750DpDisplay::Mode &m) { width = m.timing.width; height = m.timing.height; }
    int publishMode(unsigned id) { published = id; return 0; }
};
bool iomfbSetDisplayRefreshProperties(NativeGopDisplay *d) { return !d->refuse; }

// run-host.sh appends the provider commit method as well.
struct Port {
    sm8750dp::DpSelections modes;
    std::mutex mutex, *lock = &mutex;
    NativeGopDisplay *context;
    Sm8750DpModeClient v2{NativeGopDisplay::plugged, NativeGopDisplay::quiesce, NativeGopDisplay::unplugged};
    uint64_t token = 0;
    int publication = 0;
    bool published = false, retryPublication = false;
    unsigned retries = 0;
    bool wanted() { return true; }
    void retry(unsigned ms) { assert(ms == 50); ++retries; }
    bool commit(const Sm8750DpDisplay &, Sm8750DpState);
};

int main()
{
    NativeGopDisplay d;
    auto sink = d.fExternal;
    sink.count = 2;
    sink.modes[1] = sink.modes[0];
    sink.modes[1].id++;
    sink.modes[1].timing.width = 2560;
    sink.modes[1].timing.height = 1440;
    {
        NativeGopDisplay active;
        Port port;
        port.context = &active;
        auto next = sink;
        assert(port.commit(next, kSm8750DpActive));
        active.quiesce(&active, 1);
        const auto previous = active.fConnector.generation - 1;
        active.refuse = true;
        next.current = 1;
        port.token = 1;
        assert(!port.commit(next, kSm8750DpActive) && port.retries == 1);
        port.token = 0;
        --port.retries;
        assert(!port.commit(next, kSm8750DpActive) && !port.retries);
        active.refuse = false;
        assert(active.published == 1001 && active.starts > 1 && !active.fConnector.frozen);
        assert(!active.fConnector.submit(previous));
        assert(active.fConnector.submit(active.fConnector.generation));
    }
    auto choose = [&](unsigned id) { return d.set_digital_out_mode(kColorID, id); };
    assert(choose(1000) == kIOReturnNoDevice);
    auto publish = [&](uint64_t epoch, unsigned index, Sm8750DpState state = kSm8750DpActive) {
        auto actual = sink;
        actual.current = index;
        return d.plugged(&d, epoch, &actual, state);
    };
    assert(!publish(1, 0) && d.plugs == 1 && d.starts == 1);
    assert(choose(999) == kIOReturnBadArgument);
    d.loop.worker = true;
    assert(choose(1000) == kIOReturnNotReady);
    d.loop.worker = false;
    d.loop.runAction([&](auto...) { assert(choose(1000) == kIOReturnNotReady); return 0; }, &d);
    d.service.select = [&](auto &r) {
        assert(!d.loop.inGate() && r.timing == sink.modes[1].timing && r.epoch == 1);
        return kIOReturnTimeout;
    };
    assert(choose(1001) == kIOReturnTimeout);
    assert(d.published == 1000 && d.width == 1920 && d.height == 1080);

    // Re-enter the very same gate from another thread while Select waits.
    d.service.select = [&](auto &r) {
        assert(!d.loop.inGate() && d.service.refs == 2 && r.sequence == 2);
        auto callback = std::async(std::launch::async, [&] {
            d.quiesce(&d, r.epoch);
            assert(d.fConnector.frozen && !d.drains && d.published == 1000);
            return publish(r.epoch, 1);
        });
        assert(callback.wait_for(2s) == std::future_status::ready);
        return callback.get();
    };
    assert(!choose(1001) && d.published == 1001 && d.width == 2560 && d.height == 1440 && d.drains == 1);
    d.service.select = [&](auto &r) {
        d.quiesce(&d, r.epoch);
        assert(!publish(r.epoch, 1));
        return kIOReturnIOError; // previous timing restarted
    };
    assert(choose(1000) == kIOReturnIOError && d.published == 1001 && d.plugs == 1);
    d.quiesce(&d, 1);
    const auto before = d.starts;
    assert(!publish(1, 1, kSm8750DpResting));
    d.service.select = [&](auto &r) { return publish(r.epoch, 0, kSm8750DpResting); };
    assert(!choose(1000) && d.fConnector.frozen && d.starts == before && d.published == 1000);
    assert(!publish(1, 1) && !d.fConnector.frozen && d.starts == before + 1 && d.published == 1001);
    d.refuse = true;
    assert(publish(1, 1) == kIOReturnNoResources);
    d.refuse = false;
    assert(!publish(1, 1));

    // Reverse the two arrivals. A same-ID request must still reach DP.
    std::promise<void> entered, resume;
    const auto first = d.fModeSequence + 1;
    d.service.select = [&](auto &r) {
        if (r.sequence == first) {
            entered.set_value();
            resume.get_future().wait();
            return kIOReturnAborted;
        }
        assert(r.sequence == first + 1);
        return publish(r.epoch, 1);
    };
    auto slow = std::async(std::launch::async, [&] { return choose(1000); });
    assert(entered.get_future().wait_for(2s) == std::future_status::ready);
    assert(!choose(1001));
    resume.set_value();
    assert(slow.get() == kIOReturnAborted && d.published == 1001);

    d.service.select = [&](auto &r) {
        d.unplugged(&d, r.epoch);
        assert(!d.fPlugged && publish(r.epoch, 0) == kIOReturnNoDevice);
        assert(!publish(2, 0));
        d.unplugged(&d, r.epoch);
        assert(publish(r.epoch, 1) == kIOReturnNoDevice);
        return kIOReturnNoDevice;
    };
    assert(choose(1001) == kIOReturnNoDevice && d.fPlugged && d.published == 1000);
    assert(d.service.refs == 1 && d.plugs == 2 && d.fEpoch == 2);
    d.fModeSequence = UINT64_MAX;
    uint64_t expected = 1;
    d.service.select = [&](auto &r) { assert(r.sequence == expected++); return 0; };
    assert(!choose(1000) && !choose(1001));
    d.unplugged(&d, 2);
    d.fEpoch = UINT64_MAX;
    assert(!publish(1, 0));
    d.unplugged(&d, 1);
    assert(publish(UINT64_MAX, 1) == kIOReturnNoDevice);
}
