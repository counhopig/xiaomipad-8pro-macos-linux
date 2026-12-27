/* SPDX-License-Identifier: MIT */
#include "GpuPlatform.h"
#include "Sm8750BandwidthVotes.h"

namespace {
/* Display and CPU demands can arrive before GPU start, even before the kernel runs constructors. */
constinit Sm8750BandwidthVotes votes;
constinit Sm8750RpmhHost bandwidthHost{};
constinit GpuMutex sending;
constinit GpuSpin lock;
GpuCall *nowCall,*laterCall;
void settle(void *,void *) {votes.settle();}
}

Sm8750BandwidthVotes &Sm8750Bandwidth() {return votes;}

int32_t Sm8750BandwidthStart(const Sm8750RpmhIo *drv2,const Sm8750RpmhResources *resources)
{
    if(!drv2 || !resources)return kIOReturnBadArgument;
    if(votes.active())return votes.settle()?kIOReturnIOError:kIOReturnSuccess;
    if(!sending.init() || !lock.init())return kIOReturnNoMemory;
    if(!nowCall)nowCall=GpuCallAllocate(settle,nullptr);
    if(!laterCall)laterCall=GpuCallAllocate(settle,nullptr);
    if(!nowCall || !laterCall)return kIOReturnNoMemory;
    Sm8750RpmhHostInit(&bandwidthHost,drv2,resources);
    /* GpuSpin saves the interrupt mask of its current holder until unlock(). */
    const Sm8750BandwidthEnv env={
        nullptr,
        [](void *) {return GpuNow();},
        [](void *,uint64_t ns) {return GpuNsToAbs(ns);},
        [](void *) {sending.lock();},
        [](void *) {sending.unlock();},
        [](void *) {lock.lock();return uintptr_t(0);},
        [](void *,uintptr_t) {lock.unlock();},
        [](void *) {GpuCallEnter(nowCall);},
        [](void *,uint64_t at) {GpuCallEnterDelayed(laterCall,at);},
        [](void *) {GpuCallCancel(laterCall);},
        [](void *,uint32_t avg,uint32_t peak) {return Sm8750RpmhHostDdr(&bandwidthHost,avg,peak);}
    };
    return votes.start(env)?kIOReturnIOError:kIOReturnSuccess;
}

extern "C" void sm8750_bandwidth(unsigned user,uint32_t average_kbps,uint32_t peak_kbps)
{votes.need(user,{average_kbps,peak_kbps});}
extern "C" void sm8750_bandwidth_nowake(unsigned user,uint32_t average_kbps,uint32_t peak_kbps)
{votes.need(user,{average_kbps,peak_kbps},false);}
extern "C" void sm8750_bandwidth_flush(void) {votes.flushDeferred();}
extern "C" int sm8750_bandwidth_settle(void) {return votes.settle();}
