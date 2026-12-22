// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * nmv2_air_xr10.c — Stage C C.4 XR10 affine encode/decode core (pure C).
 * Spec: docs/handoff/reviews/AGX-SPEC-StageC-Wave1.md §3.1-§3.4. Formulas
 * per §3.3 (aligned with air2ir3 translator.cpp:30-40 / translator_rt.cpp:
 * 139-154 and FORMATS.md L34-47; reference-only, no GPL copied).
 */
#include "nmv2_air_xr10.h"

#include <math.h>
#include <string.h>

/* round-half-to-even of a value already clamped to [0, 1023] (§3.3.3
 * "round_even"). Explicit tie-to-even, independent of the FP rounding mode. */
static uint32_t nmv2_xr10_round_even(double x)
{
    if (x <= 0.0) {
        return 0u;
    }
    if (x >= 1023.0) {
        return 1023u;
    }
    const double fl = floor(x);
    const double diff = x - fl;
    double r;
    if (diff < 0.5) {
        r = fl;
    } else if (diff > 0.5) {
        r = fl + 1.0;
    } else {
        /* exact tie: choose the even neighbour */
        r = (((long)fl) % 2 == 0) ? fl : fl + 1.0;
    }
    return (uint32_t)r;
}

static double nmv2_xr10_clamp01(double x)
{
    if (x < 0.0) {
        return 0.0;
    }
    if (x > 1.0) {
        return 1.0;
    }
    return x;
}

/* ---- §3.2 classification ---- */
nmv2_xr_class_t nmv2_xr10_classify(nmv2_pixel_format_t fmt)
{
    switch (fmt) {
    case NMV2_FMT_BGR10_XR:
        return NMV2_XR_CLASS_BGR32; /* 554 -> Class 1 */
    case NMV2_FMT_BGRA10_XR:
        return NMV2_XR_CLASS_BGRA64; /* 552 -> Class 2 */
    case NMV2_FMT_BGRA10_XR_SRGB:
    case NMV2_FMT_BGR10_XR_SRGB:
        return NMV2_XR_CLASS_SRGB; /* 553/555 -> Class 5 */
    default:
        return NMV2_XR_CLASS_NATIVE;
    }
}

/* ---- §3.3.1 affine constants ---- */
nmv2_xr10_affine_t nmv2_xr10_affine_params(nmv2_xr_class_t cls)
{
    nmv2_xr10_affine_t a = { 0.0, 0.0 };
    if (cls == NMV2_XR_CLASS_BGR32) {
        /* 554: B10G10R10A2 view, u = n/1023 */
        a.k = 510.0 / 1023.0;
        a.c = 384.0 / 1023.0;
    } else if (cls == NMV2_XR_CLASS_BGRA64) {
        /* 552: R16G16B16A16 view, u = 64n/65535 */
        a.k = (510.0 * 64.0) / 65535.0;
        a.c = (384.0 * 64.0) / 65535.0;
    }
    return a;
}

