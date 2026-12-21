/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Option F1 Stage A.1 publish & WindowServer protection policy for NativeAdrenoMetalV2. */
#ifndef NMV2_STAGEA1_PUBLISH_H
#define NMV2_STAGEA1_PUBLISH_H

#ifndef __cplusplus
#include <stdbool.h>
#endif
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline bool nm_v2_is_compositor_proc_name(const char *prog) {
    if (!prog) {
        return false;
    }
    return (strcmp(prog, "WindowServer") == 0) || (strcmp(prog, "backboardd") == 0);
}

static inline bool nm_v2_stagea1_publish_decision(const char *prog_name,
                                                  bool has_sibling_publish_marker,
                                                  bool has_bundle_v2_publish_marker,
                                                  bool force_publish_env,
                                                  bool disable_plugin_env,
                                                  bool port_advertises_v2) {
    if (disable_plugin_env) {
        return false;
    }
    if (has_sibling_publish_marker || force_publish_env) {
        return true;
    }
    if (nm_v2_is_compositor_proc_name(prog_name)) {
        return false;
    }
    return port_advertises_v2 || has_bundle_v2_publish_marker;
}

#ifdef __cplusplus
}
#endif

#endif /* NMV2_STAGEA1_PUBLISH_H */
