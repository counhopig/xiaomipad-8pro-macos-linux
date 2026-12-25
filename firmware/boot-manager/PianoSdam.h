/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Shared PMIC SPMI arbiter v7 EE 0 SDAM2 read/write helpers for UEFI modules
 * (UniXNULib, UniXNULaunchDxe, DarwinLoader).
 * Hardware reference: Linux drivers/spmi/spmi-pmic-arb.c (v7).
 */
#ifndef PIANO_SDAM_H
#define PIANO_SDAM_H

#define PIANO_SPMI_APID_MAP_OFFSET  0x2000U
#define PIANO_SPMI_MAX_APIDS        1024U
#define PIANO_SPMI_OBSV_STRIDE      0x20U
#define PIANO_SPMI_CHNL_STRIDE      0x1000U
#define PIANO_SPMI_REG_CMD          0x00U
#define PIANO_SPMI_REG_STATUS       0x08U
#define PIANO_SPMI_REG_WDATA0       0x10U
#define PIANO_SPMI_REG_RDATA0       0x18U
#define PIANO_SPMI_OP_EXT_WRITEL    0U
#define PIANO_SPMI_OP_EXT_READL     1U
#define PIANO_SPMI_STATUS_DONE      0x01U
#define PIANO_SPMI_STATUS_ERRORS    0x0EU

/* Linux drivers/spmi/spmi-pmic-arb.c pmic_arb_wait_for_done (1000 us ceiling). */
#define PIANO_SPMI_POLL_LIMIT_US    1000U

static inline EFI_STATUS
PianoSpmiWaitChannel(UINTN ChannelBase)
{
    for (UINTN us = 0; us < PIANO_SPMI_POLL_LIMIT_US; ++us) {
        UINT32 Status = MmioRead32(ChannelBase + PIANO_SPMI_REG_STATUS);
        if ((Status & PIANO_SPMI_STATUS_DONE) != 0) {
            return (Status & PIANO_SPMI_STATUS_ERRORS) != 0 ? EFI_DEVICE_ERROR : EFI_SUCCESS;
        }
        gBS->Stall(1);
    }
    return EFI_TIMEOUT;
}

static inline EFI_STATUS
PianoSdamFindEe0Apid(UINT16 Ppid, UINT16 *OutApid)
{
    if (Ppid == 0 || OutApid == NULL) {
        return EFI_INVALID_PARAMETER;
    }
    UINT32 Version = MmioRead32(PIANO_SPMI_CORE);
    UINT32 Count   = MmioRead32(PIANO_SPMI_CORE + 4U) & 0x7FFU;
    if ((Version >> 28) != 7U || Count == 0 || Count > PIANO_SPMI_MAX_APIDS) {
        return EFI_UNSUPPORTED;
    }
    for (UINT32 i = 0; i < Count; ++i) {
        UINT32 Map = MmioRead32(PIANO_SPMI_CORE + PIANO_SPMI_APID_MAP_OFFSET + 4U * i);
        if (Map == 0 || ((Map >> 8) & 0xFFFU) != Ppid) {
            continue;
        }
        if ((MmioRead32(PIANO_SPMI_CONFIG + 4U * i) & 0x7U) == 0) {
            *OutApid = (UINT16)i;
            return EFI_SUCCESS;
        }
    }
    return EFI_NOT_FOUND;
}

static inline EFI_STATUS
PianoSdamRead8(UINT16 Apid, UINT8 Offset, UINT8 *Value)
{
    if (Apid >= PIANO_SPMI_MAX_APIDS || Value == NULL) {
        return EFI_INVALID_PARAMETER;
    }
    UINTN Obsv = PIANO_SPMI_OBSERVER + (UINTN)PIANO_SPMI_OBSV_STRIDE * Apid;
    MmioWrite32(Obsv + PIANO_SPMI_REG_CMD, (PIANO_SPMI_OP_EXT_READL << 27) | ((UINT32)Offset << 4));
    EFI_STATUS Status = PianoSpmiWaitChannel(Obsv);
    if (!EFI_ERROR(Status)) {
        *Value = (UINT8)MmioRead32(Obsv + PIANO_SPMI_REG_RDATA0);
    }
    return Status;
}

static inline EFI_STATUS
PianoSdamWriteVerified8(UINT16 Apid, UINT8 Offset, UINT8 Value)
{
    if (Apid >= PIANO_SPMI_MAX_APIDS) {
        return EFI_INVALID_PARAMETER;
    }
    UINTN Chnl = PIANO_SPMI_CHANNELS + (UINTN)PIANO_SPMI_CHNL_STRIDE * Apid;
    MmioWrite32(Chnl + PIANO_SPMI_REG_WDATA0, Value);
    MmioWrite32(Chnl + PIANO_SPMI_REG_CMD, (PIANO_SPMI_OP_EXT_WRITEL << 27) | ((UINT32)Offset << 4));
    EFI_STATUS Status = PianoSpmiWaitChannel(Chnl);
    if (EFI_ERROR(Status)) {
        return Status;
    }
    UINT8 ReadBack = (UINT8)~Value;
    Status = PianoSdamRead8(Apid, Offset, &ReadBack);
    if (EFI_ERROR(Status)) {
        return Status;
    }
    return ReadBack == Value ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}

#ifdef STAGE0_SDAM_BYTES
static inline int
PianoSdamIoRead8(VOID *Ctx, stage0_u8 Reg, stage0_u8 *Val)
{
    UINT16 Apid = *(CONST UINT16 *)Ctx;
    UINT8  V    = 0;
    if (EFI_ERROR(PianoSdamRead8(Apid, (UINT8)Reg, &V))) {
        return -1;
    }
    *Val = (stage0_u8)V;
    return 0;
}

static inline int
PianoSdamIoWrite8(VOID *Ctx, stage0_u8 Reg, stage0_u8 Val)
{
    UINT16 Apid = *(CONST UINT16 *)Ctx;
    return EFI_ERROR(PianoSdamWriteVerified8(Apid, (UINT8)Reg, (UINT8)Val)) ? -1 : 0;
}

static inline EFI_STATUS
PianoSdamInit(struct stage0_sdam_io *Io, UINT16 *ApidSlot)
{
    if (Io == NULL || ApidSlot == NULL || PIANO_SDAM_PPID == 0 ||
        PIANO_SDAM_OFFSET < STAGE0_SDAM_MIN_OFFSET ||
        (UINTN)PIANO_SDAM_OFFSET + STAGE0_SDAM_BYTES > STAGE0_SDAM_MAX_END) {
        return EFI_UNSUPPORTED;
    }
    EFI_STATUS Status = PianoSdamFindEe0Apid(PIANO_SDAM_PPID, ApidSlot);
    if (EFI_ERROR(Status)) {
        return Status;
    }
    Io->read8  = PianoSdamIoRead8;
    Io->write8 = PianoSdamIoWrite8;
    Io->ctx    = ApidSlot;
    Io->base   = (stage0_u8)PIANO_SDAM_OFFSET;
    return EFI_SUCCESS;
}
#endif /* STAGE0_SDAM_BYTES */

#endif /* PIANO_SDAM_H */
