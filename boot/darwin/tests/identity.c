// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

typedef uint8_t UINT8;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
typedef size_t UINTN;
typedef char CHAR8;
typedef bool BOOLEAN;
typedef void VOID;
#define TRUE true
#define FALSE false

#ifndef DARWIN_IDENTITY_HOST_TEST
#define DARWIN_IDENTITY_HOST_TEST
#endif
#include "DarwinBundle.h"

static UINT16 get_le16(const UINT8 *p)
{
    return (UINT16)p[0] | ((UINT16)p[1] << 8);
}

static UINT32 get_le32(const UINT8 *p)
{
    return (UINT32)p[0] | ((UINT32)p[1] << 8) | ((UINT32)p[2] << 16) | ((UINT32)p[3] << 24);
}

static void put_le32(UINT8 *p, UINT32 v)
{
    p[0] = (UINT8)v;
    p[1] = (UINT8)(v >> 8);
    p[2] = (UINT8)(v >> 16);
    p[3] = (UINT8)(v >> 24);
}

static UINT32 crc32_ieee(const UINT8 *d, UINTN n)
{
    UINT32 c = 0xFFFFFFFFU;
    for (UINTN i = 0; i < n; ++i) {
        c ^= d[i];
        for (UINTN b = 0; b < 8U; ++b) c = (c >> 1) ^ (0xEDB88320U & (0U - (c & 1U)));
    }
    return ~c;
}

static const UINT8 kSystemGuid[16] = {
    0x40, 0xA0, 0xDD, 0xD2, 0x77, 0xF8, 0x43, 0x92, 0xB4, 0xA3, 0x1E, 0x73, 0x04, 0x20, 0x65, 0x16
};
static const UINT8 kAppleGuid[16] = {
    0x7C, 0x43, 0x61, 0x10, 0xAB, 0x2A, 0x4B, 0xBB, 0xA8, 0x80, 0xFE, 0x41, 0x99, 0x5C, 0x9F, 0x82
};
static const UINT8 kEfiGlobalGuid[16] = {
    0x4D, 0x1E, 0xDE, 0x05, 0x38, 0xC7, 0x4A, 0x6A, 0x9C, 0xC6, 0x4B, 0xCC, 0xA8, 0xB3, 0x8C, 0x14
};
static const UINT8 kWifiGuid[16] = {
    0x36, 0xC2, 0x8A, 0xB5, 0x65, 0x66, 0x4C, 0x50, 0x9E, 0xBD, 0xCB, 0xB9, 0x20, 0xF8, 0x38, 0x43
};

static void build_v3_nvram(UINT8 *nv, UINT32 sz, UINT32 sys_sz, UINT32 com_sz)
{
    assert(sz >= 24U && com_sz >= 24U && sys_sz + com_sz == sz);
    memset(nv, 0xFF, sz);
    memset(nv, 0, 24);
    put_le32(nv + 0U, 0x4E565633U); // 'NVV3'
    put_le32(nv + 4U, sz);
    put_le32(nv + 8U, 1U); // generation
    nv[14] = 1U; // version
    put_le32(nv + 16U, sys_sz);
    put_le32(nv + 20U, com_sz);
}

// Independent reader mirroring XNU IONVRAMV3Handler.cpp (store header, variable header, CRC-32, 0xFF tail).
static const UINT8 *v3_find_var(const UINT8 *nv, UINTN sz, const UINT8 guid[16], const char *name,
                                UINTN *out_len, UINTN *out_count, bool *out_in_system,
                                UINTN *out_sys_used, UINTN *out_com_used)
{
    assert(sz >= 24U);
    assert(get_le32(nv + 0U) == 0x4E565633U);
    assert(get_le32(nv + 4U) == (UINT32)sz);
    assert(nv[14] == 1U);
    UINT32 sys_cap = get_le32(nv + 16U);
    UINT32 com_raw = get_le32(nv + 20U);
    assert(com_raw >= 24U && (UINT64)sys_cap + (UINT64)com_raw == (UINT64)sz);
    UINT32 com_cap = com_raw - 24U;

    UINTN off = 24U, sys_used = 0, com_used = 0, count = 0;
    const UINT8 *found_data = NULL;
    UINTN found_len = 0;
    bool found_sys = false;
    UINTN target_nlen = strlen(name) + 1U;

    while (off + 36U < sz) {
        bool all_clear = true;
        for (UINTN i = 0; i < 36U; ++i) {
            if (nv[off + i] != 0x00U && nv[off + i] != 0xFFU) {
                all_clear = false;
                break;
            }
        }
        if (all_clear) break;

        assert(get_le16(nv + off + 0U) == 0x55AAU);
        assert(nv[off + 2U] == 0x7FU); // VAR_ADDED
        UINT32 nsz = get_le32(nv + off + 8U);
        UINT32 dsz = get_le32(nv + off + 12U);
        assert(nsz >= 2U && nsz <= sz - off - 36U && dsz <= sz - off - 36U - nsz);
        const UINT8 *vname = nv + off + 36U;
        assert(vname[nsz - 1U] == '\0');
        assert(strlen((const char *)vname) + 1U == nsz);
        const UINT8 *vdata = vname + nsz;
        assert(get_le32(nv + off + 32U) == crc32_ieee(vdata, dsz));

        bool in_sys = (sys_cap != 0U) && memcmp(nv + off + 16U, kSystemGuid, 16U) == 0;
        UINTN vlen = 36U + nsz + dsz;
        if (in_sys) {
            sys_used += vlen;
            assert(sys_used <= sys_cap);
        } else {
            com_used += vlen;
            assert(com_used <= com_cap);
        }

        if (memcmp(nv + off + 16U, guid, 16U) == 0 && nsz == target_nlen && memcmp(vname, name, nsz) == 0) {
            ++count;
            found_data = vdata;
            found_len = dsz;
            found_sys = in_sys;
        }
        off += vlen;
    }
    for (UINTN i = off; i < sz; ++i) {
        assert(nv[i] == 0xFFU);
    }

    if (out_len) *out_len = found_len;
    if (out_count) *out_count = count;
    if (out_in_system) *out_in_system = found_sys;
    if (out_sys_used) *out_sys_used = sys_used;
    if (out_com_used) *out_com_used = com_used;
    return found_data;
}

static void pack_v2(UINT8 out[64], const UINT8 ecid[8], const UINT8 mac[6], const char *serial, const char *mlb)
{
    memset(out, 0, 64);
    memcpy(out, "DRID", 4);
    out[4] = 2U;
    memcpy(out + 8, ecid, 8);
    memcpy(out + 16, mac, 6);
    memcpy(out + 28, serial, 10);
    memcpy(out + 38, mlb, 17);
    put_le32(out + 60, crc32_ieee(out, 60));
}

static void test_identity_v2(void)
{
    const UINT8 ecid[8] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
    const UINT8 mac[6] = {0x02, 0x00, 0xFF, 0x10, 0x00, 0x42};
    const char *serial = "C02ABCDEF1";
    const char *mlb = "C021234567890ABCD";

    UINT8 v2[64];
    pack_v2(v2, ecid, mac, serial, mlb);
    DEVICE_IDENTITY id;
    assert(darwin_identity_parse(v2, sizeof(v2), &id) == NULL);
    assert(id.Present);
    assert(memcmp(id.Ecid, ecid, 8) == 0);
    assert(memcmp(id.WifiMac, mac, 6) == 0);
    assert(strcmp(id.Serial, serial) == 0);
    assert(strcmp(id.Mlb, mlb) == 0);

    // Every single byte flip must be rejected.
    for (UINTN i = 0; i < sizeof(v2); ++i) {
        UINT8 bad[64];
        memcpy(bad, v2, sizeof(v2));
        bad[i] ^= 0x01U;
        assert(darwin_identity_parse(bad, sizeof(bad), &id) != NULL);
        assert(!id.Present);
    }

    // Loader rejects 32-byte v1 records (host installer upgrades v1 -> v2 beforehand).
    UINT8 v1[32] = {0};
    memcpy(v1, "DRID", 4);
    v1[4] = 1U;
    memcpy(v1 + 8, ecid, 8);
    memcpy(v1 + 16, mac, 6);
    put_le32(v1 + 28, crc32_ieee(v1, 28));
    assert(strcmp(darwin_identity_parse(v1, sizeof(v1), &id), "size") == 0);
    assert(!id.Present);

    // Reject wrong version, non-zero padding, zero ECID, multicast/zero MAC, non-upper-alnum serial/MLB.
    UINT8 bad[64];
    memcpy(bad, v2, 64); bad[4] = 1U; put_le32(bad + 60, crc32_ieee(bad, 60));
    assert(strcmp(darwin_identity_parse(bad, 64, &id), "format") == 0);

    memcpy(bad, v2, 64); bad[22] = 1U; put_le32(bad + 60, crc32_ieee(bad, 60));
    assert(strcmp(darwin_identity_parse(bad, 64, &id), "format") == 0);

    memcpy(bad, v2, 64); bad[55] = 1U; put_le32(bad + 60, crc32_ieee(bad, 60));
    assert(strcmp(darwin_identity_parse(bad, 64, &id), "format") == 0);

    memcpy(bad, v2, 64); memset(bad + 8, 0, 8); put_le32(bad + 60, crc32_ieee(bad, 60));
    assert(strcmp(darwin_identity_parse(bad, 64, &id), "ECID") == 0);

    memcpy(bad, v2, 64); bad[16] |= 1U; put_le32(bad + 60, crc32_ieee(bad, 60));
    assert(strcmp(darwin_identity_parse(bad, 64, &id), "MAC") == 0);

    memcpy(bad, v2, 64); memset(bad + 16, 0, 6); put_le32(bad + 60, crc32_ieee(bad, 60));
    assert(strcmp(darwin_identity_parse(bad, 64, &id), "MAC") == 0);

    memcpy(bad, v2, 64); bad[28] = 'a'; put_le32(bad + 60, crc32_ieee(bad, 60));
    assert(strcmp(darwin_identity_parse(bad, 64, &id), "serial") == 0);

    memcpy(bad, v2, 64); bad[38] = '-'; put_le32(bad + 60, crc32_ieee(bad, 60));
    assert(strcmp(darwin_identity_parse(bad, 64, &id), "MLB") == 0);
}

