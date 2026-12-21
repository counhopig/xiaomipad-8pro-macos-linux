// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * nmv2_device_caps.h — Stage C C.1 Device Capability Profile (pure-C isolation layer).
 *
 * Spec: docs/handoff/reviews/AGX-SPEC-StageC-Wave1.md §1.2/§1.3 (agy 4 Carbon
 * finalized). Zero Apple Foundation/Metal SDK dependency — 100% host-testable
 * (§0.2). NMV2Device.mm is a thin forwarding wrapper only (§1.2): every
 * capability decision and hardware limit value lives here as the single
 * source of truth.
 */
#ifndef NMV2_DEVICE_CAPS_H
#define NMV2_DEVICE_CAPS_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Stage C staging gates (spec §1.3 C) ----
 * C.1 defaults: FB_FETCH=0 (iron rule: supportsProgrammableBlending /
 * isFramebufferReadSupported stay NO until C.3 lands), XR10=0,
 * SAMPLER_COMPARE=0, FAST_BORDER=0. The C.2 merge flips
 * NMV2_CAPS_HAS_SAMPLER_COMPARE / NMV2_CAPS_HAS_FAST_BORDER to 1. */
#ifndef NMV2_CAPS_HAS_FB_FETCH
#define NMV2_CAPS_HAS_FB_FETCH 1
#endif
#ifndef NMV2_CAPS_HAS_XR10
#define NMV2_CAPS_HAS_XR10 0
#endif
#ifndef NMV2_CAPS_HAS_SAMPLER_COMPARE
#define NMV2_CAPS_HAS_SAMPLER_COMPARE 1
#endif
#ifndef NMV2_CAPS_HAS_FAST_BORDER
#define NMV2_CAPS_HAS_FAST_BORDER 1
#endif

/* ---- A. GPU family support (spec §1.3 A) ----
 * Numeric MTLGPUFamily values: Common1=3001, Common2=3002, Common3=3003,
 * Mac1=2001, Mac2=2002, Metal3=5001, Apple1..9=1001..1009. Comparisons are
 * numeric so no deprecated (Mac1) or SDK-gated (Metal3) enum symbol is
 * referenced by the wrapper. enable_metal3 is computed by the wrapper from
 * NM_V2_DISABLE_METAL3_FAMILY / NM_V2_ENABLE_METAL3_FAMILY (spec §1.3 A;
 * upstream NativeAdrenoMetalV2.mm L31362-31373). */
bool nmv2_caps_supports_family(uint64_t gpu_family, bool enable_metal3);

/* ---- B. Feature set support (spec §1.3 B) ----
 * macOS sets 10000..10005 (macOS_GPUFamily1_v1..v4, macOS_GPUFamily2_v1,
 * macOS_ReadWriteTextureTier2) are always YES. iOS/Catalyst sets 0..16 are
 * admitted only when ios_sets_enabled AND (fs <= 10 || (12 <= fs <= 14)) —
 * strictly excluding 11/15/16 (Apple tile shader / imageblock families).
 * Upstream NativeAdrenoMetalV2.mm L30942-30953. */
bool nmv2_caps_supports_feature_set(uint64_t feature_set, bool ios_sets_enabled);

/* ---- C. Feature switches (spec §1.3 C; upstream L31069-31135) ---- */
typedef struct nmv2_caps_features {
    /* Stage C gates (macro-controlled) */
    bool programmable_blending;          /* = NMV2_CAPS_HAS_FB_FETCH, locked NO in C.1 */
    bool framebuffer_read;               /* = NMV2_CAPS_HAS_FB_FETCH, locked NO in C.1 */
    bool extended_xr10;                  /* = NMV2_CAPS_HAS_XR10 */
    bool sampler_compare;                /* = NMV2_CAPS_HAS_SAMPLER_COMPARE, YES after C.2 */
    bool black_or_white_border;          /* = NMV2_CAPS_HAS_FAST_BORDER, YES after C.2 */
    /* Locked / honest reports (all NO) */
    bool memoryless_render_targets;      /* locked NO (spec §1.3 C; upstream L31113) */
    bool mesh_shaders;
    bool tile_shaders;
    bool image_blocks;
    bool raster_order_groups;            /* L31073 */
    bool pull_model_interpolation;       /* L31076 */
    bool dynamic_libraries;              /* L31077 */
    bool render_dynamic_libraries;       /* L31078 */
    bool raytracing;                     /* L31079 */
    bool raytracing_from_render;         /* L31080 */
    bool function_pointers;              /* L31081 */
    bool function_pointers_from_render;  /* L31082 */
    bool primitive_motion_blur;          /* L31083 */
    bool bufferless_client_storage_texture; /* L31120 */
    /* YES group */
    bool barycentric_coords;             /* L31074 areBarycentricCoordsSupported */
    bool shader_barycentric_coordinates; /* L31075 */
    bool float32_filtering;              /* L31084 supports32BitFloatFiltering + isFloat32FilteringSupported */
    bool msaa32;                         /* L31086 supports32BitMSAA + isMsaa32bSupported */
    bool query_texture_lod;              /* L31088 */
    bool bc_texture_compression;         /* L31089-31090 */
    bool placement_heaps;                /* L31114-31115 supportsPlacementHeaps + isPlacementHeapSupported */
    bool resource_heaps;                 /* L31116 */
    bool shared_storage_heap_resources;  /* L31117 */
    bool shared_storage_textures;        /* L31118 */
    bool render_to_linear_textures;      /* L31119 */
    bool linear_texture_from_shared_buffer; /* L31121 */
    bool linear_texture_2d_array;        /* L31122 */
    bool linear_2d_tex_array_spi;        /* L31123 supports2DLinearTexArraySPI */
    bool texture_swizzle;                /* L31124 */
    bool srgb_writes;                    /* L31125 */
    bool bgr10a2;                        /* L31126 */
    bool extended_yuv_formats;           /* L31128 */
    bool non_uniform_threadgroup_size;   /* L31129 */
    bool base_vertex_instance_drawing;   /* L31130 */
    bool indirect_draw_and_dispatch;     /* L31131 */
    bool depth_clip_mode;                /* L31132 */
    bool read_write_buffer_arguments;    /* L31135 */
} nmv2_caps_features_t;

