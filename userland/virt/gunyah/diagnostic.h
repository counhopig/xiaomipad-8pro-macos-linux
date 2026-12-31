// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef GUNYAH_DIAGNOSTIC_H
#define GUNYAH_DIAGNOSTIC_H

#include <fcntl.h>
#include <stdatomic.h>
#include <unistd.h>

// Drop concurrent diagnostics so one vCPU cannot restore blocking mode
// while another writes to a full pipe, possibly shared with stdout.
static inline void diagnostic(const char *line, size_t bytes)
{
    static atomic_flag busy = ATOMIC_FLAG_INIT;
    if (atomic_flag_test_and_set(&busy)) return;
    int flags = fcntl(STDERR_FILENO, F_GETFL);
    if (flags >= 0 && !fcntl(STDERR_FILENO, F_SETFL, flags | O_NONBLOCK)) {
        (void)write(STDERR_FILENO, line, bytes);
        (void)fcntl(STDERR_FILENO, F_SETFL, flags);
    }
    atomic_flag_clear(&busy);
}
#endif