static void run_v3_roundtrip(UINT8 *nv, UINTN sz)
{
    static const char kMlbKey[] = "4D1EDE05-38C7-4A6A-9CC6-4BCCA8B38C14:MLB";
    static const char kMlbLowerKey[] = "4d1ede05-38c7-4a6a-9cc6-4bcca8b38c14:MLB";
    static const char kRomKey[] = "4D1EDE05-38C7-4A6A-9CC6-4BCCA8B38C14:ROM";
    static const char kCustomSysKey[] = "40A0DDD2-77F8-4392-B4A3-1E7304206516:custom-sys";
    static const char kBootArgs[] = "-v keepsyms=1 debug=0x144";
    const char *mlb1 = "C021234567890ABCD";
    const char *mlb2 = "C029999999999ZZZZ";
    const UINT8 rom[6] = {0x02, 0x00, 0xFF, 0x10, 0x00, 0x42};
    const UINT8 apple_bin[5] = {0x00, 0xFF, 0x41, 0x00, 0xFF};
    const UINT8 prev_lang[4] = {'z', 'h', 0x00, 0xFF};
    const UINT8 custom_sys[3] = {0xFF, 0x00, 0x7A};

    // System region: allowlist keys (boot-args, prev-lang:kbd) and explicit system GUID key.
    assert(darwin_nvram_set_var(nv, sz, "boot-args", (const UINT8 *)kBootArgs, strlen(kBootArgs)));
    assert(darwin_nvram_set_var(nv, sz, "prev-lang:kbd", prev_lang, sizeof(prev_lang)));
    assert(darwin_nvram_set_var(nv, sz, kCustomSysKey, custom_sys, sizeof(custom_sys)));

    // Common region: third-party GUID (MLB/ROM) and Apple GUID (backlight-level).
    assert(darwin_nvram_set_var(nv, sz, kMlbKey, (const UINT8 *)mlb1, 17U));
    assert(darwin_nvram_set_var(nv, sz, kRomKey, rom, sizeof(rom)));
    assert(darwin_nvram_set_var(nv, sz, "backlight-level", apple_bin, sizeof(apple_bin)));

    UINTN len = 0, count = 0, sys_used = 0, com_used = 0;
    bool in_sys = false;
    const UINT8 *got = NULL;

    got = v3_find_var(nv, sz, kEfiGlobalGuid, "MLB", &len, &count, &in_sys, &sys_used, &com_used);
    assert(got && count == 1U && !in_sys && len == 17U && memcmp(got, mlb1, 17U) == 0);

    got = v3_find_var(nv, sz, kEfiGlobalGuid, "ROM", &len, &count, &in_sys, NULL, NULL);
    assert(got && count == 1U && !in_sys && len == sizeof(rom) && memcmp(got, rom, sizeof(rom)) == 0);

    got = v3_find_var(nv, sz, kAppleGuid, "backlight-level", &len, &count, &in_sys, NULL, NULL);
    assert(got && count == 1U && !in_sys && len == sizeof(apple_bin) && memcmp(got, apple_bin, sizeof(apple_bin)) == 0);

    got = v3_find_var(nv, sz, kSystemGuid, "boot-args", &len, &count, &in_sys, NULL, NULL);
    assert(got && count == 1U && in_sys && len == strlen(kBootArgs) && memcmp(got, kBootArgs, len) == 0);

    got = v3_find_var(nv, sz, kSystemGuid, "prev-lang:kbd", &len, &count, &in_sys, NULL, NULL);
    assert(got && count == 1U && in_sys && len == sizeof(prev_lang) && memcmp(got, prev_lang, sizeof(prev_lang)) == 0);

    got = v3_find_var(nv, sz, kSystemGuid, "custom-sys", &len, &count, &in_sys, NULL, NULL);
    assert(got && count == 1U && in_sys && len == sizeof(custom_sys) && memcmp(got, custom_sys, sizeof(custom_sys)) == 0);

    UINTN expected_sys = (36U + 10U + strlen(kBootArgs)) + (36U + 14U + sizeof(prev_lang)) +
                         (36U + 11U + sizeof(custom_sys));
    UINTN expected_com = (36U + 4U + 17U) + (36U + 4U + sizeof(rom)) + (36U + 16U + sizeof(apple_bin));
    assert(sys_used == expected_sys && com_used == expected_com);

    // Overwrite same-name variables (same length, grow, shrink, lowercase GUID alias, idempotent rewrite).
    assert(darwin_nvram_set_var(nv, sz, kMlbKey, (const UINT8 *)mlb2, 17U));
    got = v3_find_var(nv, sz, kEfiGlobalGuid, "MLB", &len, &count, &in_sys, NULL, NULL);
    assert(got && count == 1U && !in_sys && len == 17U && memcmp(got, mlb2, 17U) == 0);

    const char *long_mlb = "LONGERMLBVALUE0123456789EXTRA";
    assert(darwin_nvram_set_var(nv, sz, kMlbLowerKey, (const UINT8 *)long_mlb, strlen(long_mlb)));
    got = v3_find_var(nv, sz, kEfiGlobalGuid, "MLB", &len, &count, &in_sys, NULL, NULL);
    assert(got && count == 1U && !in_sys && len == strlen(long_mlb) && memcmp(got, long_mlb, len) == 0);

    assert(darwin_nvram_set_var(nv, sz, kMlbKey, (const UINT8 *)mlb1, 17U));
    got = v3_find_var(nv, sz, kEfiGlobalGuid, "MLB", &len, &count, &in_sys, &sys_used, &com_used);
    assert(got && count == 1U && !in_sys && len == 17U && memcmp(got, mlb1, 17U) == 0);
    assert(sys_used == expected_sys && com_used == expected_com);

    // All sibling variables remain exact after shifts.
    got = v3_find_var(nv, sz, kEfiGlobalGuid, "ROM", &len, &count, &in_sys, NULL, NULL);
    assert(got && count == 1U && len == sizeof(rom) && memcmp(got, rom, sizeof(rom)) == 0);
    got = v3_find_var(nv, sz, kAppleGuid, "backlight-level", &len, &count, &in_sys, NULL, NULL);
    assert(got && count == 1U && len == sizeof(apple_bin) && memcmp(got, apple_bin, sizeof(apple_bin)) == 0);
    got = v3_find_var(nv, sz, kSystemGuid, "boot-args", &len, &count, &in_sys, NULL, NULL);
    assert(got && count == 1U && len == strlen(kBootArgs) && memcmp(got, kBootArgs, len) == 0);

    UINT8 *snap = malloc(sz);
    assert(snap != NULL);
    memcpy(snap, nv, sz);
    assert(darwin_nvram_set_var(nv, sz, kMlbKey, (const UINT8 *)mlb1, 17U));
    assert(memcmp(snap, nv, sz) == 0);

    // Overwrite system variable with larger value, then restore.
    const char *new_ba = "-v keepsyms=1";
    assert(darwin_nvram_set_var(nv, sz, "boot-args", (const UINT8 *)new_ba, strlen(new_ba)));
    got = v3_find_var(nv, sz, kSystemGuid, "boot-args", &len, &count, &in_sys, NULL, NULL);
    assert(got && count == 1U && in_sys && len == strlen(new_ba) && memcmp(got, new_ba, len) == 0);

    // Large binary common variable (20 KiB, simulating preferred-networks) with 0x00 and 0xFF.
    UINT8 *big = malloc(20480U);
    assert(big != NULL);
    for (UINTN i = 0; i < 20480U; ++i) big[i] = (UINT8)((i & 1U) ? 0xFFU : (i & 0xFEU));
    big[0] = 0x00U;
    assert(darwin_nvram_set_var(nv, sz, "36C28AB5-6566-4C50-9EBD-CBB920F83843:preferred-networks", big, 20480U));
    got = v3_find_var(nv, sz, kWifiGuid, "preferred-networks", &len, &count, &in_sys, NULL, NULL);
    assert(got && count == 1U && !in_sys && len == 20480U && memcmp(got, big, 20480U) == 0);
    free(big);
    free(snap);
}