void nmv2_caps_get_features(nmv2_caps_features_t *out);

/* ASTC env-gated (spec §1.3 C; upstream L31091-31098): wrapper passes
 * disable_astc_env = (NATIVE_METAL_DISABLE_ASTC non-empty && != "0"). */
bool nmv2_caps_astc_supported(bool disable_astc_env);

/* Tier constants (spec §1.3 C): MTLReadWriteTextureTier2 == 2,
 * MTLArgumentBuffersTier2 == 1. */
#define NMV2_CAPS_READ_WRITE_TEXTURE_TIER 2u
#define NMV2_CAPS_ARGUMENT_BUFFERS_TIER   1u

/* ---- D. Hardware limits (spec §1.3 D; upstream L31028-31068) ---- */
typedef struct nmv2_caps_limits {
    uint32_t max_color_attachments;           /* 8 */
    uint32_t max_framebuffer_storage_bits;    /* 512 (fix: NMV2Device.mm:1108 had 1024) */
    uint32_t max_vertex_buffers;              /* 31 */
    uint32_t max_fragment_buffers;            /* 31 */
    uint32_t max_compute_buffers;             /* 31 */
    uint32_t max_constant_buffer_arguments;   /* 31 */
    uint32_t max_vertex_textures;             /* 16 (fix: was 128) */
    uint32_t max_fragment_textures;           /* 16 (fix: was 128) */
    uint32_t max_compute_textures;            /* 16 (fix: was 128) */
    uint32_t max_vertex_samplers;             /* 16 */
    uint32_t max_fragment_samplers;           /* 16 */
    uint32_t max_compute_samplers;            /* 16 */
    uint32_t max_vertex_inline_data_size;     /* 4096 */
    uint32_t max_fragment_inline_data_size;   /* 4096 */
    uint32_t max_compute_inline_data_size;    /* 4096 */
    uint32_t max_vertex_attributes;           /* 31 (kNMV2MaxVertexAttrs) */
    uint32_t max_interpolants;                /* 32 */
    uint32_t max_interpolated_components;     /* 128 (fix: was 124) */
    uint32_t max_viewport_count;              /* 16 */
    uint32_t max_custom_sample_positions;     /* 0 (fix: was 8; spec §1.3 D explicit) */
    uint32_t max_texture_width_1d;            /* 16384 */
    uint32_t max_texture_width_2d;            /* 16384 */
    uint32_t max_texture_height_2d;           /* 16384 */
    uint32_t max_texture_dimension_cube;      /* 16384 */
    uint32_t max_texture_width_3d;            /* 2048 */
    uint32_t max_texture_height_3d;           /* 2048 */
    uint32_t max_texture_depth_3d;            /* 2048 */
    uint32_t max_texture_layers;              /* 2048 */
    uint32_t max_texture_buffer_width;        /* 65536 */
    uint32_t max_total_compute_threads_per_threadgroup; /* 1024 */
    uint32_t max_compute_threadgroup_memory;  /* 32768 (added: missing in NMV2Device.mm) */
    uint32_t max_compute_threadgroup_memory_alignment_bytes; /* 16 */
    uint32_t max_function_constant_indices;   /* 65536 */
    uint32_t max_vertex_amplification_count;  /* 1 (added: missing in NMV2Device.mm) */
    uint32_t max_vertex_amplification_factor; /* 1 */
    uint32_t max_tessellation_factor;         /* 0 (fix: was 64) */
    float    max_line_width;                  /* 1.0f (fix: was 16.0f) */
    float    max_point_size;                  /* 511.0f */
    uint32_t command_queue_limit;             /* 64 (added: missing in NMV2Device.mm) */
} nmv2_caps_limits_t;

void nmv2_caps_get_limits(nmv2_caps_limits_t *out);

#ifdef __cplusplus
}
#endif

#endif /* NMV2_DEVICE_CAPS_H */
