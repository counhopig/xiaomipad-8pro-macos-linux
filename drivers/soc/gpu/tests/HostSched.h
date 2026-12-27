/* SPDX-License-Identifier: MIT */
/* Test controls of tests/HostSched.cpp, the thread-based host double of GpuPlatform.h (authored, not XNU code). */
#ifndef GPU_HOST_SCHED_H
#define GPU_HOST_SCHED_H
#include "GpuPlatform.h"
#include <cstdint>
#include <thread>

/* thread_abort_safely() on a thread: a wait it is blocked in (or its next assert_wait) ends with THREAD_INTERRUPTED. */
void HostAbort(std::thread::id thread);
/* Threads currently waiting (asserted, not yet woken) on event. */
unsigned HostWaiting(void *event);
/* Thread calls: manual mode runs nothing by itself; HostRunCalls runs every pending call whose deadline passed (or all
 * pending ones with ignore_deadline) once, in the caller's thread, and returns how many ran. */
void HostManualCalls(bool manual);
unsigned HostRunCalls(bool ignore_deadline);
/* Pending/started state and run count of one call. */
bool HostCallPending(GpuCall *call);
uint64_t HostCallRuns(GpuCall *call);
/* Wait until no threaded call is pending with an expired deadline or running (bounded by timeout_ms); true when idle. */
bool HostCallsIdle(unsigned timeout_ms);
/* Stop and join every call worker (end of a test program). */
void HostShutdown(void);
/* Total GpuDelayUs microseconds requested (the top half's AHB fence poll). */
uint64_t HostDelayed(void);
/* Whether the last GpuAssertWait asked for an exact deadline. */
bool HostLastExact(void);
#endif
