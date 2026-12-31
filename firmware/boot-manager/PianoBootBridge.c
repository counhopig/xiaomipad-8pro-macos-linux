// SPDX-License-Identifier: BSD-2-Clause-Patent
// Board seam for UniXNULib: consume the stage 0 handoff record, record and
// revert pre-OS boot attempt counters in the retained-memory mailbox, write
// one-shot requests, reboot to fastboot, find an embedded Darwin bundle and
// feed the watchdog while the menu waits.
//
// The mailbox page is mapped uncached in the firmware memory map (checked when
// the tree is staged), so plain 32-bit volatile accesses reach DRAM directly.
// Hardware reference: Linux sm8750-piano.dts, pmk8550.dtsi (nvmem-reboot-mode,
// reboot-reason@48), drivers/spmi/spmi-pmic-arb.c (v7) and
// drivers/watchdog/gunyah_wdt.c.
#ifndef PIANO_BRIDGE_HOST_TEST
#include <PiDxe.h>

#include "Internal.h"

#include <Library/ArmSmcLib.h>
#include <Library/HobLib.h>
#include <Library/IoLib.h>
#include <Protocol/PartitionInfo.h>
#include <Protocol/SimpleFileSystem.h>

#include "BootHandoff.h"
#define DARWIN_PREV_COMPAT_UEFI 1
#include "DarwinPrevCompat.h"
#include "Handoff.h"
#include "PianoBootBoard.h"
#include "PianoSdam.h"
#include "PianoBootTerminal.h"
#include "LinuxFdtTransplant.h"

#define DARWIN_BUNDLE_PATH L"\\EFI\\DARWIN\\BOOT.BIN"

extern EFI_GUID gSiliciumEntryArgHobGuid;

STATIC BOOLEAN              mHandoffSeen;
STATIC BOOLEAN              mHaveAndroid;
STATIC stage0_u32           mInstalledOs;
STATIC BOOLEAN              mHaveHandoffRecord;
STATIC struct stage0_record mHandoffRecord;
STATIC BOOLEAN              mHasMacosPrev;
STATIC INTN                 mConfiguredTimeout;
STATIC UINT64               mFailedMask;
STATIC BOOLEAN              mCountedCurrentEntry;

UINT32 PianoGetInstalledOs(VOID)
{
    return (UINT32)mInstalledOs;
}

STATIC struct mailbox *GetEntryMailbox(VOID)
{
    VOID *Hob = GetFirstGuidHob(&gSiliciumEntryArgHobGuid);
    if (Hob == NULL || GET_GUID_HOB_DATA_SIZE(Hob) < sizeof(UINT64)) {
        return NULL;
    }
    return (VOID *)(UINTN)*(UINT64 *)GET_GUID_HOB_DATA(Hob);
}

STATIC struct handoff *GetEntryHandoff(VOID)
{
    struct handoff *Handoff = (struct handoff *)GetEntryMailbox();
    return (Handoff != NULL && Handoff->magic == HANDOFF_MAGIC) ? Handoff : NULL;
}

STATIC VOID MenuCheckpoint(CONST CHAR8 *Message)
{
    struct mailbox *Box = GetEntryMailbox();
    if (Box != NULL && Box->base != 0) {
        checkpoint(Box, Message);
    }
}

BOOLEAN PianoHasEmbeddedDarwinBundle(VOID)
{
    struct handoff *Handoff = GetEntryHandoff();
    return HANDOFF_HAS(Handoff, bundle) && Handoff->bundle != NULL;
}

