// SPDX-License-Identifier: BSD-2-Clause-Patent
static uint64_t tick, step = 1;
#if GUNYAH_POLL
enum { TH_BUCKET_RUN, TH_SFLAG_ABORTED_MASK = 3, kMicrosecondScale };
static uint32_t sched_run_buckets[] = {4}, processor_avail_count = 4;
static uint64_t pressureAt, kickAt;
static unsigned polls;
static void clock_interval_to_absolutetime_interval(unsigned us, int scale, uint64_t *p)
{
  assert(qos && !clientLocked && !locked && scale == kMicrosecondScale);
  ++polls;
  *p = us;
}
#define os_atomic_load(p, order) (*(p))
#include "scheduler.inc"
#undef os_atomic_load
#endif
static uint64_t mach_absolute_time()
{
  tick += step;
#if GUNYAH_POLL
  if (pressureAt && pressureAt == tick) ++sched_run_buckets[0];
  if (kickAt && kickAt == tick) ++rm.lines[0].generation;
#endif
  return tick;
}
