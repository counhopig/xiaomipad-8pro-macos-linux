/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Shared pure-C compatibility check between \EFI\DARWIN\VERSION and
 * \EFI\DARWIN\BOOT.PREV.ID, compiled identically by DarwinLoader,
 * UniXNULib (PianoBootBridge.c), and host tests with zero external headers.
 */
#ifndef BOOT_DARWIN_PREV_COMPAT_H
#define BOOT_DARWIN_PREV_COMPAT_H

#ifdef __cplusplus
extern "C" {
#endif

#ifdef __UINT8_TYPE__
typedef __UINT8_TYPE__ dpc_u8;
#else
typedef unsigned char  dpc_u8;
#endif

#ifdef __SIZE_TYPE__
typedef __SIZE_TYPE__      dpc_size;
#else
typedef unsigned long long dpc_size;
#endif

#ifndef DARWIN_VERSION_PATH
#define DARWIN_VERSION_PATH        L"\\EFI\\DARWIN\\VERSION"
#endif
#ifndef DARWIN_PREV_BUNDLE_PATH
#define DARWIN_PREV_BUNDLE_PATH    L"\\EFI\\DARWIN\\BOOT.PREV.BIN"
#endif
#ifndef DARWIN_PREV_BUNDLE_ID_PATH
#define DARWIN_PREV_BUNDLE_ID_PATH L"\\EFI\\DARWIN\\BOOT.PREV.ID"
#endif

enum {
    DARWIN_VERSION_MAX_BYTES = 4096U,
    DARWIN_PREV_ID_MAX_BYTES = 128U
};

static inline int dpc_is_ws(dpc_u8 c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static inline int dpc_hex_nibble(char c, dpc_u8 *out)
{
    if (c >= '0' && c <= '9') {
        *out = (dpc_u8)(c - '0');
        return 1;
    }
    if (c >= 'a' && c <= 'f') {
        *out = (dpc_u8)(c - 'a' + 10);
        return 1;
    }
    if (c >= 'A' && c <= 'F') {
        *out = (dpc_u8)(c - 'A' + 10);
        return 1;
    }
    return 0;
}

static inline int dpc_mem_eq(const dpc_u8 *a, const dpc_u8 *b, dpc_size len)
{
    for (dpc_size i = 0U; i < len; ++i) {
        if (a[i] != b[i]) {
            return 0;
        }
    }
    return 1;
}

static inline int dpc_parse_hex64(const dpc_u8 *data, dpc_size len, dpc_u8 out[32])
{
    if (!data || len != 64U) {
        return 0;
    }
    for (dpc_size i = 0U; i < 32U; ++i) {
        dpc_u8 hi = 0U;
        dpc_u8 lo = 0U;
        if (!dpc_hex_nibble((char)data[i * 2U], &hi) ||
            !dpc_hex_nibble((char)data[i * 2U + 1U], &lo)) {
            return 0;
        }
        out[i] = (dpc_u8)((hi << 4) | lo);
    }
    return 1;
}

static inline int dpc_extract_root_code_sha256(const dpc_u8 *data, dpc_size len, dpc_u8 out[32])
{
    static const char kKey[] = "root_code_sha256";
    const dpc_size kKeyLen = sizeof(kKey) - 1U;
    dpc_size depth = 0U;
    dpc_size i = 0U;

    if (!data || len < kKeyLen + 70U) {
        return 0;
    }
    while (i < len) {
        dpc_u8 c = data[i];
        if (c == '{' || c == '[') {
            if (depth == ~(dpc_size)0) {
                return 0;
            }
            ++depth;
            ++i;
            continue;
        }
        if (c == '}' || c == ']') {
            if (depth == 0U) {
                return 0;
            }
            --depth;
            ++i;
            continue;
        }
        if (c == '"') {
            dpc_size key_start = i + 1U;
            dpc_size j = key_start;
            int k_esc = 0;
            while (j < len) {
                if (k_esc) {
                    k_esc = 0;
                } else if (data[j] == '\\') {
                    k_esc = 1;
                } else if (data[j] == '"') {
                    break;
                }
                ++j;
            }
            if (j >= len) {
                return 0;
            }
            if (depth == 1U && (j - key_start) == kKeyLen &&
                dpc_mem_eq(data + key_start, (const dpc_u8 *)kKey, kKeyLen)) {
                dpc_size pos = j + 1U;
                while (pos < len && dpc_is_ws(data[pos])) {
                    ++pos;
                }
                if (pos < len && data[pos] == ':') {
                    ++pos;
                    while (pos < len && dpc_is_ws(data[pos])) {
                        ++pos;
                    }
                    if (pos >= len || data[pos] != '"') {
                        return 0;
                    }
                    ++pos;
                    if (len - pos <= 64U || data[pos + 64U] != '"') {
                        return 0;
                    }
                    return dpc_parse_hex64(data + pos, 64U, out);
                }
            }
            i = j + 1U;
            continue;
        }
        ++i;
    }
    return 0;
}

/* Returns 1 only when VERSION's root_code_sha256 and BOOT.PREV.ID both hold valid matching 64-hex digests. */
static inline int darwin_prev_bundle_compatible_raw(
    const dpc_u8 *version_data,
    dpc_size version_len,
    const dpc_u8 *prev_id_data,
    dpc_size prev_id_len)
{
    dpc_u8 version_sha[32];
    dpc_u8 prev_sha[32];
    if (!version_data || !prev_id_data) {
        return 0;
    }
    while (prev_id_len > 0U && dpc_is_ws(prev_id_data[0])) {
        ++prev_id_data;
        --prev_id_len;
    }
    while (prev_id_len > 0U && dpc_is_ws(prev_id_data[prev_id_len - 1U])) {
        --prev_id_len;
    }
    if (!dpc_extract_root_code_sha256(version_data, version_len, version_sha)) {
        return 0;
    }
    if (!dpc_parse_hex64(prev_id_data, prev_id_len, prev_sha)) {
        return 0;
    }
    return dpc_mem_eq(version_sha, prev_sha, sizeof(version_sha));
}

/* Returns 1 only when BOOT.PREV.BIN exists AND VERSION + BOOT.PREV.ID are compatible. */
static inline int darwin_prev_bundle_usable(
    int prev_bin_exists,
    const dpc_u8 *version_data,
    dpc_size version_len,
    const dpc_u8 *prev_id_data,
    dpc_size prev_id_len)
{
    if (!prev_bin_exists) {
        return 0;
    }
    return darwin_prev_bundle_compatible_raw(version_data, version_len, prev_id_data, prev_id_len);
}

#ifdef __cplusplus
}
#endif

#endif /* BOOT_DARWIN_PREV_COMPAT_H */