EFI_HANDLE PianoFindPartitionByName(CONST CHAR8 *Name)
{
    if (Name == NULL || Name[0] == '\0' || AsciiStrLen(Name) > 35) {
        return NULL;
    }
    EFI_HANDLE *Handles = NULL;
    UINTN Count = 0;
    if (EFI_ERROR(gBS->LocateHandleBuffer(ByProtocol, &gEfiPartitionInfoProtocolGuid, NULL, &Count, &Handles))) {
        return NULL;
    }
    EFI_HANDLE Match = NULL;
    for (UINTN i = 0; i < Count; ++i) {
        EFI_PARTITION_INFO_PROTOCOL *Info = NULL;
        if (EFI_ERROR(gBS->HandleProtocol(Handles[i], &gEfiPartitionInfoProtocolGuid, (VOID **)&Info)) ||
            Info == NULL || Info->Revision < EFI_PARTITION_INFO_PROTOCOL_REVISION || Info->Type != PARTITION_TYPE_GPT) {
            continue;
        }
        UINTN k = 0;
        while (Name[k] != '\0' && k < ARRAY_SIZE(Info->Info.Gpt.PartitionName) &&
               Info->Info.Gpt.PartitionName[k] == (CHAR16)(UINT8)Name[k]) {
            ++k;
        }
        if (Name[k] == '\0' && k < ARRAY_SIZE(Info->Info.Gpt.PartitionName) && Info->Info.Gpt.PartitionName[k] == L'\0') {
            if (Match != NULL) {
                Match = NULL;
                break;
            }
            Match = Handles[i];
        }
    }
    FreePool(Handles);
    return Match;
}

#endif

// MemoryInitPei.c AddHob emits ordered resource and allocation records for
// each Kernel split. Require both descriptions, with no holes or overlaps.
STATIC BOOLEAN KernelHobs(VOID *List, struct lfdt_span Span, BOOLEAN Resources)
{
    UINT64 Next = Span.start;
    for (VOID *Hob = List; !END_OF_HOB_LIST(Hob); Hob = GET_NEXT_HOB(Hob)) {
        UINT64 Base, Length;
        BOOLEAN Allowed;
        if (GET_HOB_LENGTH(Hob) < sizeof(EFI_HOB_GENERIC_HEADER) || (GET_HOB_LENGTH(Hob) & 7)) return FALSE;
        if (Resources) {
            EFI_HOB_RESOURCE_DESCRIPTOR *R = Hob;
            if (GET_HOB_TYPE(Hob) != EFI_HOB_TYPE_RESOURCE_DESCRIPTOR) continue;
            if (GET_HOB_LENGTH(Hob) < sizeof(*R)) return FALSE;
            Base = R->PhysicalStart;
            Length = R->ResourceLength;
            Allowed = R->ResourceType == EFI_RESOURCE_SYSTEM_MEMORY;
        } else {
            EFI_HOB_MEMORY_ALLOCATION *A = Hob;
            if (GET_HOB_TYPE(Hob) != EFI_HOB_TYPE_MEMORY_ALLOCATION) continue;
            if (GET_HOB_LENGTH(Hob) < sizeof(*A)) return FALSE;
            Base = A->AllocDescriptor.MemoryBaseAddress;
            Length = A->AllocDescriptor.MemoryLength;
            Allowed = GET_HOB_LENGTH(Hob) == sizeof(*A) && IsZeroGuid(&A->AllocDescriptor.Name) &&
                      (A->AllocDescriptor.MemoryType == EfiBootServicesData ||
                       A->AllocDescriptor.MemoryType == EfiReservedMemoryType);
        }
        if (Length > ~Base) return FALSE;
        if (Base >= Span.end || Base + Length <= Span.start) continue;
        if (!Allowed || !Length || ((Base | Length) & 4095) ||
            (Next == Span.start ? Base > Next : Base != Next)) return FALSE;
        Next = Base + Length;
    }
    return Next >= Span.end;
}

