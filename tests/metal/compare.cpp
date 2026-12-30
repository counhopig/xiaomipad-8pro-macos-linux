// SPDX-License-Identifier: BSD-2-Clause-Patent
// The verdict of metal-bench --compare in userland/bench/metal/Compare.h.
#include "../../userland/bench/metal/Compare.h"
#include <cstdlib>

#define EXPECT(what) do { if (!(what)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #what); exit(1); } } while (0)

namespace {

std::string row(const char *name, double value, const char *unit) { return std::string(name) + "\t" + std::to_string(value) + "\t" + unit + "\n"; }

Comparison::Result compare(const std::vector<double> &before, const std::vector<double> &after, const char *unit) {
    Comparison comparison;
    for (double value : before) comparison.add(0, "device x\n" + row("line", value, unit));
    for (double value : after) comparison.add(1, "device x\n" + row("line", value, unit));
    return comparison.result();
}

}  // namespace

int main() {
    const std::vector<double> low = {1, 2, 3, 4, 5, 6, 7}, high = {14, 8, 13, 9, 12, 10, 11}, touching = {7, 8, 9, 10, 11, 12, 13};

    auto same = compare(low, low, "us");
    EXPECT(same.complete && !same.better && !same.worse);
    auto overlap = compare(low, touching, "us");           // one run of each is as good as the other's
    EXPECT(overlap.complete && !overlap.better && !overlap.worse);
    auto slower = compare(low, high, "us");
    EXPECT(slower.complete && !slower.better && slower.worse == 1);
    EXPECT(slower.text.find("4.00") != std::string::npos && slower.text.find("11.00") != std::string::npos);
    auto faster = compare(high, low, "ms");
    EXPECT(faster.better == 1 && !faster.worse);
    auto wider = compare(low, high, "GB/s");               // more of it is better
    EXPECT(wider.better == 1 && !wider.worse);
    EXPECT(compare(high, low, "GB/s").worse == 1);

    EXPECT(!compare(low, {8, 9, 10}, "us").complete);      // a run that lost the line proves nothing
    EXPECT(!Comparison().result().complete);

    const auto zero = compare(std::vector<double>(Comparison::Runs, 0), low, "ms");
    EXPECT(zero.complete && zero.worse == 1 && zero.text.find("n/a") != std::string::npos);
    EXPECT(zero.text.find('%') == std::string::npos);

    // The plain output uses %.9g, including scientific notation and signed differences between timings.
    for (const char *bad : {"line\tNaN\tms", "line\tinf\tms", "line\t1e999\tms", "line\t3x\tms", "line\t\tms", "line\t2\tus",
                            "line\t2\tms\textra", "line\t2", "\t1\tms", "line\tunknown\tms"}) {
        Comparison broken;
        for (int run = 0; run < Comparison::Runs; run++) {
            broken.add(0, "line\t-2.5e-06\tms\n");
            broken.add(1, run == 0 ? bad : "line\t3\tms\n");
        }
        EXPECT(!broken.result().complete);
    }
    EXPECT(!compare(low, high, "unknown").complete);

    Comparison twice;                                      // the same name twice in a run: only the second one got worse
    for (int run = 0; run < Comparison::Runs; run++) {
        twice.add(0, row("clock", 5, "ms") + "clock\t-2.5e-06\tms\n");
        twice.add(1, row("clock", 5, "ms") + row("clock", 9, "ms"));
    }
    auto clocks = twice.result();
    EXPECT(clocks.complete && clocks.worse == 1 && clocks.text.rfind("clock 2", 0) == 0);
    twice.add(0, "");                                     // seven values in eight runs still means a missing result
    EXPECT(!twice.result().complete);
}
