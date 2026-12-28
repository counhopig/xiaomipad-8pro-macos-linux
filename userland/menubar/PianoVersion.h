/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Strict project MAJOR.MINOR.PATCH tokens and numeric ordering. */
#ifndef PIANO_MENUBAR_VERSION_H
#define PIANO_MENUBAR_VERSION_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

static inline const char *piano_version_core(const char *s, uint32_t out[3], bool candidate) {
    if (!s || !out) return NULL;
    if (*s == 'v' || *s == 'V') ++s;
    for (int i = 0; i < 3; ++i) {
        if (*s < '0' || *s > '9') return NULL;
        if (candidate && *s == '0' && s[1] >= '0' && s[1] <= '9') return NULL;
        uint64_t v = 0;
        while (*s >= '0' && *s <= '9') {
            v = v * 10u + (uint64_t)(*s++ - '0');
            if (v > (candidate ? 9999u : UINT32_MAX)) return NULL;
        }
        out[i] = (uint32_t)v;
        if (i < 2 && *s++ != '.') return NULL;
    }
    return s;
}

static inline bool piano_version_parse(const char *s, uint32_t out[3]) {
    const char *end = piano_version_core(s, out, false);
    return end && !*end;
}

/* Only the installed bundle can be a candidate. Keep release headings stable-only. */
static inline bool piano_installed_version(const char *s, uint32_t out[3], bool *candidate) {
    bool prerelease = s && strchr(s, '-');
    if (candidate) *candidate = prerelease;
    if (!prerelease) return piano_version_parse(s, out);
    const char *p = piano_version_core(s, out, true);
    if (!p || *p++ != '-') return false;
    if (!strncmp(p, "rc", 2)) p += 2;
    else if (!strncmp(p, "beta", 4)) p += 4;
    else if (!strncmp(p, "alpha", 5)) p += 5;
    else if (!strncmp(p, "dev", 3)) p += 3;
    else return false;
    if (*p < '1' || *p > '9') return false;
    unsigned stage = 0;
    while (*p >= '0' && *p <= '9') {
        stage = stage * 10 + (unsigned)(*p++ - '0');
        if (stage > 255) return false;
    }
    return *p == '\0';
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
