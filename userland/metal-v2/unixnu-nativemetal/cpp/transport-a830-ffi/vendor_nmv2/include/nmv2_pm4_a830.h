/* SPDX-License-Identifier: MIT */
/*
 * nmv2_pm4_a830.h — Direct Adreno 830 (Gen8, 0x44050001) PM4 packet
 * encoder, AdrenoPM4Type4/Type7 odd-parity framing & validator, and
 * render pass / draw / 2D blit emitters built directly on nmv2_contract.h.
 */

#ifndef NMV2_PM4_A830_H
#define NMV2_PM4_A830_H

#include "nmv2_contract.h"
#include "nmv2_a830_regs.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Optional surface flags stored in nmv2_surface_desc_t.flags */
#define NMV2_SURFACE_FLAG_UBWC   (1u << 0)

/* Mesa compiler/shader_enums.h slot IDs stored in nmv2_ir3_io_reg_t.slot */
#define NMV2_IR3_VERT_ATTRIB_GENERIC0       15u
#define NMV2_IR3_VARYING_SLOT_POS           0u
#define NMV2_IR3_VARYING_SLOT_PSIZ          12u
#define NMV2_IR3_VARYING_SLOT_VAR0          32u
#define NMV2_IR3_FRAG_RESULT_DEPTH          0u
#define NMV2_IR3_FRAG_RESULT_STENCIL        1u
#define NMV2_IR3_FRAG_RESULT_COLOR          2u
#define NMV2_IR3_FRAG_RESULT_SAMPLE_MASK    3u
#define NMV2_IR3_FRAG_RESULT_DATA0          4u
#define NMV2_IR3_SYSVAL_VERTEX_ID           9u
#define NMV2_IR3_SYSVAL_INSTANCE_ID         10u
#define NMV2_IR3_SYSVAL_INSTANCE_INDEX      11u
#define NMV2_IR3_SYSVAL_VERTEX_ID_ZERO_BASE 12u
#define NMV2_IR3_SYSVAL_BASE_VERTEX         13u
#define NMV2_IR3_SYSVAL_FIRST_VERTEX        14u
#define NMV2_IR3_SYSVAL_BASE_INSTANCE       16u
#define NMV2_IR3_SYSVAL_FRAG_COORD                   19u
#define NMV2_IR3_SYSVAL_FRONT_FACE                   27u
#define NMV2_IR3_SYSVAL_SAMPLE_ID                    29u
#define NMV2_IR3_SYSVAL_SAMPLE_MASK_IN               32u
#define NMV2_IR3_SYSVAL_LOCAL_INVOCATION_ID 42u
#define NMV2_IR3_SYSVAL_LOCAL_INVOCATION_INDEX 43u
#define NMV2_IR3_SYSVAL_WORKGROUP_ID        47u
#define NMV2_IR3_SYSVAL_BARYCENTRIC_PERSP_PIXEL      59u
#define NMV2_IR3_SYSVAL_BARYCENTRIC_PERSP_SAMPLE     60u
#define NMV2_IR3_SYSVAL_BARYCENTRIC_PERSP_CENTROID   61u
#define NMV2_IR3_SYSVAL_BARYCENTRIC_PERSP_CENTER_RHW 62u
#define NMV2_IR3_SYSVAL_BARYCENTRIC_LINEAR_PIXEL     63u
#define NMV2_IR3_SYSVAL_BARYCENTRIC_LINEAR_CENTROID  64u
#define NMV2_IR3_SYSVAL_BARYCENTRIC_LINEAR_SAMPLE    65u
#define NMV2_IR3_SYSVAL_FRAG_SHADING_RATE            90u

/* Surface format mapping result for RB / SP / TPL1 / A2D programming */
typedef struct nmv2_a830_format_info {
    enum nmv2_a6xx_format fmt;
    enum nmv2_a3xx_color_swap swap;
    enum nmv2_a6xx_2d_ifmt r2d_ifmt;
    enum nmv2_a6xx_sp_a2d_ifmt_type a2d_out_type;
    uint32_t bpp;
    bool is_srgb;
    bool is_float;
    bool is_depth;
} nmv2_a830_format_info_t;

