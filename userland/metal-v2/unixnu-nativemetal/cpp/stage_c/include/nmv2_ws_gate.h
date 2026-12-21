// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * nmv2_ws_gate.h — Stage C C.7 WS gray-release gate core (pure C).
 *
 * Spec: docs/handoff/reviews/AGX-SPEC-StageC-Wave2.md §3.1-§3.3 (agy 4 Carbon).
 * Zero Foundation/Metal/IOSurface dependency — 100% host-testable. The
 * ObjC++ wiring (NMV2Resource.mm / NMV2PluginEntry.mm / NMV2CommandBuffer.mm /
 * NMV2Device.mm) performs the real IOSurface / sysctl / dlsym calls and feeds
 * the decisions below. Upstream references (read-only):
 *   patch-surface-use-count.py.txt (use-count三段式 + YCbCr豁免 + submit-wait)
 *   patch-ca-pacing.py.txt (bootargs 词边界 + CA_FORCE_TRIPLE_BUFFERED_LATENCY)
 */
#ifndef NMV2_WS_GATE_H
#define NMV2_WS_GATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- shared A/B flag-file probe (§3.1.1/.2/.3, §3.2.2, §3.3.2/3) ---- */
bool nmv2_ws_gate_flag_exists(const char *path);

/* ---- §3.1.1 per-CB surface use-count (A/B: NMV2_DISABLE_SURFACE_USE=1 or
 * /Library/GPUBundles/NativeAdrenoMetal.nosurfaceuse) ---- */
bool nmv2_ws_gate_surface_use_enabled(bool env_disable_surface_use,
                                      bool flag_nosurfaceuse);

/* Per-CB use-count state machine (models cb->_activeUseSurfaces lifecycle:
 * paired acquire/release, dedup, capacity cap, dealloc-fallback release-all).
 * The ObjC++ layer keeps the real IOSurfaceRef list alongside; this tracker
 * is the host-testable accounting half. */
#define NMV2_WS_GATE_MAX_USE_SURFACE 64
typedef struct nmv2_ws_gate_use_tracker {
    uint64_t ids[NMV2_WS_GATE_MAX_USE_SURFACE];     /* 0 = empty slot */
    uint32_t counts[NMV2_WS_GATE_MAX_USE_SURFACE];  /* dedup multiplicities */
    uint32_t count;   /* distinct ids held */
    uint32_t acquired; /* CB-level acquire once-flag (upstream _x1eSurfaceUseAcquired) */
} nmv2_ws_gate_use_tracker_t;

void nmv2_ws_gate_use_tracker_init(nmv2_ws_gate_use_tracker_t *t);
bool nmv2_ws_gate_use_tracker_acquire(nmv2_ws_gate_use_tracker_t *t, uint64_t id);
bool nmv2_ws_gate_use_tracker_release(nmv2_ws_gate_use_tracker_t *t, uint64_t id);
uint32_t nmv2_ws_gate_use_tracker_release_all(nmv2_ws_gate_use_tracker_t *t);
uint32_t nmv2_ws_gate_use_tracker_count(const nmv2_ws_gate_use_tracker_t *t);
bool nmv2_ws_gate_use_tracker_holds(const nmv2_ws_gate_use_tracker_t *t, uint64_t id);

/* ---- §3.1.2 WindowServer persistent hold + multi-plane YCbCr exemption
 * (A/B: /Library/GPUBundles/NativeAdrenoMetal.nosurfacehold).
 * Hold ONLY for WindowServer && !nosurfacehold && plane_count < 2: multi-plane
 * YCbCr video (420v/420f/x420) is exempt — CVPixelBufferPool recycles frames
 * only when IOSurfaceIsInUse()==false, a lifetime hold would exhaust the
 * lock-screen video pool (patch-surface-use-count.py:165-171). ---- */
bool nmv2_ws_gate_surface_hold(bool is_windowserver, bool flag_nosurfacehold,
                               unsigned plane_count);

