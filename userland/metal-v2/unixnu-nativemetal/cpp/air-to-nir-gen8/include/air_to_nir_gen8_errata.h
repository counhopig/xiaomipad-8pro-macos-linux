/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Gen8 / Adreno 830 (0x44050001) IR3 Errata & Descriptor Guardrails for Option F1. */
#ifndef NATIVE_METAL_AIR_TO_NIR_GEN8_ERRATA_H
#define NATIVE_METAL_AIR_TO_NIR_GEN8_ERRATA_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef NM_AIR_CHIP_ADRENO_830
#define NM_AIR_CHIP_ADRENO_830                 UINT32_C(0x44050001)
#endif

#define NM_AIR_GEN8_WAVE_SIZE                  UINT32_C(64)
#define NM_AIR_GEN8_HALF_WAVE_SIZE             UINT32_C(32)
#define NM_AIR_GEN8_MAX_THREADGROUP_MEM_BYTES  UINT32_C(32768)
#define NM_AIR_GEN8_MAX_NON_BINDLESS_LDC_CONSTLEN UINT32_C(511)
#define NM_AIR_GEN8_MIN_ADDR_DELAY_SLOTS       UINT32_C(6)
#define NM_AIR_GEN8_MIN_DPACC_DELAY_SLOTS      UINT32_C(6)
#define NM_AIR_GEN8_ALU_TO_ALU_DELAY           UINT32_C(3)
#define NM_AIR_GEN8_NON_ALU_DELAY              UINT32_C(6)
#define NM_AIR_GEN8_CAT3_SRC2_READ             UINT32_C(2)
#define NM_AIR_GEN8_MAX_SSBO_BYTES             UINT64_C(2147483648) /* 2 GiB */
#define NM_AIR_GEN8_SSBO_FMT_16_UINT           UINT32_C(0x18)

typedef struct NmAirGen8ShaderDesc {
    uint32_t chip_id;
    uint8_t double_threadsize;
    uint32_t wave_size;                  /* Must be 64 (full wave) or 32 (half-wave subgroup) */
    uint32_t shared_size_bytes;          /* <= 32768 */
    uint32_t addr_delay_slots;           /* Errata #1a: >= 6 before a0.x / a1.x writes */
    uint32_t dpacc_delay_slots;          /* Errata #1b: >= 6 after dp2acc / dp4acc */
    uint32_t delay_alu_to_alu;           /* Errata #2: == 3 */
    uint32_t delay_non_alu;              /* Errata #2: == 6 */
    uint32_t delay_cat3_src2_read;       /* Errata #2: == 2 */
    uint8_t has_cat4_rpt;                /* Errata #3a: must be 0 on Gen8 */
    uint8_t has_efu_ops;                 /* 1 if shader uses cat4 EFU ops (rcp/rsq/log2/exp2/sin/cos/sqrt) */
    uint8_t uses_gen8_efu;               /* Errata #3b: must be 1 when has_efu_ops != 0 */
    uint8_t uses_non_bindless_ldc;       /* Errata #4 */
    uint8_t skip_non_bindless_ldc_warmup;
    uint32_t constlen_vec4s;             /* <= 511 on non-bindless ldc shaders */
    uint32_t ldc_max_offset_vec4s;       /* < constlen_vec4s when uses_non_bindless_ldc != 0 */
    uint8_t uses_cubemap;                /* Errata #5a */
    uint8_t cube_coord_sanitized;        /* must be 1 when uses_cubemap != 0 */
    uint8_t has_fp16_deriv;              /* Errata #5b: must be 0 (ddx/ddy widened to fp32) */
    uint64_t ssbo_max_bytes;             /* Errata #6: <= 2 GiB (a8xx_descriptors.xml) */
    uint8_t ssbo_desc_dw4_to_15_zero;    /* must be 1 when ssbo_max_bytes > 0 */
} NmAirGen8ShaderDesc;

int nm_air_gen8_verify_shader_errata(const NmAirGen8ShaderDesc *desc,
                                     char *err_buf,
                                     size_t err_cap);

void nm_air_gen8_sanitize_cube_coords(float x, float y, float z, float out_xyz[3]);

int nm_air_gen8_pack_ssbo_desc_a8xx(uint64_t gpu_va,
                                    uint64_t byte_size,
                                    uint32_t out_dw[16]);

#ifdef __cplusplus
}
#endif

#endif /* NATIVE_METAL_AIR_TO_NIR_GEN8_ERRATA_H */
