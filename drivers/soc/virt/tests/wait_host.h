// SPDX-License-Identifier: BSD-2-Clause-Patent
using event_t = uintptr_t;
using wait_interrupt_t = int;
enum { THREAD_ABORTSAFE, THREAD_WAITING, THREAD_INTERRUPTED, THREAD_AWAKENED, THREAD_CONTINUE_NULL };
static struct Thread { unsigned sched_flags; } self;
static Thread *current_thread() { return &self; }
static unsigned waits, clears, blocks;
static bool immediate, lostRace, qos;
static int assert_wait_deadline(event_t event, int mode, uint64_t)
{
  assert(event && mode == THREAD_ABORTSAFE && !locked && !clientLocked && !qos);
  ++waits;
  return immediate ? THREAD_INTERRUPTED : THREAD_WAITING;
}
static int clear_wait(Thread *t, int why)
{
  assert(t == &self && why == THREAD_AWAKENED);
  ++clears;
  return lostRace ? KERN_ABORTED : KERN_SUCCESS;
}
static int thread_block(int continuation)
{
  assert(continuation == THREAD_CONTINUE_NULL);
  ++blocks;
  return THREAD_INTERRUPTED;
}
