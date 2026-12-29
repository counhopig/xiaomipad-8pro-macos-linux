// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <stddef.h>
enum { QOS_CLASS_USER_INITIATED };
void *dispatch_get_global_queue(int, int);
void dispatch_apply_f(size_t, void *, void *, void (*)(void *, size_t));
