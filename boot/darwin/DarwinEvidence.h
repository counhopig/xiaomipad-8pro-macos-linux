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

BOOLEAN DarwinInstalledPrimary(EFI_HANDLE volume, CONST CHAR16 *path)
{
    UINT8 uuid[16];
    return DarwinSource(FALSE, FALSE, FALSE, path) == 1 && DarwinPartition(volume, uuid);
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

static BOOLEAN DarwinBundleHeaderValid(const struct boot_bundle *h, UINT64 size)
{
    // Widen before adding the four u32 lengths.
    UINT64 wanted = (UINT64)sizeof(*h) + h->kernel_bytes + h->tree_bytes + h->seed_bytes + h->trust_bytes;
    return wanted == size && h->kernel_bytes && h->tree_bytes &&
           ScanMem8(h->command_line, sizeof(h->command_line), 0) != NULL;
}

int DarwinHashStream(VOID *file, UINT8 *scratch, UINTN capacity, UINTN bytes,
                     int (*readChunk)(VOID *, UINT8 *, UINTN, UINTN), UINT8 digest[32]);

static int ReadPrevChunk(VOID *context, UINT8 *buf, UINTN count, UINTN firstSize)
{
    EFI_FILE_PROTOCOL *file = context;
    UINTN read = count;
    if (EFI_ERROR(file->Read(file, &read, buf)) || read != count) return 0;
    if (firstSize && !DarwinBundleHeaderValid((const struct boot_bundle *)buf, firstSize)) return 0;
    return !EFI_ERROR(DarwinPingWatchdog());
}

static UINTN StreamPrev(EFI_FILE_PROTOCOL *file, UINT8 digest[32])
{
    // Bound optional I/O to the DarwinBoot kernel window, without changing loader acceptance.
    enum { chunk = 64 * 1024, limit = 256 * 1024 * 1024 };
    _Static_assert(chunk >= sizeof(struct boot_bundle), "first read covers header");
    UINT64 size;
    if (EFI_ERROR(file->SetPosition(file, MAX_UINT64)) || EFI_ERROR(file->GetPosition(file, &size)) ||
        size < sizeof(struct boot_bundle) || size > limit || EFI_ERROR(file->SetPosition(file, 0))) return 0;
    UINT8 *buf = AllocatePool(chunk);
    if (!buf) return 0;
    UINTN tail = 1;
    BOOLEAN ok = DarwinHashStream(file, buf, chunk, (UINTN)size, ReadPrevChunk, digest) &&
                 !EFI_ERROR(file->Read(file, &tail, buf)) && !tail;
    FreePool(buf);
    return ok ? (UINTN)size : 0;
}

VOID DarwinMeasurePrev(DARWIN_OTA_PREV *out, EFI_HANDLE volume, const DARWIN_OTA *ota)
{
    ZeroMem(out, sizeof(*out));
    out->version = 1;
    out->probe = ota->prev;
    if (ota->source == 2 && (ota->mask[0] & 2)) {
        CopyMem(out->bytes, ota->bytes, sizeof(out->bytes));
        CopyMem(out->sha256, ota->loaded, sizeof(out->sha256));
        out->flags = DARWIN_PREV_VALID | DARWIN_PREV_REUSED;
        return;
    }
    if (ota->source != 1 || !(ota->mask[0] & 1) || (ota->prev != 2 && ota->prev != 3)) return;

    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs = NULL;
    EFI_FILE_PROTOCOL *root = NULL, *file = NULL;
    if (!volume || EFI_ERROR(gBS->HandleProtocol(volume, &gEfiSimpleFileSystemProtocolGuid, (VOID **)&fs)) ||
        !fs || EFI_ERROR(fs->OpenVolume(fs, &root)) || !root) return;
    UINT8 digest[32];
    UINTN bytes = 0;
    if (!EFI_ERROR(root->Open(root, &file, (CHAR16 *)DARWIN_PREV_BUNDLE_PATH, EFI_FILE_MODE_READ, 0)) && file) {
        bytes = StreamPrev(file, digest);
        if (EFI_ERROR(file->Close(file))) bytes = 0;
    }
    if (EFI_ERROR(root->Close(root)) || !bytes) return;
    for (UINTN i = 0; i < 8; ++i) out->bytes[i] = (UINT8)(bytes >> (8 * i));
    CopyMem(out->sha256, digest, sizeof(digest));
    out->flags = DARWIN_PREV_VALID;
}