STATIC BOOLEAN SnapshotTail(struct handoff *Handoff, struct lfdt_span Ram, struct lfdt_span Fdt,
                            UINT8 *Buffer, UINTN Length)
{
    UINT8 Header[64];
    struct lfdt_span Image = {PIANO_KERNEL_LOAD, PIANO_KERNEL_LOAD + sizeof(Header)};
    struct lfdt_span Tail = {Ram.end - Length, Ram.end};
    VOID *List = GetHobList();
    if (!List || !KernelHobs(List, Image, TRUE) || !KernelHobs(List, Image, FALSE) ||
        !KernelHobs(List, Tail, TRUE) || !KernelHobs(List, Tail, FALSE)) return FALSE;

    // Probe once, then allow two attempts for map growth from AllocatePool.
    // Cap scratch memory at 1 MiB even if firmware reports an invalid size.
    UINTN Bytes = 0, Key, Stride;
    UINT32 Version;
    EFI_STATUS Status = gBS->GetMemoryMap(&Bytes, NULL, &Key, &Stride, &Version);
    for (UINTN Try = 0; Try < 2 && Status == EFI_BUFFER_TOO_SMALL; ++Try) {
        if (!Bytes || Bytes > 512 * 1024) return FALSE;
        UINTN Capacity = Bytes * 2;
        EFI_MEMORY_DESCRIPTOR *Map = AllocatePool(Capacity);
        if (!Map) return FALSE;
        Bytes = Capacity;
        Status = gBS->GetMemoryMap(&Bytes, Map, &Key, &Stride, &Version);
        if (Status == EFI_SUCCESS && Version == EFI_MEMORY_DESCRIPTOR_VERSION && Bytes <= Capacity &&
            lfdt_mapped(Image, Map, Bytes, Stride) && lfdt_mapped(Tail, Map, Bytes, Stride)) {
            CopyMem(Header, (VOID *)(UINTN)Image.start, sizeof(Header));
            UINT64 Size = lfdt_le32(Header + 16) | ((UINT64)lfdt_le32(Header + 20) << 32);
            UINTN Address = (UINTN)Handoff;
            // arm64 Image header in boot-hook.py compose_with_android.
            if (lfdt_le32(Header + 56) == 0x644d5241 && Size >= sizeof(Header) &&
                lfdt_initrd_safe(Ram, Image.start, PIANO_INITRD_TOP, Size, Fdt) &&
                Address >= Image.start && Address - Image.start <= Size &&
                Handoff->size <= Size - (Address - Image.start)) {
                CopyMem(Buffer, (VOID *)(UINTN)Tail.start, Length);
                FreePool(Map);
                return TRUE;
            }
        }
        FreePool(Map);
    }
    return FALSE;
}

STATIC int RecoverInstallerBootconfig(CONST UNIXNU_ENTRY *Entry, struct handoff *Handoff, VOID *Tree)
{
    if (!mHandoffSeen || !mHaveAndroid || !Entry || Entry->Type != UniXNUEntryLinux ||
        !Entry->Volume || !bh_str_eq(Entry->Id, BOOT_INSTALLER_ENTRY) ||
        !boot_installer_paths_match(Entry->Path, Entry->Initrd, Entry->Dtb, Entry->ArgsFile)) return 0;

    INT32 Chosen = lfdt_subnode_offset(Tree, 0, "chosen"), Size = 0;
    CONST CHAR8 *Args = Chosen < 0 ? NULL : FdtGetProp(Tree, Chosen, "piano,abl-bootargs", &Size);
    struct lfdt_span Ram;
    if (!lfdt_cmdline(Args, Size, NULL)) return 0;
    // An unreadable trailer could contradict otherwise sufficient cmdline evidence.
    if (!lfdt_initrd(Handoff->fdt, &Ram)) return -1;

    UINTN Base = (UINTN)Handoff->fdt;
    struct lfdt_span Fdt = {Base, Base + FdtTotalSize(Handoff->fdt)};
    if (!PIANO_KERNEL_LOAD || !lfdt_initrd_safe(Ram, PIANO_KERNEL_LOAD, PIANO_INITRD_TOP, 64, Fdt)) return -1;
    // Linux init/main.c: maximum text, footer and three bytes of alignment slack.
    UINTN Length = MIN(Ram.end - Ram.start, 32766 + 20 + 3);
    UINT8 *Buffer = AllocatePool(Length);
    if (!Buffer) return -1;
    int Result = -1;
    if (SnapshotTail(Handoff, Ram, Fdt, Buffer, Length)) {
        Result = lfdt_merge_bootconfig(Tree, Chosen, Args, Size, Buffer, Length, Ram);
    }
    FreePool(Buffer);
    return Result;
}