static void test_v3_nvram(const char *proxy_path)
{
    // Pass 1: 64 KiB V3 store built in C; Pass 2 (when provided): empty_nvram_proxy() output from Python.
    UINT8 nv[65536];
    build_v3_nvram(nv, sizeof(nv), 0x4000U, 0xC000U);
    run_v3_roundtrip(nv, sizeof(nv));

    if (proxy_path) {
        FILE *fp = fopen(proxy_path, "rb");
        assert(fp != NULL);
        UINT8 *proxy = malloc(sizeof(nv));
        assert(proxy != NULL);
        assert(fread(proxy, 1, sizeof(nv), fp) == sizeof(nv));
        assert(fgetc(fp) == EOF);
        fclose(fp);
        run_v3_roundtrip(proxy, sizeof(nv));
        free(proxy);
    }

    // Stores larger than 64 KiB work without an artificial 64 KiB limit.
    UINT8 *large = malloc(81920U);
    assert(large != NULL);
    build_v3_nvram(large, 81920U, 0x4000U, 81920U - 0x4000U);
    assert(darwin_nvram_set_var(large, 81920U, "4D1EDE05-38C7-4A6A-9CC6-4BCCA8B38C14:MLB",
                                (const UINT8 *)"C021234567890ABCD", 17U));
    UINTN len = 0, count = 0;
    bool in_sys = false;
    const UINT8 *got = v3_find_var(large, 81920U, kEfiGlobalGuid, "MLB", &len, &count, &in_sys, NULL, NULL);
    assert(got && count == 1U && !in_sys && len == 17U);
    free(large);

    // Region-full boundaries on compact bank (size=512, system=128, common=384 -> common_cap=360).
    UINT8 small[512], snap[512];
    build_v3_nvram(small, sizeof(small), 128U, 384U);
    UINT8 com_fill[322]; // 36 + 2 ("k") + 322 = 360 == common_cap
    memset(com_fill, 0xAA, sizeof(com_fill));
    com_fill[0] = 0x00U;
    com_fill[1] = 0xFFU;
    assert(darwin_nvram_set_var(small, sizeof(small), "k", com_fill, sizeof(com_fill)));
    memcpy(snap, small, sizeof(small));
    // Common is full: new common insert and 1-byte grow must fail and leave image untouched.
    assert(!darwin_nvram_set_var(small, sizeof(small), "m", (const UINT8 *)"1", 1U));
    assert(memcmp(snap, small, sizeof(small)) == 0);
    UINT8 com_over[323];
    memset(com_over, 0xBB, sizeof(com_over));
    assert(!darwin_nvram_set_var(small, sizeof(small), "k", com_over, sizeof(com_over)));
    assert(memcmp(snap, small, sizeof(small)) == 0);

    // System region still has its full 128-byte budget while common is full.
    UINT8 sys_fill[82]; // 36 + 10 ("boot-args") + 82 = 128 == system_cap
    memset(sys_fill, 'z', sizeof(sys_fill));
    assert(darwin_nvram_set_var(small, sizeof(small), "boot-args", sys_fill, sizeof(sys_fill)));
    memcpy(snap, small, sizeof(small));
    assert(!darwin_nvram_set_var(small, sizeof(small), "darkboot", (const UINT8 *)"true", 4U));
    assert(memcmp(snap, small, sizeof(small)) == 0);
    UINTN sys_used = 0, com_used = 0;
    got = v3_find_var(small, sizeof(small), kAppleGuid, "k", &len, &count, &in_sys, &sys_used, &com_used);
    assert(got && count == 1U && !in_sys && len == sizeof(com_fill) && memcmp(got, com_fill, len) == 0);
    assert(sys_used == 128U && com_used == 360U);

    // Reject corrupt store/variable headers, CRC mismatches, trailing garbage and invalid arguments.
    UINT8 bad[512];
    build_v3_nvram(bad, sizeof(bad), 128U, 384U);
    assert(darwin_nvram_set_var(bad, sizeof(bad), "k", (const UINT8 *)"v", 1U));

    UINT8 mut[512];
    memcpy(mut, bad, sizeof(bad)); mut[0] ^= 1U; memcpy(snap, mut, sizeof(mut));
    assert(!darwin_nvram_set_var(mut, sizeof(mut), "x", (const UINT8 *)"1", 1U));
    assert(memcmp(snap, mut, sizeof(mut)) == 0);

    memcpy(mut, bad, sizeof(bad)); mut[14] = 2U; memcpy(snap, mut, sizeof(mut));
    assert(!darwin_nvram_set_var(mut, sizeof(mut), "x", (const UINT8 *)"1", 1U));
    assert(memcmp(snap, mut, sizeof(mut)) == 0);

    memcpy(mut, bad, sizeof(bad)); put_le32(mut + 4U, 256U); memcpy(snap, mut, sizeof(mut));
    assert(!darwin_nvram_set_var(mut, sizeof(mut), "x", (const UINT8 *)"1", 1U));
    assert(memcmp(snap, mut, sizeof(mut)) == 0);

    memcpy(mut, bad, sizeof(bad)); put_le32(mut + 20U, 20U); memcpy(snap, mut, sizeof(mut));
    assert(!darwin_nvram_set_var(mut, sizeof(mut), "x", (const UINT8 *)"1", 1U));
    assert(memcmp(snap, mut, sizeof(mut)) == 0);

    memcpy(mut, bad, sizeof(bad)); put_le32(mut + 16U, 256U); memcpy(snap, mut, sizeof(mut));
    assert(!darwin_nvram_set_var(mut, sizeof(mut), "x", (const UINT8 *)"1", 1U));
    assert(memcmp(snap, mut, sizeof(mut)) == 0);

    // Corrupt startId, state, CRC32, and trailing 0xFF area.
    memcpy(mut, bad, sizeof(bad)); mut[24] = 0x00U; memcpy(snap, mut, sizeof(mut));
    assert(!darwin_nvram_set_var(mut, sizeof(mut), "x", (const UINT8 *)"1", 1U));
    assert(memcmp(snap, mut, sizeof(mut)) == 0);

    memcpy(mut, bad, sizeof(bad)); mut[26] = 0xFDU; memcpy(snap, mut, sizeof(mut));
    assert(!darwin_nvram_set_var(mut, sizeof(mut), "x", (const UINT8 *)"1", 1U));
    assert(memcmp(snap, mut, sizeof(mut)) == 0);

    memcpy(mut, bad, sizeof(bad)); mut[56] ^= 1U; memcpy(snap, mut, sizeof(mut));
    assert(!darwin_nvram_set_var(mut, sizeof(mut), "x", (const UINT8 *)"1", 1U));
    assert(memcmp(snap, mut, sizeof(mut)) == 0);

    memcpy(mut, bad, sizeof(bad)); mut[300] = 0x00U; memcpy(snap, mut, sizeof(mut));
    assert(!darwin_nvram_set_var(mut, sizeof(mut), "x", (const UINT8 *)"1", 1U));
    assert(memcmp(snap, mut, sizeof(mut)) == 0);

    // Short buffer and invalid keys.
    memcpy(snap, bad, sizeof(bad));
    assert(!darwin_nvram_set_var(bad, 16U, "x", (const UINT8 *)"1", 1U));
    assert(!darwin_nvram_set_var(bad, sizeof(bad), "", (const UINT8 *)"1", 1U));
    assert(!darwin_nvram_set_var(bad, sizeof(bad), "bad=key", (const UINT8 *)"1", 1U));
    assert(memcmp(snap, bad, sizeof(bad)) == 0);
}

static UINTN append_prop(UINT8 *buf, UINTN off, const char *key, const void *val, UINTN vlen)
{
    UINTN pad = (vlen + 3U) & ~(UINTN)3U;
    memset(buf + off, 0, 36U + pad);
    memcpy(buf + off, key, strlen(key));
    put_le32(buf + off + 32U, (UINT32)vlen);
    if (vlen) memcpy(buf + off + 36U, val, vlen);
    return off + 36U + pad;
}

static const UINT8 *find_adt_root_prop(const UINT8 *t, UINTN n, const char *key, UINTN *vlen)
{
    UINTN props = get_le32(t), pos = 8U;
    for (UINTN i = 0; i < props; ++i) {
        UINTN l = get_le32(t + pos + 32U), pad = (l + 3U) & ~(UINTN)3U;
        assert(pos + 36U + pad <= n);
        if (strcmp((const char *)(t + pos), key) == 0) {
            *vlen = l;
            return t + pos + 36U;
        }
        pos += 36U + pad;
    }
    return NULL;
}

static BOOLEAN walk_adt(const UINT8 *t, UINTN n, UINTN *pos, UINTN depth)
{
    if (depth > 8U || *pos + 8U > n) return FALSE;
    UINTN props = get_le32(t + *pos), kids = get_le32(t + *pos + 4U);
    *pos += 8U;
    for (UINTN i = 0; i < props; ++i) {
        if (*pos + 36U > n) return FALSE;
        UINTN l = get_le32(t + *pos + 32U), pad = (l + 3U) & ~(UINTN)3U;
        if (pad > n - *pos - 36U) return FALSE;
        *pos += 36U + pad;
    }
    for (UINTN i = 0; i < kids; ++i)
        if (!walk_adt(t, n, pos, depth + 1U)) return FALSE;
    return TRUE;
}

