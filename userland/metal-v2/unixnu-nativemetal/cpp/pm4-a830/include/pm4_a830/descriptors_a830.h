/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Adreno 830 (0x44050001) 64-byte Bindless Descriptor Packer (C11/C++20/ObjC++ ABI).
 * Uses Mesa 85fda3b36405 A8XX_TEX_MEMOBJ / A8XX_TEX_SAMP / A6XX_UBO bitfields cleanly
 * without any a6xx/a7xx register headers. Exposes both nm_a830_* and drop-in nm_a740_* C ABI.
 */
#ifndef NATIVE_METAL_DESCRIPTORS_A830_H
#define NATIVE_METAL_DESCRIPTORS_A830_H

#include <stdint.h>

#include "native_metal/command_batch.h"
#include "native_metal/resource_contract.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NM_A740_BINDLESS_DESC_DWORDS         UINT32_C(16)
#define NM_A740_BINDLESS_DESC_BYTES          UINT32_C(64)
#define NM_A740_BINDLESS_SLOT_COUNT          UINT32_C(200)
#define NM_A740_BINDLESS_TABLE_BYTES         UINT32_C(16384)
#define NM_A740_SLOT_ARGBUF_BASE             UINT32_C(256)
#define NM_A740_SLOT_ARGBUF_STRIDE           UINT32_C(32)
#define NM_A740_BINDLESS_ARGBUF_SLOT_COUNT   UINT32_C(1280)
#define NM_A740_BINDLESS_ARGBUF_TABLE_BYTES  UINT32_C(81920)

#define NM_A740_SLOT_BUFFER_BASE             UINT32_C(0)
#define NM_A740_SLOT_BUFFER_MAX              UINT32_C(31)
#define NM_A740_SLOT_BUF_VA_TABLE            UINT32_C(31)
#define NM_A740_SLOT_TEXTURE_BASE            UINT32_C(32)
#define NM_A740_SLOT_TEXTURE_MAX             UINT32_C(128)
#define NM_A740_SLOT_SAMPLER_BASE            UINT32_C(160)
#define NM_A740_SLOT_SAMPLER_MAX             UINT32_C(16)
#define NM_A740_SLOT_INLINE_SAMP_BASE        UINT32_C(176)
#define NM_A740_SLOT_INLINE_SAMP_MAX         UINT32_C(16)
#define NM_A740_SLOT_FB_FETCH_BASE           UINT32_C(192)
#define NM_A740_SLOT_FB_FETCH_MAX            UINT32_C(8)

#ifndef NATIVE_METAL_DESCRIPTORS_A740_H
enum NmA740TexType {
    NM_A740_TEX_1D       = 0,
    NM_A740_TEX_2D       = 1,
    NM_A740_TEX_CUBE     = 2,
    NM_A740_TEX_3D       = 3,
    NM_A740_TEX_BUFFER   = 4,
    NM_A740_TEX_2D_ARRAY = 5,
    NM_A740_TEX_2D_MS    = 6,
};

enum NmA740TexFilter {
    NM_A740_FILTER_NEAREST = 0,
    NM_A740_FILTER_LINEAR  = 1,
};

enum NmA740MipFilter {
    NM_A740_MIP_NONE    = 0,
    NM_A740_MIP_NEAREST = 1,
    NM_A740_MIP_LINEAR  = 2,
};

enum NmA740AddressMode {
    NM_A740_ADDR_CLAMP_TO_EDGE   = 0,
    NM_A740_ADDR_REPEAT          = 1,
    NM_A740_ADDR_MIRROR_REPEAT   = 2,
    NM_A740_ADDR_CLAMP_TO_BORDER = 3,
    NM_A740_ADDR_MIRROR_CLAMP    = 4,
};

enum NmA740BorderColor {
    NM_A740_BORDER_TRANSPARENT_BLACK = 0,
    NM_A740_BORDER_OPAQUE_BLACK      = 1,
    NM_A740_BORDER_OPAQUE_WHITE      = 2,
};

enum NmA740TexSwizzle {
    NM_A740_SWIZ_DEFAULT = 0,
    NM_A740_SWIZ_ZERO    = 1,
    NM_A740_SWIZ_ONE     = 2,
    NM_A740_SWIZ_RED     = 3,
    NM_A740_SWIZ_GREEN   = 4,
    NM_A740_SWIZ_BLUE    = 5,
    NM_A740_SWIZ_ALPHA   = 6,
};

#define NM_A740_MAX_MIP_LEVELS UINT32_C(15)

typedef struct NmA740LinearMipLayout {
    uint32_t width0;
    uint32_t height0;
    uint32_t mip_levels;
    uint32_t array_layers;
    uint32_t cpp;
    uint32_t pitchalign_shift;
    uint32_t level_offset[NM_A740_MAX_MIP_LEVELS];
    uint32_t level_pitch[NM_A740_MAX_MIP_LEVELS];
    uint32_t level_size[NM_A740_MAX_MIP_LEVELS];
    uint32_t layer_size_bytes;
    uint64_t total_bo_bytes;
} NmA740LinearMipLayout;

