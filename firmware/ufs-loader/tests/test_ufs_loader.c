/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Host ASan+UBSan unit tests for firmware/ufs-loader/:
 *   - UfsGpt.c (512/4096-byte GPT headers, CRCs, overlaps, usable-range & overflow bounds)
 *   - UfsDmaLayout.c (UTRD/UPIU builders, PRDT splitting, sense/retry, LUN/capacity/cache parsing)
 *   - BaseUcs2Utf8Lib.c (ASCII, 2/3-byte UTF-8, overlong/surrogate/truncated/non-BMP rejection)
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "UfsGpt.h"
#include "UfsDmaLayout.h"
#include <Library/BaseUcs2Utf8Lib.h>
#include <Library/MemoryAllocationLib.h>

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void put_le64(uint8_t *p, uint64_t v)
{
    put_le32(p, (uint32_t)v);
    put_le32(p + 4, (uint32_t)(v >> 32));
}

static void put_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void init_gpt_entry(uint8_t *e, uint8_t type_byte, uint64_t first, uint64_t last)
{
    memset(e, 0, 128);
    e[0] = type_byte;
    put_le64(e + 32, first);
    put_le64(e + 40, last);
}

static void init_gpt_header(
    uint8_t *hdr,
    uint32_t block_bytes,
    uint64_t last_lba,
    uint64_t first_usable,
    uint64_t last_usable,
    uint64_t entry_lba,
    uint32_t entries,
    uint32_t entry_bytes,
    uint32_t array_crc)
{
    memset(hdr, 0, block_bytes);
    memcpy(hdr, "EFI PART", 8);
    put_le32(hdr + 8, 0x10000U);
    put_le32(hdr + 12, 92U);
    put_le32(hdr + 16, 0U);
    put_le32(hdr + 20, 0U);
    put_le64(hdr + 24, 1ULL);
    put_le64(hdr + 32, last_lba);
    put_le64(hdr + 40, first_usable);
    put_le64(hdr + 48, last_usable);
    put_le64(hdr + 72, entry_lba);
    put_le32(hdr + 80, entries);
    put_le32(hdr + 84, entry_bytes);
    put_le32(hdr + 88, array_crc);
    put_le32(hdr + 16, UfsGptCrc32(hdr, 92U));
}