static void test_adt_upsert(void)
{
    UINT8 tree[1024 + DARWIN_ADT_EXTRA_BYTES];
    memset(tree, 0, sizeof(tree));
    UINTN off = 0;
    put_le32(tree + off, 2); put_le32(tree + off + 4, 2); off += 8;
    off = append_prop(tree, off, "name", "device-tree", 12);
    off = append_prop(tree, off, "model", "Mac17,11", 9);
    // Child 0: chosen (2 props, 1 child)
    put_le32(tree + off, 2); put_le32(tree + off + 4, 1); off += 8;
    off = append_prop(tree, off, "name", "chosen", 7);
    const UINT8 ecid[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    off = append_prop(tree, off, "unique-chip-id", ecid, 8);
    put_le32(tree + off, 1); put_le32(tree + off + 4, 0); off += 8;
    off = append_prop(tree, off, "name", "memory-map", 11);
    // Child 1: tail
    put_le32(tree + off, 1); put_le32(tree + off + 4, 0); off += 8;
    off = append_prop(tree, off, "name", "tail", 5);

    UINTN tlen = off, cap = off + DARWIN_ADT_EXTRA_BYTES;
    assert(cap <= sizeof(tree));

    assert(darwin_adt_set_root_property(tree, &tlen, cap, "serial-number", (const UINT8 *)"ABCDEFGH12", 11U));
    assert(darwin_adt_set_root_property(tree, &tlen, cap, "mlb-serial-number", (const UINT8 *)"1234567890ABCDEFG", 18U));
    assert(tlen == off + 48U + 56U);
    assert(get_le32(tree) == 4U);

    UINTN len = 0;
    const UINT8 *v = find_adt_root_prop(tree, tlen, "serial-number", &len);
    assert(v && len == 11U && strcmp((const char *)v, "ABCDEFGH12") == 0);
    v = find_adt_root_prop(tree, tlen, "mlb-serial-number", &len);
    assert(v && len == 18U && strcmp((const char *)v, "1234567890ABCDEFG") == 0);
    UINTN walk = 0;
    assert(walk_adt(tree, tlen, &walk, 0) && walk == tlen);

    // Replace existing properties (same size, growing, shrinking).
    assert(darwin_adt_set_root_property(tree, &tlen, cap, "serial-number", (const UINT8 *)"ZZZZZZZZ99", 11U));
    v = find_adt_root_prop(tree, tlen, "serial-number", &len);
    assert(v && len == 11U && strcmp((const char *)v, "ZZZZZZZZ99") == 0);
    UINTN before_grow = tlen;
    assert(darwin_adt_set_root_property(tree, &tlen, cap, "mlb-serial-number",
                                        (const UINT8 *)"LONGERMLBVALUE0123456789", 25U));
    assert(tlen == before_grow + 8U);
    assert(darwin_adt_set_root_property(tree, &tlen, cap, "mlb-serial-number",
                                        (const UINT8 *)"1234567890ABCDEFG", 18U));
    assert(tlen == before_grow);
    walk = 0;
    assert(walk_adt(tree, tlen, &walk, 0) && walk == tlen);

    // Reject capacity overflow (tree untouched), invalid keys, and truncated ADT.
    UINT8 snap[1024 + DARWIN_ADT_EXTRA_BYTES];
    memcpy(snap, tree, sizeof(tree));
    UINTN saved_len = tlen;
    assert(!darwin_adt_set_root_property(tree, &tlen, tlen + 16U, "extra-key", (const UINT8 *)"x", 2U));
    assert(tlen == saved_len && memcmp(snap, tree, sizeof(tree)) == 0);
    assert(!darwin_adt_set_root_property(tree, &tlen, cap, "", (const UINT8 *)"x", 2U));
    assert(!darwin_adt_set_root_property(tree, &tlen, cap, "01234567890123456789012345678901", (const UINT8 *)"x", 2U));
    UINTN trunc = 4U;
    assert(!darwin_adt_set_root_property(tree, &trunc, cap, "k", (const UINT8 *)"v", 2U));
}

static const UINT8 *find_adt_chosen_prop(const UINT8 *t, UINTN n, const char *key, UINTN *vlen)
{
    UINTN rprops = get_le32(t), pos = 8U;
    for (UINTN i = 0; i < rprops; ++i) {
        UINTN l = get_le32(t + pos + 32U), pad = (l + 3U) & ~(UINTN)3U;
        assert(pos + 36U + pad <= n);
        pos += 36U + pad;
    }
    UINTN cprops = get_le32(t + pos);
    pos += 8U;
    for (UINTN i = 0; i < cprops; ++i) {
        UINTN l = get_le32(t + pos + 32U), pad = (l + 3U) & ~(UINTN)3U;
        assert(pos + 36U + pad <= n);
        if (strcmp((const char *)(t + pos), key) == 0) {
            *vlen = l;
            return t + pos + 36U;
        }
        pos += 36U + pad;
    }
    return NULL;
}

static void test_boot_args_selector(void)
{
    assert(!darwin_boot_args_has_selector(NULL, 0U, NULL));
    assert(!darwin_boot_args_has_selector("", 1U, u""));
    assert(!darwin_boot_args_has_selector("debug=0x144 piano-reset-to=bootloader", 36U,
                                          u"piano-reset-after=180 piano-reset-to=bootloader"));

    // Standalone piano-boot-args= in cmdline (=0, =NAME, or empty).
    const char *s_alt = "debug=0x144 piano-boot-args=alt keepsyms=1";
    assert(darwin_boot_args_has_selector(s_alt, strlen(s_alt), NULL));
    const char *s_zero = "piano-boot-args=0";
    assert(darwin_boot_args_has_selector(s_zero, strlen(s_zero), NULL));
    const char *s_empty = "debug=0x144\tpiano-boot-args=";
    assert(darwin_boot_args_has_selector(s_empty, strlen(s_empty), NULL));

    // Unterminated buffer bounded by cmdline_size.
    char s_unterm[16];
    memcpy(s_unterm, "piano-boot-args=", sizeof(s_unterm));
    assert(darwin_boot_args_has_selector(s_unterm, sizeof(s_unterm), NULL));

    // Standalone piano-boot-args= in Request->BootArgs (=0, =NAME, or empty).
    assert(darwin_boot_args_has_selector("debug=0x144", 12U, u"piano-boot-args=0 piano-reset-to=bootloader"));
    assert(darwin_boot_args_has_selector("debug=0x144", 12U, u"piano-boot-args=alt"));
    assert(darwin_boot_args_has_selector("debug=0x144", 12U, u"foo=1 piano-boot-args="));

    // Non-matching prefixes and keys without '='.
    assert(!darwin_boot_args_has_selector("x-piano-boot-args=0", 20U, u"my-piano-boot-args=alt"));
    assert(!darwin_boot_args_has_selector("piano-boot-args", 16U, u"piano-boot-args"));
}

static void test_adt_append_chosen_boot_args(void)
{
    const char *tail_base = "debug=0x144 piano-boot-guard=180 piano-boot-guard-exec=WindowServer "
                            "piano-reset-to=normal project-image=1";
    const UINT16 extra[] = u"piano-reset-after=180 piano-reset-to=bootloader";
    const char *expected = "debug=0x144 piano-boot-guard=180 piano-boot-guard-exec=WindowServer "
                           "piano-reset-to=normal project-image=1 "
                           "piano-reset-after=180 piano-reset-to=bootloader";

    UINT8 tree[1024 + DARWIN_ADT_EXTRA_BYTES];
    UINT8 snap[1024 + DARWIN_ADT_EXTRA_BYTES];
    memset(tree, 0, sizeof(tree));
    UINTN off = 0;
    put_le32(tree + off, 1); put_le32(tree + off + 4, 2); off += 8;
    off = append_prop(tree, off, "name", "device-tree", 12);
    // Child 0: chosen (3 props, 1 child)
    put_le32(tree + off, 3); put_le32(tree + off + 4, 1); off += 8;
    off = append_prop(tree, off, "name", "chosen", 7);
    off = append_prop(tree, off, "piano-boot-args", tail_base, strlen(tail_base) + 1U);
    const UINT8 ecid[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    off = append_prop(tree, off, "unique-chip-id", ecid, 8);
    put_le32(tree + off, 1); put_le32(tree + off + 4, 0); off += 8;
    off = append_prop(tree, off, "name", "memory-map", 11);
    // Child 1: tail
    put_le32(tree + off, 1); put_le32(tree + off + 4, 0); off += 8;
    off = append_prop(tree, off, "name", "tail", 5);

    UINTN tlen = off, cap = off + DARWIN_ADT_EXTRA_BYTES;
    assert(cap <= sizeof(tree));

    // Empty / NULL / whitespace-only extra is a no-op.
    memcpy(snap, tree, sizeof(tree));
    assert(darwin_adt_append_chosen_boot_args(tree, &tlen, cap, 872U, NULL));
    assert(tlen == off && memcmp(snap, tree, sizeof(tree)) == 0);
    assert(darwin_adt_append_chosen_boot_args(tree, &tlen, cap, 872U, u""));
    assert(tlen == off && memcmp(snap, tree, sizeof(tree)) == 0);
    assert(darwin_adt_append_chosen_boot_args(tree, &tlen, cap, 872U, u"   "));
    assert(tlen == off && memcmp(snap, tree, sizeof(tree)) == 0);

    // Append menu override after ADT tail and verify ADT alignment and sibling integrity.
    assert(darwin_adt_append_chosen_boot_args(tree, &tlen, cap, 872U, extra));
    UINTN len = 0, walk = 0;
    const UINT8 *v = find_adt_chosen_prop(tree, tlen, "piano-boot-args", &len);
    assert(v && len == strlen(expected) + 1U && v[len - 1U] == '\0');
    assert(strcmp((const char *)v, expected) == 0);
    v = find_adt_chosen_prop(tree, tlen, "unique-chip-id", &len);
    assert(v && len == 8U && memcmp(v, ecid, 8U) == 0);
    assert(walk_adt(tree, tlen, &walk, 0) && walk == tlen);

    // Tight tree_cap overflow leaves ADT untouched.
    memcpy(snap, tree, sizeof(tree));
    UINTN saved_len = tlen;
    assert(!darwin_adt_append_chosen_boot_args(tree, &tlen, tlen + 4U, 872U, u"extra-arg=1"));
    assert(tlen == saved_len && memcmp(snap, tree, sizeof(tree)) == 0);

    // Non-ASCII code unit becomes space; trailing NUL padding is trimmed before appending.
    UINT8 padded[1024 + DARWIN_ADT_EXTRA_BYTES];
    memset(padded, 0, sizeof(padded));
    off = 0;
    put_le32(padded + off, 1); put_le32(padded + off + 4, 1); off += 8;
    off = append_prop(padded, off, "name", "device-tree", 12);
    put_le32(padded + off, 2); put_le32(padded + off + 4, 0); off += 8;
    off = append_prop(padded, off, "name", "chosen", 7);
    const char raw_padded[] = "a=1\0\0\0";
    off = append_prop(padded, off, "piano-boot-args", raw_padded, sizeof(raw_padded));
    UINTN plen = off, pcap = off + DARWIN_ADT_EXTRA_BYTES;
    const UINT16 non_ascii[] = { 'b', '=', '2', 0x00E9U, 'c', '=', '3', 0 };
    assert(darwin_adt_append_chosen_boot_args(padded, &plen, pcap, 100U, non_ascii));
    v = find_adt_chosen_prop(padded, plen, "piano-boot-args", &len);
    assert(v && strcmp((const char *)v, "a=1 b=2 c=3") == 0 && len == 12U);
    walk = 0;
    assert(walk_adt(padded, plen, &walk, 0) && walk == plen);

    // Empty /chosen/piano-boot-args appends without a leading space.
    memset(padded, 0, sizeof(padded));
    off = 0;
    put_le32(padded + off, 1); put_le32(padded + off + 4, 1); off += 8;
    off = append_prop(padded, off, "name", "device-tree", 12);
    put_le32(padded + off, 2); put_le32(padded + off + 4, 0); off += 8;
    off = append_prop(padded, off, "name", "chosen", 7);
    off = append_prop(padded, off, "piano-boot-args", "", 1U);
    plen = off;
    pcap = off + DARWIN_ADT_EXTRA_BYTES;
    assert(darwin_adt_append_chosen_boot_args(padded, &plen, pcap, 0U, u"k=v"));
    v = find_adt_chosen_prop(padded, plen, "piano-boot-args", &len);
    assert(v && strcmp((const char *)v, "k=v") == 0 && len == 4U);

    // XNU 0066 4096-byte merged boot-args budget: exact fit succeeds, +1 byte fails untouched.
    char long_tail[3201];
    memset(long_tail, 'x', 3200U);
    long_tail[3200] = '\0';
    UINT8 *big = calloc(1, 1024 + DARWIN_ADT_EXTRA_BYTES);
    UINT8 *big_snap = calloc(1, 1024 + DARWIN_ADT_EXTRA_BYTES);
    assert(big && big_snap);
    off = 0;
    put_le32(big + off, 1); put_le32(big + off + 4, 1); off += 8;
    off = append_prop(big, off, "name", "device-tree", 12);
    put_le32(big + off, 2); put_le32(big + off + 4, 0); off += 8;
    off = append_prop(big, off, "name", "chosen", 7);
    off = append_prop(big, off, "piano-boot-args", long_tail, 3201U);
    UINTN blen = off, bcap = off + DARWIN_ADT_EXTRA_BYTES;
    // cmdline(872) + ' '(1) + tail(3200) + ' '(1) + add(21) = 4095 (fits); add(22) = 4096 (overflow).
    const UINT16 add22[] = u"0123456789012345678901";
    const UINT16 add21[] = u"012345678901234567890";
    memcpy(big_snap, big, 1024 + DARWIN_ADT_EXTRA_BYTES);
    assert(!darwin_adt_append_chosen_boot_args(big, &blen, bcap, 872U, add22));
    assert(blen == off && memcmp(big_snap, big, 1024 + DARWIN_ADT_EXTRA_BYTES) == 0);
    assert(darwin_adt_append_chosen_boot_args(big, &blen, bcap, 872U, add21));
    v = find_adt_chosen_prop(big, blen, "piano-boot-args", &len);
    assert(v && len == 3200U + 1U + 21U + 1U);
    free(big);
    free(big_snap);

    // Malformed existing /chosen/piano-boot-args (non-printable byte before NUL) fails untouched.
    memset(padded, 0, sizeof(padded));
    off = 0;
    put_le32(padded + off, 1); put_le32(padded + off + 4, 1); off += 8;
    off = append_prop(padded, off, "name", "device-tree", 12);
    put_le32(padded + off, 2); put_le32(padded + off + 4, 0); off += 8;
    off = append_prop(padded, off, "name", "chosen", 7);
    off = append_prop(padded, off, "piano-boot-args", "ok\x01" "bad", 7U);
    plen = off;
    pcap = off + DARWIN_ADT_EXTRA_BYTES;
    memcpy(snap, padded, sizeof(padded));
    assert(!darwin_adt_append_chosen_boot_args(padded, &plen, pcap, 0U, u"k=v"));
    assert(plen == off && memcmp(snap, padded, sizeof(padded)) == 0);

    // ADT WITHOUT /chosen/piano-boot-args returns FALSE without modifying ADT.
    memset(padded, 0, sizeof(padded));
    off = 0;
    put_le32(padded + off, 1); put_le32(padded + off + 4, 1); off += 8;
    off = append_prop(padded, off, "name", "device-tree", 12);
    put_le32(padded + off, 2); put_le32(padded + off + 4, 0); off += 8;
    off = append_prop(padded, off, "name", "chosen", 7);
    off = append_prop(padded, off, "unique-chip-id", ecid, 8);
    plen = off;
    pcap = off + DARWIN_ADT_EXTRA_BYTES;
    memcpy(snap, padded, sizeof(padded));
    assert(!darwin_adt_append_chosen_boot_args(padded, &plen, pcap, 872U, extra));
    assert(plen == off && memcmp(snap, padded, sizeof(padded)) == 0);
}

static void test_prev_bundle_compatibility(void)
{
    static const char kShaLower[] =
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    static const char kShaUpper[] =
        "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
    static const char kShaOther[] =
        "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
    static const char kVersion[] =
        "{\"version\":\"1.0\",\"root_code_sha256\":\""
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"}\n";
    static const char kVersionSpaced[] =
        "{ \"root_code_sha256\" : \""
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\" }";
    static const char kPrevWithNewline[] =
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\r\n";

    assert(darwin_prev_bundle_compatible(
        (const UINT8 *)kVersion, strlen(kVersion),
        (const UINT8 *)kShaLower, strlen(kShaLower)));
    assert(darwin_prev_bundle_compatible(
        (const UINT8 *)kVersion, strlen(kVersion),
        (const UINT8 *)kShaUpper, strlen(kShaUpper)));
    assert(darwin_prev_bundle_compatible(
        (const UINT8 *)kVersionSpaced, strlen(kVersionSpaced),
        (const UINT8 *)kPrevWithNewline, strlen(kPrevWithNewline)));

    // Mismatch, missing/empty, malformed JSON, wrong length, and non-hex must fail closed.
    assert(!darwin_prev_bundle_compatible(
        (const UINT8 *)kVersion, strlen(kVersion),
        (const UINT8 *)kShaOther, strlen(kShaOther)));
    assert(!darwin_prev_bundle_compatible(
        (const UINT8 *)kVersion, strlen(kVersion), NULL, 0));
    assert(!darwin_prev_bundle_compatible(
        NULL, 0, (const UINT8 *)kShaLower, strlen(kShaLower)));
    assert(!darwin_prev_bundle_compatible(
        (const UINT8 *)kVersion, strlen(kVersion), (const UINT8 *)"", 0));
    assert(!darwin_prev_bundle_compatible(
        (const UINT8 *)kVersion, strlen(kVersion),
        (const UINT8 *)kShaLower, strlen(kShaLower) - 1U));
    assert(!darwin_prev_bundle_compatible(
        (const UINT8 *)"{\"version\":\"1.0\"}", 17U,
        (const UINT8 *)kShaLower, strlen(kShaLower)));
    assert(!darwin_prev_bundle_compatible(
        (const UINT8 *)"{\"root_code_sha256\":\"zzzz\"}", 27U,
        (const UINT8 *)kShaLower, strlen(kShaLower)));

    // 4-state parity with boot menu via shared DarwinPrevCompat.h helper:
    // 1. present + compatible -> 1
    assert(darwin_prev_bundle_usable(
        1, (const UINT8 *)kVersion, strlen(kVersion),
        (const UINT8 *)kShaLower, strlen(kShaLower)) == 1);
    // 2. present + missing ID -> 0
    assert(darwin_prev_bundle_usable(
        1, (const UINT8 *)kVersion, strlen(kVersion),
        NULL, 0U) == 0);
    // 3. present + mismatch -> 0
    assert(darwin_prev_bundle_usable(
        1, (const UINT8 *)kVersion, strlen(kVersion),
        (const UINT8 *)kShaOther, strlen(kShaOther)) == 0);
    // 4. absent (even with compatible VERSION + ID) -> 0
    assert(darwin_prev_bundle_usable(
        0, (const UINT8 *)kVersion, strlen(kVersion),
        (const UINT8 *)kShaLower, strlen(kShaLower)) == 0);

    // Wrapper matches raw shared helper on every state.
    assert((darwin_prev_bundle_compatible(
        (const UINT8 *)kVersion, strlen(kVersion),
        (const UINT8 *)kShaLower, strlen(kShaLower)) ? 1 : 0) ==
        darwin_prev_bundle_compatible_raw(
            (const dpc_u8 *)kVersion, (dpc_size)strlen(kVersion),
            (const dpc_u8 *)kShaLower, (dpc_size)strlen(kShaLower)));
    assert((darwin_prev_bundle_compatible(
        (const UINT8 *)kVersion, strlen(kVersion),
        (const UINT8 *)kShaOther, strlen(kShaOther)) ? 1 : 0) ==
        darwin_prev_bundle_compatible_raw(
            (const dpc_u8 *)kVersion, (dpc_size)strlen(kVersion),
            (const dpc_u8 *)kShaOther, (dpc_size)strlen(kShaOther)));

    // JSON nesting and string-literal boundaries: reject nested or quoted-string decoys,
    // accept root-level keys even after strings containing braces or nested sibling objects.
    const char *kNested = "{\"nested\":{\"root_code_sha256\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"}}";
    const char *kInArray = "{\"items\":[{\"root_code_sha256\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"}]}";
    const char *kTopArray = "[{\"root_code_sha256\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"}]";
    const char *kQuotedDecoy = "{\"note\":\"\\\"root_code_sha256\\\":\\\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\\\"\"}";
    const char *kAfterBraces = "{\"note\":\"}{[]\",\"nested\":{\"a\":1},\"other\":\"root_code_sha256\",\"root_code_sha256\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"}";
    const char *kNestedDecoyThenRoot = "{\"nested\":{\"root_code_sha256\":\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\"},\"root_code_sha256\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"}";
    assert(!darwin_prev_bundle_compatible((const UINT8 *)kNested, strlen(kNested), (const UINT8 *)kShaLower, strlen(kShaLower)));
    assert(!darwin_prev_bundle_compatible((const UINT8 *)kInArray, strlen(kInArray), (const UINT8 *)kShaLower, strlen(kShaLower)));
    assert(!darwin_prev_bundle_compatible((const UINT8 *)kTopArray, strlen(kTopArray), (const UINT8 *)kShaLower, strlen(kShaLower)));
    assert(!darwin_prev_bundle_compatible((const UINT8 *)kQuotedDecoy, strlen(kQuotedDecoy), (const UINT8 *)kShaLower, strlen(kShaLower)));
    assert(darwin_prev_bundle_compatible((const UINT8 *)kAfterBraces, strlen(kAfterBraces), (const UINT8 *)kShaLower, strlen(kShaLower)));
    assert(darwin_prev_bundle_compatible((const UINT8 *)kNestedDecoyThenRoot, strlen(kNestedDecoyThenRoot), (const UINT8 *)kShaLower, strlen(kShaLower)));
}

