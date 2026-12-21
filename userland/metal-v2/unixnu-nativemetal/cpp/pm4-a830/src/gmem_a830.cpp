/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Adreno 830 (Gen8, 0x44050001) GMEM tile planner (12 MiB GMEM / 0x9CC000 usable).
 * Rejects NM_LAYOUT_UBWC_4 in Stages A-B; computes 32x16 aligned tile bins and per-RT offsets.
 */

#include "pm4_a830/gmem_a830.h"
#include "pm4_a830/pm4_a830_regs_ext.h"

#include <cstring>

namespace {

static inline uint32_t align_up_u32(uint32_t v, uint32_t align) {
    return (v + align - 1u) & ~(align - 1u);
}

static inline uint32_t ceil_div_u32(uint32_t a, uint32_t b) {
    return (a + b - 1u) / b;
}

static uint32_t gmem_cpp_for_format(uint16_t fmt) {
    switch (fmt) {
        case NM_FMT_A8_UNORM:
        case NM_FMT_R8_UNORM:
        case NM_FMT_R8_UNORM_SRGB:
        case NM_FMT_R8_SNORM:
        case NM_FMT_R8_UINT:
        case NM_FMT_R8_SINT:
        case NM_FMT_STENCIL8:
            return 1u;
        case NM_FMT_R16_UNORM:
        case NM_FMT_R16_SNORM:
        case NM_FMT_R16_UINT:
        case NM_FMT_R16_SINT:
        case NM_FMT_R16_FLOAT:
        case NM_FMT_RG8_UNORM:
        case NM_FMT_RG8_UNORM_SRGB:
        case NM_FMT_RG8_SNORM:
        case NM_FMT_RG8_UINT:
        case NM_FMT_RG8_SINT:
        case NM_FMT_B5G6R5_UNORM:
        case NM_FMT_A1BGR5_UNORM:
        case NM_FMT_ABGR4_UNORM:
        case NM_FMT_BGR5A1_UNORM:
        case NM_FMT_DEPTH16_UNORM:
            return 2u;
        case NM_FMT_RGBA32_UINT:
        case NM_FMT_RGBA32_SINT:
        case NM_FMT_RGBA32_FLOAT:
            return 16u;
        case NM_FMT_RG32_UINT:
        case NM_FMT_RG32_SINT:
        case NM_FMT_RG32_FLOAT:
        case NM_FMT_RGBA16_UNORM:
        case NM_FMT_RGBA16_SNORM:
        case NM_FMT_RGBA16_UINT:
        case NM_FMT_RGBA16_SINT:
        case NM_FMT_RGBA16_FLOAT:
            return 8u;
        case NM_FMT_R32_UINT:
        case NM_FMT_R32_SINT:
        case NM_FMT_R32_FLOAT:
        case NM_FMT_RG16_UNORM:
        case NM_FMT_RG16_SNORM:
        case NM_FMT_RG16_UINT:
        case NM_FMT_RG16_SINT:
        case NM_FMT_RG16_FLOAT:
        case NM_FMT_RGBA8_UNORM:
        case NM_FMT_RGBA8_UNORM_SRGB:
        case NM_FMT_RGBA8_SNORM:
        case NM_FMT_RGBA8_UINT:
        case NM_FMT_RGBA8_SINT:
        case NM_FMT_BGRA8_UNORM:
        case NM_FMT_BGRA8_UNORM_SRGB:
        case NM_FMT_RGB10A2_UNORM:
        case NM_FMT_RGB10A2_UINT:
        case NM_FMT_BGR10A2_UNORM:
        case NM_FMT_RG11B10_FLOAT:
        case NM_FMT_RGB9E5_FLOAT:
        case NM_FMT_DEPTH32_FLOAT:
        case NM_FMT_DEPTH32_FLOAT_STENCIL8:
            return 4u;
        default:
            return 0u;
    }
}

static uint32_t gmem_budget_for_chip(uint32_t chip_id) {
    if (chip_id == NM_ADRENO750_CHIP_ID) return UINT32_C(0x002AC000);
    if (chip_id == NM_ADRENO740_CHIP_ID) return UINT32_C(0x002F4000);
    return NM_A830_GMEM_USABLE_BYTES;
}

} // namespace