/* Embedded MIT AdrenoPM4 packet decoder plan */
typedef struct nmv2_pm4_packet_info {
    bool is_type7;
    uint32_t header;
    uint32_t reg_or_opcode;
    uint32_t payload_words;
    uint32_t total_words;
} nmv2_pm4_packet_info_t;

/* Odd-parity Type-4 / Type-7 header encoders and structural packet plan */
bool nmv2_pm4_type4_header(uint32_t reg, uint32_t count, uint32_t *out_header);
bool nmv2_pm4_type7_header(uint32_t opcode, uint32_t count, uint32_t *out_header);
bool nmv2_pm4_plan(const uint32_t *words, size_t word_count, nmv2_pm4_packet_info_t *out_info);

/* Clean MIT AdrenoPM4 compat aliases unless caller provides Kits/AdrenoPM4 */
#ifndef NMV2_PM4_NO_ADRENO_ALIASES
#ifndef ADRENO_PM4_H
typedef struct AdrenoPM4PacketInfo {
    bool is_type7;
    uint32_t header;
    uint32_t reg_or_opcode;
    uint32_t payload_words;
    uint32_t total_words;
} AdrenoPM4PacketInfo;

static inline bool AdrenoPM4Type4(uint32_t reg, uint32_t count, uint32_t *header) {
    return nmv2_pm4_type4_header(reg, count, header);
}

static inline bool AdrenoPM4Type7(uint32_t opcode, uint32_t count, uint32_t *header) {
    return nmv2_pm4_type7_header(opcode, count, header);
}

static inline bool AdrenoPM4Plan(const uint32_t *words, size_t word_count, AdrenoPM4PacketInfo *info) {
    nmv2_pm4_packet_info_t tmp;
    if (!nmv2_pm4_plan(words, word_count, &tmp)) {
        return false;
    }
    if (info) {
        info->is_type7 = tmp.is_type7;
        info->header = tmp.header;
        info->reg_or_opcode = tmp.reg_or_opcode;
        info->payload_words = tmp.payload_words;
        info->total_words = tmp.total_words;
    }
    return true;
}
#endif /* ADRENO_PM4_H */
#endif /* NMV2_PM4_NO_ADRENO_ALIASES */

/* Pixel format mapping helper */
nmv2_status_t nmv2_a830_map_pixel_format(uint32_t pixel_format, nmv2_a830_format_info_t *out_info);

/* PM4 stream lifecycle & core packet emission */
nmv2_status_t nmv2_pm4_init(nmv2_pm4_stream_t *stream,
                            uint32_t *words,
                            uint32_t word_capacity,
                            const nmv2_bo_t *bo,
                            uint64_t iova);

nmv2_status_t nmv2_pm4_emit_pkt4(nmv2_pm4_stream_t *stream,
                                 uint32_t reg,
                                 const uint32_t *values,
                                 uint32_t count);

nmv2_status_t nmv2_pm4_emit_reg(nmv2_pm4_stream_t *stream,
                                uint32_t reg,
                                uint32_t value);

nmv2_status_t nmv2_pm4_emit_reg64(nmv2_pm4_stream_t *stream,
                                  uint32_t reg_lo,
                                  uint64_t value);

nmv2_status_t nmv2_pm4_emit_pkt7(nmv2_pm4_stream_t *stream,
                                 uint32_t opcode,
                                 const uint32_t *payload,
                                 uint32_t count);

nmv2_status_t nmv2_pm4_validate(const uint32_t *words,
                                uint32_t word_count,
                                uint32_t *out_packet_count);

/* A830 high-level GPU state & command encoders */
nmv2_status_t nmv2_pm4_emit_preamble_a830(nmv2_pm4_stream_t *stream,
                                          uint64_t border_color_iova,
                                          uint64_t tess_iova);