EFI_STATUS PianoTransplantLinuxFdt(CONST UNIXNU_ENTRY *Entry, VOID *Tree)
{
    struct handoff *Handoff = GetEntryHandoff();
    if (!HANDOFF_HAS(Handoff, fdt) || Handoff->fdt == NULL || lfdt_check_header(Handoff->fdt) != 0) {
        MenuCheckpoint("Menu linux FDT missing in handoff\n");
        if (lfdt_copy_bootargs(NULL, Tree) != 0) return EFI_VOLUME_CORRUPTED;
    } else if (linux_fdt_transplant(Handoff->fdt, Tree) != 0 ||
               RecoverInstallerBootconfig(Entry, Handoff, Tree) != 0) {
        MenuCheckpoint("Menu linux FDT transplant failed\n");
        return EFI_VOLUME_CORRUPTED;
    } else {
        MenuCheckpoint("Menu linux FDT transplanted\n");
    }
    if (linux_fdt_set_installed_os(Tree, (lfdt_u32)mInstalledOs) != 0) {
        MenuCheckpoint("Menu linux FDT installed-os failed\n");
        return EFI_VOLUME_CORRUPTED;
    }
    return EFI_SUCCESS;
}

#ifndef PIANO_BRIDGE_HOST_TEST
EFI_STATUS PianoLoadEntryArgs(
    EFI_HANDLE Volume, CONST CHAR16 *ArgsFile, CONST CHAR16 *ExtraArgs, CHAR16 **OutOptions)
{
    VOID *Raw = NULL;
    UINTN Size = 0;
    EFI_STATUS Status = UniXNUReadFile(Volume, ArgsFile, &Raw, &Size);
    if (EFI_ERROR(Status)) {
        return Status;
    }
    CHAR8 *Text = Raw;
    UINTN Start = 0;
    while (Start < Size && (Text[Start] == ' ' || Text[Start] == '\t' || Text[Start] == '\r' || Text[Start] == '\n')) {
        ++Start;
    }
    while (Size > Start && (Text[Size - 1] == ' ' || Text[Size - 1] == '\t' || Text[Size - 1] == '\r' ||
                            Text[Size - 1] == '\n' || Text[Size - 1] == '\0')) {
        --Size;
    }
    UINTN BaseLen = Size - Start;
    UINTN ExtraLen = (ExtraArgs != NULL) ? StrLen(ExtraArgs) : 0;
    CHAR16 *Combined = AllocateZeroPool((BaseLen + (BaseLen && ExtraLen ? 1 : 0) + ExtraLen + 1) * sizeof(CHAR16));
    if (Combined == NULL) {
        FreePool(Raw);
        return EFI_OUT_OF_RESOURCES;
    }
    UINTN Out = 0;
    for (UINTN i = 0; i < BaseLen; ++i) {
        UINT8 ch = (UINT8)Text[Start + i];
        Combined[Out++] = (ch >= 0x20U && ch < 0x7FU) ? (CHAR16)ch : L' ';
    }
    FreePool(Raw);
    if (ExtraLen > 0) {
        if (Out > 0) Combined[Out++] = L' ';
        CopyMem(Combined + Out, ExtraArgs, ExtraLen * sizeof(CHAR16));
        Out += ExtraLen;
    }
    Combined[Out] = L'\0';
    *OutOptions = Combined;
    return EFI_SUCCESS;
}

VOID PianoMenuWatchdogKick(VOID)
{
    // Gunyah watchdog PING (SMC32 0x86000007, Linux drivers/watchdog/gunyah_wdt.c).
    ARM_SMC_ARGS Args;
    ZeroMem(&Args, sizeof(Args));
    Args.Arg0 = 0x86000007U;
    ArmCallSmc(&Args);
}

