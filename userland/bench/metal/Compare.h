// SPDX-License-Identifier: BSD-2-Clause-Patent
// Which lines of metal-bench differ between two drivers, from what several runs of each printed.
#pragma once
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iomanip>
#include <map>
#include <sstream>
#include <string>
#include <vector>

class Comparison {
public:
    // Compare the ranges of seven runs per driver. Overlap leaves the result undecided.
    static constexpr int Runs = 7;

    // What one run of a driver (0: before, 1: after) printed: NAME, tab, median, tab, unit. A name that comes again in a run, as "clock"
    // does, is another line.
    void add(int driver, const std::string &output) {
        if (!valid) return;
        if ((driver != 0 && driver != 1) || ++runs[driver] > Runs) {
            valid = false;
            return;
        }
        std::map<std::string, int> seen;
        std::istringstream text(output);
        for (std::string row; std::getline(text, row);) {
            const size_t first = row.find('\t'), second = row.find('\t', first + 1);
            if (first == std::string::npos && row.starts_with("device ")) continue;
            if (!first || first == std::string::npos || second == std::string::npos || first + 1 == second ||
                row.find_first_not_of("0123456789.+-eE", first + 1) != second) {
                valid = false;
                return;
            }
            char *end;
            errno = 0;
            const double value = std::strtod(row.c_str() + first + 1, &end);
            const std::string unit = row.substr(second + 1);
            if (end != row.c_str() + second || errno == ERANGE || !std::isfinite(value) || (unit != "ms" && unit != "us" && unit != "GB/s")) {
                valid = false;
                return;
            }
            std::string name = row.substr(0, first);
            if (const int count = ++seen[name]; count > 1) name += " " + std::to_string(count);
            const auto [place, added] = places.try_emplace(name, lines.size());
            if (added) lines.push_back({name, unit, {}});
            Line &line = lines[place->second];
            if (line.unit != unit || line.runs[driver].size() + 1 != runs[driver]) {
                valid = false;
                return;
            }
            line.runs[driver].push_back(value);
        }
    }

    struct Result {
        std::string text;
        int better = 0, worse = 0;
        bool complete = true;                              // every line came in every run
    };
    // A line differs when each run of one driver is beyond every run of the other.
    Result result() {
        if (!valid || runs[0] != Runs || runs[1] != Runs) return {"invalid or incomplete benchmark output\n", 0, 0, false};
        Result found;
        found.complete = !lines.empty();
        for (Line &line : lines) {
            for (auto &values : line.runs) {
                std::sort(values.begin(), values.end());
                if (values.size() != Runs) found.complete = false;
            }
            const auto &before = line.runs[0], &after = line.runs[1];
            if (before.size() != Runs || after.size() != Runs) {
                found.text += line.name + ": not in every run\n";
                continue;
            }
            const bool up = after.front() > before.back(), down = after.back() < before.front();
            if (!up && !down) continue;
            const bool gain = up == (line.unit == "GB/s");  // every other unit is a time
            (gain ? found.better : found.worse)++;
            const double old = before[Runs / 2], now = after[Runs / 2];
            // perPass subtracts two timings, so the baseline can be zero or negative.
            std::ostringstream change;
            change.precision(1);
            const double percent = old > 0 ? (now / old - 1) * 100 : 0;
            if (old > 0 && std::isfinite(percent)) change << std::fixed << std::showpos << percent << '%';
            else change << "n/a";
            std::ostringstream row;
            row << std::fixed << std::setprecision(2) << std::left << std::setw(58) << line.name << std::right << ' '
                << std::setw(10) << old << ' ' << std::setw(10) << now << ' ' << std::left << std::setw(4) << line.unit
                << std::right << ' ' << std::setw(8) << change.str() << "  " << (gain ? "better" : "WORSE ") << "  ("
                << before.front() << " to " << before.back() << ", " << after.front() << " to " << after.back() << ")\n";
            found.text += row.str();
        }
        found.text += std::to_string(lines.size()) + " lines, " + std::to_string(Runs) + " runs of each driver: " +
                      std::to_string(found.better) + " better, " + std::to_string(found.worse) + " worse\n";
        return found;
    }

private:
    struct Line {
        std::string name, unit;
        std::vector<double> runs[2];
    };
    std::vector<Line> lines;
    std::map<std::string, size_t> places;
    size_t runs[2] = {};
    bool valid = true;
};