typedef struct NmA740TextureDescParams {
    uint64_t gpu_va;
    uint64_t plane1_gpu_va;
    uint32_t width;
    uint32_t height;
    uint32_t depth_or_layers;
    uint32_t stride_bytes;
    uint32_t plane1_stride_bytes;
    uint32_t array_pitch_bytes;
    uint32_t mip_levels;
    uint32_t sample_count;
    uint16_t pixel_format;
    uint16_t layout;
    uint32_t tex_type;
    uint32_t chroma_midpoint_x;
    uint32_t chroma_midpoint_y;
} NmA740TextureDescParams;

typedef struct NmA740SamplerDescParams {
    uint32_t min_filter;
    uint32_t mag_filter;
    uint32_t mip_filter;
    uint32_t max_anisotropy;
    uint32_t addr_s;
    uint32_t addr_t;
    uint32_t addr_r;
    uint32_t compare_enable;
    uint32_t compare_func;
    uint32_t unnormalized_coords;
    uint32_t border_color;
    uint32_t chroma_linear;
    float    lod_min_clamp;
    float    lod_max_clamp;
    float    lod_bias;
} NmA740SamplerDescParams;
#endif /* NATIVE_METAL_DESCRIPTORS_A740_H */

typedef NmA740LinearMipLayout   NmA830LinearMipLayout;
typedef NmA740TextureDescParams NmA830TextureDescParams;
typedef NmA740SamplerDescParams NmA830SamplerDescParams;

/* Native Gen8 (A830) descriptor packers */
NmEmitStatus nm_a830_pack_buffer_descriptor(uint64_t gpu_va, uint64_t size_bytes,
                                            uint32_t out_dwords[16]);
NmEmitStatus nm_a830_pack_ubo_descriptor(uint64_t gpu_va, uint64_t size_bytes,
                                         uint32_t out_dwords[16]);
NmEmitStatus nm_a830_compute_linear_mip_layout(uint32_t width0, uint32_t height0,
                                               uint16_t pixel_format, uint32_t mip_levels,
                                               uint32_t array_layers,
                                               NmA830LinearMipLayout *out_layout);
NmEmitStatus nm_a830_compute_linear_mip_layout_ex(uint32_t width0, uint32_t height0,
                                                  uint16_t pixel_format, uint32_t mip_levels,
                                                  uint32_t array_layers, uint32_t pitch0_override,
                                                  NmA830LinearMipLayout *out_layout);
NmEmitStatus nm_a830_pack_texture_descriptor(const NmA830TextureDescParams *params,
                                             uint32_t out_dwords[16]);
NmEmitStatus nm_a830_pack_texture_descriptor_ex(const NmA830TextureDescParams *params,
                                                const uint8_t swizzle_rgba[4],
                                                float min_lod_clamp,
                                                uint32_t out_dwords[16]);
NmEmitStatus nm_a830_pack_null_texture_descriptor(uint32_t out_dwords[16]);
NmEmitStatus nm_a740_pack_null_texture_descriptor(uint32_t out_dwords[16]);

NmEmitStatus nm_a830_pack_sampler_descriptor(const NmA830SamplerDescParams *params,
                                             uint32_t out_dwords[16]);

/* Drop-in C ABI aliases matching UniXNU-NativeMetal upper callers */
NmEmitStatus nm_a740_pack_buffer_descriptor(uint64_t gpu_va, uint64_t size_bytes,
                                            uint32_t out_dwords[16]);
NmEmitStatus nm_a740_pack_ubo_descriptor(uint64_t gpu_va, uint64_t size_bytes,
                                         uint32_t out_dwords[16]);
NmEmitStatus nm_a740_compute_linear_mip_layout(uint32_t width0, uint32_t height0,
                                               uint16_t pixel_format, uint32_t mip_levels,
                                               uint32_t array_layers,
                                               NmA740LinearMipLayout *out_layout);
NmEmitStatus nm_a740_compute_linear_mip_layout_ex(uint32_t width0, uint32_t height0,
                                                  uint16_t pixel_format, uint32_t mip_levels,
                                                  uint32_t array_layers, uint32_t pitch0_override,
                                                  NmA740LinearMipLayout *out_layout);
NmEmitStatus nm_a740_pack_texture_descriptor(const NmA740TextureDescParams *params,
                                             uint32_t out_dwords[16]);
NmEmitStatus nm_a740_pack_texture_descriptor_ex(const NmA740TextureDescParams *params,
                                                const uint8_t swizzle_rgba[4],
                                                float min_lod_clamp,
                                                uint32_t out_dwords[16]);
NmEmitStatus nm_a740_pack_sampler_descriptor(const NmA740SamplerDescParams *params,
                                             uint32_t out_dwords[16]);

#ifdef __cplusplus
}
#endif

#endif /* NATIVE_METAL_DESCRIPTORS_A830_H */