static void test_gpt_valid_and_errors(void)
{
    /* Standard IEEE CRC-32 check vector. */
    assert(UfsGptCrc32("123456789", 9U) == 0xCBF43926U);

    uint8_t entries[16U * 128U];
    memset(entries, 0, sizeof(entries));
    init_gpt_entry(entries + 0U * 128U, 0xA1U, 10ULL, 19ULL);
    init_gpt_entry(entries + 1U * 128U, 0xB2U, 20ULL, 30ULL);
    uint32_t array_crc = UfsGptCrc32(entries, sizeof(entries));

    /* Valid 512-byte and 4096-byte sectors. */
    uint8_t hdr512[512];
    UFS_GPT_HEADER parsed;
    UINTN active = 99U;
    init_gpt_header(hdr512, 512U, 100ULL, 6ULL, 99ULL, 2ULL, 16U, 128U, array_crc);
    assert(UfsGptParseHeader(hdr512, 512U, 100ULL, 512U, &parsed) == EFI_SUCCESS);
    assert(parsed.FirstUsable == 6ULL && parsed.LastUsable == 99ULL && parsed.ArrayBytes == sizeof(entries));
    assert(UfsGptCheckEntries(entries, sizeof(entries), &parsed, &active) == EFI_SUCCESS);
    assert(active == 2U);

    uint8_t hdr4096[4096];
    init_gpt_header(hdr4096, 4096U, 100ULL, 6ULL, 99ULL, 2ULL, 16U, 128U, array_crc);
    assert(UfsGptParseHeader(hdr4096, 4096U, 100ULL, 4096U, &parsed) == EFI_SUCCESS);
    assert(UfsGptCheckEntries(entries, sizeof(entries), &parsed, &active) == EFI_SUCCESS);
    assert(active == 2U);

    /* Invalid parameters and bad signature/revision/size/header CRC. */
    assert(UfsGptParseHeader(NULL, 512U, 100ULL, 512U, &parsed) == EFI_INVALID_PARAMETER);
    assert(UfsGptParseHeader(hdr512, 512U, 100ULL, 1024U, &parsed) == EFI_INVALID_PARAMETER);
    assert(UfsGptParseHeader(hdr512, 256U, 100ULL, 512U, &parsed) == EFI_INVALID_PARAMETER);
    assert(UfsGptParseHeader(hdr512, 512U, 1ULL, 512U, &parsed) == EFI_INVALID_PARAMETER);

    uint8_t bad[512];
    memcpy(bad, hdr512, sizeof(bad));
    bad[0] = 'X';
    assert(UfsGptParseHeader(bad, 512U, 100ULL, 512U, &parsed) == EFI_NOT_FOUND);

    memcpy(bad, hdr512, sizeof(bad));
    bad[45] ^= 0x01U;
    assert(UfsGptParseHeader(bad, 512U, 100ULL, 512U, &parsed) == EFI_CRC_ERROR);

    /* Overflowed / out-of-range EntryLba, FirstUsable, LastUsable, Entries, EntryBytes. */
    init_gpt_header(bad, 512U, 100ULL, 6ULL, 99ULL, 0x100000000ULL, 16U, 128U, array_crc);
    assert(UfsGptParseHeader(bad, 512U, 100ULL, 512U, &parsed) == EFI_UNSUPPORTED);

    init_gpt_header(bad, 512U, 100ULL, 1ULL, 99ULL, 2ULL, 16U, 128U, array_crc);
    assert(UfsGptParseHeader(bad, 512U, 100ULL, 512U, &parsed) == EFI_UNSUPPORTED);

    init_gpt_header(bad, 512U, 100ULL, 50ULL, 40ULL, 2ULL, 16U, 128U, array_crc);
    assert(UfsGptParseHeader(bad, 512U, 100ULL, 512U, &parsed) == EFI_UNSUPPORTED);

    init_gpt_header(bad, 512U, 100ULL, 6ULL, 100ULL, 2ULL, 16U, 128U, array_crc);
    assert(UfsGptParseHeader(bad, 512U, 100ULL, 512U, &parsed) == EFI_UNSUPPORTED);

    init_gpt_header(bad, 512U, 100ULL, 6ULL, 99ULL, 2ULL, 0U, 128U, array_crc);
    assert(UfsGptParseHeader(bad, 512U, 100ULL, 512U, &parsed) == EFI_UNSUPPORTED);

    init_gpt_header(bad, 512U, 100ULL, 6ULL, 99ULL, 2ULL, 16U, 192U, array_crc);
    assert(UfsGptParseHeader(bad, 512U, 100ULL, 512U, &parsed) == EFI_UNSUPPORTED);

    init_gpt_header(bad, 512U, 100ULL, 6ULL, 99ULL, 2ULL, 513U, 128U, array_crc);
    assert(UfsGptParseHeader(bad, 512U, 100ULL, 512U, &parsed) == EFI_UNSUPPORTED);

    /* Entry array intruding into FirstUsable. */
    init_gpt_header(bad, 512U, 100ULL, 5ULL, 99ULL, 2ULL, 16U, 128U, array_crc);
    assert(UfsGptParseHeader(bad, 512U, 100ULL, 512U, &parsed) == EFI_COMPROMISED_DATA);

    /* EntryLba + Blocks - 1 overflowing UINT32. */
    init_gpt_header(bad, 512U, 0x100000100ULL, 0xFFFFFFFFULL, 0x100000010ULL, 0xFFFFFFFEULL, 16U, 128U, array_crc);
    assert(UfsGptParseHeader(bad, 512U, 0x100000100ULL, 512U, &parsed) == EFI_COMPROMISED_DATA);

    /* Bad array CRC. */
    assert(UfsGptParseHeader(hdr512, 512U, 100ULL, 512U, &parsed) == EFI_SUCCESS);
    uint8_t bad_entries[sizeof(entries)];
    memcpy(bad_entries, entries, sizeof(entries));
    bad_entries[50] ^= 0xFFU;
    assert(UfsGptCheckEntries(bad_entries, sizeof(bad_entries), &parsed, &active) == EFI_CRC_ERROR);

    /* Overlapping partitions. */
    memcpy(bad_entries, entries, sizeof(entries));
    init_gpt_entry(bad_entries + 1U * 128U, 0xB2U, 19ULL, 30ULL);
    init_gpt_header(bad, 512U, 100ULL, 6ULL, 99ULL, 2ULL, 16U, 128U, UfsGptCrc32(bad_entries, sizeof(bad_entries)));
    assert(UfsGptParseHeader(bad, 512U, 100ULL, 512U, &parsed) == EFI_SUCCESS);
    assert(UfsGptCheckEntries(bad_entries, sizeof(bad_entries), &parsed, &active) == EFI_COMPROMISED_DATA);

    /* Partition outside usable range. */
    memcpy(bad_entries, entries, sizeof(entries));
    init_gpt_entry(bad_entries + 1U * 128U, 0xB2U, 20ULL, 100ULL);
    init_gpt_header(bad, 512U, 100ULL, 6ULL, 99ULL, 2ULL, 16U, 128U, UfsGptCrc32(bad_entries, sizeof(bad_entries)));
    assert(UfsGptParseHeader(bad, 512U, 100ULL, 512U, &parsed) == EFI_SUCCESS);
    assert(UfsGptCheckEntries(bad_entries, sizeof(bad_entries), &parsed, &active) == EFI_COMPROMISED_DATA);
}