/* ---- §3.1 hardware format mapping ---- */
nmv2_status_t nmv2_xr10_hw_format(nmv2_pixel_format_t fmt,
                                  nmv2_xr10_hw_format_t *out)
{
    if (!out) {
        return NMV2_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    /* both XR formats store channels in B,G,R,A memory order (FORMATS.md
     * L36-37); alpha = slot 3. */
    const uint8_t bgra[4] = { NMV2_XR10_CH_B, NMV2_XR10_CH_G,
                              NMV2_XR10_CH_R, NMV2_XR10_CH_A };
    memcpy(out->channel_order, bgra, sizeof(bgra));
    switch (fmt) {
    case NMV2_FMT_BGR10_XR: /* 554, Class 1 */
        out->fmt6 = NMV2_XR10_FMT6_10_10_10_2_UNORM; /* 0x36 */
        out->bpp = 4u;
        out->valid = true;
        out->is_class5 = false;
        return NMV2_OK;
    case NMV2_FMT_BGRA10_XR: /* 552, Class 2 */
        out->fmt6 = NMV2_XR10_FMT6_16_16_16_16_UNORM; /* 0x60 */
        out->bpp = 8u;
        out->valid = true;
        out->is_class5 = false;
        return NMV2_OK;
    case NMV2_FMT_BGRA10_XR_SRGB: /* 553, Class 5 */
    case NMV2_FMT_BGR10_XR_SRGB:  /* 555, Class 5 */
        /* Class 5: no direct hardware mapping — RGBA16Float shadow +
         * conversion blit (spec §3.1). */
        out->valid = false;
        out->is_class5 = true;
        return NMV2_OK;
    default:
        return NMV2_ERR_INVALID_ARG;
    }
}

/* ---- §3.3.2 decode on sample ---- */
nmv2_status_t nmv2_xr10_decode(nmv2_xr_class_t cls, const float u[4],
                               float v[4])
{
    if (!u || !v) {
        return NMV2_ERR_INVALID_ARG;
    }
    if (cls == NMV2_XR_CLASS_SRGB) {
        return NMV2_ERR_UNSUPPORTED; /* Class 5: shadow blit path */
    }
    if (cls != NMV2_XR_CLASS_BGR32 && cls != NMV2_XR_CLASS_BGRA64) {
        return NMV2_ERR_INVALID_ARG; /* native: not an XR decode */
    }
    const nmv2_xr10_affine_t a = nmv2_xr10_affine_params(cls);
    const double inv_k = 1.0 / a.k;
    for (int i = 0; i < 4; i++) {
        v[i] = (float)(((double)u[i] - a.c) * inv_k);
    }
    if (cls == NMV2_XR_CLASS_BGR32) {
        /* 554 has no alpha: force alpha = 1.0f after decode (§3.3.2). */
        v[3] = 1.0f;
    }
    return NMV2_OK;
}

/* ---- §3.3.3 encode on write ---- */
nmv2_status_t nmv2_xr10_encode(nmv2_xr_class_t cls, const float v[4],
                               uint32_t out_code[4], float out_u[4],
                               bool *alpha_write_mask_clear,
                               bool *alpha_fsat_applied)
{
    if (!v || !out_code || !out_u) {
        return NMV2_ERR_INVALID_ARG;
    }
    if (alpha_write_mask_clear) {
        *alpha_write_mask_clear = false;
    }
    if (alpha_fsat_applied) {
        *alpha_fsat_applied = false;
    }
    if (cls == NMV2_XR_CLASS_SRGB) {
        return NMV2_ERR_UNSUPPORTED; /* Class 5: shadow blit path */
    }
    if (cls != NMV2_XR_CLASS_BGR32 && cls != NMV2_XR_CLASS_BGRA64) {
        return NMV2_ERR_INVALID_ARG; /* native: not an XR encode */
    }
    const bool is_bgr32 = (cls == NMV2_XR_CLASS_BGR32);
    for (int i = 0; i < 4; i++) {
        double val = (double)v[i];
        if (i == 3 && !is_bgr32) {
            /* Class 2 (552) alpha is NOT extended-range: nir_fsat clamp to
             * [0,1] BEFORE encode (translator_rt.cpp:139-152; prevents the
             * ~102-code error, e.g. 1.2f -> 894 not 996). */
            val = nmv2_xr10_clamp01(val);
            if (alpha_fsat_applied) {
                *alpha_fsat_applied = true;
            }
        }
        /* n = round_even(clamp(v*510 + 384, 0, 1023)) (§3.3.3) */
        double scaled = val * 510.0 + 384.0;
        if (scaled < 0.0) {
            scaled = 0.0;
        } else if (scaled > 1023.0) {
            scaled = 1023.0;
        }
        const uint32_t n = nmv2_xr10_round_even(scaled);
        out_code[i] = n;
        if (is_bgr32) {
            out_u[i] = (float)((double)n / 1023.0);
        } else {
            out_u[i] = (float)((double)n * 64.0 / 65535.0);
        }
    }
    if (is_bgr32) {
        /* Class 1 (554): alpha channel writes 1.0f and the RB clears the A
         * write mask (554 stores no alpha; FORMATS.md L47). */
        out_u[3] = 1.0f;
        out_code[3] = 1023u; /* u=1.0 equivalent in the 10-bit domain */
        if (alpha_write_mask_clear) {
            *alpha_write_mask_clear = true;
        }
    }
    return NMV2_OK;
}

/* ---- §3.3.2 clamp_to_zero border (u-domain) ---- */
void nmv2_xr10_clamp_to_zero_border(nmv2_xr_class_t cls, float border[4])
{
    if (!border) {
        return;
    }
    const nmv2_xr10_affine_t a = nmv2_xr10_affine_params(cls);
    for (int i = 0; i < 4; i++) {
        border[i] = (float)a.c; /* (c, c, c, c) in the u-domain */
    }
}

/* ---- §3.4.5 / §3.1 Class 5 NIR lowering gate ---- */
nmv2_status_t nmv2_xr10_nir_lower_gate(nmv2_pixel_format_t fmt)
{
    switch (nmv2_xr10_classify(fmt)) {
    case NMV2_XR_CLASS_BGR32:
    case NMV2_XR_CLASS_BGRA64:
        return NMV2_OK; /* affine lowering supported (NIR emission = 204) */
    case NMV2_XR_CLASS_SRGB:
        return NMV2_ERR_UNSUPPORTED; /* 553/555 -> shadow blit path */
    default:
        return NMV2_ERR_INVALID_ARG; /* native: not an XR lowering */
    }
}
