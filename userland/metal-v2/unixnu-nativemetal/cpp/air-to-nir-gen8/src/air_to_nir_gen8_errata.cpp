/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Gen8 / Adreno 830 (0x44050001) IR3 Errata Validator & Helpers for Option F1. */

#include "air_to_nir_gen8_errata.h"

#include <cmath>
#include <cstdio>
#include <cstring>

namespace {

static int fail_errata(char *err_buf, size_t err_cap, const char *msg) {
    if (err_buf && err_cap > 0u) {
        std::snprintf(err_buf, err_cap, "%s", msg ? msg : "unknown Gen8 errata error");
    }
    return -1;
}

} // namespace

extern "C" {

int nm_air_gen8_verify_shader_errata(const NmAirGen8ShaderDesc *desc,
                                     char *err_buf,
                                     size_t err_cap) {
    if (err_buf && err_cap > 0u) {
        err_buf[0] = '\0';
    }
    if (!desc) {
        return fail_errata(err_buf, err_cap, "null NmAirGen8ShaderDesc");
    }
    if (desc->chip_id != NM_AIR_CHIP_ADRENO_830) {
        return fail_errata(err_buf, err_cap, "chip_id is not Adreno 830 (0x44050001)");
    }

    /* 1. Single wavesize (supports_double_threadsize=false: wave64 / half-wave 32) & 32 KiB SLM. */
    if (desc->double_threadsize != 0u) {
        return fail_errata(err_buf, err_cap,
                           "Gen8 errata #0: double_threadsize must be 0 (supports_double_threadsize=false)");
    }
    if (desc->wave_size != NM_AIR_GEN8_WAVE_SIZE &&
        desc->wave_size != NM_AIR_GEN8_HALF_WAVE_SIZE) {
        return fail_errata(err_buf, err_cap,
                           "Gen8 errata #0: wave_size must be 64 or 32 (half-wave)");
    }
    if (desc->shared_size_bytes > NM_AIR_GEN8_MAX_THREADGROUP_MEM_BYTES) {
        return fail_errata(err_buf, err_cap,
                           "Gen8 errata #0: threadgroup shared_size_bytes exceeds 32 KiB");
    }

    /* 2. Errata #1: >= 6 delay slots before a0.x/a1.x writes & after dp2acc/dp4acc. */
    if (desc->addr_delay_slots < NM_AIR_GEN8_MIN_ADDR_DELAY_SLOTS) {
        return fail_errata(err_buf, err_cap,
                           "Gen8 errata #1: addr_delay_slots before a0.x/a1.x must be >= 6");
    }
    if (desc->dpacc_delay_slots < NM_AIR_GEN8_MIN_DPACC_DELAY_SLOTS) {
        return fail_errata(err_buf, err_cap,
                           "Gen8 errata #1: dpacc_delay_slots after dp2acc/dp4acc must be >= 6");
    }

    /* 3. Errata #2: Gen8 cat3 timings & delay_slots = {3, 6, 2}. */
    if (desc->delay_alu_to_alu != NM_AIR_GEN8_ALU_TO_ALU_DELAY ||
        desc->delay_non_alu != NM_AIR_GEN8_NON_ALU_DELAY ||
        desc->delay_cat3_src2_read != NM_AIR_GEN8_CAT3_SRC2_READ) {
        return fail_errata(err_buf, err_cap,
                           "Gen8 errata #2: delay_slots must match Gen8 {alu=3, non_alu=6, cat3_src2_read=2}");
    }

    /* 4. Errata #3: Ban cat4 (rptN) + require Gen8 EFU path. */
    if (desc->has_cat4_rpt != 0u) {
        return fail_errata(err_buf, err_cap,
                           "Gen8 errata #3: cat4 (rptN) is forbidden on Gen8");
    }
    if (desc->has_efu_ops != 0u && desc->uses_gen8_efu == 0u) {
        return fail_errata(err_buf, err_cap,
                           "Gen8 errata #3: cat4 EFU ops require Gen8 EFU lowering");
    }

    /* 5. Errata #4: Non-bindless ldc constlen bounds (<= 511 vec4s) & skip warmup. */
    if (desc->uses_non_bindless_ldc != 0u) {
        if (desc->skip_non_bindless_ldc_warmup == 0u) {
            return fail_errata(err_buf, err_cap,
                               "Gen8 errata #4: non-bindless ldc warmup must be skipped");
        }
        if (desc->constlen_vec4s == 0u ||
            desc->constlen_vec4s > NM_AIR_GEN8_MAX_NON_BINDLESS_LDC_CONSTLEN) {
            return fail_errata(err_buf, err_cap,
                               "Gen8 errata #4: constlen_vec4s must be in 1..511 for non-bindless ldc");
        }
        if (desc->ldc_max_offset_vec4s >= desc->constlen_vec4s) {
            return fail_errata(err_buf, err_cap,
                               "Gen8 errata #4: ldc offset >= constlen_vec4s out of bounds");
        }
    } else if (desc->constlen_vec4s > 512u) {
        return fail_errata(err_buf, err_cap, "Gen8 constlen_vec4s exceeds hardware 512 limit");
    }

    /* 6. Errata #5 & #6: A8xx cube-map coord sanitization, fp32 ddx/ddy, 2 GiB SSBO descriptors. */
    if (desc->uses_cubemap != 0u && desc->cube_coord_sanitized == 0u) {
        return fail_errata(err_buf, err_cap,
                           "Gen8 errata #5: cube-map coordinates must be sanitized");
    }
    if (desc->has_fp16_deriv != 0u) {
        return fail_errata(err_buf, err_cap,
                           "Gen8 errata #5: fp16 ddx/ddy derivatives must be widened to fp32");
    }
    if (desc->ssbo_max_bytes > NM_AIR_GEN8_MAX_SSBO_BYTES) {
        return fail_errata(err_buf, err_cap,
                           "Gen8 errata #6: SSBO size exceeds 2 GiB A8XX_TEX_MEMOBJ limit");
    }
    if (desc->ssbo_max_bytes > 0ULL && desc->ssbo_desc_dw4_to_15_zero == 0u) {
        return fail_errata(err_buf, err_cap,
                           "Gen8 errata #6: A8XX DESC_BUFFER DW4..15 must be zeroed");
    }
    return 0;
}

void nm_air_gen8_sanitize_cube_coords(float x, float y, float z, float out_xyz[3]) {
    if (!out_xyz) return;
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) {
        out_xyz[0] = 0.0f;
        out_xyz[1] = 0.0f;
        out_xyz[2] = 1.0f;
        return;
    }
    const float ax = std::fabs(x);
    const float ay = std::fabs(y);
    const float az = std::fabs(z);
    const float m = (ax > ay) ? ((ax > az) ? ax : az) : ((ay > az) ? ay : az);
    if (!(m > 1.0e-30f)) {
        out_xyz[0] = 0.0f;
        out_xyz[1] = 0.0f;
        out_xyz[2] = 1.0f;
        return;
    }
    out_xyz[0] = x;
    out_xyz[1] = y;
    out_xyz[2] = z;
}