extern "C" {

int nm_a830_gmem_blit_can_resolve(uint16_t pixel_format) {
    switch (pixel_format) {
        case NM_FMT_R8_UNORM:
        case NM_FMT_R8_UNORM_SRGB:
        case NM_FMT_R16_FLOAT:
        case NM_FMT_RG16_FLOAT:
        case NM_FMT_RGBA8_UNORM:
        case NM_FMT_RGBA8_UNORM_SRGB:
        case NM_FMT_BGRA8_UNORM:
        case NM_FMT_BGRA8_UNORM_SRGB:
        case NM_FMT_RGB10A2_UNORM:
        case NM_FMT_BGR10A2_UNORM:
        case NM_FMT_RG11B10_FLOAT:
        case NM_FMT_RGBA16_FLOAT:
            return 1;
        default:
            return 0;
    }
}

int nm_a830_gmem_color_store_uses_cp_blit(const NmRenderPassAttachmentDesc *att,
                                          uint32_t sample_count,
                                          uint32_t render_w,
                                          uint32_t render_h) {
    if (!att || (sample_count ? sample_count : 1u) != 1u || att->va == 0ULL) return 0;
    if (att->store_action != NM_STORE_ACTION_STORE) return 0;
    if (att->layout != NM_LAYOUT_LINEAR && att->layout != NM_LAYOUT_TILED_6_3) return 0;
    const uint32_t cpp = gmem_cpp_for_format(att->pixel_format);
    if (cpp == 0u) return 0;
    const uint32_t aligned_w = align_up_u32(render_w, NM_A830_GMEM_RESOLVE_ALIGN_W);
    const uint32_t aligned_h = align_up_u32(render_h, NM_A830_GMEM_RESOLVE_ALIGN_H);
    if (att->layout == NM_LAYOUT_LINEAR &&
        !(att->stride_bytes >= static_cast<uint64_t>(aligned_w) * cpp &&
          att->size_bytes >= static_cast<uint64_t>(att->stride_bytes) * aligned_h)) {
        return 1;
    }
    if (att->load_action == NM_LOAD_ACTION_LOAD) return 0;
    return ((aligned_w > render_w && att->width > render_w) ||
            (aligned_h > render_h && att->height > render_h)) ? 1 : 0;
}

NmEmitStatus nm_a830_plan_gmem_tiles(const NmRenderPassBeginPayload *rp,
                                     NmA830GmemTilePlan *out_plan) {
    return nm_a830_plan_gmem_tiles_mrt_for_chip_ex(
        PM4_A830_CHIP_ID, rp, nullptr, 0u, nullptr, out_plan);
}

NmEmitStatus nm_a830_plan_gmem_tiles_ex(const NmRenderPassBeginPayload *rp,
                                        const NmRenderPassAttachmentDesc *resolve_color0,
                                        NmA830GmemTilePlan *out_plan) {
    NmRenderPassAttachmentDesc res[8]{};
    uint32_t mask = 0u;
    if (resolve_color0 && rp && rp->color_count > 0u) {
        res[0] = *resolve_color0;
        mask = 1u;
    }
    return nm_a830_plan_gmem_tiles_mrt_for_chip_ex(
        PM4_A830_CHIP_ID, rp, mask ? res : nullptr, mask, nullptr, out_plan);
}

NmEmitStatus nm_a830_plan_gmem_tiles_mrt(const NmRenderPassBeginPayload *rp,
                                         const NmRenderPassAttachmentDesc *resolve_colors,
                                         uint32_t resolve_mask,
                                         NmA830GmemTilePlan *out_plan) {
    return nm_a830_plan_gmem_tiles_mrt_for_chip_ex(
        PM4_A830_CHIP_ID, rp, resolve_colors, resolve_mask, nullptr, out_plan);
}

NmEmitStatus nm_a830_plan_gmem_tiles_mrt_for_chip(uint32_t chip_id,
                                                  const NmRenderPassBeginPayload *rp,
                                                  const NmRenderPassAttachmentDesc *resolve_colors,
                                                  uint32_t resolve_mask,
                                                  NmA830GmemTilePlan *out_plan) {
    return nm_a830_plan_gmem_tiles_mrt_for_chip_ex(
        chip_id, rp, resolve_colors, resolve_mask, nullptr, out_plan);
}

NmEmitStatus nm_a830_plan_gmem_tiles_mrt_for_chip_ex(uint32_t chip_id,
                                                     const NmRenderPassBeginPayload *rp,
                                                     const NmRenderPassAttachmentDesc *resolve_colors,
                                                     uint32_t resolve_mask,
                                                     const NmRenderPassAttachmentDesc *sep_stencil,
                                                     NmA830GmemTilePlan *out_plan) {
    if (!rp || !out_plan || rp->render_width == 0u || rp->render_height == 0u || rp->color_count > 8u) {
        return NM_EMIT_ERR_INVALID_ARGUMENT;
    }
    const uint32_t samples = rp->sample_count ? rp->sample_count : 1u;
    if (samples != 1u && samples != 2u && samples != 4u) {
        return NM_EMIT_ERR_INVALID_ARGUMENT;
    }
    for (uint32_t i = 0u; i < rp->color_count; ++i) {
        if (rp->colors[i].pixel_format != NM_FMT_NONE &&
            rp->colors[i].layout == NM_LAYOUT_UBWC_4) {
            return NM_EMIT_ERR_UNSUPPORTED_FEATURE;
        }
        if ((resolve_mask & (1u << i)) != 0u && resolve_colors &&
            resolve_colors[i].layout == NM_LAYOUT_UBWC_4) {
            return NM_EMIT_ERR_UNSUPPORTED_FEATURE;
        }
    }
    if (rp->has_depth_stencil && rp->depth_stencil.layout == NM_LAYOUT_UBWC_4) {
        return NM_EMIT_ERR_UNSUPPORTED_FEATURE;
    }
    if (sep_stencil && sep_stencil->layout == NM_LAYOUT_UBWC_4) {
        return NM_EMIT_ERR_UNSUPPORTED_FEATURE;
    }

    std::memset(out_plan, 0, sizeof(*out_plan));
    out_plan->color_count = rp->color_count;
    out_plan->resolve_w_aligned = align_up_u32(rp->render_width, NM_A830_GMEM_RESOLVE_ALIGN_W);
    out_plan->resolve_h_aligned = align_up_u32(rp->render_height, NM_A830_GMEM_RESOLVE_ALIGN_H);

    uint32_t total_cpp = 0u;
    uint32_t color_eff_cpp[8]{};
    for (uint32_t i = 0u; i < rp->color_count; ++i) {
        if (rp->colors[i].pixel_format == NM_FMT_NONE) continue;
        const uint32_t c = gmem_cpp_for_format(rp->colors[i].pixel_format);
        if (c == 0u) return NM_EMIT_ERR_UNSUPPORTED_FEATURE;
        color_eff_cpp[i] = c * samples;
        out_plan->color_cpp[i] = color_eff_cpp[i];
        total_cpp += color_eff_cpp[i];
    }
    out_plan->color0_cpp = (rp->color_count > 0u) ? color_eff_cpp[0] : 0u;

    uint32_t depth_eff_cpp = 0u;
    uint32_t stencil_eff_cpp = 0u;
    if (rp->has_depth_stencil && rp->depth_stencil.pixel_format != NM_FMT_NONE) {
        const uint32_t dc = gmem_cpp_for_format(rp->depth_stencil.pixel_format);
        if (dc == 0u) return NM_EMIT_ERR_UNSUPPORTED_FEATURE;
        if (rp->depth_stencil.pixel_format == NM_FMT_STENCIL8) {
            stencil_eff_cpp = samples;
        } else {
            depth_eff_cpp = dc * samples;
            if (rp->depth_stencil.pixel_format == NM_FMT_DEPTH32_FLOAT_STENCIL8 || sep_stencil) {
                stencil_eff_cpp = samples;
            }
        }
    }
    out_plan->depth_cpp = depth_eff_cpp;
    total_cpp += depth_eff_cpp + stencil_eff_cpp;
    if (total_cpp == 0u) total_cpp = 4u;

    const uint32_t budget = gmem_budget_for_chip(chip_id);
    const uint32_t w_cap = align_up_u32(rp->render_width, NM_A830_GMEM_TILE_ALIGN_W);
    const uint32_t h_cap = align_up_u32(rp->render_height, NM_A830_GMEM_TILE_ALIGN_H);

    /* Choose largest 32x16-aligned tile fitting comfortably in usable GMEM (preferring square/wide tiles). */
    uint32_t bin_w = (w_cap < 512u) ? w_cap : 512u;
    uint32_t bin_h = (h_cap < 512u) ? h_cap : 512u;
    auto fits = [&](uint32_t w, uint32_t h, uint32_t *used_out) -> bool {
        uint64_t off = 0ULL;
        const uint64_t area = static_cast<uint64_t>(w) * h;
        for (uint32_t i = 0u; i < rp->color_count; ++i) {
            if (color_eff_cpp[i] == 0u) continue;
            off = align_up_u32(static_cast<uint32_t>(off), NM_A830_GMEM_OFFSET_ALIGN);
            off += area * color_eff_cpp[i];
        }
        if (depth_eff_cpp > 0u) {
            off = align_up_u32(static_cast<uint32_t>(off), NM_A830_GMEM_OFFSET_ALIGN);
            off += area * depth_eff_cpp;
        }
        if (stencil_eff_cpp > 0u) {
            off = align_up_u32(static_cast<uint32_t>(off), NM_A830_GMEM_OFFSET_ALIGN);
            off += area * stencil_eff_cpp;
        }
        if (used_out) *used_out = (off > UINT32_MAX) ? UINT32_MAX : static_cast<uint32_t>(off);
        return off <= budget;
    };

    uint32_t used = 0u;
    while (!fits(bin_w, bin_h, &used)) {
        if (bin_h > NM_A830_GMEM_TILE_ALIGN_H) {
            bin_h = (bin_h / 2u >= NM_A830_GMEM_TILE_ALIGN_H)
                ? align_up_u32(bin_h / 2u, NM_A830_GMEM_TILE_ALIGN_H)
                : NM_A830_GMEM_TILE_ALIGN_H;
        } else if (bin_w > NM_A830_GMEM_TILE_ALIGN_W) {
            bin_w = (bin_w / 2u >= NM_A830_GMEM_TILE_ALIGN_W)
                ? align_up_u32(bin_w / 2u, NM_A830_GMEM_TILE_ALIGN_W)
                : NM_A830_GMEM_TILE_ALIGN_W;
        } else {
            return NM_EMIT_ERR_OUT_OF_CAPACITY;
        }
    }

    uint32_t gmem_off = 0u;
    const uint32_t tile_area = bin_w * bin_h;
    for (uint32_t i = 0u; i < rp->color_count; ++i) {
        if (color_eff_cpp[i] == 0u) continue;
        gmem_off = align_up_u32(gmem_off, NM_A830_GMEM_OFFSET_ALIGN);
        out_plan->color_gmem_offset[i] = gmem_off;
        gmem_off += tile_area * color_eff_cpp[i];
    }
    out_plan->color0_gmem_offset = (rp->color_count > 0u) ? out_plan->color_gmem_offset[0] : 0u;
    if (depth_eff_cpp > 0u) {
        gmem_off = align_up_u32(gmem_off, NM_A830_GMEM_OFFSET_ALIGN);
        out_plan->depth_gmem_offset = gmem_off;
        gmem_off += tile_area * depth_eff_cpp;
    }
    if (stencil_eff_cpp > 0u) {
        gmem_off = align_up_u32(gmem_off, NM_A830_GMEM_OFFSET_ALIGN);
        out_plan->stencil_gmem_offset = gmem_off;
        gmem_off += tile_area * stencil_eff_cpp;
    }

    out_plan->bin_w = bin_w;
    out_plan->bin_h = bin_h;
    out_plan->tile_count_x = ceil_div_u32(rp->render_width, bin_w);
    out_plan->tile_count_y = ceil_div_u32(rp->render_height, bin_h);
    out_plan->total_tiles = out_plan->tile_count_x * out_plan->tile_count_y;
    out_plan->gmem_bytes_used = gmem_off;
    return NM_EMIT_OK;
}

/* --- Drop-in nm_a740_* C ABI aliases --- */
int nm_a740_gmem_blit_can_resolve(uint16_t pixel_format) {
    return nm_a830_gmem_blit_can_resolve(pixel_format);
}

int nm_a740_gmem_color_store_uses_cp_blit(const NmRenderPassAttachmentDesc *att,
                                          uint32_t sample_count,
                                          uint32_t render_w,
                                          uint32_t render_h) {
    return nm_a830_gmem_color_store_uses_cp_blit(att, sample_count, render_w, render_h);
}

NmEmitStatus nm_a740_plan_gmem_tiles(const NmRenderPassBeginPayload *rp,
                                     NmA740GmemTilePlan *out_plan) {
    return nm_a830_plan_gmem_tiles(rp, out_plan);
}

NmEmitStatus nm_a740_plan_gmem_tiles_ex(const NmRenderPassBeginPayload *rp,
                                        const NmRenderPassAttachmentDesc *resolve_color0,
                                        NmA740GmemTilePlan *out_plan) {
    return nm_a830_plan_gmem_tiles_ex(rp, resolve_color0, out_plan);
}

NmEmitStatus nm_a740_plan_gmem_tiles_mrt(const NmRenderPassBeginPayload *rp,
                                         const NmRenderPassAttachmentDesc *resolve_colors,
                                         uint32_t resolve_mask,
                                         NmA740GmemTilePlan *out_plan) {
    return nm_a830_plan_gmem_tiles_mrt(rp, resolve_colors, resolve_mask, out_plan);
}

NmEmitStatus nm_a740_plan_gmem_tiles_mrt_for_chip(uint32_t chip_id,
                                                  const NmRenderPassBeginPayload *rp,
                                                  const NmRenderPassAttachmentDesc *resolve_colors,
                                                  uint32_t resolve_mask,
                                                  NmA740GmemTilePlan *out_plan) {
    return nm_a830_plan_gmem_tiles_mrt_for_chip(chip_id, rp, resolve_colors, resolve_mask, out_plan);
}

NmEmitStatus nm_a740_plan_gmem_tiles_mrt_for_chip_ex(uint32_t chip_id,
                                                     const NmRenderPassBeginPayload *rp,
                                                     const NmRenderPassAttachmentDesc *resolve_colors,
                                                     uint32_t resolve_mask,
                                                     const NmRenderPassAttachmentDesc *sep_stencil,
                                                     NmA740GmemTilePlan *out_plan) {
    return nm_a830_plan_gmem_tiles_mrt_for_chip_ex(
        chip_id, rp, resolve_colors, resolve_mask, sep_stencil, out_plan);
}

} // extern "C"
