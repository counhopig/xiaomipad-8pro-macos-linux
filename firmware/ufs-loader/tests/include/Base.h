/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef UFS_LOADER_HOST_BASE_H
#define UFS_LOADER_HOST_BASE_H
#include <stddef.h>
#include <stdint.h>

#define STATIC static
#define CONST const
#define IN
#define OUT
#define EFIAPI
#define TRUE 1
#define FALSE 0
#define MIN(a, b) ((a) < (b) ? (a) : (b))

typedef uint8_t BOOLEAN;
typedef uint8_t UINT8;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
typedef size_t UINTN;
typedef char CHAR8;
typedef uint16_t CHAR16;
typedef void VOID;
typedef uint64_t EFI_STATUS;

#define MAX_UINT32 UINT32_MAX
#define MAX_UINT64 UINT64_MAX

#define EFI_SUCCESS           0ULL
#define EFI_INVALID_PARAMETER 0x8000000000000002ULL
#define EFI_UNSUPPORTED       0x8000000000000003ULL
#define EFI_DEVICE_ERROR      0x8000000000000007ULL
#define EFI_OUT_OF_RESOURCES  0x8000000000000009ULL
#define EFI_NOT_FOUND         0x800000000000000EULL
#define EFI_COMPROMISED_DATA  0x8000000000000021ULL
#define EFI_CRC_ERROR         0x800000000000001BULL
#define EFI_ERROR(s)          (((s) & 0x8000000000000000ULL) != 0ULL)

#endif
