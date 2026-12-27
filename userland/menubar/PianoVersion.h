/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Strict project MAJOR.MINOR.PATCH tokens and numeric ordering. */
#ifndef PIANO_MENUBAR_VERSION_H
#define PIANO_MENUBAR_VERSION_H

#include <stdbool.h>
#include <stdint.h>

static inline bool piano_version_parse(const char *s, uint32_t out[3]) {
    if (!s || !out) return false;
    if (*s == 'v' || *s == 'V') ++s;
    for (int i = 0; i < 3; ++i) {
        if (*s < '0' || *s > '9') return false;
        uint64_t v = 0;
        while (*s >= '0' && *s <= '9') {
            v = v * 10u + (uint64_t)(*s++ - '0');
            if (v > UINT32_MAX) return false;
        }
        out[i] = (uint32_t)v;
        if (i < 2 && *s++ != '.') return false;
    }
    return *s == '\0';
}

static inline int version_compare(const uint32_t a[3], const uint32_t b[3]) {
    for (int i = 0; i < 3; ++i) {
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    }
    return 0;
}

static inline int piano_version_compare_strings(const char *a, const char *b, bool *ok) {
    uint32_t va[3], vb[3];
    if (!piano_version_parse(a, va) || !piano_version_parse(b, vb)) {
        if (ok) *ok = false;
        return 0;
    }
    if (ok) *ok = true;
    return version_compare(va, vb);
}

#endif /* PIANO_MENUBAR_VERSION_H */
