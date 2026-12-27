// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

// What the reader of a frame (the display, the video encoder) waits for: the GPU's writes of the frame's surfaces. Sm8750Gpu's service
// answers callPlatformFunction(kGpuFrameFunction, false, GpuFrame *) before it is read: kIOReturnSuccess, kIOReturnTimeout, or NotReady
// and NotResponding when no GPU writes any more. A kext linked after Sm8750Gpu calls sm8750_gpu_frame_wait instead.
constexpr const char *kGpuFrameFunction = "sm8750-gpu-frame";

struct GpuFrame {
  const void *surfaces[2];   // IOSurface objects the caller holds, or null
  uint64_t deadline;         // mach_absolute_time, UINT64_MAX for none
  uint64_t wanted;           // when the reader needs the frame (mach_absolute_time, 0 for no wish): the GPU's clock follows it
  uint64_t period;           // with wanted: a frame that misses it is needed this much later
  uint32_t fence;            // out: the ring's number of the frame's last job, 0 when unknown (the trace)
  uint64_t done;             // out: when that job ended (mach_absolute_time), 0 when unknown
};

// Optional second platform argument. On the calling thread, outside GPU locks, resume can service
// other work and return the next absolute wake, or 0 to stop the wait with kIOReturnTimeout.
// While waiting on layer 0 the caller can replace layer 1 before the GPU looks up its writer.
struct GpuFrameWake {
  uint64_t next;
  void *context;
  uint64_t (*resume)(void *context, uint64_t scheduled, unsigned layer);
  unsigned layer = 0;
};

extern "C" int sm8750_gpu_frame_wait(GpuFrame *);