VOID PianoMenuNoteHealthyExit(VOID)
{
    struct stage0_sdam_io Sdam;
    UINT16                Apid = 0;
    if (!EFI_ERROR(PianoSdamInit(&Sdam, &Apid))) {
        (VOID)stage0_sdam_guard_clear_launcher(&Sdam);
    }
}

VOID PianoBeforeStartEntry(CONST CHAR8 *EntryId)
{
    struct stage0_sdam_io Sdam;
    UINT16                Apid = 0;
    if (EFI_ERROR(PianoSdamInit(&Sdam, &Apid))) {
        return;
    }
    mCountedCurrentEntry = boot_before_start_image(&Sdam, EntryId, mCountedCurrentEntry) != 0;
}

VOID PianoAfterEntryReturned(CONST CHAR8 *EntryId)
{
    struct stage0_sdam_io Sdam;
    struct stage0_guard   Guard;
    UINT16                Apid = 0;
    if (!EFI_ERROR(PianoSdamInit(&Sdam, &Apid))) {
        (VOID)boot_record_entry_failure(&Sdam, EntryId, mCountedCurrentEntry ? 1 : 0);
        int GuardStatus = stage0_sdam_guard_read(&Sdam, &Guard);
        if (GuardStatus > 0 || (GuardStatus == 0 && mHaveHandoffRecord)) {
            mHandoffRecord.attempts[STAGE0_ATTEMPT_BOOT_BIN] = Guard.boot_bin;
            mHandoffRecord.attempts[STAGE0_ID_MACOS]         = Guard.macos;
            mHandoffRecord.attempts[STAGE0_ID_LINUX]         = Guard.linux_os;
            mHaveHandoffRecord                               = TRUE;
        }
    }
    mCountedCurrentEntry = FALSE;
}

VOID PianoHandleEntryFailed(
    CONST UNIXNU_CONFIG *Config,
    UINTN FailedIndex,
    CONST UNIXNU_ENTRY *Entry)
{
    if (FailedIndex < 64) {
        mFailedMask |= (1ULL << FailedIndex);
    }
    CONST CHAR8 *EntryId   = (Entry != NULL) ? Entry->Id : NULL;
    BOOLEAN      IsAction  = (Entry != NULL && Entry->Type == UniXNUEntryAction);
    BOOLEAN      WasPaused = mHaveHandoffRecord &&
                             boot_entry_should_pause(EntryId, &mHandoffRecord, mHasMacosPrev ? 1 : 0) != 0;

    PianoAfterEntryReturned(EntryId);

    if (Config != NULL &&
        boot_decide_after_failure(EntryId, (unsigned)FailedIndex, (unsigned)Config->DefaultIndex,
                                  IsAction ? 1 : 0, WasPaused ? 1 : 0) == BOOT_FAIL_COLD_RESET) {
        MenuCheckpoint("Menu default entry failed; cold reset\n");
        gRT->ResetSystem(EfiResetCold, EFI_SUCCESS, 0, NULL);
    }
}

STATIC CONST CHAR8 **AutoEntryIds(CONST UNIXNU_CONFIG *Config)
{
    CONST CHAR8 **Ids = AllocateZeroPool(Config->EntryCount * sizeof(CHAR8 *));
    if (Ids != NULL) {
        for (UINTN i = 0; i < Config->EntryCount; ++i) {
            CONST UNIXNU_ENTRY *Entry = &Config->Entries[i];
            Ids[i] = boot_auto_entry_id(Entry->Id, Entry->Confirm != NULL);
        }
    }
    return Ids;
}

BOOLEAN PianoSelectAutoTarget(CONST UNIXNU_CONFIG *Config, OUT UINTN *OutIndex)
{
    if (Config == NULL || Config->EntryCount == 0 || OutIndex == NULL) {
        return FALSE;
    }
    CONST CHAR8 **Ids = AutoEntryIds(Config);
    if (Ids == NULL) {
        return FALSE;
    }
    struct boot_auto_target Target = boot_select_auto_target(
        Ids, (unsigned)Config->EntryCount, (unsigned)Config->DefaultIndex,
        mFailedMask, mHaveHandoffRecord ? &mHandoffRecord : NULL, mHasMacosPrev ? 1 : 0, mInstalledOs);
    FreePool(Ids);

    if (Target.kind == BOOT_AUTO_ENTRY) {
        *OutIndex = (UINTN)Target.entry_index;
        return TRUE;
    }
    return FALSE;
}

