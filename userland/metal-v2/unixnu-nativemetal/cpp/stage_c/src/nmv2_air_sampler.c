/* SPDX-License-Identifier: MIT */
/*
 * nmv2_air_sampler.c — Stage C C.2 implementation.
 *
 * Decodes Apple AIR inline `constexpr sampler` words (w0/w1) into the contract
 * sampler descriptor and assigns static S# slots, per AGX-RULING-StageC-C2.md
 * (which supersedes AGX-SPEC-StageC-Wave1.md §2 on conflict). Bit layouts are
 * aligned to Crimson crates/metal2vulkan-air/src/abi/sampler.rs
 * (SamplerState::from_words) and the A8XX_TEX_SAMP hardware truth in
 * a8xx_descriptors.xml / nmv2_a830_regs.h.
 *
 * Pure C11, no external dependencies, 100% host-testable.
 */
#include "nmv2_air_sampler.h"

#include <stdlib.h>
#include <string.h>

/* -------------------------------------------------------------------------- */
/* SHA-256 (FIPS 180-4) — compact, self-contained, used only for the          */
/* deterministic unique_id / set_id identifiers.                              */
/* -------------------------------------------------------------------------- */

static const uint32_t kSha256K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u,
    0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u,
    0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
    0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
    0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au,
    0x5b9cca4fu, 0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static uint32_t sha_rotr(uint32_t x, int n) {
    return (x >> n) | (x << (32 - n));
}

