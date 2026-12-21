/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Adreno 830 (0x44050001) GMEM tile planner & surface helpers (12 MiB GMEM / 0x9CC000 usable). */
#ifndef NATIVE_METAL_GMEM_A830_H
#define NATIVE_METAL_GMEM_A830_H

#include <stdint.h>

#include "native_metal/command_batch.h"
#include "native_metal/resource_contract.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NM_A830_GMEM_TOTAL_BYTES        UINT32_C(0x00C00000) /* 12 MiB */
#define NM_A830_GMEM_USABLE_BYTES       UINT32_C(0x009CC000) /* 0x9CC000 */
#define NM_A830_GMEM_COLOR_CCU_OFFSET   UINT32_C(0x009D8000)
#define NM_A830_GMEM_DEPTH_CCU_OFFSET   UINT32_C(0x009CC000)
#define NM_A830_GMEM_OFFSET_ALIGN       UINT32_C(16384)
#define NM_A830_GMEM_TILE_ALIGN_W       UINT32_C(32)
#define NM_A830_GMEM_TILE_ALIGN_H       UINT32_C(16)
#define NM_A830_GMEM_RESOLVE_ALIGN_W    UINT32_C(16)
#define NM_A830_GMEM_RESOLVE_ALIGN_H    UINT32_C(4)

#ifndef NATIVE_METAL_GMEM_A740_H
#define NM_A740_VSC_MAX_PIPES           UINT32_C(32)

typedef struct NmA740VscPlan {
    uint32_t pipe_w;
    uint32_t pipe_h;
    uint32_t pipe_count_x;
    uint32_t pipe_count_y;
    uint32_t used_pipes;
    uint32_t prim_strm_pitch;
    uint32_t draw_strm_pitch;
    uint32_t prim_offset;
    uint32_t draw_offset;
    uint32_t size_offset;
    uint32_t pipe_config[NM_A740_VSC_MAX_PIPES];
    uint32_t pipe_sizes[NM_A740_VSC_MAX_PIPES];
} NmA740VscPlan;

typedef struct NmA740GmemTilePlan {
    uint32_t bin_w;
    uint32_t bin_h;
    uint32_t tile_count_x;
    uint32_t tile_count_y;
    uint32_t total_tiles;
    uint32_t color0_gmem_offset;
    uint32_t depth_gmem_offset;
    uint32_t stencil_gmem_offset;
    uint32_t gmem_bytes_used;
    uint32_t color0_cpp;
    uint32_t depth_cpp;
    uint32_t resolve_w_aligned;
    uint32_t resolve_h_aligned;
    uint32_t color_count;
    uint32_t color_gmem_offset[8];
    uint32_t color_cpp[8];
} NmA740GmemTilePlan;
#endif /* NATIVE_METAL_GMEM_A740_H */

typedef NmA740VscPlan      NmA830VscPlan;
typedef NmA740GmemTilePlan NmA830GmemTilePlan;

int nm_a830_gmem_blit_can_resolve(uint16_t pixel_format);
NmEmitStatus nm_a830_plan_gmem_tiles(const NmRenderPassBeginPayload *rp,
                                     NmA830GmemTilePlan *out_plan);
NmEmitStatus nm_a830_plan_gmem_tiles_ex(const NmRenderPassBeginPayload *rp,
                                        const NmRenderPassAttachmentDesc *resolve_color0,
                                        NmA830GmemTilePlan *out_plan);
NmEmitStatus nm_a830_plan_gmem_tiles_mrt(const NmRenderPassBeginPayload *rp,
                                         const NmRenderPassAttachmentDesc *resolve_colors,
                                         uint32_t resolve_mask,
                                         NmA830GmemTilePlan *out_plan);
NmEmitStatus nm_a830_plan_gmem_tiles_mrt_for_chip(uint32_t chip_id,
                                                  const NmRenderPassBeginPayload *rp,
                                                  const NmRenderPassAttachmentDesc *resolve_colors,
                                                  uint32_t resolve_mask,
                                                  NmA830GmemTilePlan *out_plan);
NmEmitStatus nm_a830_plan_gmem_tiles_mrt_for_chip_ex(uint32_t chip_id,
                                                     const NmRenderPassBeginPayload *rp,
                                                     const NmRenderPassAttachmentDesc *resolve_colors,
                                                     uint32_t resolve_mask,
                                                     const NmRenderPassAttachmentDesc *sep_stencil,
                                                     NmA830GmemTilePlan *out_plan);
int nm_a830_gmem_color_store_uses_cp_blit(const NmRenderPassAttachmentDesc *att,
                                          uint32_t sample_count,
                                          uint32_t render_w,
                                          uint32_t render_h);

/* Drop-in C ABI aliases */
int nm_a740_gmem_blit_can_resolve(uint16_t pixel_format);
NmEmitStatus nm_a740_plan_gmem_tiles(const NmRenderPassBeginPayload *rp,
                                     NmA740GmemTilePlan *out_plan);
NmEmitStatus nm_a740_plan_gmem_tiles_ex(const NmRenderPassBeginPayload *rp,
                                        const NmRenderPassAttachmentDesc *resolve_color0,
                                        NmA740GmemTilePlan *out_plan);
NmEmitStatus nm_a740_plan_gmem_tiles_mrt(const NmRenderPassBeginPayload *rp,
                                         const NmRenderPassAttachmentDesc *resolve_colors,
                                         uint32_t resolve_mask,
                                         NmA740GmemTilePlan *out_plan);
NmEmitStatus nm_a740_plan_gmem_tiles_mrt_for_chip(uint32_t chip_id,
                                                  const NmRenderPassBeginPayload *rp,
                                                  const NmRenderPassAttachmentDesc *resolve_colors,
                                                  uint32_t resolve_mask,
                                                  NmA740GmemTilePlan *out_plan);
NmEmitStatus nm_a740_plan_gmem_tiles_mrt_for_chip_ex(uint32_t chip_id,
                                                     const NmRenderPassBeginPayload *rp,
                                                     const NmRenderPassAttachmentDesc *resolve_colors,
                                                     uint32_t resolve_mask,
                                                     const NmRenderPassAttachmentDesc *sep_stencil,
                                                     NmA740GmemTilePlan *out_plan);
int nm_a740_gmem_color_store_uses_cp_blit(const NmRenderPassAttachmentDesc *att,
                                          uint32_t sample_count,
                                          uint32_t render_w,
                                          uint32_t render_h);

#ifdef __cplusplus
}
#endif

#endif /* NATIVE_METAL_GMEM_A830_H */