UINTN PianoGetResumeCountdownSec(CONST UNIXNU_CONFIG *Config)
{
    (VOID)Config;
    return (mConfiguredTimeout > 0) ? (UINTN)mConfiguredTimeout : 0;
}

VOID PianoEnterTerminal(VOID)
{
    PianoEnterTerminalState(GetEntryMailbox(), "Menu");
}

EFI_STATUS PianoBootActionAndroid(VOID)
{
    if (mHandoffSeen && !mHaveAndroid) {
        MenuCheckpoint("Menu android unavailable: no Android kernel\n");
        return EFI_NOT_FOUND;
    }
    struct stage0_sdam_io Sdam;
    UINT16                Apid = 0;
    EFI_STATUS            Status = PianoSdamInit(&Sdam, &Apid);
    if (EFI_ERROR(Status)) {
        MenuCheckpoint("Menu android unavailable: no SDAM2\n");
        return EFI_UNSUPPORTED;
    }
    // Only stage 0 clears the one-shot request before jumping to Android.
    if (stage0_sdam_request_write(&Sdam, STAGE0_ID_ANDROID) != 0) {
        MenuCheckpoint("Menu android failed: SDAM2 read-back\n");
        return EFI_DEVICE_ERROR;
    }
    (VOID)stage0_sdam_guard_clear_launcher(&Sdam);
    MenuCheckpoint("Menu android request written\n");
    gRT->ResetSystem(EfiResetCold, EFI_SUCCESS, 0, NULL);
    return EFI_DEVICE_ERROR;
}

EFI_STATUS PianoBootActionFastboot(VOID)
{
    return PianoEnterFastboot(GetEntryMailbox(), "Menu");
}

STATIC stage0_u32 ProbeInstalledOs(
    CONST UNIXNU_CONFIG *Config,
    BOOLEAN HaveAndroid,
    BOOLEAN *HasMacosPrevOut)
{
    struct boot_os_probe Probe;
    ZeroMem(&Probe, sizeof(Probe));
    Probe.have_android  = HaveAndroid ? 1 : 0;
    Probe.has_macos_ram = PianoHasEmbeddedDarwinBundle() ? 1 : 0;

    EFI_HANDLE MacosVol = Config->Volume;
    for (UINTN i = 0; i < Config->EntryCount; ++i) {
        CONST UNIXNU_ENTRY *Entry = &Config->Entries[i];
        if (Entry->Id == NULL) {
            continue;
        }
        if (AsciiStrCmp(Entry->Id, "macos") == 0 && Entry->Volume != NULL) {
            MacosVol = Entry->Volume;
        } else if (AsciiStrCmp(Entry->Id, "linux") == 0 && Entry->Type == UniXNUEntryLinux) {
            Probe.has_linux_part = (Entry->Volume != NULL) ? 1 : 0;
            if (Entry->Volume != NULL) {
                Probe.has_linux_kernel  = (Entry->Path != NULL && UniXNUFileExists(Entry->Volume, Entry->Path)) ? 1 : 0;
                Probe.has_linux_initrd  = (Entry->Initrd != NULL && UniXNUFileExists(Entry->Volume, Entry->Initrd)) ? 1 : 0;
                Probe.has_linux_dtb     = (Entry->Dtb != NULL && UniXNUFileExists(Entry->Volume, Entry->Dtb)) ? 1 : 0;
                Probe.has_linux_cmdline = (Entry->ArgsFile != NULL && UniXNUFileExists(Entry->Volume, Entry->ArgsFile)) ? 1 : 0;
            }
        }
    }

    if (MacosVol != NULL) {
        Probe.has_macos_bin  = UniXNUFileExists(MacosVol, DARWIN_BUNDLE_PATH) ? 1 : 0;
        if (UniXNUFileExists(MacosVol, DARWIN_PREV_BUNDLE_PATH)) {
            Probe.has_macos_prev = dpc_prev_bundle_compatible_volume(MacosVol) ? 1 : 0;
        }
    }
    if (HasMacosPrevOut != NULL) {
        *HasMacosPrevOut = (Probe.has_macos_prev != 0);
    }
    return boot_compute_installed_os(&Probe);
}