/* Mock UEFI environment to exercise the real dpc_prev_bundle_compatible_volume() contract. */
typedef uint64_t EFI_STATUS;
typedef void *EFI_HANDLE;
typedef wchar_t CHAR16;
#define CONST const
#define EFI_SUCCESS           0ULL
#define EFI_NOT_FOUND         0x800000000000000EULL
#define EFI_END_OF_FILE       0x800000000000001FULL
#define EFI_BAD_BUFFER_SIZE   0x8000000000000004ULL
#define EFI_ERROR(s)          (((s) & 0x8000000000000000ULL) != 0)
#define EFI_FILE_MODE_READ    0x0000000000000001ULL
#define MAX_UINT64            UINT64_MAX

typedef struct {
    UINT32 Data1;
    UINT16 Data2;
    UINT16 Data3;
    UINT8  Data4[8];
} MOCK_EFI_GUID;

typedef MOCK_EFI_GUID EFI_GUID;
#define PARTITION_TYPE_GPT 2
#define EFI_PART_TYPE_EFI_SYSTEM_PART_GUID { .Data1 = 123 }
typedef struct {
    EFI_GUID PartitionTypeGUID, UniquePartitionGUID;
    CHAR16 PartitionName[36];
    UINT64 StartingLBA, EndingLBA;
} EFI_PARTITION_ENTRY;
typedef struct {
    UINT32 Type, System;
    struct { EFI_PARTITION_ENTRY Gpt; } Info;
} EFI_PARTITION_INFO_PROTOCOL;
static EFI_PARTITION_INFO_PROTOCOL partition;
static const MOCK_EFI_GUID gEfiPartitionInfoProtocolGuid = { .Data1 = 1 };
static const MOCK_EFI_GUID gEfiSimpleFileSystemProtocolGuid = {0};

