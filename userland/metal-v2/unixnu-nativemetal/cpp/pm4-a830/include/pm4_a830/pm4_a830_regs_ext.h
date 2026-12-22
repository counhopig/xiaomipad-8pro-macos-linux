/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Gen8 / Adreno 830 (0x44050001) supplementary register & descriptor definitions.
 * Derived strictly from Mesa 85fda3b36405 a8xx_descriptors.xml / a8xx_enums.xml / a6xx.xml
 * and W2 nmv2_a830_regs.h — ZERO a6xx/a7xx register headers included.
 */
#ifndef NATIVE_METAL_PM4_A830_REGS_EXT_H
#define NATIVE_METAL_PM4_A830_REGS_EXT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PM4_A830_CHIP_ID                  UINT32_C(0x44050001)
#define PM4_A830_GMEM_BASE                UINT64_C(0x0000000001000000)
#define PM4_A830_GMEM_TOTAL_BYTES         UINT32_C(0x00C00000) /* 12 MiB on-chip GMEM */
#define PM4_A830_GMEM_USABLE_BYTES        UINT32_C(0x009CC000) /* 12 MiB - depth/color CCU @ 0x9CC000 */
#define PM4_A830_SYSMEM_VPC_POS_BUF_SIZE  UINT32_C(65536)

/* Gen8 SP bindless invalidation & state update control registers (a6xx.xml:4937-4954) */
#define PM4_A830_REG_SP_CS_BINDLESS_INVALIDATE  UINT32_C(0x0000A9C0)
#define PM4_A830_REG_SP_GFX_BINDLESS_INVALIDATE UINT32_C(0x0000AB08)
#define PM4_A830_REG_SP_UPDATE_CNTL             UINT32_C(0x0000AB1F)
#define PM4_A830_REG_SP_CS_BINDLESS_BASE(i)     (UINT32_C(0x0000A9E8) + 2u * (uint32_t)(i))
#define PM4_A830_REG_SP_GFX_BINDLESS_BASE(i)    (UINT32_C(0x0000AB0A) + 2u * (uint32_t)(i))
#define PM4_A830_REG_SP_CS_UBO_BASE             UINT32_C(0x0000A9E2)
#define PM4_A830_REG_SP_PS_CONST_CONFIG         UINT32_C(0x0000AB03)
#define PM4_A830_REG_SP_CS_CONST_CONFIG         UINT32_C(0x0000A9CD)
#define PM4_A830_REG_SP_VS_CONST_CONFIG         UINT32_C(0x0000A803)

/* PC / VPC / Timestamp / Mem-to-mem Gen8 PM4 registers & opcodes */
#define PM4_A830_REG_PC_POS_BUF_GMEM_SIZE       UINT32_C(0x00009B17)
#define PM4_A830_REG_PC_ATTR_BUF_GMEM_SIZE      UINT32_C(0x00009B16)
#define PM4_A830_REG_PC_BV_POS_BUF_GMEM_SIZE    UINT32_C(0x00009B18)
#define PM4_A830_REG_PC_DRAWCALL_CNTL_OVERRIDE  UINT32_C(0x00009E0Cu)
/* A8XX (Gen8) CP_ALWAYS_ON_COUNTER is 0x08E7/0x08E8 (read-only in CP_PROTECT_GLOBAL[11]),
 * matching drivers/soc/gpu/Sm8750Gpu/adreno830/A830Regs.h:244 and NativeAdrenoTimer.cpp:9. */
#define PM4_A830_REG_CP_ALWAYS_ON_COUNTER       UINT32_C(0x000008E7)
#define PM4_A830_REG_RBBM_PERFCTR_CP(i)         (UINT32_C(0x00000400) + 2u * (uint32_t)(i))

#define PM4_A830_PKT_CP_REG_TO_MEM              UINT32_C(0x3E) /* adreno_pm4.xml:302 */
#define PM4_A830_PKT_CP_MEM_TO_MEM              UINT32_C(0x73)
#define PM4_A830_PKT_CP_CCHE_INVALIDATE         UINT32_C(0x3A) /* adreno_pm4.xml:665 A7XX- */

/* SP_UPDATE_CNTL bits (A8XX variant: bits [5:0] only; bindless invalidates moved out!) */
#define PM4_A830_SP_UPDATE_VS_STATE             (UINT32_C(1) << 0)
#define PM4_A830_SP_UPDATE_HS_STATE             (UINT32_C(1) << 1)
#define PM4_A830_SP_UPDATE_DS_STATE             (UINT32_C(1) << 2)
#define PM4_A830_SP_UPDATE_GS_STATE             (UINT32_C(1) << 3)
#define PM4_A830_SP_UPDATE_FS_STATE             (UINT32_C(1) << 4)
#define PM4_A830_SP_UPDATE_CS_STATE             (UINT32_C(1) << 5)
#define PM4_A830_SP_UPDATE_ALL                  UINT32_C(0x3F)

