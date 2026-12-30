// SPDX-License-Identifier: APSL-2.0
/*
 * Run against a tools/xnu-tree sync checkout, with tmp a temporary directory:
 * sed -n '/^processor_boot($/,/^}/p; /^processor_wake($/,/^}/p' "$tree/osfmk/kern/processor.c" |
 *   sed '/^processor_.*($/i void' > "$tmp/boot.h"
 * clang -std=c11 -pthread -I"$tmp" kernel/patches/xnu-12377.121.6/tests/test_serial_first_boot.c -o "$tmp/test" && "$tmp/test"
 */
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct processor {
	int cpu_id, processor_offline_state, state, last_startup_reason;
	bool processor_booted;
	void *idle_thread, *processor_self;
} *processor_t;

enum { PROCESSOR_OFFLINE_NOT_BOOTED, PROCESSOR_OFFLINE_STARTED_NOT_WAITED,
       PROCESSOR_OFFLINE_RUNNING, PROCESSOR_RUNNING, PROCESSOR_FIRST_BOOT, REASON_SYSTEM };
static struct processor cpus[3];
static processor_t master_processor = &cpus[0];
static _Atomic(processor_t) pending[3];
static pthread_mutex_t cluster_powerdown_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t processor_updown_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t state_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static bool waiting, release_cpu1;
static int outstanding, peak, starts, waits, master_starts, wakes;

/* CPU2 either encounters the held cluster lock or reaches CPU_ON.
 * Release CPU1 only after observing one of these events, without sleeps. */
static void
allow_completion(void)
{
	release_cpu1 = true;
	pthread_cond_signal(&changed);
}

static void
lck_mtx_lock(pthread_mutex_t *lock)
{
	if (lock == &cluster_powerdown_lock) {
		int rc = pthread_mutex_trylock(lock);
		if (rc == 0) {
			return;
		}
		assert(rc == EBUSY);
		pthread_mutex_lock(&state_lock);
		assert(waiting && outstanding == 1);
		allow_completion();
		pthread_mutex_unlock(&state_lock);
	}
	pthread_mutex_lock(lock);
}

static void
processor_dostartup(processor_t cpu, bool first)
{
	assert(first && cpu != master_processor);
	pthread_mutex_lock(&state_lock);
	assert(cpu == &cpus[++starts]);
	if (++outstanding > peak) {
		peak = outstanding;
	}
	if (cpu == &cpus[2]) {
		allow_completion();
	}
	pthread_mutex_unlock(&state_lock);
}

static void
processor_wait_for_start(processor_t cpu, int kind)
{
	assert(cpu != master_processor && cpu->processor_booted && kind == PROCESSOR_FIRST_BOOT);
	assert(pthread_mutex_trylock(&processor_updown_lock) == 0);
	pthread_mutex_unlock(&processor_updown_lock);
	pthread_mutex_lock(&state_lock);
	waits++;
	if (cpu == &cpus[1]) {
		waiting = true;
		pthread_cond_signal(&changed);
		while (!release_cpu1) {
			pthread_cond_wait(&changed, &state_lock);
		}
	}
	outstanding--;
	pthread_mutex_unlock(&state_lock);
}

#define lck_mtx_unlock pthread_mutex_unlock
#define lck_mtx_assert(lock, mode) assert(pthread_mutex_trylock(lock) == EBUSY)
#define sched_is_in_sleep() false
#define sched_is_cpu_init_completed() false
#define panic(...) abort()
#define THREAD_NULL NULL
#define IP_NULL NULL
#define idle_thread_create(cpu, fn) ((cpu)->idle_thread = (cpu))
#define ipc_processor_init(cpu) ((cpu)->processor_self = (cpu))
#define ml_cpu_power_enable(id) assert((id) == 0)
#define thread_block(fn) ((void)0)
#define cpu_start(id) do { assert((id) == 0); master_starts++; } while (0)
#define processor_update_offline_state(cpu, value) ((cpu)->processor_offline_state = (value))
#define processor_start_reason(cpu, reason) do { assert((cpu) == &cpus[2] && (reason) == REASON_SYSTEM); wakes++; } while (0)
static processor_t thread_bind(processor_t cpu) { return cpu; }
#include "boot.h"

/* Model ArmCpu's per-slot exchange and synchronous ml_processor_register. */
static void *
drain(void *unused)
{
	(void)unused;
	for (int i = 1; i <= 2; i++) {
		processor_t cpu = atomic_exchange(&pending[i], NULL);
		if (cpu) {
			processor_boot(cpu);
		}
	}
	return NULL;
}

int
main(void)
{
	master_processor->state = PROCESSOR_RUNNING;
	master_processor->processor_offline_state = PROCESSOR_OFFLINE_STARTED_NOT_WAITED;
	processor_boot(master_processor);
	assert(master_starts == 1 && master_processor->processor_booted && waits == 0);

	pthread_t first;
	pending[1] = &cpus[1];
	assert(pthread_create(&first, NULL, drain, NULL) == 0);
	pthread_mutex_lock(&state_lock);
	while (!waiting) {
		pthread_cond_wait(&changed, &state_lock);
	}
	pthread_mutex_unlock(&state_lock);
	pending[2] = &cpus[2];
	drain(NULL);
	assert(pthread_join(first, NULL) == 0);

	pthread_mutex_lock(&cluster_powerdown_lock);
	processor_wake(&cpus[2]);
	pthread_mutex_unlock(&cluster_powerdown_lock);
	printf("CPU_ON peak=%d starts=%d waits=%d master=%d wake=%d\n",
	    peak, starts, waits, master_starts, wakes);
	return !(peak == 1 && outstanding == 0 && starts == 2 && waits == 2 && wakes == 1);
}