STATIC VOID FilterUninstalledEntries(UNIXNU_CONFIG *Config, stage0_u32 InstalledOs)
{
    // Drop malformed installer entries even for manual selection. In particular a
    // mistyped XNU entry would otherwise reach DarwinBoot and consume a trial.
    for (UINTN i = Config->EntryCount; i > 0; --i) {
        UNIXNU_ENTRY *Entry = &Config->Entries[i - 1];
        if (!bh_str_eq(Entry->Id, BOOT_INSTALLER_ENTRY)) continue;
        if (Entry->Type == UniXNUEntryLinux && Entry->Volume != NULL && Entry->Volume == Config->Volume &&
            boot_installer_paths_match(Entry->Path, Entry->Initrd, Entry->Dtb, Entry->ArgsFile) &&
            UniXNUFileExists(Entry->Volume, Entry->Path) && UniXNUFileExists(Entry->Volume, Entry->Initrd) &&
            UniXNUFileExists(Entry->Volume, Entry->Dtb) && UniXNUFileExists(Entry->Volume, Entry->ArgsFile)) {
            continue;
        }
        MenuCheckpoint("Menu discarded invalid installer\n");
        CopyMem(Entry, Entry + 1, (Config->EntryCount - i) * sizeof(*Entry));
        if (Config->DefaultIndex == i - 1) Config->DefaultIndex = 0;
        else if (Config->DefaultIndex >= i) --Config->DefaultIndex;
        --Config->EntryCount;
    }
    if (Config->EntryCount == 0) {
        PianoEnterTerminal();
        CpuDeadLoop(); // Both resets returned. Never index the rejected entry.
    }
    CONST CHAR8 **Ids = AllocateZeroPool(Config->EntryCount * sizeof(CHAR8 *));
    unsigned *Keep    = AllocateZeroPool(Config->EntryCount * sizeof(unsigned));
    if (Ids == NULL || Keep == NULL) {
        if (Ids != NULL) FreePool(Ids);
        if (Keep != NULL) FreePool(Keep);
        return;
    }
    for (UINTN i = 0; i < Config->EntryCount; ++i) {
        Ids[i] = Config->Entries[i].Id;
    }
    unsigned Default = (unsigned)Config->DefaultIndex;
    unsigned NewCount = boot_filter_installed_indices(
        Ids, (unsigned)Config->EntryCount, InstalledOs, &Default, Keep);
    if (NewCount > 0) {
        for (unsigned Out = 0; Out < NewCount; ++Out) {
            UINTN In = (UINTN)Keep[Out];
            if ((UINTN)Out != In) {
                CopyMem(&Config->Entries[Out], &Config->Entries[In], sizeof(Config->Entries[Out]));
            }
        }
        Config->EntryCount   = (UINTN)NewCount;
        Config->DefaultIndex = (UINTN)Default;
    }
    FreePool(Keep);
    FreePool(Ids);
}