static void test_dma_layout(void)
{
    uint8_t trd[32];
    uint8_t ucd[UFS_UCD_BYTES];
    const uint64_t ucd_iova = 0x80000000ULL;
    const uint64_t data_iova = 0x80100000ULL;

    /* NOP build & check. */
    assert(UfsBuildNop(trd, sizeof(trd), ucd, sizeof(ucd), ucd_iova, 7U) == EFI_SUCCESS);
    trd[8] = 0U;
    ucd[UFS_RESPONSE_OFFSET + 0] = 0x20U;
    ucd[UFS_RESPONSE_OFFSET + 3] = 7U;
    assert(UfsCheckNop(trd, ucd, 7U) == EFI_SUCCESS);
    assert(UfsCheckNop(trd, ucd, 8U) == EFI_DEVICE_ERROR);
    assert(UfsBuildNop(trd, sizeof(trd), ucd, sizeof(ucd), ucd_iova + 64ULL, 7U) == EFI_INVALID_PARAMETER);

    /* Query & resume builders. */
    assert(UfsBuildReadDescriptor(trd, sizeof(trd), ucd, sizeof(ucd), ucd_iova, 1U, 2U, 0U, 16U) == EFI_SUCCESS);
    assert(UfsBuildReadDescriptor(trd, sizeof(trd), ucd, sizeof(ucd), ucd_iova, 1U, 1U, 0U, 16U) == EFI_INVALID_PARAMETER);
    assert(UfsBuildReadPowerMode(trd, sizeof(trd), ucd, sizeof(ucd), ucd_iova, 2U) == EFI_SUCCESS);
    assert(UfsBuildReadWriteProtectFlag(trd, sizeof(trd), ucd, sizeof(ucd), ucd_iova, 3U, 2U) == EFI_SUCCESS);
    assert(UfsBuildReadWriteProtectFlag(trd, sizeof(trd), ucd, sizeof(ucd), ucd_iova, 3U, 1U) == EFI_INVALID_PARAMETER);
    assert(UfsBuildResumeActive(trd, sizeof(trd), ucd, sizeof(ucd), ucd_iova, 4U) == EFI_SUCCESS);

    /* A full loader read uses all four PRDT entries. */
    assert(UfsBuildReadCommand(trd, sizeof(trd), ucd, sizeof(ucd), ucd_iova, data_iova,
                               1024U * 1024U, 5U, 0U, UfsReadLba10, 100U, 256U) == EFI_SUCCESS);
    assert(UfsDataLayoutMatches(trd, ucd, data_iova, 1024U * 1024U));

    /* Multi-PRDT READ10 (> 256 KiB splits into 2 PRDT entries). */
    const uint32_t xfer = 300U * 1024U;
    assert(UfsBuildReadCommand(trd, sizeof(trd), ucd, sizeof(ucd), ucd_iova, data_iova,
                               xfer, 5U, 0U, UfsReadLba10, 100U, (uint16_t)(xfer / 4096U)) == EFI_SUCCESS);
    assert(UfsDataLayoutMatches(trd, ucd, data_iova, xfer));
    assert(!UfsDataLayoutMatches(trd, ucd, data_iova + 4ULL, xfer));
    assert(UfsBuildReadCommand(trd, sizeof(trd), ucd, sizeof(ucd), ucd_iova, data_iova,
                               UFS_MAX_TRANSFER_BYTES + 4096U, 5U, 0U, UfsReadLba10, 0U, 257U) == EFI_INVALID_PARAMETER);

    /* Read response with residual and overflow rejection. */
    trd[8] = 0U;
    ucd[UFS_RESPONSE_OFFSET + 0] = 0x21U;
    ucd[UFS_RESPONSE_OFFSET + 3] = 5U;
    put_be32(ucd + UFS_RESPONSE_OFFSET + 12, 4096U);
    UINT32 transferred = 0U;
    assert(UfsCheckReadResponse(trd, ucd, 5U, xfer, &transferred) == EFI_SUCCESS);
    assert(transferred == xfer - 4096U);
    ucd[UFS_RESPONSE_OFFSET + 1] = 0x40U;
    assert(UfsCheckReadResponse(trd, ucd, 5U, xfer, &transferred) == EFI_COMPROMISED_DATA);

    /* Sense decoding & retry classification (fixed UNIT ATTENTION). */
    memset(ucd, 0, sizeof(ucd));
    trd[8] = 0U;
    uint8_t *resp = ucd + UFS_RESPONSE_OFFSET;
    resp[0] = 0x21U;
    resp[2] = 0U;
    resp[3] = 5U;
    resp[6] = 0U;
    resp[7] = 2U; /* CHECK CONDITION */
    put_be16(resp + 10, 20U);
    put_be16(resp + 32, 18U);
    resp[34] = 0x70U;
    resp[36] = 6U; /* UNIT ATTENTION */
    resp[46] = 0x29U;
    resp[47] = 0x00U;
    UINT8 key = 0U, asc = 0U, ascq = 0U;
    assert(UfsReadSense(ucd, &key, &asc, &ascq));
    assert(key == 6U && asc == 0x29U && ascq == 0x00U);
    assert(UfsReadRetryable(trd, ucd, 5U, 0U, 4096U));

    /* REPORT LUNS parsing. */
    uint8_t luns_buf[24];
    memset(luns_buf, 0, sizeof(luns_buf));
    put_be32(luns_buf, 16U);
    luns_buf[9] = 0U;
    luns_buf[17] = 4U;
    UINT8 luns[8];
    UINTN lun_count = 0U;
    assert(UfsParseLuns(luns_buf, sizeof(luns_buf), luns, &lun_count) == EFI_SUCCESS);
    assert(lun_count == 2U && luns[0] == 0U && luns[1] == 4U);
    luns_buf[17] = 0U; /* duplicate */
    assert(UfsParseLuns(luns_buf, sizeof(luns_buf), luns, &lun_count) == EFI_COMPROMISED_DATA);

    /* READ CAPACITY(16) parsing. */
    uint8_t cap[32];
    memset(cap, 0, sizeof(cap));
    put_be32(cap, 0U);
    put_be32(cap + 4, 1024U);
    put_be32(cap + 8, 4096U);
    UINT64 last_lba = 0ULL;
    UINT32 block_bytes = 0U;
    assert(UfsParseCapacity(cap, sizeof(cap), &last_lba, &block_bytes) == EFI_SUCCESS);
    assert(last_lba == 1024ULL && block_bytes == 4096U);
    put_be32(cap + 8, 1024U);
    assert(UfsParseCapacity(cap, sizeof(cap), &last_lba, &block_bytes) == EFI_UNSUPPORTED);

    /* MODE SENSE(10) caching page 0x08. */
    uint8_t mode[28];
    memset(mode, 0, sizeof(mode));
    put_be16(mode, 26U);
    mode[3] = 0x90U; /* WP | DPOFUA */
    put_be16(mode + 6, 0U);
    mode[8] = 0x08U;
    mode[9] = 0x12U;
    mode[10] = 0x05U; /* WCE | RCD */
    BOOLEAN wp = 0U, fua = 0U, wc = 0U, rcd = 0U;
    assert(UfsParseCacheMode(mode, sizeof(mode), &wp, &fua, &wc, &rcd) == EFI_SUCCESS);
    assert(wp && fua && wc && rcd);
}

