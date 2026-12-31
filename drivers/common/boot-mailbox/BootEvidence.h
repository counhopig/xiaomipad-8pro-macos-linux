// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

// DarwinBundle.h wire layout. Read bytes directly, since OSData need not be aligned.
static inline int bootEvidenceValid(const uint8_t *p, size_t size)
{
    if (!p || size != 96 || p[0] != 1 || p[1] > 5 || p[2] > 3 || p[3] ||
        p[4] > 7 || p[5] || p[6] || p[7]) return 0;
    unsigned length = 0, uuid = 0;
    for (unsigned i = 8; i < 16; ++i) length |= p[i];
    for (unsigned i = 16; i < 32; ++i) uuid |= p[i];
    for (unsigned i = 32; i < 64; ++i)
        if ((!(p[4] & 2) && p[i]) || (!(p[4] & 4) && p[i + 32])) return 0;
    return !!length == !!(p[4] & 2) && !!uuid == !!(p[4] & 1) && (p[2] != 3 || (p[4] & 4));
}

// /chosen/piano-ota-prev-v1 (DARWIN_OTA_PREV): version, probe, flags,
// five reserved bytes, LE64 length and raw SHA-256. Probe is independent
// of measurement success. Reuse is meaningful only for a valid digest.
static inline int prevBootEvidenceValid(const uint8_t *p, size_t size)
{
    enum { valid = 1, reused = 2 };
    if (!p || size != 48 || p[0] != 1 || p[1] > 3 || (p[2] & ~(valid | reused))) return 0;
    for (unsigned i = 3; i < 8; ++i)
        if (p[i]) return 0;
    unsigned length = 0;
    for (unsigned i = 8; i < 16; ++i) length |= p[i];
    if (p[2] & valid) return length != 0;
    if (length || (p[2] & reused)) return 0;
    for (unsigned i = 16; i < 48; ++i)
        if (p[i]) return 0;
    return 1;
}
