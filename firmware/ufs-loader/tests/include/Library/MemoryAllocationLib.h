/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef UFS_LOADER_HOST_MEMORY_ALLOCATION_LIB_H
#define UFS_LOADER_HOST_MEMORY_ALLOCATION_LIB_H
#include <Base.h>
#include <stdlib.h>

static inline VOID *AllocatePool(UINTN AllocationSize)
{
    return malloc(AllocationSize ? AllocationSize : 1U);
}

static inline VOID FreePool(VOID *Buffer)
{
    free(Buffer);
}

#endif