/* a6xx_bindless_descriptor_size (a6xx.xml:4213-4220): NEVER use 2 for 64B! */
#define PM4_A830_BINDLESS_DESC_16B              UINT32_C(1)
#define PM4_A830_BINDLESS_DESC_64B              UINT32_C(3)
#define PM4_A830_BINDLESS_INVALIDATE_ALL_SLOTS  UINT32_C(0xFF)

/* Gen8 Compute Constant / Mode / Indirect State Helpers (a6xx.xml:4300-4611, adreno_pm4.xml:1099) */
#define PM4_A830_SP_MODE_CNTL_GL_DEMOTE         UINT32_C(0x5)
#define PM4_A830_SP_CONST_CONFIG_ENABLED        (UINT32_C(1) << 8)
#define PM4_A830_SP_CONST_CONFIG_READ_IMM_SHARED (UINT32_C(1) << 9)
#define PM4_A830_CP_SET_DRAW_STATE_DISABLE_ALL  (UINT32_C(1) << 18)
#define PM4_A830_EV_DEBUG_LABEL                 UINT32_C(0x3F)

/* Hardware texture types (a6xx_tex_type) */
#define PM4_A830_TEX_1D                         UINT32_C(0)
#define PM4_A830_TEX_2D                         UINT32_C(1)
#define PM4_A830_TEX_CUBE                       UINT32_C(2)
#define PM4_A830_TEX_3D                         UINT32_C(3)
#define PM4_A830_TEX_BUFFER                     UINT32_C(4)

/* Hardware A8XX texture swizzles (a8xx_tex_swiz, a8xx_enums.xml) */
#define PM4_A830_SWIZ_IDENTITY                  UINT32_C(0)
#define PM4_A830_SWIZ_ZERO                      UINT32_C(1)
#define PM4_A830_SWIZ_ONE                       UINT32_C(2)
#define PM4_A830_SWIZ_X                         UINT32_C(3)
#define PM4_A830_SWIZ_Y                         UINT32_C(4)
#define PM4_A830_SWIZ_Z                         UINT32_C(5)
#define PM4_A830_SWIZ_W                         UINT32_C(6)

