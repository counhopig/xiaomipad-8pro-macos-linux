// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

#include <stdint.h>
#include <string.h>

typedef enum {
    DiagInputPending, DiagInputFailed, DiagInputReady, DiagInputDetached
} DiagInputState;

// Drivers publish their signed initialization stage through a 32-bit IORegistry number.
static inline int32_t diagInputStage(int64_t value) {
    return (int32_t)(uint32_t)value;
}

// PianoTouch::run reaches step 7 before serving. Survey mode also counts good frames.
static inline DiagInputState diagTouchState(int64_t level, int32_t stage, int64_t frames) {
    if (stage < 0) return DiagInputFailed;
    return level >= 2 && stage == 7 && frames > 0 ? DiagInputReady : DiagInputPending;
}

// PianoKeyboard::run sets step 6 before publish() starts both the keyboard and touchpad.
static inline DiagInputState diagCoverState(int64_t level, int32_t stage, unsigned devices,
                                            int64_t attached, const char *link) {
    if (stage < 0 || (link && strcmp(link, "failed") == 0)) return DiagInputFailed;
    if (level < 2 || stage != 6 || devices != 2 || !link) return DiagInputPending;
    if (attached == 1 && strcmp(link, "ok") == 0) return DiagInputReady;
    if (attached == 0 && strcmp(link, "detached") == 0) return DiagInputDetached;
    return DiagInputPending;
}

// ErhaiButtons::start publishes step 6 once it has started the HID poll thread.
static inline DiagInputState diagButtonState(int32_t stage) {
    if (stage < 0) return DiagInputFailed;
    return stage == 6 ? DiagInputReady : DiagInputPending;
}

// A missing optional match or a past delivery error warrants a check only on an attached
// cover with multitouch requested. The ordinary keyboard and pointer remain independent.
static inline int diagCheckTrackpad(DiagInputState cover, int64_t requested, int matched,
                                    int64_t lastSample, int64_t errors) {
    return cover == DiagInputReady && requested == 1 && (!matched || lastSample == 0 || errors > 0);
}
