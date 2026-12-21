// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * nmv2_device_caps.c — Stage C C.1 Device Capability Profile implementation.
 *
 * Spec: docs/handoff/reviews/AGX-SPEC-StageC-Wave1.md §1.2/§1.3 (agy 4 Carbon
 * finalized). Pure C, no Foundation/Metal dependency (§0.2 host-testable).
 * All values traced to spec §1.3 and upstream
 * reference/UniXNU-NativeMetal/objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm
 * (L31028-31135 limits/features, L30942-30953 feature sets, L31351-31377
 * families). Reference-only alignment; no GPL code copied.
 */
#include "nmv2_device_caps.h"

/* ---- A. GPU family support (spec §1.3 A) ---- */
bool nmv2_caps_supports_family(uint64_t gpu_family, bool enable_metal3)
{
    switch (gpu_family) {
    case 3001: /* MTLGPUFamilyCommon1 */
    case 3002: /* MTLGPUFamilyCommon2 */
    case 3003: /* MTLGPUFamilyCommon3 */
    case 2001: /* MTLGPUFamilyMac1 (numeric compare: no deprecated symbol) */
    case 2002: /* MTLGPUFamilyMac2 */
        return true;
    case 5001: /* MTLGPUFamilyMetal3 */
        return enable_metal3;
    default:
        /* Apple1..9 (1001..1009) and every unknown family: honest NO.
         * Adreno 830 has no Apple TBDR imageblock / tile-shader hardware
         * (spec §1.1 bug fix; upstream L31374-31376). */
        return false;
    }
}

/* ---- B. Feature set support (spec §1.3 B) ---- */
bool nmv2_caps_supports_feature_set(uint64_t feature_set, bool ios_sets_enabled)
{
    if (feature_set >= 10000 && feature_set <= 10005) {
        return true; /* macOS_GPUFamily1_v1..v4, macOS_GPUFamily2_v1,
                        macOS_ReadWriteTextureTier2 */
    }
    if (ios_sets_enabled &&
        (feature_set <= 10 || (feature_set >= 12 && feature_set <= 14))) {
        return true; /* iOS/Catalyst 0..10, 12..14; 11/15/16 strictly
                        excluded (tile shader / imageblock families) */
    }
    return false;
}

/* ---- C. Feature switches (spec §1.3 C) ---- */
void nmv2_caps_get_features(nmv2_caps_features_t *out)
{
    if (!out) {
        return;
    }
    /* Stage C macro gates (C.1 defaults: FB_FETCH/XR10/COMPARE/FAST_BORDER=0) */
    out->programmable_blending = (NMV2_CAPS_HAS_FB_FETCH != 0);
    out->framebuffer_read = (NMV2_CAPS_HAS_FB_FETCH != 0);
    out->extended_xr10 = (NMV2_CAPS_HAS_XR10 != 0);
    out->sampler_compare = (NMV2_CAPS_HAS_SAMPLER_COMPARE != 0);
    out->black_or_white_border = (NMV2_CAPS_HAS_FAST_BORDER != 0);
    /* Locked / honest reports (all NO) */
    out->memoryless_render_targets = false;
    out->mesh_shaders = false;
    out->tile_shaders = false;
    out->image_blocks = false;
    out->raster_order_groups = false;
    out->pull_model_interpolation = false;
    out->dynamic_libraries = false;
    out->render_dynamic_libraries = false;
    out->raytracing = false;
    out->raytracing_from_render = false;
    out->function_pointers = false;
    out->function_pointers_from_render = false;
    out->primitive_motion_blur = false;
    out->bufferless_client_storage_texture = false;
    /* YES group */
    out->barycentric_coords = true;
    out->shader_barycentric_coordinates = true;
    out->float32_filtering = true;
    out->msaa32 = true;
    out->query_texture_lod = true;
    out->bc_texture_compression = true;
    out->placement_heaps = true;
    out->resource_heaps = true;
    out->shared_storage_heap_resources = true;
    out->shared_storage_textures = true;
    out->render_to_linear_textures = true;
    out->linear_texture_from_shared_buffer = true;
    out->linear_texture_2d_array = true;
    out->linear_2d_tex_array_spi = true;
    out->texture_swizzle = true;
    out->srgb_writes = true;
    out->bgr10a2 = true;
    out->extended_yuv_formats = true;
    out->non_uniform_threadgroup_size = true;
    out->base_vertex_instance_drawing = true;
    out->indirect_draw_and_dispatch = true;
    out->depth_clip_mode = true;
    out->read_write_buffer_arguments = true;
}

/* ASTC env gate (spec §1.3 C; upstream L31091-31098) */
bool nmv2_caps_astc_supported(bool disable_astc_env)
{
    return !disable_astc_env;
}

/* ---- D. Hardware limits (spec §1.3 D; upstream L31028-31068) ---- */
void nmv2_caps_get_limits(nmv2_caps_limits_t *out)
{
    if (!out) {
        return;
    }
    out->max_color_attachments = 8;
    out->max_framebuffer_storage_bits = 512;
    out->max_vertex_buffers = 31;
    out->max_fragment_buffers = 31;
    out->max_compute_buffers = 31;
    out->max_constant_buffer_arguments = 31;
    out->max_vertex_textures = 16;
    out->max_fragment_textures = 16;
    out->max_compute_textures = 16;
    out->max_vertex_samplers = 16;
    out->max_fragment_samplers = 16;
    out->max_compute_samplers = 16;
    out->max_vertex_inline_data_size = 4096;
    out->max_fragment_inline_data_size = 4096;
    out->max_compute_inline_data_size = 4096;
    out->max_vertex_attributes = 31; /* kNMV2MaxVertexAttrs */
    out->max_interpolants = 32;
    out->max_interpolated_components = 128;
    out->max_viewport_count = 16;
    out->max_custom_sample_positions = 0;
    out->max_texture_width_1d = 16384;
    out->max_texture_width_2d = 16384;
    out->max_texture_height_2d = 16384;
    out->max_texture_dimension_cube = 16384;
    out->max_texture_width_3d = 2048;
    out->max_texture_height_3d = 2048;
    out->max_texture_depth_3d = 2048;
    out->max_texture_layers = 2048;
    out->max_texture_buffer_width = 65536;
    out->max_total_compute_threads_per_threadgroup = 1024;
    out->max_compute_threadgroup_memory = 32768;
    out->max_compute_threadgroup_memory_alignment_bytes = 16;
    out->max_function_constant_indices = 65536;
    out->max_vertex_amplification_count = 1;
    out->max_vertex_amplification_factor = 1;
    out->max_tessellation_factor = 0;
    out->max_line_width = 1.0f;
    out->max_point_size = 511.0f;
    out->command_queue_limit = 64;
}