/* Complete Adreno Gen8 hardware surface format codes (a6xx_enums.xml:15-173) */
#define PM4_A830_FMT_A8_UNORM                   UINT32_C(0x02)
#define PM4_A830_FMT_8_UNORM                    UINT32_C(0x03)
#define PM4_A830_FMT_8_SNORM                    UINT32_C(0x04)
#define PM4_A830_FMT_8_UINT                     UINT32_C(0x05)
#define PM4_A830_FMT_8_SINT                     UINT32_C(0x06)
#define PM4_A830_FMT_4_4_4_4_UNORM              UINT32_C(0x08)
#define PM4_A830_FMT_5_5_5_1_UNORM              UINT32_C(0x0A)
#define PM4_A830_FMT_1_5_5_5_UNORM              UINT32_C(0x0C)
#define PM4_A830_FMT_5_6_5_UNORM                UINT32_C(0x0E)
#define PM4_A830_FMT_8_8_UNORM                  UINT32_C(0x0F)
#define PM4_A830_FMT_8_8_SNORM                  UINT32_C(0x10)
#define PM4_A830_FMT_8_8_UINT                   UINT32_C(0x11)
#define PM4_A830_FMT_8_8_SINT                   UINT32_C(0x12)
#define PM4_A830_FMT_16_UNORM                   UINT32_C(0x15)
#define PM4_A830_FMT_16_SNORM                   UINT32_C(0x16)
#define PM4_A830_FMT_16_FLOAT                   UINT32_C(0x17)
#define PM4_A830_FMT_16_UINT                    UINT32_C(0x18)
#define PM4_A830_FMT_16_SINT                    UINT32_C(0x19)
#define PM4_A830_FMT_8_8_8_8_UNORM              UINT32_C(0x30)
#define PM4_A830_FMT_8_8_8_8_SNORM              UINT32_C(0x32)
#define PM4_A830_FMT_8_8_8_8_UINT               UINT32_C(0x33)
#define PM4_A830_FMT_8_8_8_8_SINT               UINT32_C(0x34)
#define PM4_A830_FMT_9_9_9_E5_FLOAT             UINT32_C(0x35)
#define PM4_A830_FMT_10_10_10_2_UNORM           UINT32_C(0x36)
#define PM4_A830_FMT_10_10_10_2_UNORM_DEST      UINT32_C(0x37)
#define PM4_A830_FMT_10_10_10_2_UINT            UINT32_C(0x3A)
#define PM4_A830_FMT_11_11_10_FLOAT             UINT32_C(0x42)
#define PM4_A830_FMT_16_16_UNORM                UINT32_C(0x43)
#define PM4_A830_FMT_16_16_SNORM                UINT32_C(0x44)
#define PM4_A830_FMT_16_16_FLOAT                UINT32_C(0x45)
#define PM4_A830_FMT_16_16_UINT                 UINT32_C(0x46)
#define PM4_A830_FMT_16_16_SINT                 UINT32_C(0x47)
#define PM4_A830_FMT_32_FLOAT                   UINT32_C(0x4A)
#define PM4_A830_FMT_32_UINT                    UINT32_C(0x4B)
#define PM4_A830_FMT_32_SINT                    UINT32_C(0x4C)
#define PM4_A830_FMT_16_16_16_16_UNORM          UINT32_C(0x60)
#define PM4_A830_FMT_16_16_16_16_SNORM          UINT32_C(0x61)
#define PM4_A830_FMT_16_16_16_16_FLOAT          UINT32_C(0x62)
#define PM4_A830_FMT_16_16_16_16_UINT           UINT32_C(0x63)
#define PM4_A830_FMT_16_16_16_16_SINT           UINT32_C(0x64)
#define PM4_A830_FMT_32_32_FLOAT                UINT32_C(0x67)
#define PM4_A830_FMT_32_32_UINT                 UINT32_C(0x68)
#define PM4_A830_FMT_32_32_SINT                 UINT32_C(0x69)
#define PM4_A830_FMT_32_32_32_UINT              UINT32_C(0x72)
#define PM4_A830_FMT_32_32_32_SINT              UINT32_C(0x73)
#define PM4_A830_FMT_32_32_32_FLOAT             UINT32_C(0x74)
#define PM4_A830_FMT_32_32_32_32_FLOAT          UINT32_C(0x82)
#define PM4_A830_FMT_32_32_32_32_UINT           UINT32_C(0x83)
#define PM4_A830_FMT_32_32_32_32_SINT           UINT32_C(0x84)
#define PM4_A830_FMT_G8R8B8R8_422_UNORM         UINT32_C(0x8C)
#define PM4_A830_FMT_R8G8R8B8_422_UNORM         UINT32_C(0x8D)
#define PM4_A830_FMT_R8_G8B8_2PLANE_420_UNORM   UINT32_C(0x8E)
#define PM4_A830_FMT_P010                       UINT32_C(0x9A)
#define PM4_A830_FMT_ETC2_RG11_UNORM            UINT32_C(0xAB)
#define PM4_A830_FMT_ETC2_RG11_SNORM            UINT32_C(0xAC)
#define PM4_A830_FMT_ETC2_R11_UNORM             UINT32_C(0xAD)
#define PM4_A830_FMT_ETC2_R11_SNORM             UINT32_C(0xAE)
#define PM4_A830_FMT_ETC2_RGB8                  UINT32_C(0xB0)
#define PM4_A830_FMT_ETC2_RGBA8                 UINT32_C(0xB1)
#define PM4_A830_FMT_ETC2_RGB8A1                UINT32_C(0xB2)
#define PM4_A830_FMT_DXT1                       UINT32_C(0xB3)
#define PM4_A830_FMT_DXT3                       UINT32_C(0xB4)
#define PM4_A830_FMT_DXT5                       UINT32_C(0xB5)
#define PM4_A830_FMT_RGTC1_UNORM_FAST           UINT32_C(0xB7)
#define PM4_A830_FMT_RGTC1_SNORM_FAST           UINT32_C(0xB9)
#define PM4_A830_FMT_RGTC2_UNORM_FAST           UINT32_C(0xBB)
#define PM4_A830_FMT_RGTC2_SNORM_FAST           UINT32_C(0xBD)
#define PM4_A830_FMT_BPTC_UFLOAT                UINT32_C(0xBE)
#define PM4_A830_FMT_BPTC_FLOAT                 UINT32_C(0xBF)
#define PM4_A830_FMT_BPTC                       UINT32_C(0xC0)
#define PM4_A830_FMT_ASTC_4x4                   UINT32_C(0xC1)
#define PM4_A830_FMT_ASTC_5x4                   UINT32_C(0xC2)
#define PM4_A830_FMT_ASTC_5x5                   UINT32_C(0xC3)
#define PM4_A830_FMT_ASTC_6x5                   UINT32_C(0xC4)
#define PM4_A830_FMT_ASTC_6x6                   UINT32_C(0xC5)
#define PM4_A830_FMT_ASTC_8x5                   UINT32_C(0xC6)
#define PM4_A830_FMT_ASTC_8x6                   UINT32_C(0xC7)
#define PM4_A830_FMT_ASTC_8x8                   UINT32_C(0xC8)
#define PM4_A830_FMT_ASTC_10x5                  UINT32_C(0xC9)
#define PM4_A830_FMT_ASTC_10x6                  UINT32_C(0xCA)
#define PM4_A830_FMT_ASTC_10x8                  UINT32_C(0xCB)
#define PM4_A830_FMT_ASTC_10x10                 UINT32_C(0xCC)
#define PM4_A830_FMT_ASTC_12x10                 UINT32_C(0xCD)
#define PM4_A830_FMT_ASTC_12x12                 UINT32_C(0xCE)
#define PM4_A830_FMT_NONE                       UINT32_C(0xFF)