/* ---- §3.1.3 non-WindowServer submit-before-handoff wait
 * (A/B: /Library/GPUBundles/NativeAdrenoMetal.nosubmitwait).
 * Wait decision: !WS && !nosubmitwait && CB touches a surface && no event
 * waits && not already on the submit/present/callback path (deadlock guard).
 * NOTE: the local baseline submits synchronously inside -commit, so the wait
 * is a fast path there; the mechanism guards future deferred-submission
 * changes (see REPORT.md §5). ---- */
bool nmv2_ws_gate_submit_wait(bool is_windowserver, bool flag_nosubmitwait,
                              bool cb_touches_surface, bool cb_has_event_waits,
                              bool on_submit_or_callback_path);

/* ---- §3.1.4 cross-process no-modifier UBWC prohibition.
 * Imported/shared surfaces without modifier negotiation must stay linear
 * (NMV2_TILE6_LINEAR; CA framebuffer/IOSurface compression disabled per
 * NMV2PluginEntry.mm). Owned (non-shared) textures keep normal tiling. ---- */
bool nmv2_ws_gate_ubwc_allowed(bool surface_imported_or_shared,
                               bool modifier_negotiated);

/* ---- §3.2.2/§3.3.2 kern.bootargs word-boundary matching.
 * Exact word match: left boundary = start / ' ' / '\t'; right boundary =
 * NUL / ' ' / '\t'. Negative vectors: "foo-ca-triple-buffer=1" (left fails),
 * "ca-triple-buffer=10" (right fails). ---- */
bool nmv2_ws_gate_boot_arg_contains(const char *bootargs, const char *needle);

/* ---- §3.3 two-level gray gating + SSH escape hatch ---- */
/* Level 1 (single process): NATIVE_ADRENO_V2=1 && NMV2_DISABLE_PLUGIN!=1. */
bool nmv2_ws_gate_level1(const char *env_native_adreno_v2,
                         const char *env_disable_plugin);
/* Level 2 (WS test slot): (bootargs piano-metal-v2-ws=1 OR plist EnableWS)
 * && !disable_ws. The disable_ws escape flag has TOP priority and always
 * intercepts (SSH one-liner rollback to V1). */
bool nmv2_ws_gate_level2(bool bootargs_ws, bool plist_enable_ws,
                         bool flag_disable_ws);
/* Combined WS gate (disable_ws wins over everything). */
bool nmv2_ws_gate_ws_allowed(bool bootargs_ws, bool plist_enable_ws,
                             bool flag_disable_ws);
/* CA triple-buffer pacing (§3.2.2): prog==WindowServer && !notriplebuf &&
 * bootargs ca-triple-buffer=1. */
bool nmv2_ws_gate_ca_pacing(bool is_windowserver, bool flag_notriplebuf,
                            bool bootargs_triplebuf);

/* ---- §3.2.1 SharedEvent hardening (pure-C halves) ---- */
/* waitUntilSignaledValue:timeoutMS: safety clamp: UINT64_MAX / overlong
 * timeouts clamp to cap_ms (interruptible wait quantum). 0 passes through. */
#define NMV2_WS_GATE_WAIT_CAP_MS 60000ULL
uint64_t nmv2_ws_gate_wait_timeout_clamp(uint64_t requested_ms, uint64_t cap_ms);

/* XPC-transferable shared-event handle token (§3.2.1): event UID + optional
 * Mach send-right. Serialized little-endian, fixed 24 bytes. */
typedef struct nmv2_ws_gate_handle_token {
    uint64_t event_uid;
    uint32_t has_mach_right; /* 0/1 */
    uint32_t _pad;
    uint64_t mach_right;     /* mach_port_t carried as uint64 */
} nmv2_ws_gate_handle_token_t;
#define NMV2_WS_GATE_HANDLE_TOKEN_BYTES 24
size_t nmv2_ws_gate_handle_token_encode(const nmv2_ws_gate_handle_token_t *t,
                                        uint8_t *out, size_t cap);
size_t nmv2_ws_gate_handle_token_decode(const uint8_t *in, size_t n,
                                        nmv2_ws_gate_handle_token_t *out);

#ifdef __cplusplus
}
#endif

#endif /* NMV2_WS_GATE_H */
