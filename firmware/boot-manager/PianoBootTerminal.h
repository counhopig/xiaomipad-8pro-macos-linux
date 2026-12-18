/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Shared Fastboot reboot-reason and bounded terminal state helpers for
 * UniXNULaunchDxe and UniXNULib (PianoBootBridge.c).
 *
 * Requires Checkpoint.h, PianoBootBoard.h, BootHandoff.h, PianoSdam.h, and
 * UefiRuntimeServicesTableLib.h to be included beforehand.
 */
#ifndef PIANO_BOOT_TERMINAL_H
#define PIANO_BOOT_TERMINAL_H

static inline VOID
PianoTerminalCheckpoint(struct mailbox *Box, CONST CHAR8 *Tag, CONST CHAR8 *Message)
{
    if (Box != NULL && Box->base != 0) {
        checkpoint(Box, Tag);
        checkpoint(Box, " ");
        checkpoint(Box, Message);
        checkpoint(Box, "\n");
    }
}

static inline EFI_STATUS
PianoWriteFastbootRebootReason(struct mailbox *Box, CONST CHAR8 *Tag)
{
    // The reboot-reason cell Linux nvmem-reboot-mode writes for `reboot bootloader`.
    if (PIANO_REBOOT_REASON_PPID == 0) {
        PianoTerminalCheckpoint(Box, Tag, "fastboot unavailable: no reboot-reason cell");
        return EFI_UNSUPPORTED;
    }
    UINT16     Apid   = 0;
    UINT8      Old    = 0;
    EFI_STATUS Status = PianoSdamFindEe0Apid(PIANO_REBOOT_REASON_PPID, &Apid);
    if (!EFI_ERROR(Status)) {
        Status = PianoSdamRead8(Apid, PIANO_REBOOT_REASON_OFFSET, &Old);
    }
    if (!EFI_ERROR(Status)) {
        UINT8 Keep = (UINT8)((1U << PIANO_REBOOT_REASON_SHIFT) - 1U);
        UINT8 Next = (UINT8)((Old & Keep) | (PIANO_REBOOT_MODE_BOOTLOADER << PIANO_REBOOT_REASON_SHIFT));
        Status = PianoSdamWriteVerified8(Apid, PIANO_REBOOT_REASON_OFFSET, Next);
    }
    if (EFI_ERROR(Status)) {
        PianoTerminalCheckpoint(Box, Tag, "fastboot failed: reboot-reason write");
        return Status;
    }
    struct stage0_sdam_io Sdam;
    UINT16                SdamApid = 0;
    if (!EFI_ERROR(PianoSdamInit(&Sdam, &SdamApid))) {
        (VOID)stage0_sdam_guard_clear(&Sdam);
    }
    PianoTerminalCheckpoint(Box, Tag, "fastboot reason written");
    return EFI_SUCCESS;
}

static inline EFI_STATUS
PianoEnterFastboot(struct mailbox *Box, CONST CHAR8 *Tag)
{
    EFI_STATUS Status = PianoWriteFastbootRebootReason(Box, Tag);
    if (EFI_ERROR(Status)) {
        return Status;
    }
    gRT->ResetSystem(EfiResetCold, EFI_SUCCESS, 0, NULL);
    return EFI_DEVICE_ERROR;
}

static inline enum boot_vbus_state
PianoProbeVbusState(VOID)
{
    /*
     * On SM8750/PMIH0108, Linux exposes no HLOS SPMI USBIN/VBUS status
     * peripheral (arch/arm64/boot/dts/qcom/pmih0108.dtsi only has temp-alarm,
     * gpios, and eusb2-repeater; USB VBUS telemetry lives on ADSP charger_pd
     * via drivers/power/supply/qcom_battmgr.c). Without a documented SPMI
     * observer register, return UNKNOWN so terminal recovery enters Fastboot.
     */
#if defined(PIANO_VBUS_PPID) && (PIANO_VBUS_PPID != 0)
    UINT16 Apid = 0;
    UINT8  Val  = 0;
    if (EFI_ERROR(PianoSdamFindEe0Apid(PIANO_VBUS_PPID, &Apid)) ||
        EFI_ERROR(PianoSdamRead8(Apid, PIANO_VBUS_OFFSET, &Val))) {
        return BOOT_VBUS_UNKNOWN;
    }
    return ((Val & PIANO_VBUS_MASK) != 0U) ? BOOT_VBUS_PRESENT : BOOT_VBUS_ABSENT;
#else
    return BOOT_VBUS_UNKNOWN;
#endif
}

static inline VOID
PianoEnterTerminalState(struct mailbox *Box, CONST CHAR8 *Tag)
{
    enum boot_terminal_action Action = boot_terminal_action_for(PianoProbeVbusState());
    if (Action == BOOT_TERMINAL_SHUTDOWN) {
        PianoTerminalCheckpoint(Box, Tag, "terminal shutdown (no VBUS)");
        gRT->ResetSystem(EfiResetShutdown, EFI_SUCCESS, 0, NULL);
        return;
    }
    (VOID)PianoEnterFastboot(Box, Tag);
    PianoTerminalCheckpoint(Box, Tag, "terminal fastboot failed; shutting down");
    gRT->ResetSystem(EfiResetShutdown, EFI_SUCCESS, 0, NULL);
}

#endif /* PIANO_BOOT_TERMINAL_H */
