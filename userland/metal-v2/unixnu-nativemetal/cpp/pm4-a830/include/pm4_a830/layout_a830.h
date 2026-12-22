/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Adreno 830 (0x44050001) Surface Layout Helper:
 * - TILE6_LINEAR forced on scanout IOSurfaces
 * - Uncompressed TILE6_3 macrotiled for GpuPrivate=4 RTs/D/S
 * - UBWC 4.0 explicitly disabled (ubwc = false) for Stages A-B
 */
#ifndef NATIVE_METAL_LAYOUT_A830_H
#define NATIVE_METAL_LAYOUT_A830_H

#include <stdint.h>

#include "native_metal/command_batch.h"
#include "native_metal/resource_contract.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NM_A830_SURFACE_BASE_ALIGN UINT32_C(4096)

#ifndef NATIVE_METAL_UBWC_A740_H
#define NM_A740_UBWC_MIN_WIDTH           UINT32_C(16)
#define NM_A740_UBWC_BASE_ALIGN          UINT32_C(4096)
#define NM_A740_UBWC_FLAG_PITCH_ALIGN    UINT32_C(64)
#define NM_A740_UBWC_FLAG_HEIGHT_ALIGN   UINT32_C(16)
#define NM_A740_UBWC_FLAG_MIP_H_ALIGN    UINT32_C(64)
#define NM_A740_UBWC_FLAG_PLANE_ALIGN    UINT32_C(4096)
#define NM_A740_UBWC_UNCOMPRESSED_BYTE   UINT8_C(0x1F)
#define NM_A740_UBWC_UNCOMPRESSED_U32    UINT32_C(0x1F1F1F1F)

typedef struct NmA740Ubwc4Layout {
    uint32_t block_width;
    uint32_t block_height;
    uint32_t cpp;
    uint32_t pitchalign_rel;
    uint32_t pixel_pitch;
    uint32_t pixel_height_aligned;
    uint32_t pixel_layer_size;
    uint64_t pixel_offset;
    uint32_t flag_pitch;
    uint32_t flag_height_aligned;
    uint32_t flag_layer_size;
    uint64_t flag_total_bytes;
    uint32_t flag_logw;
    uint32_t flag_logh;
    uint32_t flag_pitch_reg_val;
    uint64_t total_bo_bytes;
} NmA740Ubwc4Layout;

typedef struct NmA740Tiled63Layout {
    uint32_t cpp;
    uint32_t pitchalign_rel;
    uint32_t pitch_align_bytes;
    uint32_t height_align;
    uint32_t pixel_pitch;
    uint32_t pixel_height_aligned;
    uint32_t layer_size;
    uint64_t total_bo_bytes;
} NmA740Tiled63Layout;
#endif /* NATIVE_METAL_UBWC_A740_H */

typedef NmA740Ubwc4Layout   NmA830Ubwc4Layout;
typedef NmA740Tiled63Layout NmA830Tiled63Layout;

NmEmitStatus nm_a830_compute_ubwc4_layout(uint32_t width, uint32_t height,
                                          uint16_t pixel_format, uint32_t sample_count,
                                          uint32_t mip_levels, uint32_t layers,
                                          NmA830Ubwc4Layout *out_layout);
NmEmitStatus nm_a830_validate_ubwc4_surface(uint64_t bo_va, uint64_t size_bytes,
                                            uint32_t check_size, uint32_t width,
                                            uint32_t height, uint32_t stride_bytes,
                                            uint16_t pixel_format, uint32_t sample_count,
                                            uint32_t mip_levels, uint32_t layers,
                                            NmA830Ubwc4Layout *out_layout);
NmEmitStatus nm_a830_compute_tiled63_layout(uint32_t width, uint32_t height,
                                            uint16_t pixel_format, uint32_t sample_count,
                                            uint32_t layers, NmA830Tiled63Layout *out_layout);
NmEmitStatus nm_a830_validate_tiled63_surface(uint64_t bo_va, uint64_t size_bytes,
                                              uint32_t check_size, uint32_t width,
                                              uint32_t height, uint32_t stride_bytes,
                                              uint16_t pixel_format, uint32_t sample_count,
                                              uint32_t layers, NmA830Tiled63Layout *out_layout);
NmEmitStatus nm_a830_compute_d32s8_stencil_plane(uint32_t width, uint32_t height,
                                                 uint32_t depth_stride_bytes, uint32_t sample_count,
                                                 uint64_t *out_stencil_offset,
                                                 NmA830Tiled63Layout *out_stencil_layout);

/* Drop-in C ABI aliases */
NmEmitStatus nm_a740_compute_ubwc4_layout(uint32_t width, uint32_t height,
                                          uint16_t pixel_format, uint32_t sample_count,
                                          uint32_t mip_levels, uint32_t layers,
                                          NmA740Ubwc4Layout *out_layout);
NmEmitStatus nm_a740_validate_ubwc4_surface(uint64_t bo_va, uint64_t size_bytes,
                                            uint32_t check_size, uint32_t width,
                                            uint32_t height, uint32_t stride_bytes,
                                            uint16_t pixel_format, uint32_t sample_count,
                                            uint32_t mip_levels, uint32_t layers,
                                            NmA740Ubwc4Layout *out_layout);
NmEmitStatus nm_a740_compute_tiled63_layout(uint32_t width, uint32_t height,
                                            uint16_t pixel_format, uint32_t sample_count,
                                            uint32_t layers, NmA740Tiled63Layout *out_layout);
NmEmitStatus nm_a740_validate_tiled63_surface(uint64_t bo_va, uint64_t size_bytes,
                                              uint32_t check_size, uint32_t width,
                                              uint32_t height, uint32_t stride_bytes,
                                              uint16_t pixel_format, uint32_t sample_count,
                                              uint32_t layers, NmA740Tiled63Layout *out_layout);
NmEmitStatus nm_a740_compute_d32s8_stencil_plane(uint32_t width, uint32_t height,
                                                 uint32_t depth_stride_bytes, uint32_t sample_count,
                                                 uint64_t *out_stencil_offset,
                                                 NmA740Tiled63Layout *out_stencil_layout);

#ifdef __cplusplus
}
#endif

#endif /* NATIVE_METAL_LAYOUT_A830_H */
