/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* A C consumer of the same header the kernel and the Mesa C++ backend use. */
#include "gpu_abi.h"
#include <assert.h>
#include <stddef.h>

_Static_assert(GpuAbiVersion == 2 && GpuOpenType == 0x41330002 && GpuMethodInfo == 0 && GpuMethodSubmit == 7 && GpuMethodWait == 8 && GpuMethodClose == 9,
               "connection and selectors");
_Static_assert(GpuWindowOpenType == 0x20 && GpuMethodWindow == 10 && GpuMethodWindowImage == 11 && GpuMethodBind == 12 && GpuMethodCount == 13,
               "window selectors");
_Static_assert(sizeof(struct GpuWindow) == 16 && sizeof(struct GpuWindowImage) == 24 &&
               offsetof(struct GpuWindowImage, surface) == 16, "window images");
_Static_assert(GpuIbBegins == 1 && offsetof(struct GpuIb, flags) == 12, "command buffer boundaries");
_Static_assert(sizeof(struct GpuPage) == 16384 && offsetof(struct GpuPage, slots) == 64 && GpuPageSlots == 2040, "poll page");
_Static_assert(sizeof(struct GpuInfo) == 72 && offsetof(struct GpuInfo, budget_bytes) == 64, "device limits");
_Static_assert(sizeof(struct GpuBoCreate) == 24 && sizeof(struct GpuBoCreated) == 32 && sizeof(struct GpuBoState) == 16, "buffers");
_Static_assert(sizeof(struct GpuEventCreate) == 16 && sizeof(struct GpuEventCreated) == 16, "event ports");
_Static_assert(sizeof(struct GpuQueueCreated) == 16 && offsetof(struct GpuQueueCreated, fault_slot) == 12, "queue faults");
_Static_assert(sizeof(struct GpuPoint) == 16 && sizeof(struct GpuWait) == 16 && sizeof(struct GpuHandle) == 8, "waits");
_Static_assert(sizeof(struct GpuSubmit) == 16 && offsetof(struct GpuSubmit, signals) == 14, "submission counts");
_Static_assert(sizeof(struct GpuIb) == 16 && sizeof(struct GpuSurfaceUse) == 16 && GpuMaxInput == 4096, "inline input");

_Static_assert(sizeof(struct GpuBind) == 32 && sizeof(struct GpuBindRange) == 12 && GpuBoSparse == 16, "sparse ranges");
_Static_assert(offsetof(struct GpuInfo, cores) == 52 && GpuInfoRayTracing == 2, "shader and ray units");

int main(void)
{
    assert(GpuTicksToNs(0) == 0);
    assert(GpuTicksToNs(1) == 52);
    assert(GpuTicksToNs(12) == 625);
    assert(GpuTicksToNs(19200000) == 1000000000);
    assert(625 * GpuClockTicks / GpuClockNs == 12);
    assert(1000000000ULL * GpuClockTicks / GpuClockNs == 19200000);
    return 0;
}
