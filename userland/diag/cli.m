// SPDX-License-Identifier: BSD-2-Clause-Patent
// CLI hardware & sensor diagnostics tool (hardware-diag).
#import "DiagCore.h"
#include <stdio.h>
#include <string.h>

int main(int argc, const char *argv[]) {
    @autoreleasepool {
        BOOL jsonMode = NO;
        BOOL runBench = NO;
        for (int i = 1; i < argc; ++i) {
            if (strcmp(argv[i], "--json") == 0) jsonMode = YES;
            else if (strcmp(argv[i], "--bench") == 0) runBench = YES;
            else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
                printf("Usage: hardware-diag [--json] [--bench]\n");
                return 0;
            }
        }
        NSArray<DiagItem *> *items = [DiagCore collectAllSnapshots];
        if (jsonMode) {
            NSMutableDictionary *rep = [[DiagCore formatJsonReport:items] mutableCopy];
            if (runBench) {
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
            if (runBench) {
                printf("== Metal Self-Test ==\n  %s\n", [DiagCore runMetalSelfTest].UTF8String);
                printf("== UFS Storage Benchmark ==\n  %s\n", [DiagCore runStorageBenchmark].UTF8String);
            }
        }
    }
    return 0;
}