static void test_ucs2_utf8(void)
{
    CHAR16 *out = NULL;
    assert(UTF8StrToUCS2(NULL, &out) == EFI_INVALID_PARAMETER);
    assert(UTF8StrToUCS2("abc", NULL) == EFI_INVALID_PARAMETER);

    assert(UTF8StrToUCS2("", &out) == EFI_SUCCESS);
    assert(out[0] == 0U);
    FreePool(out);

    /* ASCII + 2-byte (U+00E9) + 3-byte (U+4E2D). */
    CHAR8 valid[] = "A\xC3\xA9\xE4\xB8\xAD";
    assert(UTF8StrToUCS2(valid, &out) == EFI_SUCCESS);
    assert(out[0] == 0x0041U && out[1] == 0x00E9U && out[2] == 0x4E2DU && out[3] == 0U);
    FreePool(out);

    /* Reject overlong, surrogate, truncated, and 4-byte non-BMP sequences. */
    CHAR8 overlong2[] = "\xC0\xAF";
    CHAR8 overlong3[] = "\xE0\x80\xAF";
    CHAR8 surrogate[] = "\xED\xA0\x80";
    CHAR8 truncated[] = "\xE4\xB8";
    CHAR8 non_bmp[] = "\xF0\x9F\x98\x80";
    assert(UTF8StrToUCS2(overlong2, &out) == EFI_INVALID_PARAMETER);
    assert(UTF8StrToUCS2(overlong3, &out) == EFI_INVALID_PARAMETER);
    assert(UTF8StrToUCS2(surrogate, &out) == EFI_INVALID_PARAMETER);
    assert(UTF8StrToUCS2(truncated, &out) == EFI_INVALID_PARAMETER);
    assert(UTF8StrToUCS2(non_bmp, &out) == EFI_INVALID_PARAMETER);
}

int main(void)
{
    test_gpt_valid_and_errors();
    test_dma_layout();
    test_ucs2_utf8();
    puts("test_ufs_loader: OK");
    return 0;
}