typedef struct MOCK_EFI_FILE_PROTOCOL EFI_FILE_PROTOCOL;
struct MOCK_EFI_FILE_PROTOCOL {
    EFI_STATUS (*Open)(EFI_FILE_PROTOCOL *self, EFI_FILE_PROTOCOL **out, CHAR16 *path, UINT64 mode, UINT64 attrs);
    EFI_STATUS (*Close)(EFI_FILE_PROTOCOL *self);
    EFI_STATUS (*SetPosition)(EFI_FILE_PROTOCOL *self, UINT64 pos);
    EFI_STATUS (*GetPosition)(EFI_FILE_PROTOCOL *self, UINT64 *pos);
    EFI_STATUS (*Read)(EFI_FILE_PROTOCOL *self, UINTN *buf_size, VOID *buf);
    const UINT8 *data;
    UINTN len;
    UINTN pos;
};

typedef struct {
    EFI_STATUS (*OpenVolume)(void *self, EFI_FILE_PROTOCOL **root);
} EFI_SIMPLE_FILE_SYSTEM_PROTOCOL;

typedef struct {
    EFI_STATUS (*HandleProtocol)(EFI_HANDLE handle, const MOCK_EFI_GUID *guid, VOID **iface);
} MOCK_BOOT_SERVICES;

static struct {
    BOOLEAN has_prev_bin;
    EFI_STATUS prev_error;
    BOOLEAN prev_bin_null_on_success;
    const char *version_data;
    const char *prev_id_data;
    UINT64 reported;
    int reads, fail_read;
    int open_handles;
    int open_prev_bin_calls;
    int open_version_calls;
    int open_prev_id_calls;
    EFI_FILE_PROTOCOL root;
    EFI_FILE_PROTOCOL prev_bin_file;
    EFI_FILE_PROTOCOL version_file;
    EFI_FILE_PROTOCOL prev_id_file;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL fs;
} gMockEsp;

static EFI_STATUS mock_file_close(EFI_FILE_PROTOCOL *self)
{
    (void)self;
    assert(gMockEsp.open_handles > 0);
    --gMockEsp.open_handles;
    return EFI_SUCCESS;
}

static EFI_STATUS mock_file_set_pos(EFI_FILE_PROTOCOL *self, UINT64 pos)
{
    if (pos == MAX_UINT64) {
        self->pos = self->len;
    } else if (pos <= self->len) {
        self->pos = (UINTN)pos;
    } else {
        return EFI_END_OF_FILE;
    }
    return EFI_SUCCESS;
}

static EFI_STATUS mock_file_get_pos(EFI_FILE_PROTOCOL *self, UINT64 *pos)
{
    *pos = self == &gMockEsp.prev_bin_file && gMockEsp.reported ? gMockEsp.reported : self->pos;
    return EFI_SUCCESS;
}

static EFI_STATUS mock_file_read(EFI_FILE_PROTOCOL *self, UINTN *buf_size, VOID *buf)
{
    if (self == &gMockEsp.prev_bin_file) {
        assert(*buf_size <= 65536);
        if (++gMockEsp.reads == gMockEsp.fail_read) return EFI_END_OF_FILE;
    }
    UINTN avail = self->len - self->pos;
    UINTN n = *buf_size < avail ? *buf_size : avail;
    if (n > 0) {
        memcpy(buf, self->data + self->pos, n);
        self->pos += n;
    }
    *buf_size = n;
    return EFI_SUCCESS;
}

static EFI_STATUS mock_root_open(EFI_FILE_PROTOCOL *self, EFI_FILE_PROTOCOL **out, CHAR16 *path, UINT64 mode, UINT64 attrs)
{
    (void)self;
    (void)attrs;
    assert(mode == EFI_FILE_MODE_READ);
    *out = NULL;
    if (wcscmp(path, L"\\EFI\\DARWIN\\BOOT.PREV.BIN") == 0) {
        ++gMockEsp.open_prev_bin_calls;
        if (gMockEsp.prev_error) return gMockEsp.prev_error;
        if (!gMockEsp.has_prev_bin) {
            return EFI_NOT_FOUND;
        }
        if (gMockEsp.prev_bin_null_on_success) {
            return EFI_SUCCESS;
        }
        gMockEsp.prev_bin_file.pos = 0;
        *out = &gMockEsp.prev_bin_file;
        ++gMockEsp.open_handles;
        return EFI_SUCCESS;
    }
    if (wcscmp(path, L"\\EFI\\DARWIN\\VERSION") == 0) {
        ++gMockEsp.open_version_calls;
        if (!gMockEsp.version_data) {
            return EFI_NOT_FOUND;
        }
        gMockEsp.version_file.data = (const UINT8 *)gMockEsp.version_data;
        gMockEsp.version_file.len = strlen(gMockEsp.version_data);
        gMockEsp.version_file.pos = 0;
        *out = &gMockEsp.version_file;
        ++gMockEsp.open_handles;
        return EFI_SUCCESS;
    }
    if (wcscmp(path, L"\\EFI\\DARWIN\\BOOT.PREV.ID") == 0) {
        ++gMockEsp.open_prev_id_calls;
        if (!gMockEsp.prev_id_data) {
            return EFI_NOT_FOUND;
        }
        gMockEsp.prev_id_file.data = (const UINT8 *)gMockEsp.prev_id_data;
        gMockEsp.prev_id_file.len = strlen(gMockEsp.prev_id_data);
        gMockEsp.prev_id_file.pos = 0;
        *out = &gMockEsp.prev_id_file;
        ++gMockEsp.open_handles;
        return EFI_SUCCESS;
    }
    return EFI_NOT_FOUND;
}

static EFI_STATUS mock_open_volume(void *self, EFI_FILE_PROTOCOL **root)
{
    (void)self;
    *root = &gMockEsp.root;
    ++gMockEsp.open_handles;
    return EFI_SUCCESS;
}

static EFI_STATUS mock_handle_protocol(EFI_HANDLE handle, const MOCK_EFI_GUID *guid, VOID **iface)
{
    if (guid == &gEfiPartitionInfoProtocolGuid) {
        if (handle != &partition) return EFI_NOT_FOUND;
        *iface = &partition;
        return EFI_SUCCESS;
    }
    assert(guid == &gEfiSimpleFileSystemProtocolGuid);
    if (handle == NULL) {
        return EFI_NOT_FOUND;
    }
    *iface = &gMockEsp.fs;
    return EFI_SUCCESS;
}

static MOCK_BOOT_SERVICES gMockBs = { mock_handle_protocol };
static MOCK_BOOT_SERVICES *gBS = &gMockBs;

#undef DARWIN_IDENTITY_HOST_TEST
#define DARWIN_PREV_COMPAT_UEFI 1
#include "DarwinPrevCompat.h"

static void mock_esp_reset(BOOLEAN has_prev_bin, const char *version_data, const char *prev_id_data)
{
    memset(&gMockEsp, 0, sizeof(gMockEsp));
    gMockEsp.has_prev_bin = has_prev_bin;
    gMockEsp.version_data = version_data;
    gMockEsp.prev_id_data = prev_id_data;
    gMockEsp.root.Open = mock_root_open;
    gMockEsp.root.Close = mock_file_close;
    gMockEsp.prev_bin_file.Close = mock_file_close;
    gMockEsp.prev_bin_file.SetPosition = mock_file_set_pos;
    gMockEsp.prev_bin_file.GetPosition = mock_file_get_pos;
    gMockEsp.prev_bin_file.Read = mock_file_read;
    gMockEsp.version_file = gMockEsp.prev_bin_file;
    gMockEsp.prev_id_file = gMockEsp.prev_bin_file;
    gMockEsp.fs.OpenVolume = mock_open_volume;
}

