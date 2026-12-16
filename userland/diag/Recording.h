// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    size_t limit;
    size_t captured;
    bool openedMic;
} DiagRecording;

// Input, cancellation and the duration timer run on the same run loop.
static inline bool diagBeginRecording(DiagRecording *record, size_t frames, bool monitoring) {
    if (!frames || record->limit) return false;
    *record = (DiagRecording){frames, 0, !monitoring};
    return true;
}

static inline size_t diagRecordBytes(DiagRecording *record, size_t bytes) {
    size_t frames = bytes / sizeof(int16_t);
    size_t remaining = record->limit - record->captured;
    if (frames > remaining) frames = remaining;
    record->captured += frames;
    return frames * sizeof(int16_t);
}

static inline bool diagEndRecording(DiagRecording *record) {
    bool closeMic = record->openedMic;
    *record = (DiagRecording){0};
    return closeMic;
}
