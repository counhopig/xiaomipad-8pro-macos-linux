// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <mutex>
struct IOLock {
    std::mutex mu;
};
static inline void IOLockLock(IOLock *l) { l->mu.lock(); }
static inline void IOLockUnlock(IOLock *l) { l->mu.unlock(); }