static void test_prev_bundle_compatible_volume(void)
{
    static const char kVersion[] =
        "{\"root_code_sha256\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"}";
    static const char kMatchId[] =
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\n";
    static const char kMismatchId[] =
        "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\n";
    int dummy_vol = 1;
    EFI_HANDLE vol = &dummy_vol;

    UINT8 claim[32] = {0}, mask = 0;
    assert(!dpc_prev_bundle_compatible_volume(NULL));
    mock_esp_reset(FALSE, kVersion, kMatchId);
    assert(dpc_probe(vol, claim, &mask) == 1 && mask == 4 && claim[31] == 0xaa);
    gMockEsp.prev_error = EFI_END_OF_FILE;
    assert(dpc_probe(vol, claim, &mask) == 0);
    mock_esp_reset(TRUE, kVersion, kMismatchId);
    assert(dpc_probe(vol, claim, &mask) == 2);
    mock_esp_reset(TRUE, kVersion, kMatchId);
    assert(dpc_probe(vol, claim, &mask) == 3 && !gMockEsp.open_handles);

    // Missing BOOT.PREV.BIN with matching VERSION + BOOT.PREV.ID must fail before reading them.
    mock_esp_reset(FALSE, kVersion, kMatchId);
    assert(!dpc_prev_bundle_compatible_volume(vol));
    assert(gMockEsp.open_prev_bin_calls == 1);
    assert(gMockEsp.open_version_calls == 0);
    assert(gMockEsp.open_prev_id_calls == 0);
    assert(gMockEsp.open_handles == 0);

    // EFI_SUCCESS with NULL file handle must fail cleanly without leaking root.
    mock_esp_reset(TRUE, kVersion, kMatchId);
    gMockEsp.prev_bin_null_on_success = TRUE;
    assert(!dpc_prev_bundle_compatible_volume(vol));
    assert(gMockEsp.open_handles == 0);

    // Present + matching -> TRUE, zero leaked handles.
    mock_esp_reset(TRUE, kVersion, kMatchId);
    assert(dpc_prev_bundle_compatible_volume(vol));
    assert(gMockEsp.open_prev_bin_calls == 1);
    assert(gMockEsp.open_version_calls == 1);
    assert(gMockEsp.open_prev_id_calls == 1);
    assert(gMockEsp.open_handles == 0);

    // Present + mismatch -> FALSE, zero leaked handles.
    mock_esp_reset(TRUE, kVersion, kMismatchId);
    assert(!dpc_prev_bundle_compatible_volume(vol));
    assert(gMockEsp.open_handles == 0);

    // Present + missing BOOT.PREV.ID -> FALSE, zero leaked handles.
    mock_esp_reset(TRUE, kVersion, NULL);
    assert(!dpc_prev_bundle_compatible_volume(vol));
    assert(gMockEsp.open_handles == 0);
}

#define CompareMem memcmp
#define ZeroMem(p, n) memset(p, 0, n)
static int feeds;
static EFI_STATUS DarwinPingWatchdog(void) { ++feeds; return EFI_SUCCESS; }
static BOOLEAN darwin_is_zero(const UINT8 *p, UINTN n) { return !memcmp(p, (UINT8[16]){0}, n); }
// Mirror Handoff.h without pulling firmware checkpoint dependencies into the host shim.
struct boot_bundle {
    UINT32 kernel_bytes, tree_bytes, seed_bytes, trust_bytes;
    char command_line[1024];
};
#define CopyMem memcpy
#define FreePool free
#define ScanMem8(p, n, v) memchr(p, v, n)
static VOID *AllocatePool(UINTN n) { assert(n == 65536); return malloc(n); }
#include "DarwinEvidence.h"

static void test_measure(void)
{
    partition.Type = PARTITION_TYPE_GPT;
    partition.System = 1;
    EFI_PARTITION_ENTRY *g = &partition.Info.Gpt;
    g->PartitionTypeGUID.Data1 = 123;
    wcscpy(g->PartitionName, L"macos_esp");
    g->StartingLBA = 100;
    g->EndingLBA = 200;
    UINT8 id[16];
    assert(!DarwinPartition(&partition, id));
    g->UniquePartitionGUID = (EFI_GUID){0x01020304, 0x0506, 0x0708, {9,10,11,12,13,14,15,16}};
    assert(DarwinPartition(&partition, id));
    for (unsigned i = 0; i < sizeof(id); ++i) assert(id[i] == i+1);
    assert(!DarwinPartition(&gMockEsp, id));
    partition.Type = 1;
    assert(!DarwinPartition(&partition, id));
    partition.Type = PARTITION_TYPE_GPT;
    partition.System = 0;
    assert(!DarwinPartition(&partition, id));
    partition.System = 1;
    g->EndingLBA = 99;
    assert(!DarwinPartition(&partition, id));
    g->EndingLBA = 200;
    g->PartitionTypeGUID.Data1++;
    assert(!DarwinPartition(&partition, id));
    g->PartitionTypeGUID.Data1--;
    g->PartitionName[9] = '2';
    assert(!DarwinPartition(&partition, id));
    g->PartitionName[9] = 0;

    assert(DarwinSource(0,0,0,NULL) == 1);
    assert(DarwinSource(0,0,0,L"/EFI/DARWIN\\BOOT.BIN") == 1);
    assert(DarwinSource(0,0,0,L"/EFI/DARWIN/BOOT.BIN.old") == 4);
    assert(DarwinSource(0,0,0,L"EFI/DARWIN/BOOT.BIN") == 4);
    assert(DarwinSource(0,1,0,NULL) == 5);
    enum { length = 1048576 + 13 };
    static UINT8 input[length + 4096];
    static const UINT8 expected[32] = {178,50,117,250,200,190,238,144,212,59,45,182,244,106,24,0,188,246,57,180,248,191,254,199,98,28,150,159,17,105,16,167};
    DARWIN_OTA ota = {0};
    mock_esp_reset(FALSE, NULL, NULL);
    DarwinMeasure(&ota, &partition, NULL, 0, 0, 0, (const void *)input, length);
    assert(feeds == 2 && ota.mask[0] == 3 && ota.bytes[0] == 13 && ota.bytes[2] == 16);
    assert(!memcmp(ota.loaded, expected, 32));
    input[length] = 42;
    DarwinMeasure(&ota, &partition, NULL, 0, 0, 0, (const void *)input, length);
    assert(!memcmp(ota.loaded, expected, 32));
    input[length-1] = 42;
    DarwinMeasure(&ota, &partition, NULL, 0, 0, 1, (const void *)input, length);
    assert(ota.source == 2 && memcmp(ota.loaded, expected, 32));
    DarwinMeasure(&ota, NULL, NULL, 1, 0, 0, NULL, 0);
    assert(!memcmp(&ota, &(DARWIN_OTA){.version=1,.source=3}, sizeof(ota)));
}

static void test_prev_stream(void)
{
    static const char *vectors[] = {
        "62c035e377ac32cd7c7729757c0b2e2bef0a2e97fc414a9707c7f773bb730470",
        "35a256f2c2da400850b20aa34ab1fdb040a0d50a1e60b453c729937bde1b37aa"
    };
    static const char id[] = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    static const char version[] =
        "{\"root_code_sha256\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"}";
    static UINT8 data[65549 + 1];
    DARWIN_OTA ota;
    DARWIN_OTA_PREV prev;
    for (int i = 0; i < 2; ++i) {
        UINTN n = i ? 65549 : 65536;
        put_le32(data, n - 1041);
        put_le32(data + 4, 1);
        mock_esp_reset(TRUE, i ? version : NULL, i ? id : NULL);
        gMockEsp.prev_bin_file.data = data;
        gMockEsp.prev_bin_file.len = n;
        DarwinMeasure(&ota, &partition, NULL, 0, 0, 0, (const void *)data, n);
        UINT8 legacy[96] = {1, 1, 2 + i, 0, i ? 7 : 3};
        put_le32(legacy + 8, n);
        for (int j = 0; j < 16; ++j) legacy[16+j] = j + 1;
        assert(dpc_parse_hex64((const UINT8 *)vectors[i], 64, legacy + 32));
        if (i) memset(legacy + 64, 0xaa, 32);
        assert(!memcmp(&ota, legacy, sizeof(legacy)));
        DARWIN_OTA before = ota;
        feeds = 0;
        DarwinMeasurePrev(&prev, &partition, &ota);
        assert(!memcmp(&before, &ota, 96));
        UINT8 expected[48] = {1, ota.prev, 1};
        put_le32(expected + 8, n);
        assert(dpc_parse_hex64((const UINT8 *)vectors[i], 64, expected + 16));
        assert(!memcmp(&prev, expected, 48));
        assert(feeds == i + 1 && gMockEsp.reads == i + 2 && !gMockEsp.open_handles);
    }

    DARWIN_OTA primary = ota;
    DarwinMeasure(&ota, &partition, NULL, 0, 0, 1, (const void *)data, 65549);
    int opens = gMockEsp.open_prev_bin_calls, reads = gMockEsp.reads;
    data[65548] = 1;
    DarwinMeasurePrev(&prev, &partition, &ota);
    assert(prev.flags == 3 && !memcmp(prev.bytes, ota.bytes, 8) && !memcmp(prev.sha256, ota.loaded, 32));
    assert(gMockEsp.open_prev_bin_calls == opens && gMockEsp.reads == reads);
    DarwinMeasurePrev(&prev, &partition, &primary);
    assert(prev.flags == 1 && memcmp(prev.sha256, ota.loaded, 32));

    // At the inclusive limit, stop on the first read without a 256 MiB fixture.
    for (int at_limit = 0; at_limit <= 1; ++at_limit) {
        mock_esp_reset(TRUE, NULL, NULL);
        gMockEsp.prev_bin_file.data = data;
        gMockEsp.prev_bin_file.len = at_limit ? 65549 : 0;
        gMockEsp.reported = at_limit ? 256U * 1024 * 1024 : 0;
        gMockEsp.fail_read = 1;
        DarwinMeasurePrev(&prev, &partition, &primary);
        assert(gMockEsp.reads == at_limit);
        assert(!memcmp(&prev, &(DARWIN_OTA_PREV){.version=1, .probe=primary.prev}, 48));
        assert(!gMockEsp.open_handles);
    }

    for (int mode = 0; mode < 19; ++mode) {
        mock_esp_reset(TRUE, NULL, NULL);
        gMockEsp.prev_bin_file.data = data;
        gMockEsp.prev_bin_file.len = 65549;
        gMockEsp.reported = 65549;
        memset(data, 0, 1040);
        put_le32(data, 65549 - 1041);
        put_le32(data + 4, 1);
        ota = primary;
        switch (mode) {
        case 0: gMockEsp.has_prev_bin = FALSE; break;
        case 1: gMockEsp.fail_read = 2; break;
        case 2: gMockEsp.fail_read = 3; break;
        case 3: --gMockEsp.prev_bin_file.len; break;
        case 4: ++gMockEsp.prev_bin_file.len; break;
        case 5: put_le32(data, 0); put_le32(data + 4, 65549 - 1040); break;
        case 6: memset(data + 16, 'x', 1024); break;
        case 7: put_le32(data + 8, UINT32_MAX); ++data[0]; break;
        case 8: put_le32(data, 65549 - 1040); put_le32(data + 4, 0); break;
        case 9: gMockEsp.reported = 256U * 1024 * 1024 + 1; break;
        case 10: gMockEsp.reported = UINT64_MAX; break;
        case 11: gMockEsp.reported = 1039; break;
        case 12: ota.source = 0; break;
        case 13: ota.source = 3; break;
        case 14: ota.source = 4; break;
        case 15: ota.source = 5; break;
        case 16: ota.mask[0] = 2; break;
        case 17: ota.prev = 1; break;
        case 18: ota.prev = 0; break;
        }
        DARWIN_OTA before = ota;
        memset(&prev, 0xff, sizeof(prev));
        DarwinMeasurePrev(&prev, &partition, &ota);
        assert(!memcmp(&prev, &(DARWIN_OTA_PREV){.version=1, .probe=ota.prev}, 48));
        assert(!memcmp(&before, &ota, 96) && !gMockEsp.open_handles);
        if (mode >= 9) assert(!gMockEsp.reads);
        if (mode >= 12) assert(!gMockEsp.open_prev_bin_calls);
    }
}

