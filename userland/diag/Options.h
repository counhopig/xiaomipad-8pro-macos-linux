// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

#include <stdbool.h>
#include <string.h>

typedef struct {
    bool json;
    bool bench;
    bool help;
} DiagOptions;

static inline bool diagParseOptions(int argc, const char *argv[], DiagOptions *options) {
    DiagOptions parsed = {0};
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--json")) parsed.json = true;
        else if (!strcmp(argv[i], "--bench")) parsed.bench = true;
        else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) parsed.help = true;
        else return false;
    }
    *options = parsed;
    return true;
}
