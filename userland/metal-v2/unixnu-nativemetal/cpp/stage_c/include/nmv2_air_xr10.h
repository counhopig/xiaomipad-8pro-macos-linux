// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * nmv2_air_xr10.h — Stage C C.4 XR10 affine encode/decode + format
 * classification core (pure C).
 *
 * Spec: docs/handoff/reviews/AGX-SPEC-StageC-Wave1.md §3.1-§3.4 (agy 4 Carbon
 * finalized). Zero Foundation/Metal/NIR dependency — 100% host-testable.
 * Hardware FMT6 values verified against the authoritative Mesa register XML
 * reference/.../adreno/a6xx_enums.xml (FMT6_10_10_10_2_UNORM=0x36,
 * FMT6_16_16_16_16_UNORM=0x60) and FORMATS.md bit layouts. Upstream
 * Snapintosh-air2ir3 translator.cpp:30-40 / translator_rt.cpp:139-154 are
 * reference-only (no GPL copied).
 */
#ifndef NMV2_AIR_XR10_H
#define NMV2_AIR_XR10_H

#include "nmv2_contract.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- §3.1 hardware FMT6 values (source: mesa a6xx_enums.xml L52/L79) ----
 * The local pm4 nmv2_a6xx_format enum carries only the UNORM_DEST (0x37) and
 * FLOAT (0x62) variants; the two UNORM variants needed here are defined
 * self-contained so the mapping is host-testable without touching the pm4
 * hardware header (REPORT.md §5). */
#define NMV2_XR10_FMT6_10_10_10_2_UNORM  0x36u /* 54: B10G10R10A2 view (554) */
#define NMV2_XR10_FMT6_16_16_16_16_UNORM 0x60u /* 96: R16G16B16A16 view (552) */

/* Memory channel-order descriptor (FORMATS.md L36-37): both XR formats store
 * channels in B,G,R,A memory order; alpha is slot 3. */
#define NMV2_XR10_CH_B 0u
#define NMV2_XR10_CH_G 1u
#define NMV2_XR10_CH_R 2u
#define NMV2_XR10_CH_A 3u

/* ---- §3.1 hardware format mapping (host-testable table) ---- */
typedef struct nmv2_xr10_hw_format {
    uint32_t fmt6;              /* NMV2_XR10_FMT6_* (0 for Class 5) */
    uint32_t bpp;               /* bytes per pixel: 4 (554) / 8 (552) */
    uint8_t  channel_order[4];  /* memory slot -> channel (B,G,R,A) */
    bool     valid;             /* false => Class 5 (shadow blit, no direct map) */
    bool     is_class5;         /* 553/555 sRGB XR */
} nmv2_xr10_hw_format_t;

nmv2_status_t nmv2_xr10_hw_format(nmv2_pixel_format_t fmt,
                                  nmv2_xr10_hw_format_t *out);

/* ---- §3.2 classification ---- */
nmv2_xr_class_t nmv2_xr10_classify(nmv2_pixel_format_t fmt);

/* ---- §3.3.1 affine constants ----
 * Class 1 (554): k=510/1023, c=384/1023.
 * Class 2 (552): k=510*64/65535, c=384*64/65535. */
typedef struct nmv2_xr10_affine {
    double k;
    double c;
} nmv2_xr10_affine_t;
nmv2_xr10_affine_t nmv2_xr10_affine_params(nmv2_xr_class_t cls);

/* ---- §3.3.2 decode on sample: v = (u - c) / k ----
 * u[4]/v[4] in memory channel order {B,G,R,A}; alpha = index 3.
 * Class 1 (554): alpha forced to 1.0f after decode (554 has no alpha).
 * Class 5 / native: NMV2_ERR_UNSUPPORTED / NMV2_ERR_INVALID_ARG. */
nmv2_status_t nmv2_xr10_decode(nmv2_xr_class_t cls, const float u[4],
                               float v[4]);

/* ---- §3.3.3 encode on write ----
 * n = round_even(clamp(v*510+384, 0, 1023)); u-domain per class.
 * Class 1 (554): u=n/1023; alpha writes 1.0f + *alpha_write_mask_clear=true
 *   (RB clears the A write mask; 554 stores no alpha).
 * Class 2 (552): u=n*64/65535; alpha nir_fsat-clamped to [0,1] BEFORE encode
 *   (*alpha_fsat_applied=true; prevents ~102-code error, translator_rt.cpp:139).
 * Class 5: NMV2_ERR_UNSUPPORTED (shadow blit). Native: NMV2_ERR_INVALID_ARG. */
nmv2_status_t nmv2_xr10_encode(nmv2_xr_class_t cls, const float v[4],
                               uint32_t out_code[4], float out_u[4],
                               bool *alpha_write_mask_clear,
                               bool *alpha_fsat_applied);

/* ---- §3.3.2 clamp_to_zero border: u-domain (c,c,c,c) ----
 * (otherwise a black border decodes to -384/510 = -0.752941). */
void nmv2_xr10_clamp_to_zero_border(nmv2_xr_class_t cls, float border[4]);

/* ---- §3.4.5 / §3.1 Class 5 NIR lowering gate ----
 * 553/555 (Class 5) -> NMV2_ERR_UNSUPPORTED (RGBA16Float shadow + conversion
 * blit). 552/554 -> NMV2_OK (affine lowering supported; actual NIR emission
 * is a 204/Mesa task — this is the gate). Native -> NMV2_ERR_INVALID_ARG. */
nmv2_status_t nmv2_xr10_nir_lower_gate(nmv2_pixel_format_t fmt);

#ifdef __cplusplus
}
#endif

#endif /* NMV2_AIR_XR10_H */
