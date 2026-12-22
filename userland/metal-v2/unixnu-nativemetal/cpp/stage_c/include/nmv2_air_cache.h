// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * nmv2_air_cache.h — Stage C C.6 air-v3 persistent shader cache core (pure C).
 *
 * Spec: docs/handoff/reviews/AGX-SPEC-StageC-Wave2.md §2 (agy 4 Carbon).
 * Zero Objective-C/Foundation dependency (§2.1): 100% host-testable.
 * Key format §2.2 / layout §2.3 / directory fallback §2.4 align with
 * reference/Snapintosh-air2ir3 CACHE-FORMAT.md (read-only reference; the
 * spec's chip_id 0x44050001 + constexpr_set_id field are authoritative).
 */
#ifndef NMV2_AIR_CACHE_H
#define NMV2_AIR_CACHE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NMV2_AIR_CACHE_DIR_NAME       "air-v3"
/* Spec §2.2: format=5, abi=6 (freeze point 2; the NMV2Device.mm bridge may
 * pass the live NMV2_ABI_VERSION instead — both are spec-sanctioned),
 * chip=0x44050001 (SM8750 Adreno 830, nmv2_contract.h NMV2_A830_CHIP_ID). */
#define NMV2_AIR_CACHE_FORMAT_VERSION 5u
#define NMV2_AIR_CACHE_ABI_VERSION    6u
#define NMV2_AIR_CACHE_CHIP_ID        0x44050001ULL
#define NMV2_AIR_CACHE_KEY_HEX_LEN    64

typedef enum {
    NMV2_AIR_CACHE_OK            = 0,
    NMV2_AIR_CACHE_ERR_INVALID   = 1, /* bad args / bad key */
    NMV2_AIR_CACHE_ERR_IO        = 2, /* unexpected I/O failure */
    NMV2_AIR_CACHE_ERR_MISS      = 3, /* no valid entry in any candidate root */
    NMV2_AIR_CACHE_ERR_NO_WRITE  = 4, /* every candidate root unwritable (L1-only) */
    NMV2_AIR_CACHE_ERR_VERSION   = 5  /* manifest identity mismatch */
} nmv2_air_cache_status_t;

/* Driver identity: written to manifest.json on store, checked on lookup.
 * Any mismatch => the whole cache subtree of that root is ignored (§2.2). */
typedef struct nmv2_air_cache_identity {
    uint32_t    format_version; /* NMV2_AIR_CACHE_FORMAT_VERSION (5) */
    uint32_t    abi_version;    /* NMV2_AIR_CACHE_ABI_VERSION (6) or NMV2_ABI_VERSION */
    uint64_t    chip_id;        /* NMV2_AIR_CACHE_CHIP_ID (0x44050001) */
    const char *compiler_id;    /* air_to_nir + Mesa 26.1.0 + LLVM fingerprint */
} nmv2_air_cache_identity_t;

/* One function-constant record (§2.2 fc stream). defined=0 => no value bytes;
 * "unset" and "set to 0" are different pipelines (CACHE-FORMAT.md §2.1). */
typedef struct nmv2_air_cache_fc {
    uint16_t       index;
    uint16_t       mtl_data_type; /* Metal/MTLArgument.h numbering */
    uint8_t        defined;
    uint8_t        pad0;          /* spec-reserved u8 0 */
    uint16_t       nbytes;        /* 0 when !defined */
    const uint8_t *value;         /* NULL when !defined */
} nmv2_air_cache_fc_t;

/* Canonical key inputs (§2.2). All integers hashed little-endian;
 * constexpr_set_id hashed big-endian (canonical set id, 0 when none). */
typedef struct nmv2_air_cache_key_input {
    const uint8_t *air_sha256;   /* 32 bytes: AIR bitcode SHA-256 or metallib HASH tag */
    uint32_t       stage;        /* 1=VS, 2=FS, 3=CS */
    const char    *entry_name;   /* UTF-8, NUL-terminated; the NUL is NOT hashed */
    uint32_t       n_fc;
    const nmv2_air_cache_fc_t *fc; /* sorted by index */
    uint8_t        rt_class[8];  /* colour attachment classes 0..7; all 0 unless fragment */
    uint8_t        rt_blend[8][7]; /* {enabled,rgbOp,alphaOp,srcRGB,dstRGB,srcAlpha,dstAlpha};
                                      hashed only for rt_class[i] != 0, in i order */
    uint8_t        tex_class[16];  /* draw-time T# classes; undeclared T# = 0 */
    uint64_t       constexpr_set_id;
    uint8_t        safe_constlen;  /* 0 or 1 */
} nmv2_air_cache_key_input_t;

/* Compute the canonical §2.2 key => 64 lowercase hex chars + NUL. */
void nmv2_air_cache_compute_key(const nmv2_air_cache_identity_t *id,
                                const nmv2_air_cache_key_input_t *in,
                                char out_hex[65]);

/* Bridge mirror key (NMV2Device.mm L2 cache path): domain-separated SHA-256
 * over the existing opaque L1 cacheKey string. NOT the canonical §2.2 key —
 * it disk-mirrors the process-local L1 map so cross-process/cross-restart
 * hits work without pipeline-level inputs at the function-level call site.
 * See work/StageC-C6/REPORT.md §5 for the rationale + agy flag. */
void nmv2_air_cache_identifier_key(const char *identifier, char out_hex[65]);

/* Blob out-parameter (data is malloc'd; release with the helper below). */
typedef struct nmv2_air_cache_blob {
    uint8_t *data;
    size_t   size;
} nmv2_air_cache_blob_t;
void nmv2_air_cache_blob_free(nmv2_air_cache_blob_t *b);

/* Validator hook: return 0 => blob valid, non-zero => corrupt.
 * Corrupt entries are unlinked and treated as misses (§2.3).
 * Production (NMV2Device.mm) passes an ops->ir3_cache_deserialize wrapper;
 * host tests pass a test-double validator. NULL => no validation. */
typedef int (*nmv2_air_cache_validate_fn)(const uint8_t *data, size_t size, void *ctx);

/* Lookup across candidate roots in priority order (§2.4). Per root:
 * manifest identity check => read entries/<k[0:2]>/<k>.ir3 => validate.
 * Corrupt => unlink + continue. All roots exhausted => ERR_MISS. */
nmv2_air_cache_status_t nmv2_air_cache_lookup(const nmv2_air_cache_identity_t *id,
                                              const char *const *roots, size_t n_roots,
                                              const char key_hex[65],
                                              nmv2_air_cache_validate_fn validate,
                                              void *vctx,
                                              nmv2_air_cache_blob_t *out_blob);

/* Store under the first writable candidate root (§2.4): atomic write
 * (O_EXCL temp + fsync + fchmod 0644 + rename, §2.3). A pre-existing
 * manifest with a different identity is wiped first (§2.2 invalidation).
 * All roots unwritable => ERR_NO_WRITE (caller silently degrades to L1). */
nmv2_air_cache_status_t nmv2_air_cache_store(const nmv2_air_cache_identity_t *id,
                                             const char *const *roots, size_t n_roots,
                                             const char key_hex[65],
                                             const uint8_t *blob, size_t size);

/* Best-effort removal of one entry across candidate roots. */
nmv2_air_cache_status_t nmv2_air_cache_remove(const nmv2_air_cache_identity_t *id,
                                              const char *const *roots, size_t n_roots,
                                              const char key_hex[65]);

#ifdef __cplusplus
}
#endif

#endif /* NMV2_AIR_CACHE_H */
