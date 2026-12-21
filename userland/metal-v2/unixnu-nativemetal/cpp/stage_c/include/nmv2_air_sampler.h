/* SPDX-License-Identifier: MIT */
/*
 * nmv2_air_sampler.h — Stage C C.2: Apple AIR inline `constexpr sampler`
 * decode + static slot assignment for NativeAdrenoMetalV2 (Adreno 830 / Gen8).
 *
 * Authoritative sources (read-only verified before implementation):
 *   - ry-diffusion/Crimson  crates/metal2vulkan-air/src/abi/sampler.rs
 *       (SamplerState::from_words) and abi/tests.rs (sampler table)
 *   - Snapintosh/air2ir3    BINDING-ABI.md §3.4 / §3.5 (slot + NSAMP rules)
 *   - docs/handoff/reviews/AGX-RULING-StageC-C2.md (zero-ambiguity errata;
 *     supersedes AGX-SPEC-StageC-Wave1.md §2 where they conflict)
 *   - docs/native-metal-v2/v0016-stage/mesa .../adreno/a8xx_descriptors.xml
 *     (A8XX_TEX_SAMP bitfields — the hardware truth for A830 / Gen8)
 *
 * This module is pure C, dependency-free (no Apple Foundation / Metal SDK), and
 * is 100% host-testable. It does NOT depend on pm4_a830: the pre-encoded
 * A8XX_TEX_SAMP_0..3 slot of nmv2_constexpr_sampler_desc_t is filled at bind
 * time by pm4_a830 / metal_spi via nmv2_pm4_pack_samp_desc_a830().
 */
#ifndef NMV2_AIR_SAMPLER_H
#define NMV2_AIR_SAMPLER_H

#include "nmv2_contract.h"

#ifdef __cplusplus
extern "C" {
#endif

/* One inline constexpr sampler extracted from an AIR module: a global
 * @__air_sampler_state* record carrying the raw 64-bit AIR sampler words. */
typedef struct nmv2_air_constexpr_input {
    const char *name;   /* global symbol name — lexicographic sort key */
    uint64_t    w0;     /* AIR sampler word0 */
    uint64_t    w1;     /* AIR sampler word1 (0 for the 1-word form) */
} nmv2_air_constexpr_input_t;

/*
 * Decode raw AIR constexpr sampler words into a contract sampler descriptor,
 * applying the AGX-RULING-StageC-C2 §2 bitfield table and error handling:
 *   - address code >= 4            -> NMV2_ERR_UNSUPPORTED (MirrorClamp abolished)
 *   - address code 0               -> linked with w0[57:56] border_color
 *   - mag/min/mip filter == 3      -> NMV2_ERR_UNSUPPORTED
 *   - compare >= 9                  -> NMV2_ERR_UNSUPPORTED
 *   - border_color == 3 / reduction == 3 -> NMV2_ERR_UNSUPPORTED
 *   - w0[62:60] != 0 / w1[63:16] != 0   -> NMV2_ERR_UNSUPPORTED
 *   - w0[63]                          -> ignored (1-word sampler sets it)
 *
 * Returns NMV2_OK on success; *out is fully populated (and zero-initialised
 * first) on success, untouched-on-error is not guaranteed (callers must not
 * use *out when a non-OK status is returned).
 */
nmv2_status_t nmv2_air_sampler_decode(uint64_t w0, uint64_t w1,
                                      nmv2_sampler_desc_t *out);

/*
 * Assign static S# slots to inline constexpr samplers (air2ir3 BINDING-ABI
 * §3.4). API samplers already occupy the bits set in api_sampler_mask; the
 * constexpr inputs are sorted by name (lexicographic ascending) and each takes
 * the lowest free slot in 0..15. out[i] is filled parallel to inputs[i]
 * (slot / air_word0 / air_word1 / unique_id / present); *out_mask receives the
 * OR of (1u << slot).
 *
 * Returns NMV2_ERR_CAPACITY when input_count > NMV2_MAX_STAGE_SAMPLERS or no
 * free slot remains. a8xx_tex_samp[4] is left zeroed (filled at bind time).
 */
nmv2_status_t nmv2_air_sampler_assign(uint32_t api_sampler_mask,
                                      const nmv2_air_constexpr_input_t *inputs,
                                      uint32_t input_count,
                                      nmv2_constexpr_sampler_desc_t *out,
                                      uint32_t *out_mask);

/*
 * Deterministic SHA-256 based identifiers (AGX-SPEC-StageC-Wave1.md §2.1):
 *   unique_id = big-endian first 8 bytes of SHA-256("AIRSAMP1" || w0 || w1)
 *   set_id    = first 8 bytes of SHA-256(unique_id_be || u8 slot)
 * The module-level nmv2_nir_module_t.constexpr_set_id aggregation is an
 * integration concern (not covered by the C.2 host vectors).
 */
void nmv2_air_sampler_unique_id(uint64_t w0, uint64_t w1, uint64_t *out_id);
void nmv2_air_sampler_set_id(uint64_t unique_id_be, uint32_t slot, uint64_t *out_id);

/* SHA-256 core self-check: returns 1 when the empty-input digest matches the
 * FIPS 180-4 vector e3b0c442...b855. Used by the host test to validate the
 * hash core that backs unique_id / set_id. */
int nmv2_air_sampler_sha256_selfcheck(void);

#ifdef __cplusplus
}
#endif

#endif /* NMV2_AIR_SAMPLER_H */