VOID PianoApplyStage0Handoff(UNIXNU_CONFIG *Config)
{
    if (Config == NULL || Config->EntryCount == 0) {
        return;
    }

    mConfiguredTimeout   = Config->Timeout;
    mFailedMask          = 0;
    mCountedCurrentEntry = FALSE;
    mHaveHandoffRecord   = FALSE;
    mHandoffSeen         = FALSE;
    mHaveAndroid         = FALSE;
    mInstalledOs         = 0U;
    mHasMacosPrev        = FALSE;
    stage0_record_zero(&mHandoffRecord);

    struct stage0_record  Handoff;
    struct stage0_sdam_io Sdam;
    struct stage0_guard   Guard;
    UINT16                SdamApid = 0;
    BOOLEAN               HaveSdam = !EFI_ERROR(PianoSdamInit(&Sdam, &SdamApid));
    if (HaveSdam) {
        (VOID)stage0_sdam_stage_write(&Sdam, (stage0_u8)PIANO_SDAM_STAGE_OFFSET, STAGE0_BOOT_STAGE_UEFI);
    }

    BOOLEAN HavePolicyRecord = FALSE;
    volatile void *Mailbox = PIANO_MAILBOX_BASE != 0 ? (volatile void *)(UINTN)PIANO_MAILBOX_BASE : NULL;
    if (Mailbox != NULL && stage0_handoff_consume(Mailbox, &Handoff)) {
        mHandoffSeen     = TRUE;
        mHaveAndroid     = (Handoff.flags & STAGE0_HF_HAVE_ANDROID) != 0;
        HavePolicyRecord = TRUE;

        CHAR8 Line[144];
        AsciiSPrint(Line, sizeof(Line),
                    "Menu handoff target=%u request=%u keys=%02x flags=%02x mode=%u attempts=%u/%u/%u/%u\n",
                    Handoff.target, Handoff.request_target, Handoff.keys, Handoff.flags, Handoff.boot_mode,
                    Handoff.attempts[0], Handoff.attempts[1], Handoff.attempts[2], Handoff.attempts[3]);
        MenuCheckpoint(Line);
    } else if (HaveSdam && stage0_sdam_guard_read(&Sdam, &Guard) > 0) {
        // Temporary RAM boots enter UEFI without Stage 0; still honor active guard counts.
        stage0_record_zero(&Handoff);
        Handoff.attempts[STAGE0_ATTEMPT_BOOT_BIN] = Guard.boot_bin;
        Handoff.attempts[STAGE0_ID_MACOS]         = Guard.macos;
        Handoff.attempts[STAGE0_ID_LINUX]         = Guard.linux_os;
        HavePolicyRecord                          = TRUE;
        MenuCheckpoint("Menu handoff absent; guard record active\n");
    } else {
        MenuCheckpoint("Menu handoff absent\n");
    }

    mInstalledOs = ProbeInstalledOs(Config, mHaveAndroid, &mHasMacosPrev);
    {
        CHAR8 Line[96];
        AsciiSPrint(Line, sizeof(Line), "Menu installed%a%a%a%a (0x%x)\n",
                    stage0_os_installed(mInstalledOs, STAGE0_ID_MACOS)   ? " macos"   : "",
                    stage0_os_installed(mInstalledOs, STAGE0_ID_LINUX)   ? " linux"   : "",
                    stage0_os_installed(mInstalledOs, STAGE0_ID_ANDROID) ? " android" : "",
                    mInstalledOs == 0U                                   ? " none"    : "",
                    (UINT32)mInstalledOs);
        MenuCheckpoint(Line);
    }

    FilterUninstalledEntries(Config, mInstalledOs);

    if (!HavePolicyRecord) {
        return;
    }

    mHandoffRecord     = Handoff;
    mHaveHandoffRecord = TRUE;

    CONST CHAR8 **Ids = AutoEntryIds(Config);
    if (Ids == NULL) {
        return;
    }
    struct boot_menu_decision Decision = boot_apply_handoff_policy_ex(
        Ids, (unsigned)Config->EntryCount, (unsigned)Config->DefaultIndex,
        (int)Config->Timeout, &Handoff, mHasMacosPrev ? 1 : 0);
    FreePool(Ids);

    Config->DefaultIndex = Decision.default_index;
    Config->Timeout      = (INTN)Decision.menu_countdown_sec;
    if (Decision.notice != NULL) {
        AsciiStrCpyS(Config->Notice, sizeof(Config->Notice), Decision.notice);
    }
}
#endif
