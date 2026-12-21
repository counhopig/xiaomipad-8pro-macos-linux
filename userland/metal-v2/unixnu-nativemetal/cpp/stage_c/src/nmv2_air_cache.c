// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * nmv2_air_cache.c — Stage C C.6 air-v3 persistent shader cache core.
 * Spec: docs/handoff/reviews/AGX-SPEC-StageC-Wave2.md §2.1-§2.4.
 * Pure C99/POSIX, zero Foundation/Metal dependency. SHA-256 is a compact
 * FIPS 180-4 implementation (standard algorithm, written for this module;
 * cf. air_to_nir/src/nmv2_metallib.c sha256 for repo style reference).
 */
#include "nmv2_air_cache.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* ------------------------------------------------------------------ */
/* SHA-256 (FIPS 180-4), compact streaming implementation             */
/* ------------------------------------------------------------------ */
typedef struct {
    uint32_t h[8];
    uint64_t len_bytes;
    uint8_t  buf[64];
    size_t   buflen;
} nmv2_sha256_ctx;

static const uint32_t k_sha256_k[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu,
    0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u,
    0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u,
    0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u,
    0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
    0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
    0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u,
    0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u, 0x1e376c08u,
    0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu,
    0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

#define SHA25_ROTR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha256_transform(nmv2_sha256_ctx *ctx, const uint8_t *block)
{
    uint32_t w[64];
    uint32_t a = ctx->h[0], b = ctx->h[1], c = ctx->h[2], d = ctx->h[3];
    uint32_t e = ctx->h[4], f = ctx->h[5], g = ctx->h[6], h = ctx->h[7];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)block[i * 4] << 24) | ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) | (uint32_t)block[i * 4 + 3];
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = SHA25_ROTR(w[i - 15], 7) ^ SHA25_ROTR(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = SHA25_ROTR(w[i - 2], 17) ^ SHA25_ROTR(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    for (int i = 0; i < 64; i++) {
        uint32_t s1 = SHA25_ROTR(e, 6) ^ SHA25_ROTR(e, 11) ^ SHA25_ROTR(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = h + s1 + ch + k_sha256_k[i] + w[i];
        uint32_t s0 = SHA25_ROTR(a, 2) ^ SHA25_ROTR(a, 13) ^ SHA25_ROTR(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = s0 + maj;
        h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    ctx->h[0] += a; ctx->h[1] += b; ctx->h[2] += c; ctx->h[3] += d;
    ctx->h[4] += e; ctx->h[5] += f; ctx->h[6] += g; ctx->h[7] += h;
}

static void sha256_init(nmv2_sha256_ctx *ctx)
{
    static const uint32_t h0[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
    };
    memcpy(ctx->h, h0, sizeof(h0));
    ctx->len_bytes = 0;
    ctx->buflen = 0;
}

static void sha256_update(nmv2_sha256_ctx *ctx, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    ctx->len_bytes += (uint64_t)len;
    if (ctx->buflen > 0) {
        size_t need = 64 - ctx->buflen;
        size_t take = len < need ? len : need;
        memcpy(ctx->buf + ctx->buflen, p, take);
        ctx->buflen += take;
        p += take;
        len -= take;
        if (ctx->buflen == 64) {
            sha256_transform(ctx, ctx->buf);
            ctx->buflen = 0;
        }
    }
    while (len >= 64) {
        sha256_transform(ctx, p);
        p += 64;
        len -= 64;
    }
    if (len > 0) {
        memcpy(ctx->buf, p, len);
        ctx->buflen = len;
    }
}

static void sha256_final(nmv2_sha256_ctx *ctx, uint8_t out[32])
{
    const uint64_t bitlen = ctx->len_bytes * 8ULL;
    /* Invariant: update() leaves buflen < 64, so the 0x80 fits. */
    ctx->buf[ctx->buflen++] = 0x80u;
    if (ctx->buflen > 56) {
        while (ctx->buflen < 64) {
            ctx->buf[ctx->buflen++] = 0x00u;
        }
        sha256_transform(ctx, ctx->buf);
        ctx->buflen = 0;
    }
    while (ctx->buflen < 56) {
        ctx->buf[ctx->buflen++] = 0x00u;
    }
    for (int i = 0; i < 8; i++) {
        ctx->buf[56 + i] = (uint8_t)(bitlen >> (56 - i * 8));
    }
    sha256_transform(ctx, ctx->buf);
    ctx->buflen = 0;
    for (int i = 0; i < 8; i++) {
        out[i * 4 + 0] = (uint8_t)(ctx->h[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(ctx->h[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(ctx->h[i] >> 8);
        out[i * 4 + 3] = (uint8_t)(ctx->h[i]);
    }
}

/* ------------------------------------------------------------------ */
/* §2.2 canonical key + bridge mirror key                              */
/* ------------------------------------------------------------------ */
static void put_u16_le(nmv2_sha256_ctx *ctx, uint16_t v)
{
    uint8_t b[2] = { (uint8_t)(v & 0xffu), (uint8_t)(v >> 8) };
    sha256_update(ctx, b, 2);
}

static void put_u32_le(nmv2_sha256_ctx *ctx, uint32_t v)
{
    uint8_t b[4] = {
        (uint8_t)(v & 0xffu), (uint8_t)((v >> 8) & 0xffu),
        (uint8_t)((v >> 16) & 0xffu), (uint8_t)((v >> 24) & 0xffu),
    };
    sha256_update(ctx, b, 4);
}

static void put_u64_be(nmv2_sha256_ctx *ctx, uint64_t v)
{
    uint8_t b[8];
    for (int i = 0; i < 8; i++) {
        b[i] = (uint8_t)(v >> (56 - i * 8));
    }
    sha256_update(ctx, b, 8);
}

static void digest_to_hex(const uint8_t digest[32], char out_hex[65])
{
    static const char kHex[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out_hex[i * 2] = kHex[digest[i] >> 4];
        out_hex[i * 2 + 1] = kHex[digest[i] & 0x0fu];
    }
    out_hex[64] = '\0';
}

void nmv2_air_cache_compute_key(const nmv2_air_cache_identity_t *id,
                                const nmv2_air_cache_key_input_t *in,
                                char out_hex[65])
{
    if (!out_hex) {
        return;
    }
    if (!id || !in) {
        out_hex[0] = '\0';
        return;
    }
    nmv2_sha256_ctx ctx;
    sha256_init(&ctx);
    /* Domain separation magic: "AIR2IR3-CACHE-KEY" (17 chars) + NUL = 18 B. */
    sha256_update(&ctx, "AIR2IR3-CACHE-KEY", 18);
    put_u32_le(&ctx, id->format_version);
    put_u32_le(&ctx, id->abi_version);
    put_u32_le(&ctx, (uint32_t)id->chip_id);
    if (in->air_sha256) {
        sha256_update(&ctx, in->air_sha256, 32);
    } else {
        const uint8_t zeros[32] = { 0 };
        sha256_update(&ctx, zeros, 32);
    }
    put_u32_le(&ctx, in->stage);
    const size_t elen = in->entry_name ? strlen(in->entry_name) : 0;
    put_u32_le(&ctx, (uint32_t)elen);
    if (elen > 0) {
        sha256_update(&ctx, in->entry_name, elen);
    }
    put_u32_le(&ctx, in->n_fc);
    for (uint32_t i = 0; i < in->n_fc; i++) {
        const nmv2_air_cache_fc_t *fc = &in->fc[i];
        put_u16_le(&ctx, fc->index);
        put_u16_le(&ctx, fc->mtl_data_type);
        const uint8_t defb[2] = { fc->defined ? 1u : 0u, 0u };
        sha256_update(&ctx, defb, 2);
        const uint16_t nb = fc->defined ? fc->nbytes : 0u;
        put_u16_le(&ctx, nb);
        if (nb > 0 && fc->value) {
            sha256_update(&ctx, fc->value, nb);
        }
    }
    put_u32_le(&ctx, 8u);
    sha256_update(&ctx, in->rt_class, 8);
    for (int i = 0; i < 8; i++) {
        if (in->rt_class[i] != 0u) {
            sha256_update(&ctx, in->rt_blend[i], 7);
        }
    }
    put_u32_le(&ctx, 16u);
    sha256_update(&ctx, in->tex_class, 16);
    put_u64_be(&ctx, in->constexpr_set_id);
    const uint8_t scl = in->safe_constlen ? 1u : 0u;
    sha256_update(&ctx, &scl, 1);
    uint8_t digest[32];
    sha256_final(&ctx, digest);
    digest_to_hex(digest, out_hex);
}

void nmv2_air_cache_identifier_key(const char *identifier, char out_hex[65])
{
    if (!out_hex) {
        return;
    }
    if (!identifier) {
        out_hex[0] = '\0';
        return;
    }
    nmv2_sha256_ctx ctx;
    sha256_init(&ctx);
    /* Domain separation distinct from the canonical §2.2 stream so a mirror
     * key can never collide with a prewarm-package canonical key. */
    static const char kDomain[] = "NMV2-AIR-CACHE-MIRROR"; /* 21 chars + NUL = 22 B */
    sha256_update(&ctx, kDomain, sizeof(kDomain));
    sha256_update(&ctx, identifier, strlen(identifier) + 1);
    uint8_t digest[32];
    sha256_final(&ctx, digest);
    digest_to_hex(digest, out_hex);
}

/* ------------------------------------------------------------------ */
/* Path / directory helpers                                            */
/* ------------------------------------------------------------------ */
#define NMV2_AIR_CACHE_PATH_MAX 4096

static int key_valid(const char *key)
{
    if (!key) {
        return 0;
    }
    for (int i = 0; i < NMV2_AIR_CACHE_KEY_HEX_LEN; i++) {
        char c = key[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
            return 0;
        }
    }
    return key[64] == '\0';
}

/* "<airv3>/entries/<k[0:2]>" */
static int shard_dir_path(char *out, size_t cap, const char *airv3, const char *key)
{
    int n = snprintf(out, cap, "%s/entries/%c%c", airv3, key[0], key[1]);
    return (n > 0 && (size_t)n < cap) ? 0 : -1;
}

/* "<airv3>/entries/<k[0:2]>/<key>.ir3" */
static int entry_path(char *out, size_t cap, const char *airv3, const char *key)
{
    int n = snprintf(out, cap, "%s/entries/%c%c/%s.ir3", airv3, key[0], key[1], key);
    return (n > 0 && (size_t)n < cap) ? 0 : -1;
}

static int mkdir_one(const char *path, mode_t mode)
{
    if (mkdir(path, mode) == 0) {
        return 0;
    }
    if (errno == EEXIST) {
        struct stat st;
        if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) {
            return 0;
        }
    }
    return -1;
}

/* Create every component of |path| with |mode| (0755); EEXIST on dirs is OK. */
static int mkdir_p(const char *path, mode_t mode)
{
    char buf[NMV2_AIR_CACHE_PATH_MAX];
    size_t len = strlen(path);
    if (len == 0 || len >= sizeof(buf)) {
        return -1;
    }
    memcpy(buf, path, len + 1);
    for (size_t i = 1; i < len; i++) {
        if (buf[i] == '/') {
            buf[i] = '\0';
            if (mkdir_one(buf, mode) != 0) {
                return -1;
            }
            buf[i] = '/';
        }
    }
    return mkdir_one(buf, mode);
}

/* Atomic write per spec §2.3.2: temp ".<temp_base>.tmp.<pid>.XXXXXX" in the
 * same directory (mkstemp => O_CREAT|O_EXCL|O_RDWR), full write with
 * EINTR/short-write handling, fsync, fchmod(0644), close, rename.
 * Any failure unlinks the temp file; no partial final file can exist. */
static int atomic_write_file(const char *dir, const char *temp_base,
                             const char *final_name,
                             const uint8_t *data, size_t size)
{
    char tmpl[NMV2_AIR_CACHE_PATH_MAX];
    int tn = snprintf(tmpl, sizeof(tmpl), "%s/.%s.tmp.%d.XXXXXX",
                      dir, temp_base, (int)getpid());
    if (tn <= 0 || (size_t)tn >= sizeof(tmpl)) {
        return -1;
    }
    int fd = mkstemp(tmpl);
    if (fd < 0) {
        return -1;
    }
    (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
    size_t off = 0;
    int rc = -1;
    while (off < size) {
        ssize_t w = write(fd, data + off, size - off);
        if (w < 0) {
            if (errno == EINTR) {
                continue;
            }
            goto fail;
        }
        if (w == 0) {
            goto fail; /* defensive: progress impossible */
        }
        off += (size_t)w;
    }
    if (fsync(fd) != 0) {
        goto fail;
    }
    if (fchmod(fd, 0644) != 0) {
        goto fail;
    }
    if (close(fd) != 0) {
        goto fail;
    }
    fd = -1;
    char final_path[NMV2_AIR_CACHE_PATH_MAX];
    int fn = snprintf(final_path, sizeof(final_path), "%s/%s", dir, final_name);
    if (fn <= 0 || (size_t)fn >= sizeof(final_path)) {
        goto fail;
    }
    if (rename(tmpl, final_path) != 0) {
        goto fail;
    }
    rc = 0;
fail:
    if (fd >= 0) {
        close(fd);
    }
    if (rc != 0) {
        unlink(tmpl);
    }
    return rc;
}

/* ------------------------------------------------------------------ */
/* manifest.json (§2.2 version-invalidation rule)                      */
/* ------------------------------------------------------------------ */
#define NMV2_AIR_CACHE_MANIFEST_NAME "manifest.json"

static int manifest_path(char *out, size_t cap, const char *airv3)
{
    int n = snprintf(out, cap, "%s/%s", airv3, NMV2_AIR_CACHE_MANIFEST_NAME);
    return (n > 0 && (size_t)n < cap) ? 0 : -1;
}

static int manifest_write(const char *airv3, const nmv2_air_cache_identity_t *id)
{
    char buf[1536];
    char compiler[512];
    size_t ci = 0;
    if (id->compiler_id) {
        for (const char *p = id->compiler_id; *p && ci + 2 < sizeof(compiler); p++) {
            /* sanitize: no quotes/backslashes inside the JSON string */
            if (*p == '"' || *p == '\\') {
                continue;
            }
            compiler[ci++] = *p;
        }
    }
    compiler[ci] = '\0';
    int n = snprintf(buf, sizeof(buf),
                     "{\"format_version\": %u, \"abi_version\": %u, "
                     "\"chip_id\": %llu, \"compiler_id\": \"%s\", "
                     "\"created_unix\": %lld}\n",
                     id->format_version, id->abi_version,
                     (unsigned long long)id->chip_id, compiler,
                     (long long)time(NULL));
    if (n <= 0 || (size_t)n >= sizeof(buf)) {
        return -1;
    }
    return atomic_write_file(airv3, "manifest", NMV2_AIR_CACHE_MANIFEST_NAME,
                             (const uint8_t *)buf, (size_t)n);
}

/* Minimal strict-JSON field scanners (the writer above is the only producer;
 * fields are plain numbers / one quoted string). */
static int json_scan_u64(const char *json, const char *field, uint64_t *out)
{
    char pat[64];
    int pn = snprintf(pat, sizeof(pat), "\"%s\"", field);
    if (pn <= 0 || (size_t)pn >= sizeof(pat)) {
        return -1;
    }
    const char *p = strstr(json, pat);
    if (!p) {
        return -1;
    }
    p += pn;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    if (*p != ':') {
        return -1;
    }
    p++;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    char *end = NULL;
    unsigned long long v = strtoull(p, &end, 10);
    if (!end || end == p) {
        return -1;
    }
    *out = (uint64_t)v;
    return 0;
}

static int json_scan_str(const char *json, const char *field, char *out, size_t cap)
{
    char pat[64];
    int pn = snprintf(pat, sizeof(pat), "\"%s\"", field);
    if (pn <= 0 || (size_t)pn >= sizeof(pat)) {
        return -1;
    }
    const char *p = strstr(json, pat);
    if (!p) {
        return -1;
    }
    p += pn;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    if (*p != ':') {
        return -1;
    }
    p++;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    if (*p != '"') {
        return -1;
    }
    p++;
    size_t oi = 0;
    while (*p && *p != '"') {
        if (oi + 1 < cap) {
            out[oi++] = *p;
        }
        p++;
    }
    if (*p != '"') {
        return -1;
    }
    out[oi] = '\0';
    return 0;
}

/* 0 = match, 1 = manifest missing/unreadable, 2 = identity mismatch. */
static int manifest_check(const char *airv3, const nmv2_air_cache_identity_t *id)
{
    char mpath[NMV2_AIR_CACHE_PATH_MAX];
    if (manifest_path(mpath, sizeof(mpath), airv3) != 0) {
        return 1;
    }
    FILE *f = fopen(mpath, "r");
    if (!f) {
        return 1;
    }
    char buf[2048];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    uint64_t fv = 0, av = 0, cid = 0;
    char compiler[512];
    if (json_scan_u64(buf, "format_version", &fv) != 0 ||
        json_scan_u64(buf, "abi_version", &av) != 0 ||
        json_scan_u64(buf, "chip_id", &cid) != 0 ||
        json_scan_str(buf, "compiler_id", compiler, sizeof(compiler)) != 0) {
        return 2; /* malformed manifest => treat as mismatch (never trust) */
    }
    if (fv != id->format_version || av != id->abi_version ||
        cid != (uint64_t)id->chip_id) {
        return 2;
    }
    const char *mine = id->compiler_id ? id->compiler_id : "";
    if (strcmp(compiler, mine) != 0) {
        return 2;
    }
    return 0;
}

/* Best-effort wipe of an invalidated air-v3 subtree (spec §2.2: "直接忽略旧
 * 缓存并触发重新编译/覆盖"). Two-level layout only: entries/<kk>/<file>. */
static void reset_airv3(const char *airv3)
{
    char entries[NMV2_AIR_CACHE_PATH_MAX];
    if (snprintf(entries, sizeof(entries), "%s/entries", airv3) <= 0) {
        return;
    }
    DIR *er = opendir(entries);
    if (er) {
        struct dirent *shard;
        while ((shard = readdir(er)) != NULL) {
            if (shard->d_name[0] == '.') {
                continue;
            }
            char spath[NMV2_AIR_CACHE_PATH_MAX];
            if (snprintf(spath, sizeof(spath), "%s/%s", entries, shard->d_name) <= 0) {
                continue;
            }
            DIR *sr = opendir(spath);
            if (sr) {
                struct dirent *ef;
                while ((ef = readdir(sr)) != NULL) {
                    if (ef->d_name[0] == '.') {
                        continue;
                    }
                    char epath[NMV2_AIR_CACHE_PATH_MAX];
                    if (snprintf(epath, sizeof(epath), "%s/%s", spath, ef->d_name) > 0) {
                        unlink(epath);
                    }
                }
                closedir(sr);
            }
            rmdir(spath);
        }
        closedir(er);
        rmdir(entries);
    }
    char mpath[NMV2_AIR_CACHE_PATH_MAX];
    if (manifest_path(mpath, sizeof(mpath), airv3) == 0) {
        unlink(mpath);
    }
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */
void nmv2_air_cache_blob_free(nmv2_air_cache_blob_t *b)
{
    if (!b) {
        return;
    }
    free(b->data);
    b->data = NULL;
    b->size = 0;
}

/* Read a whole file into a malloc'd buffer. Returns 0 on success; on error
 * sets *errno_like to the failing errno (or ENOENT for missing files). */
static int read_whole_file(const char *path, uint8_t **out_data, size_t *out_size,
                           int *err)
{
    *out_data = NULL;
    *out_size = 0;
    *err = 0;
    FILE *f = fopen(path, "r");
    if (!f) {
        *err = errno ? errno : EIO;
        return -1;
    }
    size_t cap = 65536;
    uint8_t *buf = (uint8_t *)malloc(cap);
    if (!buf) {
        fclose(f);
        *err = ENOMEM;
        return -1;
    }
    size_t n = 0;
    for (;;) {
        if (n == cap) {
            size_t ncap = cap * 2;
            uint8_t *nbuf = (uint8_t *)realloc(buf, ncap);
            if (!nbuf) {
                free(buf);
                fclose(f);
                *err = ENOMEM;
                return -1;
            }
            buf = nbuf;
            cap = ncap;
        }
        errno = 0;
        size_t r = fread(buf + n, 1, cap - n, f);
        n += r;
        if (r == 0) {
            if (ferror(f)) {
                *err = EIO;
                free(buf);
                fclose(f);
                return -1;
            }
            break; /* clean EOF */
        }
        /* progress made; fread() loops internally on EINTR, so a short
         * return with r > 0 only happens at EOF or on error. */
    }
    fclose(f);
    *out_data = buf;
    *out_size = n;
    return 0;
}

nmv2_air_cache_status_t nmv2_air_cache_lookup(const nmv2_air_cache_identity_t *id,
                                              const char *const *roots, size_t n_roots,
                                              const char key_hex[65],
                                              nmv2_air_cache_validate_fn validate,
                                              void *vctx,
                                              nmv2_air_cache_blob_t *out_blob)
{
    if (!id || !roots || n_roots == 0 || !out_blob || !key_valid(key_hex)) {
        return NMV2_AIR_CACHE_ERR_INVALID;
    }
    out_blob->data = NULL;
    out_blob->size = 0;
    char epath[NMV2_AIR_CACHE_PATH_MAX];
    for (size_t ri = 0; ri < n_roots; ri++) {
        const char *airv3 = roots[ri];
        if (!airv3 || !airv3[0]) {
            continue;
        }
        if (manifest_check(airv3, id) != 0) {
            continue; /* missing or mismatched manifest => root invalid */
        }
        if (entry_path(epath, sizeof(epath), airv3, key_hex) != 0) {
            continue;
        }
        uint8_t *data = NULL;
        size_t size = 0;
        int err = 0;
        if (read_whole_file(epath, &data, &size, &err) != 0) {
            continue; /* ENOENT or unreadable => next root */
        }
        if (validate && validate(data, size, vctx) != 0) {
            /* corrupt entry: delete (best effort) and treat as miss (§2.3) */
            unlink(epath);
            free(data);
            continue;
        }
        out_blob->data = data;
        out_blob->size = size;
        return NMV2_AIR_CACHE_OK;
    }
    return NMV2_AIR_CACHE_ERR_MISS;
}

nmv2_air_cache_status_t nmv2_air_cache_store(const nmv2_air_cache_identity_t *id,
                                             const char *const *roots, size_t n_roots,
                                             const char key_hex[65],
                                             const uint8_t *blob, size_t size)
{
    if (!id || !roots || n_roots == 0 || !key_valid(key_hex) ||
        (!blob && size != 0) || size > (64u * 1024u * 1024u)) {
        return NMV2_AIR_CACHE_ERR_INVALID;
    }
    char airv3[NMV2_AIR_CACHE_PATH_MAX];
    char shard[NMV2_AIR_CACHE_PATH_MAX];
    char final_name[NMV2_AIR_CACHE_PATH_MAX + 8];
    for (size_t ri = 0; ri < n_roots; ri++) {
        const char *root = roots[ri];
        if (!root || !root[0]) {
            continue;
        }
        if (snprintf(airv3, sizeof(airv3), "%s", root) <= 0) {
            continue;
        }
        int mc = manifest_check(airv3, id);
        if (mc == 2) {
            reset_airv3(airv3); /* identity changed: drop incompatible subtree */
            mc = 1;
        }
        if (shard_dir_path(shard, sizeof(shard), airv3, key_hex) != 0) {
            continue;
        }
        if (mkdir_p(shard, 0755) != 0) {
            continue; /* unwritable root => next candidate (§2.4 fallback) */
        }
        if (snprintf(final_name, sizeof(final_name), "%s.ir3", key_hex) <= 0) {
            continue;
        }
        if (mc != 0) {
            /* manifest missing/mismatched: (re)write it before the entry so a
             * reader never trusts an entry under a stale identity. */
            if (manifest_write(airv3, id) != 0) {
                continue;
            }
        }
        if (atomic_write_file(shard, key_hex, final_name, blob, size) != 0) {
            continue;
        }
        return NMV2_AIR_CACHE_OK;
    }
    return NMV2_AIR_CACHE_ERR_NO_WRITE; /* caller silently degrades to L1 */
}

nmv2_air_cache_status_t nmv2_air_cache_remove(const nmv2_air_cache_identity_t *id,
                                              const char *const *roots, size_t n_roots,
                                              const char key_hex[65])
{
    (void)id;
    if (!roots || n_roots == 0 || !key_valid(key_hex)) {
        return NMV2_AIR_CACHE_ERR_INVALID;
    }
    int removed = 0;
    char epath[NMV2_AIR_CACHE_PATH_MAX];
    for (size_t ri = 0; ri < n_roots; ri++) {
        const char *airv3 = roots[ri];
        if (!airv3 || !airv3[0]) {
            continue;
        }
        if (entry_path(epath, sizeof(epath), airv3, key_hex) != 0) {
            continue;
        }
        if (unlink(epath) == 0) {
            removed = 1;
        }
    }
    return removed ? NMV2_AIR_CACHE_OK : NMV2_AIR_CACHE_ERR_MISS;
}
