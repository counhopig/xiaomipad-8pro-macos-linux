// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

// Only the file system handle used for this attempt can identify its ESP.
static inline BOOLEAN DarwinPartition(EFI_HANDLE volume, UINT8 uuid[16])
{
    static const EFI_GUID esp = EFI_PART_TYPE_EFI_SYSTEM_PART_GUID;
    static const CHAR16 name[] = L"macos_esp";
    EFI_PARTITION_INFO_PROTOCOL *info = NULL;
    if (!volume || EFI_ERROR(gBS->HandleProtocol(volume, &gEfiPartitionInfoProtocolGuid, (VOID **)&info)) ||
        !info || info->Type != PARTITION_TYPE_GPT || info->System != 1) return FALSE;
    const EFI_PARTITION_ENTRY *entry = &info->Info.Gpt;
    const UINT8 *id = (const UINT8 *)&entry->UniquePartitionGUID;
    if (CompareMem(&entry->PartitionTypeGUID, &esp, sizeof(esp)) ||
        CompareMem(entry->PartitionName, name, sizeof(name)) || darwin_is_zero(id, 16) ||
        !entry->StartingLBA || entry->EndingLBA < entry->StartingLBA || entry->EndingLBA == MAX_UINT64)
        return FALSE;
    static const UINT8 order[] = {3,2,1,0,5,4,7,6,8,9,10,11,12,13,14,15};
    for (UINTN i = 0; i < sizeof(order); ++i) uuid[i] = id[order[i]];
    return TRUE;
}

static inline UINT8 DarwinSource(BOOLEAN embedded, BOOLEAN next, BOOLEAN prev, const CHAR16 *path)
{
    if (embedded) return 3;
    if (next) return 5;
    if (prev) return 2;
    if (!path || !*path) return 1;
    const CHAR16 *primary = L"\\EFI\\DARWIN\\BOOT.BIN";
    for (; *primary; ++path, ++primary)
        if ((*path == '/' ? '\\' : *path) != *primary) return 4;
    return *path ? 4 : 1;
}

VOID DarwinHash(const UINT8 *input, UINTN bytes, UINT8 digest[32], VOID (*feed)(VOID));

static VOID FeedHashWatchdog(VOID)
{
    (VOID)DarwinPingWatchdog();
}

VOID DarwinMeasure(DARWIN_OTA *ota, EFI_HANDLE volume, CONST CHAR16 *path, BOOLEAN embedded,
                   BOOLEAN next, BOOLEAN prev, const struct boot_bundle *input, UINTN bytes)
{
    ZeroMem(ota, sizeof(*ota));
    ota->version = 1;
    ota->source = DarwinSource(embedded, next, prev, path);
    if (!bytes) return;
    DarwinHash((const UINT8 *)input, bytes, ota->loaded, FeedHashWatchdog);
    for (UINTN i = 0; i < 8; ++i) ota->bytes[i] = (UINT8)(bytes >> (8 * i));
    ota->mask[0] = 2 | DarwinPartition(volume, ota->uuid);
    ota->prev = dpc_probe(volume, ota->root, ota->mask);
}
