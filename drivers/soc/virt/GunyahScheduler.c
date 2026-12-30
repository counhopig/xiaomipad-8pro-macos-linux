// SPDX-License-Identifier: BSD-2-Clause-Patent
// Private XNU scheduler state stays out of the IOKit translation units.
#define MACH_KERNEL_PRIVATE 1
#include <mach/mach_types.h>
#include <osfmk/kern/ast.h>
#include <kern/processor.h>
#include <kern/sched.h>
#include <kern/thread.h>

// Advisory snapshots only. Never pin a CPU or mask interrupts to poll.
// Leave safe aborts pending for assert_wait_deadline(THREAD_ABORTSAFE).
bool gunyahCanPoll(void)
{
  const uint32_t runnable = os_atomic_load(&sched_run_buckets[TH_BUCKET_RUN], relaxed);
  const uint32_t available = os_atomic_load(&processor_avail_count, relaxed);
  return runnable && runnable <= available &&
         !(os_atomic_load(&current_thread()->sched_flags, relaxed) & TH_SFLAG_ABORTED_MASK);
}