static void sha256_transform(uint32_t state[8], const uint8_t block[64]) {
    uint32_t w[64];
    int i;
    for (i = 0; i < 16; i++) {
        w[i] = ((uint32_t)block[i * 4] << 24) | ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) | (uint32_t)block[i * 4 + 3];
    }
    for (i = 16; i < 64; i++) {
        uint32_t s0 = sha_rotr(w[i - 15], 7) ^ sha_rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = sha_rotr(w[i - 2], 17) ^ sha_rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
    for (i = 0; i < 64; i++) {
        uint32_t S1 = sha_rotr(e, 6) ^ sha_rotr(e, 11) ^ sha_rotr(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + kSha256K[i] + w[i];
        uint32_t S0 = sha_rotr(a, 2) ^ sha_rotr(a, 13) ^ sha_rotr(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    state[0] += a; state[1] += b; state[2] += c; state[3] += d;
    state[4] += e; state[5] += f; state[6] += g; state[7] += h;
}

static void sha256_oneshot(const uint8_t *data, size_t len, uint8_t out[32]) {
    static const uint32_t kInit[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };
    uint32_t state[8];
    uint64_t bitlen = (uint64_t)len * 8u;
    size_t r = (len + 1) % 64;                 /* length after appending 0x80 */
    size_t z = (r <= 56) ? (56 - r) : (120 - r); /* zero pad bytes */
    size_t total = len + 1 + z + 8;
    uint8_t *buf = (uint8_t *)malloc(total);
    int i;
    for (i = 0; i < 8; i++) state[i] = kInit[i];
    if (!buf) {
        memset(out, 0, 32);
        return;
    }
    memcpy(buf, data, len);
    buf[len] = 0x80u;
    memset(buf + len + 1, 0, z);
    for (i = 0; i < 8; i++)
        buf[len + 1 + z + i] = (uint8_t)(bitlen >> (56 - 8 * i));
    for (size_t off = 0; off < total; off += 64)
        sha256_transform(state, buf + off);
    free(buf);
    for (i = 0; i < 8; i++) {
        out[i * 4]     = (uint8_t)(state[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(state[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(state[i] >> 8);
        out[i * 4 + 3] = (uint8_t)state[i];
    }
}

int nmv2_air_sampler_sha256_selfcheck(void) {
    /* Canonical FIPS 180-4 vectors (verified against system shasum + python):
     * SHA-256("")   = e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855
     * SHA-256("abc") = ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad */
    static const uint8_t kEmpty[32] = {
        0xe3u, 0xb0u, 0xc4u, 0x42u, 0x98u, 0xfcu, 0x1cu, 0x14u,
        0x9au, 0xfbu, 0xf4u, 0xc8u, 0x99u, 0x6fu, 0xb9u, 0x24u,
        0x27u, 0xaeu, 0x41u, 0xe4u, 0x64u, 0x9bu, 0x93u, 0x4cu,
        0xa4u, 0x95u, 0x99u, 0x1bu, 0x78u, 0x52u, 0xb8u, 0x55u
    };
    static const uint8_t kAbc[32] = {
        0xbau, 0x78u, 0x16u, 0xbfu, 0x8fu, 0x01u, 0xcfu, 0xeau,
        0x41u, 0x41u, 0x40u, 0xdeu, 0x5du, 0xaeu, 0x22u, 0x23u,
        0xb0u, 0x03u, 0x61u, 0xa3u, 0x96u, 0x17u, 0x7au, 0x9cu,
        0xb4u, 0x10u, 0xffu, 0x61u, 0xf2u, 0x00u, 0x15u, 0xadu
    };
    uint8_t d1[32], d2[32];
    sha256_oneshot((const uint8_t *)"", 0u, d1);
    sha256_oneshot((const uint8_t *)"abc", 3u, d2);
    return (memcmp(d1, kEmpty, 32) == 0 && memcmp(d2, kAbc, 32) == 0) ? 1 : 0;
}

/* -------------------------------------------------------------------------- */
/* IEEE 754 binary16 -> binary32 (handles subnormals / inf / NaN)             */
/* -------------------------------------------------------------------------- */

static float fp16_to_float(uint16_t h) {
    uint32_t sign = (uint32_t)(h >> 15) & 0x1u;
    uint32_t exp  = (uint32_t)(h >> 10) & 0x1Fu;
    uint32_t man  = (uint32_t)h & 0x3FFu;
    uint32_t bits;
    if (exp == 0x1Fu) { /* binary16 exp is 5-bit (max 0x1F); 0xFFu was a dead branch (verdict NEW-MUST-FIX #2) */
        bits = (sign << 31) | (0xFFu << 23) | (man ? (man << 13) : 0u);
    } else if (exp == 0u) {
        if (man == 0u) {
            bits = sign << 31; /* +/- 0 */
        } else {
            uint32_t k = 0;
            while ((man >> (k + 1)) != 0u) k++;          /* highest set bit */
            uint32_t f32exp = k + 103u;                   /* (k-24)+127 */
            uint32_t f32man = (man - (1u << k)) << (23u - k);
            bits = (sign << 31) | (f32exp << 23) | (f32man & 0x7FFFFFu);
        }
    } else {
        uint32_t f32exp = exp + 112u;                     /* exp-15+127 */
        uint32_t f32man = (man << 13) & 0x7FFFFFu;
        bits = (sign << 31) | (f32exp << 23) | f32man;
    }
    float out;
    memcpy(&out, &bits, sizeof(out));
    return out;
}

/* -------------------------------------------------------------------------- */
/* AIR constexpr sampler decode                                               */
/* -------------------------------------------------------------------------- */

/* AIR address code 0 is linked with w0[57:56] border_color (ruling point 3).
 * Codes 1..3 map directly; codes >= 4 are rejected by the caller. */
static nmv2_address_mode_t air_addr_decode(uint32_t addr, uint32_t border) {
    switch (addr) {
    case 0u:
        if (border == 0u) return NMV2_ADDR_CLAMP_TO_ZERO;          /* (0,0,0,0) */
        if (border == 1u) return NMV2_ADDR_CLAMP_TO_OPAQUE_BLACK;  /* (0,0,0,1) */
        return NMV2_ADDR_CLAMP_TO_OPAQUE_WHITE;                    /* (1,1,1,1) */
    case 1u: return NMV2_ADDR_CLAMP_TO_EDGE;
    case 2u: return NMV2_ADDR_REPEAT;
    default: return NMV2_ADDR_MIRROR_REPEAT; /* 3 */
    }
}

/* AIR compare code (MSL order) -> Adreno compare_func. Index = AIR code 0..8.
 * 0=None(enable=0)->NEVER, 8=Never(enable=1)->NEVER; both write COMPARE_FUNC=0. */
static const uint8_t kAirToAdrenoCompare[9] = {
    0u, /* 0 None      -> NEVER  (compare_enable = 0) */
    1u, /* 1 Less       -> LESS   */
    3u, /* 2 LessEqual  -> LESS_EQUAL */
    4u, /* 3 Greater    -> GREATER */
    6u, /* 4 GreaterEq  -> GREATER_EQUAL */
    2u, /* 5 Equal      -> EQUAL */
    5u, /* 6 NotEqual   -> NOT_EQUAL */
    7u, /* 7 Always     -> ALWAYS */
    0u  /* 8 Never      -> NEVER  (compare_enable = 1) */
};

nmv2_status_t nmv2_air_sampler_decode(uint64_t w0, uint64_t w1,
                                      nmv2_sampler_desc_t *out) {
    uint32_t addr_s, addr_t, addr_r, mag, minf, mip, coord, cmp, aniso1;
    uint32_t lodmin, lodmax, border, red, must0, bias;
    uint64_t w1hi; /* w1[63:16] reserved; uint64 so w1[63:48] is not truncated (verdict NEW-MUST-FIX #1) */

    if (!out) return NMV2_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));

    addr_s = (uint32_t)(w0 >> 0)  & 0x7u;    /* [2:0]  */
    addr_t = (uint32_t)(w0 >> 3)  & 0x7u;    /* [5:3]  */
    addr_r = (uint32_t)(w0 >> 6)  & 0x7u;    /* [8:6]  */
    mag    = (uint32_t)(w0 >> 9)  & 0x3u;    /* [10:9] */
    minf   = (uint32_t)(w0 >> 11) & 0x3u;    /* [12:11] */
    mip    = (uint32_t)(w0 >> 13) & 0x3u;    /* [14:13] */
    coord  = (uint32_t)(w0 >> 15) & 0x1u;    /* [15]   */
    cmp    = (uint32_t)(w0 >> 16) & 0xFu;    /* [19:16] */
    aniso1 = (uint32_t)(w0 >> 20) & 0xFu;    /* [23:20] = max_anisotropy-1 */
    lodmin = (uint32_t)(w0 >> 24) & 0xFFFFu; /* [39:24] fp16 */
    lodmax = (uint32_t)(w0 >> 40) & 0xFFFFu; /* [55:40] fp16 */
    border = (uint32_t)(w0 >> 56) & 0x3u;    /* [57:56] */
    red    = (uint32_t)(w0 >> 58) & 0x3u;    /* [59:58] */
    must0  = (uint32_t)(w0 >> 60) & 0x7u;    /* [62:60] must be 0 */
    /* w0[63] intentionally ignored (1-word sampler sets it; ruling §2). */
    bias = (uint32_t)w1 & 0xFFFFu;           /* w1[15:0] fp16 lod_bias */
    w1hi = (w1 >> 16);                       /* w1[63:16] must be 0 (full uint64, no truncation) */

    if (must0 != 0u)  return NMV2_ERR_UNSUPPORTED;
    if (w1hi != 0u)   return NMV2_ERR_UNSUPPORTED;
    if (mag == 3u)    return NMV2_ERR_UNSUPPORTED;
    if (minf == 3u)   return NMV2_ERR_UNSUPPORTED;
    if (mip == 3u)    return NMV2_ERR_UNSUPPORTED;
    if (cmp >= 9u)    return NMV2_ERR_UNSUPPORTED;
    if (border == 3u) return NMV2_ERR_UNSUPPORTED;
    if (red == 3u)    return NMV2_ERR_UNSUPPORTED;
    if (addr_s >= 4u) return NMV2_ERR_UNSUPPORTED;
    if (addr_t >= 4u) return NMV2_ERR_UNSUPPORTED;
    if (addr_r >= 4u) return NMV2_ERR_UNSUPPORTED;

    out->s_addr = air_addr_decode(addr_s, border);
    out->t_addr = air_addr_decode(addr_t, border);
    out->r_addr = air_addr_decode(addr_r, border);

    /* 0=Nearest, 1=Linear, 2=Bicubic. The contract nmv2_filter_t has no CUBIC
     * enumerator, so Bicubic (AIR 2) is approximated by Linear; faithful
     * NMV2_TEX_CUBIC requires a future contract filter extension (out of C.2
     * scope). AIR 3 is rejected above. */
    out->mag_filter = (mag == 0u) ? NMV2_FILTER_NEAREST : NMV2_FILTER_LINEAR;
    out->min_filter = (minf == 0u) ? NMV2_FILTER_NEAREST : NMV2_FILTER_LINEAR;
    out->mip_filter = (nmv2_mip_filter_t)mip; /* 0=None, 1=Nearest, 2=Linear */

    out->normalized_coords = (coord == 0u) ? 1u : 0u;
    out->unnorm_coords     = (uint8_t)coord;

    out->compare_func   = (nmv2_compare_func_t)kAirToAdrenoCompare[cmp];
    out->compare_enable = (cmp == 0u) ? 0u : 1u;

    out->max_anisotropy = aniso1 + 1u;
    out->lod_min_clamp   = fp16_to_float((uint16_t)lodmin);
    out->lod_max_clamp   = fp16_to_float((uint16_t)lodmax);
    out->border_color    = (uint8_t)border;
    out->reduction_mode  = (uint8_t)red;
    out->lod_bias        = fp16_to_float((uint16_t)bias);
    return NMV2_OK;
}

/* -------------------------------------------------------------------------- */
/* Static slot assignment                                                     */
/* -------------------------------------------------------------------------- */

static int samp_name_cmp(const char *a, const char *b) {
    const char *sa = a ? a : "";
    const char *sb = b ? b : "";
    return strcmp(sa, sb);
}

nmv2_status_t nmv2_air_sampler_assign(uint32_t api_sampler_mask,
                                      const nmv2_air_constexpr_input_t *inputs,
                                      uint32_t input_count,
                                      nmv2_constexpr_sampler_desc_t *out,
                                      uint32_t *out_mask) {
    uint32_t order[NMV2_MAX_STAGE_SAMPLERS];
    uint32_t used, mask, oi, idx, s;

    if (!out || !out_mask) return NMV2_ERR_INVALID_ARG;
    if (input_count == 0u) { *out_mask = 0u; return NMV2_OK; }
    if (!inputs) return NMV2_ERR_INVALID_ARG;
    if (input_count > NMV2_MAX_STAGE_SAMPLERS) return NMV2_ERR_CAPACITY;

    /* sort input indices by name, lexicographic ascending (insertion sort;
     * input_count <= NMV2_MAX_STAGE_SAMPLERS == 16). */
    for (uint32_t i = 0; i < input_count; i++) order[i] = i;
    for (uint32_t i = 1; i < input_count; i++) {
        uint32_t key = order[i];
        int32_t j = (int32_t)i - 1;
        while (j >= 0 && samp_name_cmp(inputs[order[j]].name, inputs[key].name) > 0) {
            order[j + 1] = order[j];
            j--;
        }
        order[j + 1] = key;
    }

    used = api_sampler_mask;
    mask = 0u;
    for (oi = 0; oi < input_count; oi++) {
        idx = order[oi];
        uint32_t slot = 0xFFFFFFFFu;
        for (s = 0; s < NMV2_MAX_STAGE_SAMPLERS; s++) {
            if (!(used & (1u << s))) { slot = s; break; }
        }
        if (slot == 0xFFFFFFFFu) return NMV2_ERR_CAPACITY;
        used |= (1u << slot);
        mask |= (1u << slot);

        nmv2_constexpr_sampler_desc_t *d = &out[idx];
        memset(d, 0, sizeof(*d));
        d->slot = slot;
        d->air_word0 = inputs[idx].w0;
        d->air_word1 = inputs[idx].w1;
        nmv2_air_sampler_unique_id(inputs[idx].w0, inputs[idx].w1, &d->unique_id);
        d->present = 1u;
        /* a8xx_tex_samp[4] left zeroed; filled at bind time by pm4/metal_spi. */
    }
    *out_mask = mask;
    return NMV2_OK;
}

/* -------------------------------------------------------------------------- */
/* Deterministic identifiers                                                  */
/* -------------------------------------------------------------------------- */

void nmv2_air_sampler_unique_id(uint64_t w0, uint64_t w1, uint64_t *out_id) {
    uint8_t msg[24];
    uint8_t digest[32];
    uint64_t id = 0;
    int i;
    if (!out_id) return;
    memcpy(msg, "AIRSAMP1", 8);
    for (i = 0; i < 8; i++) msg[8 + i]  = (uint8_t)(w0 >> (56 - 8 * i));
    for (i = 0; i < 8; i++) msg[16 + i] = (uint8_t)(w1 >> (56 - 8 * i));
    sha256_oneshot(msg, sizeof(msg), digest);
    for (i = 0; i < 8; i++) id = (id << 8) | digest[i];
    *out_id = id;
}

void nmv2_air_sampler_set_id(uint64_t unique_id_be, uint32_t slot, uint64_t *out_id) {
    uint8_t msg[9];
    uint8_t digest[32];
    uint64_t id = 0;
    int i;
    if (!out_id) return;
    for (i = 0; i < 8; i++) msg[i] = (uint8_t)(unique_id_be >> (56 - 8 * i));
    msg[8] = (uint8_t)slot;
    sha256_oneshot(msg, sizeof(msg), digest);
    for (i = 0; i < 8; i++) id = (id << 8) | digest[i];
    *out_id = id;
}