static inline uint64_t pm4_a830_pack_bindless_base_desc(uint64_t gpu_va, uint32_t desc_size_enum) {
    return (gpu_va & ~UINT64_C(0x3)) | ((uint64_t)desc_size_enum & UINT64_C(0x3));
}

static inline uint32_t pm4_a830_pack_ubo_dw0(uint64_t gpu_va) {
    return (uint32_t)(gpu_va & UINT64_C(0xFFFFFFFF));
}

static inline uint32_t pm4_a830_pack_ubo_dw1(uint64_t gpu_va, uint32_t size_vec4s) {
    uint32_t clamped = (size_vec4s > UINT32_C(0x7FFF)) ? UINT32_C(0x7FFF) : size_vec4s;
    return ((uint32_t)(gpu_va >> 32) & UINT32_C(0x1FFFF)) | (clamped << 17);
}

static inline uint32_t pm4_a830_pack_memobj_buf_dw0(uint64_t gpu_va) {
    return (uint32_t)(gpu_va & UINT64_C(0xFFFFFFFF));
}

static inline uint32_t pm4_a830_pack_memobj_buf_dw1(uint64_t gpu_va, uint32_t struct_size_texels) {
    return ((uint32_t)(gpu_va >> 32) & UINT32_C(0x1FFFF)) |
           ((PM4_A830_TEX_BUFFER & UINT32_C(0x7)) << 17) |
           ((struct_size_texels & UINT32_C(0xFFF)) << 20);
}

static inline uint32_t pm4_a830_pack_memobj_buf_dw3(uint32_t fmt_hw, uint32_t swap,
                                                    uint32_t sx, uint32_t sy,
                                                    uint32_t sz, uint32_t sw) {
    return (fmt_hw & UINT32_C(0xFF)) |
           ((swap & UINT32_C(0x3)) << 8) |
           ((sx & UINT32_C(0x7)) << 10) |
           ((sy & UINT32_C(0x7)) << 13) |
           ((sz & UINT32_C(0x7)) << 16) |
           ((sw & UINT32_C(0x7)) << 19);
}

static inline uint32_t pm4_a830_pack_cs_const_config(uint32_t constlen_vec4,
                                                     uint32_t enabled,
                                                     uint32_t read_imm_shared) {
    uint32_t aligned = (constlen_vec4 + UINT32_C(3)) & ~UINT32_C(3);
    return (((aligned >> 2) & UINT32_C(0xFF)) << 0) |
           (enabled ? PM4_A830_SP_CONST_CONFIG_ENABLED : UINT32_C(0)) |
           (read_imm_shared ? PM4_A830_SP_CONST_CONFIG_READ_IMM_SHARED : UINT32_C(0));
}

static inline uint32_t pm4_a830_pack_pvt_mem_param(uint32_t size_per_item,
                                                   uint32_t hw_stack_size) {
    return (((size_per_item >> 9) & UINT32_C(0xFF)) << 0) |
           ((hw_stack_size & UINT32_C(0xFF)) << 24);
}

static inline uint32_t pm4_a830_pack_pvt_mem_size(uint32_t total_size,
                                                  uint32_t per_wave) {
    return (((total_size >> 12) & UINT32_C(0x3FFFF)) << 0) |
           (per_wave ? (UINT32_C(1) << 31) : UINT32_C(0));
}

static inline uint32_t pm4_a830_pack_pvt_mem_stack_offset(uint32_t offset) {
    return (offset >> 11) & UINT32_C(0x7FFFF);
}

#ifdef __cplusplus
}
#endif

#endif /* NATIVE_METAL_PM4_A830_REGS_EXT_H */
