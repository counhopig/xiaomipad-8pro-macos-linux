// SPDX-License-Identifier: BSD-2-Clause-Patent
// CLI hardware & sensor diagnostics tool (hardware-diag).
#import "DiagCore.h"
#include <stdio.h>
#include "Options.h"

int main(int argc, const char *argv[]) {
    DiagOptions options;
    bool valid = diagParseOptions(argc, argv, &options);
    if (!valid || options.help) {
        fputs("Usage: hardware-diag [--json] [--bench]\n", valid ? stdout : stderr);
        return valid ? 0 : 2;
    }
    @autoreleasepool {
        NSArray<DiagItem *> *items = [DiagCore collectAllSnapshots];
        if (options.json) {
            NSMutableDictionary *rep = [[DiagCore formatJsonReport:items] mutableCopy];
            if (options.bench) {
                rep[@"metal_test"] = [DiagCore runMetalSelfTest];
                rep[@"storage_bench"] = [DiagCore runStorageBenchmark];
            }
            NSData *data = [NSJSONSerialization dataWithJSONObject:rep options:NSJSONWritingPrettyPrinted error:nil];
            if (data) {
                fwrite(data.bytes, 1, data.length, stdout);
                fputc('\n', stdout);
            }
        } else {
            NSString *txt = [DiagCore formatTextReport:items];
            fputs(txt.UTF8String, stdout);
            if (options.bench) {
                printf("== Metal Self-Test ==\n  %s\n", [DiagCore runMetalSelfTest].UTF8String);
                printf("== UFS Storage Benchmark ==\n  %s\n", [DiagCore runStorageBenchmark].UTF8String);
            }
        }
    }
    return 0;
}