static void test_loader_tree_capacity(void)
{
    DARWIN_OTA ota = {.version=1, .source=1, .prev=3, .mask={7}, .bytes={12}, .loaded={99}};
    DARWIN_OTA_PREV prevEvidence = {.version=1, .probe=3};
    UINT8 tree[512 + DARWIN_ADT_EXTRA_BYTES] = {0};
    put_le32(tree + 4, 1);
    put_le32(tree + 8, 1);
    UINTN tree_bytes = append_prop(tree, 16, "name", "chosen", 7);
    // Compile the actual tree_cap declaration from DarwinLoader.c.
#include "DarwinTreeCapacity.inc"
    assert(tree_cap == tree_bytes + DARWIN_ADT_EXTRA_BYTES + 216);
    assert(tree_cap <= sizeof(tree));

    // Consume the general allowance with one property before publishing both records.
    put_le32(tree + 8, 2);
    static const UINT8 padding[DARWIN_ADT_EXTRA_BYTES - 36] = {0};
    tree_bytes = append_prop(tree, tree_bytes, "padding", padding, sizeof(padding));
    assert(darwin_adt_ota(tree, &tree_bytes, tree_cap, &ota));
    assert(darwin_adt_prev(tree, &tree_bytes, tree_cap, &prevEvidence));
    assert(tree_bytes == tree_cap);
}

static void test_prev_tree(void)
{
    const char key[] = "piano-ota-prev-v1";
    DARWIN_OTA_PREV prev = {.version=1, .probe=3, .flags=1, .bytes={13,0,1}, .sha256={42}};
    DARWIN_OTA ota = {.version=1, .source=1, .prev=3, .mask={7}, .bytes={12}, .loaded={99}};
    for (int reverse = 0; reverse < 2; ++reverse) {
        for (int mode = 0; mode < 5; ++mode) {
            UINT8 tree[512] = {0}, saved[128];
            UINTN pos = 8, other = 0, span = 0, chosen = 0, stale = 0;
            put_le32(tree + 4, 2);
            for (int i = 0; i < 2; ++i) {
                if (i == reverse) {
                    other = pos;
                    put_le32(tree + pos, 2);
                    pos = append_prop(tree, pos + 8, key, "KEEP", 4);
                    pos = append_prop(tree, pos, "name", "other", 6);
                    span = pos - other;
                    memcpy(saved, tree + other, span);
                } else {
                    chosen = pos;
                    put_le32(tree + pos, mode == 0 ? 1 : mode == 4 ? 3 : 2);
                    pos += 8;
                    stale = pos + 36;
                    if (mode) pos = append_prop(tree, pos, key, &prev, mode == 3 ? 4 : 48);
                    if (mode == 4) pos = append_prop(tree, pos, key, &prev, 48);
                    pos = append_prop(tree, pos, "name", "chosen", 7);
                }
            }
            UINTN cap = pos + 132 + (mode == 0 ? 84 : 0);
            assert(darwin_adt_ota(tree, &pos, cap, &ota));
            DARWIN_OTA_PREV fresh = mode == 1 ? prev : (DARWIN_OTA_PREV){.version=1};
            fresh.sha256[0] = mode == 1 ? 77 : 0;
            assert(darwin_adt_prev(tree, &pos, cap, &fresh) == (mode < 3));
            assert(pos == cap);
            if (mode >= 3) {
                assert(!memcmp(tree + stale, (UINT8[48]){0}, mode == 3 ? 4 : 48));
                if (mode == 4) assert(!memcmp(tree + stale + 84, (UINT8[48]){0}, 48));
            }
            assert(!memcmp(saved, tree + (reverse ? pos - span : other), span));
            // Present just the chosen child to the single-child fixture reader.
            UINT8 view[512] = {0};
            memcpy(view + 8, tree + chosen, pos - chosen);
            UINTN bytes;
            const UINT8 *v = find_adt_chosen_prop(view, sizeof(view), "piano-ota-v1", &bytes);
            assert(v && bytes == 96 && !memcmp(v, &ota, 96));
            v = find_adt_chosen_prop(view, sizeof(view), key, &bytes);
            if (mode < 3) assert(v && bytes == 48 && !memcmp(v, &fresh, 48));
            if (!mode) {
                const UINT8 *published = tree + chosen - 8 + (v - view);
                assert(darwin_adt_prev(tree, &pos, cap, &prev));
                assert(!darwin_adt_prev(tree, &pos, cap - 1, &prev));
                assert(!memcmp(published, (UINT8[48]){0}, 48));
                for (int j = 0; j < 6; ++j) {
                    DARWIN_OTA_PREV bad = prev;
                    if (j == 0) bad.version++;
                    if (j == 1) bad.flags |= 4;
                    if (j == 2) bad.flags = 2;
                    if (j == 3) bad.reserved[4] = 1;
                    if (j == 4) bad.probe++;
                    if (j == 5) bad.flags = 0;
                    assert(darwin_adt_prev(tree, &pos, cap, &prev));
                    assert(!darwin_adt_prev(tree, &pos, cap, &bad));
                    assert(!memcmp(published, (UINT8[48]){0}, 48));
                }
            }
        }
    }
}

static void test_ota_sibling(UINTN inherited)
{
    UINT8 tree[512] = {0};
    DARWIN_OTA old = {.version=1, .source=1}, ota = {.version=1, .source=3};
    put_le32(tree + 4, 2);
    put_le32(tree + 8, inherited ? 2 : 1);
    UINTN len = 16;
    if (inherited) len = append_prop(tree, len, "piano-ota-v1", &old, inherited);
    len = append_prop(tree, len, "name", "chosen", 7);

    UINTN other = len;
    put_le32(tree + len, 2);
    len = append_prop(tree, len + 8, "piano-ota-v1", "KEEP", 4);
    len = append_prop(tree, len, "name", "other", 6);
    UINTN span = len - other;
    UINT8 before[sizeof(tree)];
    memcpy(before, tree + other, span);

    BOOLEAN short_record = inherited && inherited < sizeof(ota);
    assert(darwin_adt_ota(tree, &len, short_record ? len : sizeof(tree), &ota) == !short_record);
    UINTN bytes;
    const UINT8 *data = find_adt_chosen_prop(tree, len, "piano-ota-v1", &bytes);
    if (short_record) {
        assert(data && bytes == inherited && !memcmp(data, &(DARWIN_OTA){0}, bytes));
    } else {
        assert(data && bytes == sizeof(ota) && !memcmp(data, &ota, bytes));
    }
    assert(len >= span && !memcmp(tree + len - span, before, span));
}

static void test_ota_tree(void)
{
    DARWIN_OTA ota = {.version=1, .source=3};
    test_ota_sibling(0);
    test_ota_sibling(sizeof(ota));
    test_ota_sibling(4);

    UINT8 fresh[256] = {0};
    put_le32(fresh + 4, 1);
    put_le32(fresh + 8, 1);
    UINTN size = append_prop(fresh, 16, "name", "chosen", 7);
    assert(!darwin_adt_ota(fresh, &size, size, &ota));
    assert(darwin_adt_ota(fresh, &size, sizeof(fresh), &ota));
    UINTN bytes;
    const UINT8 *data = find_adt_chosen_prop(fresh, size, "piano-ota-v1", &bytes);
    assert(data && bytes == 96 && !memcmp(data, &ota, bytes));

    for (int mode = 0; mode < 5; ++mode) {
        UINT8 tree[1024] = {0};
        UINTN len = 8, offsets[2], count = 0;
        put_le32(tree + 4, mode == 2 ? 2 : 1);
        for (int c = 0; c < (mode == 2 ? 2 : 1); ++c) {
            if (c == 0 && mode == 2) put_le32(tree + len + 4, 1);
            put_le32(tree + len, mode == 1 || mode == 4 ? 3 : 2);
            len = append_prop(tree, len + 8, "name", "chosen", 7);
            if (mode == 4) len = append_prop(tree, len, "name", "other", 6);
            for (int j = 0; j < (mode == 1 ? 2 : 1); ++j) {
                offsets[count++] = len + 36;
                len = append_prop(tree, len, "piano-ota-v1", &ota, mode == 3 ? 4 : 96);
            }
            // A deep first child must not hide the second chosen from the scrub.
            if (c == 0 && mode == 2) {
                for (int depth = 0; depth < 20; ++depth, len += 8)
                    put_le32(tree + len + 4, depth < 19);
            }
        }
        tree[offsets[0]+1] = 1;
        assert(darwin_adt_ota(tree, &len, mode == 3 ? len : sizeof(tree), &ota) == (mode == 0));
        if (!mode) assert(!memcmp(tree + offsets[0], &ota, sizeof(ota)));
        else for (UINTN i = 0; i < count; ++i) assert(!tree[offsets[i]]);
    }
}

int main(int argc, char **argv)
{
    test_measure();
    test_prev_stream();
    test_loader_tree_capacity();
    test_prev_tree();
    test_ota_tree();
    test_identity_v2();
    test_v3_nvram(argc > 1 ? argv[1] : NULL);
    test_adt_upsert();
    test_boot_args_selector();
    test_adt_append_chosen_boot_args();
    test_prev_bundle_compatibility();
    test_prev_bundle_compatible_volume();
    return 0;
}