int nm_air_gen8_pack_ssbo_desc_a8xx(uint64_t gpu_va,
                                    uint64_t byte_size,
                                    uint32_t out_dw[16]) {
    if (!out_dw || gpu_va == 0ULL || byte_size == 0ULL ||
        byte_size > NM_AIR_GEN8_MAX_SSBO_BYTES || (gpu_va & 3ULL) != 0ULL) {
        return -1;
    }
    std::memset(out_dw, 0, sizeof(uint32_t) * 16u);
    const uint64_t num_elems = (byte_size + 1ULL) / 2ULL; /* 16-bit elements, max 0x40000000 for 2 GiB */
    out_dw[0] = static_cast<uint32_t>(gpu_va & UINT64_C(0xFFFFFFFF));
    out_dw[1] = (static_cast<uint32_t>(gpu_va >> 32u) & UINT32_C(0x1FFFF)) |
                (UINT32_C(4) << 17u) | /* TEX_BUFFER */
                (UINT32_C(1) << 20u);  /* STRUCTSIZETEXELS = 1 */
    out_dw[2] = static_cast<uint32_t>(num_elems);
    out_dw[3] = (NM_AIR_GEN8_SSBO_FMT_16_UINT & UINT32_C(0xFF)) |
                (UINT32_C(3) << 10u) | /* A8XX_SWIZ_X */
                (UINT32_C(4) << 13u) | /* A8XX_SWIZ_Y */
                (UINT32_C(5) << 16u) | /* A8XX_SWIZ_Z */
                (UINT32_C(6) << 19u);  /* A8XX_SWIZ_W */
    return 0;
}

} // extern "C"
