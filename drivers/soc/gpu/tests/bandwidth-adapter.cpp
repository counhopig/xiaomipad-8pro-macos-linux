/* SPDX-License-Identifier: MIT */
/* The DRAM votes against a recorded RPMh and a clock that the test moves. */
#include "GpuHost.h"
#include "GpuPlatform.h"
#include <array>
#include "Sm8750BandwidthVotes.h"
#include <atomic>

static int failures;
#define CHECK(x) do {if(!(x)) {std::printf("%s:%d: %s\n",__FILE__,__LINE__,#x);++failures;}} while(0)
using Rate=Sm8750BandwidthRate;
enum : uint32_t {Lowest=Sm8750BandwidthVotes::LowestPeak,Window=Sm8750BandwidthVotes::WindowMs,Hold=Sm8750BandwidthVotes::HoldMs};

/* ---- the kernel */

static std::atomic<uint64_t> clock_ns=1000000000;
struct A830Call {A830CallFn function;void *self;std::atomic<bool> pending=false;std::atomic<uint64_t> deadline=0;std::atomic<unsigned> entered=0;};
static A830Call storage[2],*calls[2];                             /* at once, later */
static unsigned made;
static std::atomic<unsigned> woken;                    /* times a thread ran */
uint64_t a830Now(void) {return clock_ns;}
uint64_t a830NsToAbs(uint64_t ns) {return ns;}
A830Call *a830CallAllocate(A830CallFn function,void *self)
{
    if(made>=2)return nullptr;
    A830Call *call=&storage[made];
    call->function=function;
    call->self=self;
    calls[made++]=call;
    return call;
}
bool a830CallEnter(A830Call *c) {c->deadline=0;++c->entered;return c->pending.exchange(true);}
bool a830CallEnterDelayed(A830Call *c,uint64_t deadline) {c->deadline=deadline;++c->entered;return c->pending.exchange(true);}
bool a830CallCancel(A830Call *c) {return c->pending.exchange(false);}
static void run()
{
    for(A830Call *c:calls)if(c->pending && c->deadline<=clock_ns) {c->pending=false;++woken;c->function(c->self,nullptr);}
}
static void pass(unsigned ms) {for(;ms;--ms) {clock_ns+=1000000;run();}}

extern "C" {volatile uint32_t sm8750_rpmh_drv2_owner;}
struct sm8750_rpmh_cmd {uint32_t addr,data,wait;};
static std::vector<std::array<uint32_t,3>> sent;       /* SH0, MC0, ACV */
static int refusal;
extern "C" int sm8750_rpmh_write_batch(uint32_t state,const sm8750_rpmh_cmd *c,unsigned count)
{
    CHECK(!state && count==3);
    if(refusal)return refusal;
    sent.push_back({c[0].data,c[1].data,c[2].data});
    return 0;
}
static uint32_t x(const std::array<uint32_t,3> &vote,unsigned bcm) {return vote[bcm]>>14&0x3fff;}
static uint32_t y(const std::array<uint32_t,3> &vote,unsigned bcm) {return vote[bcm]&0x3fff;}

/* An SM8750's cmd-db: 4800000 Hz a unit, SH0 64 and MC0 16 bytes wide. */
static Sm8750RpmhResources resources()
{
    Sm8750RpmhResources r{};
    r.sh0={0x50008,4800000,64,1,1,8};r.mc0={0x50004,4800000,16,0,1,8};r.acv={0x50000,0,0,0,1,8};
    return r;
}
static const Sm8750RpmhResources res=resources();
static const Sm8750RpmhIo io={nullptr,[](void *,uint32_t) {return 0u;},[](void *,uint32_t,uint32_t) {},[](void *,unsigned) {}};


int main()
{
    auto &v=Sm8750Bandwidth();
    sm8750_bandwidth(SM8750_BANDWIDTH_DISPLAY,4257792,800000);
    CHECK(!v.active() && !sm8750_bandwidth_settle() && sent.empty());
    CHECK(Sm8750BandwidthStart(nullptr,&res)==kIOReturnBadArgument);
    CHECK(!Sm8750BandwidthStart(&io,&res) && v.active() && sent.size()==1);
    /* The piano 120 Hz AB in 4800 kB/s units. Unsampled CPU clusters still request the maximum. */
    CHECK(x(sent[0],0)==887 && x(sent[0],1)==887 && y(sent[0],1)==15870 && sent[0][2]==0x60000001);
    sm8750_bandwidth(SM8750_BANDWIDTH_CPU0,0,Lowest);
    sm8750_bandwidth(SM8750_BANDWIDTH_CPU1,0,Lowest);
    pass(Hold);
    CHECK(sent.size()==2 && y(sent[1],1)==1823);
    const unsigned now=calls[0]->entered,later=calls[1]->entered;
    sm8750_bandwidth_nowake(SM8750_BANDWIDTH_CPU1,0,3187*4000);
    CHECK(calls[0]->entered==now && calls[1]->entered==later);
    sm8750_bandwidth_flush();
    CHECK(calls[0]->entered==now && calls[1]->entered==later+1);
    pass(Window-1);
    CHECK(sent.size()==2);
    pass(1);
    CHECK(sent.size()==3 && v.report().sent.peak==3187*4000);
    sm8750_bandwidth_nowake(SM8750_BANDWIDTH_UNDERRUN,0,3686*4000);
    CHECK(calls[0]->entered==now);
    sm8750_bandwidth_flush();
    run();
    CHECK(v.report().sent.peak==3686*4000 && sent.size()==4);
    CHECK(!v.park(true) && v.report().parked && v.report().sent==(Rate{4257792,Lowest}));
    sm8750_bandwidth(SM8750_BANDWIDTH_DISPLAY,5109350,800000);
    CHECK(!v.unpark() && v.report().sent==(Rate{5109350,3686*4000}));
    refusal=1;
    sm8750_bandwidth(SM8750_BANDWIDTH_DISPLAY,5109351,800000);
    run();
    CHECK(v.report().failed==1);
    refusal=0;
    pass(Hold);
    CHECK(v.report().sent.average==5109351 && made==2);
    CHECK(!Sm8750BandwidthStart(&io,&res) && made==2);
    return failures?1:0;
}
