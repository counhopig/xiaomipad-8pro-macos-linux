/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Pure installed-OS inventory decoding and request validation for PianoBootMailbox.
 * Compiles identically in XNU C++17 and host unit tests.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "../../../boot/stage0/handoff.h"

static inline bool piano_boot_decode_installed_os(const uint8_t *bytes, size_t len, uint32_t *out)
{
    if (!out) {
        return false;
    }
    *out = 0;
    if (!bytes || len != 4) {
        return false;
    }
    uint32_t raw = static_cast<uint32_t>(bytes[0]) |
                   (static_cast<uint32_t>(bytes[1]) << 8) |
                   (static_cast<uint32_t>(bytes[2]) << 16) |
                   (static_cast<uint32_t>(bytes[3]) << 24);
    *out = raw & STAGE0_OS_ALL_MASK;
    return true;
}

static inline bool piano_boot_sdam_trial_offset_valid(uint64_t trial_offset, uint8_t mailbox_offset)
{
    if (trial_offset > 0xFFULL) {
        return false;
    }
    const stage0_u8 trial = static_cast<stage0_u8>(trial_offset);
    return stage0_sdam_trial_valid_offset(trial) &&
           !stage0_sdam_ranges_overlap(trial, STAGE0_SDAM_TRIAL_BYTES, mailbox_offset, STAGE0_SDAM_BYTES);
}

static inline bool piano_boot_sdam_stage_offset_valid(uint64_t stage_offset,
                                                      uint8_t mailbox_offset,
                                                      uint8_t trial_offset)
{
    if (stage_offset > 0xFFULL) {
        return false;
    }
    const stage0_u8 stage = static_cast<stage0_u8>(stage_offset);
    if (!stage0_sdam_stage_valid_offset(stage)) {
        return false;
    }
    if (stage0_sdam_ranges_overlap(stage, STAGE0_SDAM_STAGE_BYTES, mailbox_offset, STAGE0_SDAM_BYTES)) {
        return false;
    }
    if (trial_offset != 0u &&
        stage0_sdam_ranges_overlap(stage, STAGE0_SDAM_STAGE_BYTES, trial_offset, STAGE0_SDAM_TRIAL_BYTES)) {
        return false;
    }
    return true;
}

static inline bool piano_boot_have_android(uint32_t installed_os)
{
    return stage0_os_installed(installed_os, STAGE0_ID_ANDROID) != 0;
}

static inline bool piano_boot_have_linux(uint32_t installed_os)
{
    return stage0_os_installed(installed_os, STAGE0_ID_LINUX) != 0;
}

static inline bool piano_boot_request_allowed(uint32_t installed_os, unsigned target)
{
    if (!stage0_id_is_request_target(target)) {
        return false;
    }
    if (!stage0_id_is_os(target)) {
        return true; /* STAGE0_ID_MENU is always allowed */
    }
    return stage0_os_installed(installed_os, target) != 0;
}

static inline uint8_t piano_boot_encode_restart_reason(uint8_t current_byte, uint8_t reason)
{
    return static_cast<uint8_t>((current_byte & 0x01u) | static_cast<uint8_t>((reason & 0x7Fu) << 1));
}

template <typename ClearRequest, typename MarkRestartStarted, typename WriteReason, typename PublishPending>
static inline int piano_boot_request_fastboot(ClearRequest &&clearRequest,
                                              MarkRestartStarted &&markRestartStarted,
                                              WriteReason &&writeReason,
                                              PublishPending &&publishPending,
                                              bool &fastbootPending)
{
    const int marked = markRestartStarted();
    if (marked != 0) return marked;
    clearRequest();
    const int err = writeReason();
    if (err == 0) {
        fastbootPending = true;
        publishPending();
    }
    return err;
}

// k27 0063 reports reason errors before the health deadline field.
static inline bool bootGuardHealthy(const char *line)
{
    constexpr char healthy[] = "healthy; restart reason normal; health at ";
    for (size_t i = 0; i < sizeof(healthy) - 1; ++i)
        if (line[i] != healthy[i]) return false;
    return line[sizeof(healthy) - 1] >= '1' && line[sizeof(healthy) - 1] <= '9';
}

struct BootStatus {
    stage0_guard guard;
    unsigned selector;
    uint8_t trial;
};

// The normal boot decoder treats torn pairs as empty. For telemetry only
// the canonical clear (0,0) and a nonzero value with its inverse are valid.
static inline bool readBootStatus(const stage0_sdam_io &io, uint8_t trialOffset, BootStatus &out)
{
    if (!stage0_sdam_io_valid(&io) || !io.read8 ||
        !piano_boot_sdam_trial_offset_valid(trialOffset, io.base)) return false;
    auto pair = [&](uint8_t reg, uint8_t *p) {
        if (io.read8(io.ctx, reg, p) || io.read8(io.ctx, reg + 1, p + 1)) return false;
        return p[0] ? stage0_pair_decode(p[0], p[1], nullptr) != 0 : p[1] == 0;
    };
    uint8_t raw[STAGE0_SDAM_BYTES], token[STAGE0_SDAM_TRIAL_BYTES];
    for (unsigned i = 0; i < sizeof(raw); i += 2)
        if (!pair(io.base + i, raw + i)) return false;
    if (!pair(trialOffset, token) ||
        (token[0] && !stage0_sdam_trial_valid_nonce(token[0] & STAGE0_SDAM_TRIAL_NONCE_MASK)) ||
        (raw[0] && !stage0_id_is_request_target(raw[0])) ||
        raw[STAGE0_SDAM_LAUNCHER_OFFSET] > STAGE0_ATTEMPT_CAP ||
        raw[STAGE0_SDAM_LINUX_OFFSET] > STAGE0_ATTEMPT_CAP) return false;
    stage0_sdam_decode_guard(raw + STAGE0_SDAM_GUARD_OFFSET, &out.guard);
    out.selector = raw[0];
    out.trial = token[0];
    return true;
}
