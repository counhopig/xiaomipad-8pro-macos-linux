// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

// Each group has room for 16 counters of 64 bytes. Drop incomplete lines.
enum { DiagSection = 1024, DiagTotal = 4 * DiagSection };
typedef struct {
    size_t used;
    char text[DiagTotal + 1];
} Diagnostics;

// Only our decimal metrics survive. Unknown lines (including serials,
// network identities, credentials, UUIDs and binary data) never pass through.
static inline bool diagMetric(const char *line, size_t n)
{
    static const char *const keys[] = {
        "cpu_percent", "memory_used_bytes", "memory_total_bytes", "cpu_limit_percent",
        "gpu_max_mhz", "gpu_ceiling_mhz", "display_width", "display_height",
        "battery_percent", "battery_mv", "network_errors", "uptime_seconds"
    };
    const char *eq = memchr(line, '=', n);
    if (!eq || eq + 1 == line + n) return false;
    for (const char *p = eq + 1; p < line + n; ++p)
        if (*p < '0' || *p > '9') return false;
    size_t len = (size_t)(eq - line);
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i)
        if (strlen(keys[i]) == len && !memcmp(keys[i], line, len)) return true;
    return false;
}

static inline void diagAppend(Diagnostics *d, const char *src, size_t bytes)
{
    if (!src || d->used >= DiagTotal) return;
    size_t room = DiagTotal - d->used;
    if (room > DiagSection) room = DiagSection;
    size_t scan = bytes < DiagSection ? bytes : DiagSection;
    while (scan && room) {
        const char *end = memchr(src, '\n', scan);
        if (!end && bytes > scan) break;
        size_t n = end ? (size_t)(end - src) : scan;
        const char *out = src;
        size_t len = n;
        if (!diagMetric(src, n)) {
            out = "<redacted>";
            for (size_t i = 0; i + 7 <= n; ++i)
                if (!memcmp(src + i, "/Users/", 7)) { out = "/Users/<redacted>"; break; }
            len = strlen(out);
        }
        if (len >= room) break;
        memcpy(d->text + d->used, out, len);
        d->used += len;
        d->text[d->used++] = '\n';
        d->text[d->used] = 0;
        room -= len + 1;
        size_t step = n + (end != NULL);
        src += step;
        scan -= step;
        bytes -= step;
    }
}

static inline void diagAdd(Diagnostics *d, const char *key, uint64_t value)
{
    char line[64];
    int n = snprintf(line, sizeof(line), "%s=%llu", key, (unsigned long long)value);
    if (n > 0 && (size_t)n < sizeof(line)) diagAppend(d, line, (size_t)n);
}

// Output only. The caller opens Desktop once. No source paths, file reads,
// replacement of existing files or following links at the destination.
static inline bool diagPublish(int desktop, const char *name, const Diagnostics *d)
{
    if (!d->used || d->used > DiagTotal || !name || !*name || strchr(name, '/')) return false;
    char tmp[64];
    snprintf(tmp, sizeof(tmp), ".PianoStatus-%ld.tmp", (long)getpid());
    int fd = openat(desktop, tmp, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) return false;
    bool ok = write(fd, d->text, d->used) == (ssize_t)d->used;
    if (close(fd) != 0) ok = false;
    if (ok) ok = linkat(desktop, tmp, desktop, name, 0) == 0;
    unlinkat(desktop, tmp, 0);
    return ok;
}
