// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <assert.h>
#include <stddef.h>

typedef struct { void *base; size_t stride, height; } Plane;
typedef struct {
  size_t count;
  Plane planes[2];
  int failLock, locked, unlocks;
} PixelBuffer, *CVPixelBufferRef;

static inline int CVPixelBufferLockBaseAddress(CVPixelBufferRef pb, int flags)
{
  assert(!flags && !pb->locked);
  pb->locked = !pb->failLock;
  return pb->failLock;
}

static inline int CVPixelBufferUnlockBaseAddress(CVPixelBufferRef pb, int flags)
{
  assert(!flags && pb->locked);
  pb->locked = 0;
  ++pb->unlocks;
  return 0;
}

static inline size_t CVPixelBufferGetPlaneCount(CVPixelBufferRef pb) { return pb->count; }
static inline Plane planeAt(CVPixelBufferRef pb, size_t index)
{
  assert(pb->locked && index < pb->count);
  return pb->planes[index];
}
static inline void *CVPixelBufferGetBaseAddressOfPlane(CVPixelBufferRef pb, size_t i) { return planeAt(pb, i).base; }
static inline size_t CVPixelBufferGetBytesPerRowOfPlane(CVPixelBufferRef pb, size_t i) { return planeAt(pb, i).stride; }
static inline size_t CVPixelBufferGetHeightOfPlane(CVPixelBufferRef pb, size_t i) { return planeAt(pb, i).height; }
