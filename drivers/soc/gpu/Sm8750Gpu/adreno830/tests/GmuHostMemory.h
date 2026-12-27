/* SPDX-License-Identifier: MIT */
#pragma once
#include "GpuHost.h"
#include "NativeAdrenoGmuMemory.h"

/* Keep the actual region and page allocator paths, replacing the CPU cache operations on Linux. */
bool GpuCpuPagesFit() {return true;}
IOReturn GpuCacheMaintain(void *mapping,size_t bytes,GpuCacheOperation op)
{
    return mapping && bytes && op<=GpuCacheInvalidate?kIOReturnSuccess:kIOReturnBadArgument;
}
IOReturn GpuCacheSetWriteCombined(const GpuSpan *spans,size_t count,bool)
{
    return spans && count?kIOReturnSuccess:kIOReturnBadArgument;
}

/* The real GMU stays allocated for the boot. A host case owns its regions until it finishes. */
inline void releaseGmuMemory(NativeAdrenoGmuMemory &memory)
{
    for(size_t i=0;i<memory.regionCount();++i)memory.memory(i)->release();
    memory.tables().release();
}
