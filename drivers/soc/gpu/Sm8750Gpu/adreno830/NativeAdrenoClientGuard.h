// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure helpers coordinating AGXDeviceUserClient::clientMemoryForType()/clientClose()
// readiness checks and locked noteMarker() cursor state updates.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace adreno830 {

inline bool canMapScanout(bool closing, bool live, bool handoffOnly)
{
    return !closing && (live || handoffOnly);
}

inline bool canMapFencePage(bool closing, bool live)
{
    return !closing && live;
}

inline bool canMapBo(bool closing, bool live)
{
    return !closing && live;
}

// Atomically detaches one cached BO view slot while lock_ is held (never
// treating token 0 as a wildcard). Releasing the descriptor's mappings happens
// after lock_ is dropped so token recycling can never expose a stale view.
template<typename ViewSlot>
auto detachTokenView(ViewSlot *slots, size_t maxViews, uint32_t token) -> decltype(slots[0].descriptor)
{
    if (!slots || !token || token > maxViews) return nullptr;
    ViewSlot &v = slots[token - 1];
    if (!v.descriptor || v.token != token) return nullptr;
    auto desc = v.descriptor;
    v.descriptor = nullptr;
    v.token = 0;
    return desc;
}

inline void copyBounded(char *dst, size_t cap, const char *src)
{
    if (!cap) return;
    size_t i = 0;
    for (; i + 1 < cap && src[i]; ++i) dst[i] = src[i];
    dst[i] = 0;
}

// All fields must be accessed while holding g.lock.
struct MarkerStreamState {
    unsigned row = 48;
    unsigned rowLength = 0;
    uint32_t lineLength = 0;
    char *line = nullptr;

    template<size_t Rows, size_t Cols>
    void applyRow(uint32_t value, char (&rows)[Rows][Cols], volatile uint32_t &seq)
    {
        if (value >= 0xC000u) {
            row = value & 0x3fu;
            rowLength = 0;
            if (row < Rows) memset(rows[row], 0, Cols);
            seq = seq + 1;
            return;
        }
        if (row >= Rows) return;
        const char pair[2] = {char((value >> 7) & 0x7fu), char(value & 0x7fu)};
        for (unsigned i = 0; i < 2; ++i) {
            if (pair[i] && rowLength < Cols - 1) {
                rows[row][rowLength++] = pair[i];
                rows[row][rowLength] = 0;
            }
        }
    }

    template<typename ClientText, size_t ClientCount>
    void applyLine(uint32_t value, bool clientLine, const char *who,
                   char *report2, char *report, size_t lineCap, ClientText (&clients)[ClientCount])
    {
        if (!lineCap) return;
        if (value == 0x7fffu || value == 0x7ffeu) {
            line = value == 0x7fffu ? report2 : report;
            if (clientLine) {
                for (auto &entry : clients) {
                    if (!entry.name[0]) copyBounded(entry.name, sizeof(entry.name), who);
                    if (!strncmp(entry.name, who, sizeof(entry.name))) {
                        line = entry.text;
                        break;
                    }
                }
            }
            memset(line, 0, lineCap);
            lineLength = 0;
            return;
        }
        if (value < 0x7100u && lineLength < lineCap - 1) {
            if (!line) line = report2;
            line[lineLength++] = char(value & 0xffu);
            line[lineLength] = 0;
        }
    }

    template<size_t MarkCount, size_t StarterCount, size_t StarterLen>
    bool recordMark(uint32_t value, uint32_t &marksTotal, uint32_t (&marks)[MarkCount],
                    char (&starter)[StarterCount][StarterLen], const char *who = nullptr)
    {
        marks[marksTotal & (MarkCount - 1)] = value;
        marksTotal = marksTotal + 1;
        if (value != 1u) return false;
        for (size_t i = StarterCount - 1; i > 0; --i) {
            memcpy(starter[i], starter[i - 1], StarterLen);
        }
        if (who) copyBounded(starter[0], StarterLen, who);
        else starter[0][0] = 0;
        return true;
    }
};

} // namespace adreno830
