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

#if defined(DARWIN_PREV_COMPAT_UEFI) && !defined(DARWIN_IDENTITY_HOST_TEST) && !defined(BOOT_DARWIN_PREV_COMPAT_UEFI_H)
#define BOOT_DARWIN_PREV_COMPAT_UEFI_H

static inline BOOLEAN dpc_read_small_esp_file(
    EFI_FILE_PROTOCOL *root,
    CONST CHAR16 *path,
    UINT8 *buf,
    UINTN cap,
    UINTN *out_len)
{
    EFI_FILE_PROTOCOL *file = NULL;
    UINT64 size = 0;
    *out_len = 0;
    if (EFI_ERROR(root->Open(root, &file, (CHAR16 *)path, EFI_FILE_MODE_READ, 0))) {
        return FALSE;
    }
    EFI_STATUS status = file->SetPosition(file, MAX_UINT64);
    if (!EFI_ERROR(status)) {
        status = file->GetPosition(file, &size);
    }
    if (!EFI_ERROR(status)) {
        status = file->SetPosition(file, 0);
    }
    if (!EFI_ERROR(status) && size > 0 && size <= cap) {
        UINTN read = (UINTN)size;
        status = file->Read(file, &read, buf);
        if (!EFI_ERROR(status) && read == (UINTN)size) {
            *out_len = read;
        } else {
            status = EFI_END_OF_FILE;
        }
    } else if (!EFI_ERROR(status)) {
        status = EFI_BAD_BUFFER_SIZE;
    }
    file->Close(file);
    return !EFI_ERROR(status);
}

static inline UINT8 dpc_probe(EFI_HANDLE volume_handle, UINT8 *claim, UINT8 *mask)
{
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs = NULL;
    EFI_FILE_PROTOCOL *root = NULL;
    if (volume_handle == NULL) {
        return FALSE;
    }
    if (EFI_ERROR(gBS->HandleProtocol(volume_handle, &gEfiSimpleFileSystemProtocolGuid, (VOID **)&fs)) ||
        fs == NULL || EFI_ERROR(fs->OpenVolume(fs, &root)) || root == NULL) {
        return FALSE;
    }

    EFI_FILE_PROTOCOL *prev_bin = NULL;
    EFI_STATUS status = root->Open(root, &prev_bin, (CHAR16 *)DARWIN_PREV_BUNDLE_PATH, EFI_FILE_MODE_READ, 0);
    BOOLEAN present = !EFI_ERROR(status) && prev_bin;
    if (present) prev_bin->Close(prev_bin);

    UINT8 version_buf[DARWIN_VERSION_MAX_BYTES];
    UINT8 prev_id_buf[DARWIN_PREV_ID_MAX_BYTES];
    UINTN version_len = 0;
    UINTN prev_id_len = 0;
    BOOLEAN version = (present || claim) &&
                      dpc_read_small_esp_file(root, DARWIN_VERSION_PATH, version_buf, sizeof(version_buf), &version_len);
    UINT8 digest[32];
    if (claim && version && dpc_extract_root_code_sha256(version_buf, version_len, digest)) {
        for (UINTN i = 0; i < sizeof(digest); ++i) claim[i] = digest[i];
        *mask |= 4;
    }
    BOOLEAN ok = present && version &&
                 dpc_read_small_esp_file(root, DARWIN_PREV_BUNDLE_ID_PATH, prev_id_buf, sizeof(prev_id_buf), &prev_id_len) &&
                 darwin_prev_bundle_compatible_raw(version_buf, (dpc_size)version_len,
                                                   prev_id_buf, (dpc_size)prev_id_len) != 0;
    root->Close(root);
    return ok ? 3 : present ? 2 : status == EFI_NOT_FOUND ? 1 : 0;
}

static inline BOOLEAN dpc_prev_bundle_compatible_volume(EFI_HANDLE volume_handle)
{
    return dpc_probe(volume_handle, NULL, NULL) == 3;
}

#endif /* DARWIN_PREV_COMPAT_UEFI */
