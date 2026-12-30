/* SPDX-License-Identifier: MIT */
/* Host double of GpuPlatform.h (GPU_HOST_TEST): the XNU wait-event and thread-call contract on std::thread, written for
 * the A830Irq/A830Fence/A830SelfTest tests. Semantics kept from XNU:
 *   - GpuAssertWait registers the calling thread on the event with a deadline; GpuWakeup wakes every registered waiter
 *     (also before it blocks, so GpuBlock then returns at once); GpuClearWait withdraws the registration; GpuBlock
 *     returns AWAKENED, TIMED_OUT or INTERRUPTED (HostAbort, THREAD_ABORTSAFE);
 *   - thread calls run on one worker each (THREAD_CALL_OPTIONS_ONCE: never concurrently with themselves; an entry while the
 *     call runs makes it run once more afterwards); enter of a pending call returns true; cancel only stops a call that has
 *     not started.
 * Absolute time is nanoseconds that stand still while the host does not run the test: at most Step passes from one reading to the next,
 * and whoever waits for a deadline reads it more often. A busy host slows a test down and does not change what it sees. */
#include "HostSched.h"
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <vector>

namespace {
using Clock=std::chrono::steady_clock;

struct Waiter {
    std::thread::id id;
    void *event=nullptr;
    uint64_t deadline=0;
    int result=GpuWaitAwakened;
    bool waiting=false,blocked=false,abort=false;
};

std::mutex &lock() {static std::mutex m;return m;}
std::condition_variable &changed() {static std::condition_variable c;return c;}
std::vector<Waiter *> &waiters() {static std::vector<Waiter *> v;return v;}
/* Aborts aimed at threads that have not waited yet (they register on their first wait). */
std::vector<std::thread::id> &pendingAborts() {static std::vector<std::thread::id> v;return v;}
bool gLastExact=false;

struct Registered {
    Waiter waiter;
    Registered()
    {
        waiter.id=std::this_thread::get_id();
        std::lock_guard<std::mutex> g(lock());
        waiters().push_back(&waiter);
        auto &p=pendingAborts();
        auto at=std::find(p.begin(),p.end(),waiter.id);
        if(at!=p.end()) {waiter.abort=true;p.erase(at);}
    }
    ~Registered()
    {
        std::lock_guard<std::mutex> g(lock());
        auto &v=waiters();
        v.erase(std::remove(v.begin(),v.end(),&waiter),v.end());
    }
};
Waiter &self() {thread_local Registered registered;return registered.waiter;}

constexpr uint64_t Step=100000;
/* Until something changes or the deadline may have come. */
void waitFor(std::unique_lock<std::mutex> &held,uint64_t deadline)
{
    if(deadline==UINT64_MAX)changed().wait(held);
    else changed().wait_for(held,std::chrono::nanoseconds(std::min(Step/2,deadline-std::min(deadline,GpuNow()))));
}
}

static thread_local uint64_t manualTime;
void HostSetTime(uint64_t ns) {manualTime=ns;}
void HostAdvance(uint64_t ns) {if(manualTime)manualTime+=ns;}
uint64_t GpuNow(void)
{
    if(manualTime)return manualTime;
    static std::mutex reading;
    static uint64_t last,now=Step;
    std::lock_guard<std::mutex> g(reading);
    const uint64_t real=uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count());
    now+=std::min(real-last,Step);
    last=real;
    return now;
}
uint64_t GpuNsToAbs(uint64_t ns) {return ns;}
uint64_t GpuAbsToNs(uint64_t abs) {return abs;}

int GpuAssertWait(void *event,uint64_t deadline,bool,bool exact)
{
    Waiter &w=self();
    std::lock_guard<std::mutex> g(lock());
    gLastExact=exact;
    if(w.abort) {w.abort=false;w.waiting=false;w.result=GpuWaitInterrupted;return GpuWaitInterrupted;}
    w.event=event;w.deadline=deadline;w.waiting=true;w.result=GpuWaitWaiting;
    return GpuWaitWaiting;
}

int GpuBlock(void)
{
    Waiter &w=self();
    std::unique_lock<std::mutex> g(lock());
    w.blocked=true;
    while(w.waiting) {
        if(w.abort) {w.abort=false;w.waiting=false;w.result=GpuWaitInterrupted;break;}
        if(GpuNow()>=w.deadline) {w.waiting=false;w.result=GpuWaitTimedOut;break;}
        /* A manual clock has no relation to a steady-clock deadline. Only a wake can advance this thread. */
        if(manualTime)changed().wait(g);
        else waitFor(g,w.deadline);
    }
    w.blocked=false;
    return w.result==GpuWaitWaiting?GpuWaitAwakened:w.result;
}

void GpuClearWait(void)
{
    Waiter &w=self();
    std::lock_guard<std::mutex> g(lock());
    w.waiting=false;w.result=GpuWaitAwakened;
}

void GpuWakeup(void *event)
{
    std::lock_guard<std::mutex> g(lock());
    for(Waiter *w:waiters())
        if(w->waiting && w->event==event) {w->waiting=false;w->result=GpuWaitAwakened;}
    changed().notify_all();
}

