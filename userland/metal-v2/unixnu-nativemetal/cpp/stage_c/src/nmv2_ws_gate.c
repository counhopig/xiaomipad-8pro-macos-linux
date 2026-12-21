// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * nmv2_ws_gate.c — Stage C C.7 WS gray-release gate core implementation.
 * Spec: docs/handoff/reviews/AGX-SPEC-StageC-Wave2.md §3.1-§3.3. Pure C, no
 * platform dependency; decision logic mirrored from the read-only upstream
 * references (patch-surface-use-count.py / patch-ca-pacing.py) per spec.
 */
#include "nmv2_ws_gate.h"

#include <string.h>
#include <unistd.h>

/* ---- shared flag-file probe (A/B switches live under
 * /Library/GPUBundles/; access() is POSIX-portable, host-testable) ---- */
bool nmv2_ws_gate_flag_exists(const char *path)
{
    return path && path[0] != '\0' && access(path, F_OK) == 0;
}

/* ---- §3.1.1 per-CB use-count enable ---- */
bool nmv2_ws_gate_surface_use_enabled(bool env_disable_surface_use,
                                      bool flag_nosurfaceuse)
{
    return !(env_disable_surface_use || flag_nosurfaceuse);
}

/* ---- §3.1.1 use-count state machine ---- */
void nmv2_ws_gate_use_tracker_init(nmv2_ws_gate_use_tracker_t *t)
{
    if (!t) {
        return;
    }
    memset(t, 0, sizeof(*t));
}

bool nmv2_ws_gate_use_tracker_acquire(nmv2_ws_gate_use_tracker_t *t, uint64_t id)
{
    if (!t || id == 0) {
        return false;
    }
    t->acquired = 1;
    for (uint32_t i = 0; i < NMV2_WS_GATE_MAX_USE_SURFACE; i++) {
        if (t->ids[i] == id) {
            t->counts[i]++; /* dedup: same surface referenced twice */
            return true;
        }
        if (t->ids[i] == 0 && t->counts[i] == 0) {
            t->ids[i] = id;
            t->counts[i] = 1;
            t->count++;
            return true;
        }
    }
    return false; /* capacity exhausted */
}

bool nmv2_ws_gate_use_tracker_release(nmv2_ws_gate_use_tracker_t *t, uint64_t id)
{
    if (!t || id == 0) {
        return false;
    }
    for (uint32_t i = 0; i < NMV2_WS_GATE_MAX_USE_SURFACE; i++) {
        if (t->ids[i] == id && t->counts[i] > 0) {
            t->counts[i]--;
            if (t->counts[i] == 0) {
                t->ids[i] = 0; /* free slot */
                t->count--;
            }
            return true;
        }
    }
    return false; /* not held */
}

uint32_t nmv2_ws_gate_use_tracker_release_all(nmv2_ws_gate_use_tracker_t *t)
{
    if (!t) {
        return 0;
    }
    uint32_t released = t->count;
    memset(t, 0, sizeof(*t));
    return released;
}

uint32_t nmv2_ws_gate_use_tracker_count(const nmv2_ws_gate_use_tracker_t *t)
{
    return t ? t->count : 0;
}

bool nmv2_ws_gate_use_tracker_holds(const nmv2_ws_gate_use_tracker_t *t, uint64_t id)
{
    if (!t || id == 0) {
        return false;
    }
    for (uint32_t i = 0; i < NMV2_WS_GATE_MAX_USE_SURFACE; i++) {
        if (t->ids[i] == id && t->counts[i] > 0) {
            return true;
        }
    }
    return false;
}

/* ---- §3.1.2 WS persistent hold + multi-plane YCbCr exemption ---- */
bool nmv2_ws_gate_surface_hold(bool is_windowserver, bool flag_nosurfacehold,
                               unsigned plane_count)
{
    return is_windowserver && !flag_nosurfacehold && plane_count < 2u;
}

/* ---- §3.1.3 submit-before-handoff wait decision ---- */
bool nmv2_ws_gate_submit_wait(bool is_windowserver, bool flag_nosubmitwait,
                              bool cb_touches_surface, bool cb_has_event_waits,
                              bool on_submit_or_callback_path)
{
    return !is_windowserver && !flag_nosubmitwait && cb_touches_surface &&
           !cb_has_event_waits && !on_submit_or_callback_path;
}

/* ---- §3.1.4 cross-process no-modifier UBWC prohibition ---- */
bool nmv2_ws_gate_ubwc_allowed(bool surface_imported_or_shared,
                               bool modifier_negotiated)
{
    return !(surface_imported_or_shared && !modifier_negotiated);
}

