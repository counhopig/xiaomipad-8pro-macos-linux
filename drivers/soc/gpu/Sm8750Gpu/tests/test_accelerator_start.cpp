// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "Sm8750MetalPlugin.h"
#include <cassert>

struct IOLock { bool held; };
static IOLock lock;
static bool failAlloc = true;
static unsigned allocations, starts, properties, sysctls, services;

static IOLock *IOLockAlloc()
{
  ++allocations;
  return failAlloc ? nullptr : &lock;
}
static void IOLockLock(IOLock *p) { assert(p == &lock && !p->held); p->held = true; }
static void IOLockUnlock(IOLock *p) { assert(p == &lock && p->held); p->held = false; }

struct IOService {
  const char *getName() { return "GPU"; }
};
struct IOAccelerator : IOService {
  bool start(IOService *) { ++starts; return true; }
  void stop(IOService *) {}
  void registerService() { assert(!lock.held); ++services; }
};
struct AGXAccelerator : IOAccelerator {
  bool start(IOService *);
  void stop(IOService *);
};

static IOLock *gMetalV2Lock;
static AGXAccelerator *gAccelerator;
static volatile uint32_t gMetalV2;
static int bootArg(const char *, int) { return 1; }
static void applyMetalV2PropertiesLocked(uint32_t mode)
{
  assert(lock.held && gAccelerator && mode == gMetalV2);
  ++properties;
}
static void registerMetalV2Sysctls() { ++sysctls; }
static void sm8750_a830_note(const char *, ...) {}

// Exercise the driver's actual IOKit lifecycle with a failing allocator.
#include "accelerator_start.inc"

int main()
{
  IOService provider;
  AGXAccelerator gpu;
  assert(!gpu.start(&provider));
  assert(allocations == 1 && !starts && !gAccelerator && !gMetalV2);
  assert(!properties && !sysctls && !services);

  failAlloc = false;
  assert(gpu.start(&provider));
  assert(starts == 1 && gAccelerator == &gpu && gMetalV2 == 1);
  assert(properties == 1 && sysctls == 1 && services == 1);
  gpu.stop(&provider);
  assert(!gAccelerator && !lock.held);

  failAlloc = true;
  assert(gpu.start(&provider));
  assert(allocations == 2 && gAccelerator == &gpu);
  gpu.stop(&provider);
}
