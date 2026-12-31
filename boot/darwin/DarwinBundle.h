// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "DarwinPrevCompat.h"
#ifndef DARWIN_IDENTITY_HOST_TEST
#include <Uefi.h>
#endif

// /chosen/piano-ota-v1. Mask bits 0..2 indicate UUID, measurement and ESP VERSION claim.
typedef struct {
    UINT8 version, source, prev, next;
    UINT8 mask[4], bytes[8]; // LE32 and LE64
    UINT8 uuid[16], loaded[32], root[32];
} DARWIN_OTA;
_Static_assert(sizeof(DARWIN_OTA) == 96, "OTA v1 layout");

// /chosen/piano-ota-prev-v1. Probe mirrors OTA v1, independently of measurement success.
enum { DARWIN_PREV_VALID = 1, DARWIN_PREV_REUSED = 2 };
typedef struct {
    UINT8 version, probe, flags, reserved[5];
    UINT8 bytes[8], sha256[32]; // LE64, then raw digest
} DARWIN_OTA_PREV;
_Static_assert(sizeof(DARWIN_OTA_PREV) == 48, "OTA PREV v1 layout");

BOOLEAN darwin_adt_prev(UINT8 *tree, UINTN *len, UINTN cap, const DARWIN_OTA_PREV *prev);
BOOLEAN darwin_adt_ota(UINT8 *tree, UINTN *len, UINTN cap, const DARWIN_OTA *ota);

struct mailbox;
struct boot_bundle;

enum {
    DARWIN_IDENTITY_V2_BYTES = 64,
    DARWIN_SERIAL_LEN = 10,
    DARWIN_MLB_LEN = 17,
    DARWIN_ROM_LEN = 6,
    DARWIN_ADT_EXTRA_BYTES = 12288,
    DARWIN_PIANO_BOOT_ARGS_SIZE = 4096, // Matches XNU 0066 PIANO_BOOT_ARGS_SIZE
};

// This tablet's identity from EFI/DARWIN/IDENTITY.BIN (v2 layout in DarwinBundle.c). Present is FALSE when the file is
// missing or invalid; the device tree then keeps the build's placeholders.
typedef struct {
    BOOLEAN Present;
    UINT8 Ecid[8];      // /chosen/unique-chip-id
    UINT8 WifiMac[6];   // /chosen/mac-address-wifi0 and NVRAM ROM
    CHAR8 Serial[11];   // ADT root /serial-number (NUL-terminated)
    CHAR8 Mlb[18];      // ADT root /mlb-serial-number and NVRAM MLB (NUL-terminated)
} DEVICE_IDENTITY;

// Validates a 64-byte v2 IDENTITY.BIN record into out; returns NULL on success or a short reason string.
const CHAR8 *darwin_identity_parse(const UINT8 *data, UINTN bytes, DEVICE_IDENTITY *out);

// Returns TRUE only when VERSION's root_code_sha256 and BOOT.PREV.ID both hold valid matching 64-hex digests.
BOOLEAN darwin_prev_bundle_compatible(const UINT8 *version_data, UINTN version_bytes,
                                      const UINT8 *prev_id_data, UINTN prev_id_bytes);

// Parses an Apple Silicon V3 NVRAM image (/chosen/nvram-proxy-data), routes the key by GUID and
// IONVRAMSystemVariableList, replaces an existing variable or appends a new one with IEEE CRC-32, and fills the free
// tail with 0xFF. Leaves nv untouched on failure.
BOOLEAN darwin_nvram_set_var(UINT8 *nv, UINTN sz, const CHAR8 *name, const UINT8 *val, UINTN vlen);

// Inserts or replaces a property on ADT root (/). Leaves the tree untouched on failure.
BOOLEAN darwin_adt_set_root_property(UINT8 *tree, UINTN *tlen, UINTN cap,
                                     const CHAR8 *key, const UINT8 *val, UINTN vlen);

// Inserts or replaces a property on ADT /chosen. Leaves the tree untouched on failure.
BOOLEAN darwin_adt_set_chosen_property(UINT8 *tree, UINTN *tlen, UINTN cap,
                                       const CHAR8 *key, const UINT8 *val, UINTN vlen);

// Returns TRUE if cmdline (ASCII, bounded by cmdline_size) or extra (UTF-16LE, NUL-terminated) contains any
// standalone "piano-boot-args=" token (=0, =NAME, or empty).
BOOLEAN darwin_boot_args_has_selector(const CHAR8 *cmdline, UINTN cmdline_size, const UINT16 *extra);

// Appends printable-ASCII boot arguments (UTF-16LE code units) to ADT /chosen/piano-boot-args (space-separated,
// NUL-terminated), enforcing both cap and XNU 0066's DARWIN_PIANO_BOOT_ARGS_SIZE merged budget with cmdline_len.
// Empty/NULL/whitespace-only extra is a no-op returning TRUE. Returns FALSE without modifying tree when
// /chosen/piano-boot-args is absent, malformed, or lacks space.
BOOLEAN darwin_adt_append_chosen_boot_args(UINT8 *tree, UINTN *tlen, UINTN cap,
                                           UINTN cmdline_len, const UINT16 *extra);

#ifndef DARWIN_IDENTITY_HOST_TEST
BOOLEAN DarwinInstalledPrimary(EFI_HANDLE volume, CONST CHAR16 *path);
VOID DarwinMeasurePrev(DARWIN_OTA_PREV *out, EFI_HANDLE volume, const DARWIN_OTA *ota);
VOID DarwinMeasure(DARWIN_OTA *ota, EFI_HANDLE volume, CONST CHAR16 *path, BOOLEAN embedded,
                   BOOLEAN next, BOOLEAN prev, const struct boot_bundle *input, UINTN bytes);

// Feeds the Gunyah watchdog: EFI_SUCCESS when the hypervisor accepted it.
EFI_STATUS DarwinPingWatchdog(VOID);

// Returns TRUE only when EFI/DARWIN/BOOT.PREV.ID matches EFI/DARWIN/VERSION's root_code_sha256.
BOOLEAN DarwinPrevBundleCompatible(struct mailbox *Box, EFI_HANDLE VolumeHandle);

// Reads only EFI/DARWIN/IDENTITY.BIN from a FAT volume (used when booting an embedded RAM bundle with an ESP).
VOID DarwinReadIdentity(struct mailbox *Box, EFI_HANDLE VolumeHandle, DEVICE_IDENTITY *Identity);

// Reads BundlePath (EFI/DARWIN/BOOT.BIN when NULL or empty) and the identity from the volume into allocated pages.
EFI_STATUS DarwinReadBundle(
    struct mailbox *Box,
    EFI_HANDLE VolumeHandle,
    CONST CHAR16 *BundlePath,
    const struct boot_bundle **Out,
    UINTN *OutPages, UINTN *OutBytes,
    DEVICE_IDENTITY *Identity);
#endif