/* ---- §3.2.2/§3.3.2 kern.bootargs word-boundary matching ----
 * Algorithm mirrored from patch-ca-pacing.py nm_x1e_boot_arg_set: left
 * boundary = start / ' ' / '\t'; right boundary = NUL / ' ' / '\t'. */
bool nmv2_ws_gate_boot_arg_contains(const char *bootargs, const char *needle)
{
    if (!bootargs || !needle || needle[0] == '\0') {
        return false;
    }
    const size_t nlen = strlen(needle);
    const char *p = bootargs;
    while ((p = strstr(p, needle)) != NULL) {
        const bool left_ok = (p == bootargs) || p[-1] == ' ' || p[-1] == '\t';
        const char r = p[nlen];
        const bool right_ok = (r == '\0') || r == ' ' || r == '\t';
        if (left_ok && right_ok) {
            return true;
        }
        p += nlen;
    }
    return false;
}

/* ---- §3.3 two-level gray gating + escape hatch ---- */
bool nmv2_ws_gate_level1(const char *env_native_adreno_v2,
                         const char *env_disable_plugin)
{
    const bool v2_on =
        env_native_adreno_v2 && strcmp(env_native_adreno_v2, "1") == 0;
    const bool plugin_off =
        env_disable_plugin && strcmp(env_disable_plugin, "1") == 0;
    return v2_on && !plugin_off;
}

bool nmv2_ws_gate_level2(bool bootargs_ws, bool plist_enable_ws,
                         bool flag_disable_ws)
{
    return (bootargs_ws || plist_enable_ws) && !flag_disable_ws;
}

bool nmv2_ws_gate_ws_allowed(bool bootargs_ws, bool plist_enable_ws,
                             bool flag_disable_ws)
{
    /* disable_ws escape flag has top priority: always intercepts (SSH
     * one-liner rollback to V1, spec §3.3.3). */
    if (flag_disable_ws) {
        return false;
    }
    return bootargs_ws || plist_enable_ws;
}

bool nmv2_ws_gate_ca_pacing(bool is_windowserver, bool flag_notriplebuf,
                            bool bootargs_triplebuf)
{
    return is_windowserver && !flag_notriplebuf && bootargs_triplebuf;
}

/* ---- §3.2.1 SharedEvent hardening (pure-C halves) ---- */
uint64_t nmv2_ws_gate_wait_timeout_clamp(uint64_t requested_ms, uint64_t cap_ms)
{
    if (requested_ms == 0) {
        return 0; /* explicit poll-now passes through */
    }
    if (cap_ms > 0 && requested_ms > cap_ms) {
        return cap_ms; /* UINT64_MAX / overlong => safe interruptible quantum */
    }
    return requested_ms;
}

size_t nmv2_ws_gate_handle_token_encode(const nmv2_ws_gate_handle_token_t *t,
                                        uint8_t *out, size_t cap)
{
    if (!t || !out || cap < NMV2_WS_GATE_HANDLE_TOKEN_BYTES) {
        return 0;
    }
    uint64_t uid = t->event_uid;
    uint64_t mr = t->has_mach_right ? t->mach_right : 0;
    uint32_t has = t->has_mach_right ? 1u : 0u;
    for (int i = 0; i < 8; i++) {
        out[i] = (uint8_t)(uid >> (i * 8));
    }
    out[8] = (uint8_t)(has & 0xffu);
    out[9] = (uint8_t)((has >> 8) & 0xffu);
    out[10] = (uint8_t)((has >> 16) & 0xffu);
    out[11] = (uint8_t)((has >> 24) & 0xffu);
    out[12] = out[13] = out[14] = out[15] = 0; /* pad */
    for (int i = 0; i < 8; i++) {
        out[16 + i] = (uint8_t)(mr >> (i * 8));
    }
    return NMV2_WS_GATE_HANDLE_TOKEN_BYTES;
}

size_t nmv2_ws_gate_handle_token_decode(const uint8_t *in, size_t n,
                                        nmv2_ws_gate_handle_token_t *out)
{
    if (!in || !out || n < NMV2_WS_GATE_HANDLE_TOKEN_BYTES) {
        return 0;
    }
    uint64_t uid = 0;
    for (int i = 7; i >= 0; i--) {
        uid = (uid << 8) | in[i];
    }
    uint32_t has = (uint32_t)in[8] | ((uint32_t)in[9] << 8) |
                   ((uint32_t)in[10] << 16) | ((uint32_t)in[11] << 24);
    uint64_t mr = 0;
    for (int i = 7; i >= 0; i--) {
        mr = (mr << 8) | in[16 + i];
    }
    out->event_uid = uid;
    out->has_mach_right = has ? 1u : 0u;
    out->_pad = 0;
    out->mach_right = out->has_mach_right ? mr : 0;
    return NMV2_WS_GATE_HANDLE_TOKEN_BYTES;
}
