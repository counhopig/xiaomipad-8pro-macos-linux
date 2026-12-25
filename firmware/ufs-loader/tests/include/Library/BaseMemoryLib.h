/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef UFS_LOADER_HOST_BASE_MEMORY_LIB_H
#define UFS_LOADER_HOST_BASE_MEMORY_LIB_H
#include <Base.h>
#include <string.h>

static inline VOID *ZeroMem(VOID *Buffer, UINTN Length)
{
    return memset(Buffer, 0, Length);
}

#endif
