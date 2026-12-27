// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <Uefi.h>
#include "Checkpoint.h"
#include "UfsDmaLayout.h"

const CHAR8 *UfsStage(VOID);
EFI_STATUS UfsStart(struct mailbox *Box, UINT64 *Last, UINT32 *BlockBytes);
EFI_STATUS UfsRead(UINT32 Lba, UINT16 Blocks, VOID *Buffer);
EFI_STATUS UfsStop(struct mailbox *box);
// One READ(10) can fill four 256 KiB PRDT entries.
#define UFS_DATA_BYTES UFS_MAX_TRANSFER_BYTES
#define UFS_IOVA_BASE 0x40000000U