nmv2_status_t nmv2_pm4_emit_gmem_sysmem_barrier(nmv2_pm4_stream_t *stream,
                                                bool to_gmem,
                                                bool flush_color,
                                                bool flush_depth,
                                                bool flush_uche);

nmv2_status_t nmv2_pm4_emit_clear_2d(nmv2_pm4_stream_t *stream,
                                     const nmv2_surface_desc_t *surface,
                                     const nmv2_rect_t *rect,
                                     const float clear_color[4]);

nmv2_status_t nmv2_pm4_emit_render_pass_begin(nmv2_pm4_stream_t *stream,
                                              const nmv2_render_pass_desc_t *desc);

nmv2_status_t nmv2_pm4_emit_render_pass_end(nmv2_pm4_stream_t *stream,
                                            const nmv2_render_pass_desc_t *desc);

nmv2_status_t nmv2_pm4_emit_draw(nmv2_pm4_stream_t *stream,
                                 const nmv2_draw_desc_t *draw);

nmv2_status_t nmv2_pm4_emit_blit_2d(nmv2_pm4_stream_t *stream,
                                    const nmv2_blit_desc_t *blit);

nmv2_status_t nmv2_pm4_pack_tex_desc_a830(const nmv2_surface_desc_t *surf,
                                           uint32_t out_dw[NMV2_A830_TEX_DESC_DWORDS]);

nmv2_status_t nmv2_pm4_pack_samp_desc_a830(const nmv2_sampler_desc_t *samp,
                                            uint32_t out_dw[NMV2_A830_SAMP_DESC_DWORDS]);

nmv2_status_t nmv2_pm4_emit_blit_2d_surfaces(nmv2_pm4_stream_t *stream,
                                             const nmv2_surface_desc_t *src,
                                             const nmv2_rect_t *src_rect,
                                             const nmv2_surface_desc_t *dst,
                                             const nmv2_rect_t *dst_rect,
                                             bool linear_filter);

/* M3 GMEM binning planner & planned render-pass / per-tile emission.
 * active_bin_x0..x1 / y0..y1 are half-open bin indices [x0, x1) x [y0, y1).
 * Usable GMEM attachment budget is capped at NMV2_A830_GMEM_DEPTH_CCU_OFFSET (0x9CC000).
 * Sysmem fallback reasons: 0 = GMEM active, 1 = GMEM not requested, 2 = exceeds usable GMEM. */
nmv2_status_t nmv2_pm4_plan_gmem_pass(const nmv2_render_pass_desc_t *desc,
                                      nmv2_gmem_plan_t *out_plan);

nmv2_status_t nmv2_pm4_emit_render_pass_begin_planned(nmv2_pm4_stream_t *stream,
                                                      const nmv2_render_pass_desc_t *desc,
                                                      const nmv2_gmem_plan_t *plan);

nmv2_status_t nmv2_pm4_emit_render_pass_end_planned(nmv2_pm4_stream_t *stream,
                                                    const nmv2_render_pass_desc_t *desc,
                                                    const nmv2_gmem_plan_t *plan);

nmv2_status_t nmv2_pm4_emit_gmem_tile_begin(nmv2_pm4_stream_t *stream,
                                            const nmv2_render_pass_desc_t *desc,
                                            const nmv2_gmem_plan_t *plan,
                                            uint32_t tile_x,
                                            uint32_t tile_y);

nmv2_status_t nmv2_pm4_emit_gmem_tile_end(nmv2_pm4_stream_t *stream,
                                          const nmv2_render_pass_desc_t *desc,
                                          const nmv2_gmem_plan_t *plan,
                                          uint32_t tile_x,
                                          uint32_t tile_y);

nmv2_status_t nmv2_pm4_emit_compute_dispatch(nmv2_pm4_stream_t *stream,
                                             const nmv2_compute_dispatch_desc_t *disp);

#ifdef __cplusplus
}
#endif

#endif /* NMV2_PM4_A830_H */