void HostAbort(std::thread::id thread)
{
    std::lock_guard<std::mutex> g(lock());
    bool found=false;
    for(Waiter *w:waiters())
        if(w->id==thread) {
            found=true;
            if(w->waiting) {w->waiting=false;w->result=GpuWaitInterrupted;}
            else w->abort=true;
        }
    if(!found)pendingAborts().push_back(thread);
    changed().notify_all();
}

unsigned HostWaiting(void *event,bool blocked)
{
    std::lock_guard<std::mutex> g(lock());
    unsigned n=0;
    for(Waiter *w:waiters())if(w->waiting && w->event==event && (!blocked || w->blocked))++n;
    return n;
}

/* ---- thread calls ---- */
struct GpuCall {
    GpuCallFn function=nullptr;
    void *param0=nullptr;
    bool pending=false,running=false,stop=false;
    uint64_t deadline=0,runs=0;
    std::thread worker;
};

namespace {
std::vector<GpuCall *> &calls() {static std::vector<GpuCall *> v;return v;}
bool gManual=false;
uint64_t gDelayed=0;

void work(GpuCall *call)
{
    std::unique_lock<std::mutex> g(lock());
    for(;;) {
        while(!call->stop && (gManual || !call->pending || GpuNow()<call->deadline)) {
            if(!gManual && call->pending)waitFor(g,call->deadline);
            else changed().wait(g);
        }
        if(call->stop)return;
        call->pending=false;call->running=true;
        g.unlock();
        call->function(call->param0,nullptr);
        g.lock();
        call->running=false;++call->runs;
        changed().notify_all();
    }
}
}

GpuCall *GpuCallAllocate(GpuCallFn function,void *param0)
{
    GpuCall *call=new GpuCall;
    call->function=function;call->param0=param0;
    {
        std::lock_guard<std::mutex> g(lock());
        calls().push_back(call);
    }
    call->worker=std::thread(work,call);
    return call;
}

bool GpuCallEnter(GpuCall *call)
{
    std::lock_guard<std::mutex> g(lock());
    const bool was=call->pending;
    call->pending=true;call->deadline=0;
    changed().notify_all();
    return was;
}

bool GpuCallEnterDelayed(GpuCall *call,uint64_t deadline)
{
    std::lock_guard<std::mutex> g(lock());
    const bool was=call->pending;
    call->pending=true;call->deadline=deadline;
    changed().notify_all();
    return was;
}

bool GpuCallCancel(GpuCall *call)
{
    std::lock_guard<std::mutex> g(lock());
    const bool was=call->pending;
    call->pending=false;
    changed().notify_all();
    return was;
}

void GpuSleepUs(uint32_t microseconds) {std::this_thread::sleep_for(std::chrono::microseconds(microseconds));}
void GpuDelayUs(uint32_t microseconds)
{
    {std::lock_guard<std::mutex> g(lock());gDelayed+=microseconds;}
    std::this_thread::sleep_for(std::chrono::microseconds(microseconds));
}

void HostManualCalls(bool manual)
{
    std::unique_lock<std::mutex> g(lock());
    gManual=manual;
    changed().notify_all();
    if(manual)changed().wait(g,[] {
        return std::none_of(calls().begin(),calls().end(),[](GpuCall *call) {return call->running;});
    });
}

unsigned HostRunCalls(bool ignore_deadline)
{
    std::vector<GpuCall *> due;
    {
        std::lock_guard<std::mutex> g(lock());
        const uint64_t now=GpuNow();
        for(GpuCall *call:calls())
            if(call->pending && !call->running && (ignore_deadline || now>=call->deadline)) {
                call->pending=false;call->running=true;due.push_back(call);
            }
    }
    for(GpuCall *call:due) {
        call->function(call->param0,nullptr);
        std::lock_guard<std::mutex> g(lock());
        call->running=false;++call->runs;
        changed().notify_all();
    }
    return unsigned(due.size());
}

bool HostCallPending(GpuCall *call)
{
    std::lock_guard<std::mutex> g(lock());
    return call->pending || call->running;
}

uint64_t HostCallRuns(GpuCall *call)
{
    std::lock_guard<std::mutex> g(lock());
    return call->runs;
}

bool HostCallsIdle(unsigned timeout_ms)
{
    const Clock::time_point until=Clock::now()+std::chrono::milliseconds(timeout_ms);
    std::unique_lock<std::mutex> g(lock());
    for(;;) {
        bool busy=false;
        const uint64_t now=GpuNow();
        for(GpuCall *call:calls())if(call->running || (call->pending && now>=call->deadline))busy=true;
        if(!busy)return true;
        if(Clock::now()>=until)return false;
        changed().wait_until(g,std::min(until,Clock::now()+std::chrono::milliseconds(1)));
    }
}

void HostShutdown(void)
{
    std::vector<GpuCall *> all;
    {
        std::lock_guard<std::mutex> g(lock());
        all=calls();
        for(GpuCall *call:all)call->stop=true;
        changed().notify_all();
    }
    for(GpuCall *call:all)if(call->worker.joinable())call->worker.join();
    std::lock_guard<std::mutex> g(lock());
    for(GpuCall *call:all)delete call;
    calls().clear();
}

uint64_t HostDelayed(void)
{
    std::lock_guard<std::mutex> g(lock());
    return gDelayed;
}

bool HostLastExact(void)
{
    std::lock_guard<std::mutex> g(lock());
    return gLastExact;
}
