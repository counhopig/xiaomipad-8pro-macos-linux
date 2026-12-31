// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for PianoBootMailbox installed-OS decoding, property
// derivation (have-android, have-linux) and request-next gating.
#include <assert.h>
#include <initializer_list>
#include <stdint.h>

#include "../BootInventory.h"
#include "../BootEvidence.h"

// DARWIN_OTA_PREV in DarwinBundle.h, also decoded by test_wifi_update.py.
static void testPrevEvidence()
{
    uint8_t p[48] = {1, 3, 1, 0, 0, 0, 0, 0, 13, 0, 0, 0, 1};
    for (unsigned i = 0; i < 32; ++i) p[16 + i] = i;
    assert(prevBootEvidenceValid(p, sizeof(p)));
    assert(!prevBootEvidenceValid(nullptr, 48));
    assert(!prevBootEvidenceValid(p, 47));
    assert(!prevBootEvidenceValid(p, 49));
    p[2] = 3;
    assert(prevBootEvidenceValid(p, 48));
    for (unsigned i = 0; i < 8; ++i) {
        uint8_t saved = p[i];
        p[i] = i == 0 ? 2 : i == 1 ? 4 : i == 2 ? 7 : 1;
        assert(!prevBootEvidenceValid(p, 48));
        p[i] = saved;
    }
    p[0] = 0;
    assert(!prevBootEvidenceValid(p, 48));
    p[0] = 1;
    for (unsigned bit = 2; bit < 8; ++bit) {
        p[2] = 1 | (1u << bit);
        assert(!prevBootEvidenceValid(p, 48));
    }
    p[2] = 2;
    assert(!prevBootEvidenceValid(p, 48));
    p[2] = 0;
    assert(!prevBootEvidenceValid(p, 48));
    for (unsigned i = 8; i < 48; ++i) p[i] = 0;
    for (unsigned probe = 0; probe <= 3; ++probe) {
        p[1] = probe;
        assert(prevBootEvidenceValid(p, 48));
    }
    for (unsigned i = 8; i < 48; ++i) {
        p[i] = 1;
        assert(!prevBootEvidenceValid(p, 48));
        p[i] = 0;
    }
    for (uint8_t flags : {1, 2, 3}) {
        p[2] = flags;
        assert(!prevBootEvidenceValid(p, 48));
    }
    p[2] = 1;
    p[15] = 1;
    assert(prevBootEvidenceValid(p, 48));
}

int main(void)
{
    testPrevEvidence();
    assert(bootGuardHealthy("healthy; restart reason normal; health at 180 s (decided at 180 s)"));
    assert(!bootGuardHealthy("armed; restart reason normal; health at 180 s"));
    assert(!bootGuardHealthy("healthy; restart reason bootloader; health at 180 s"));
    assert(!bootGuardHealthy("healthy; restart reason normal (SDAM write error 1); health at 180 s"));
    assert(!bootGuardHealthy("off"));
    assert(!bootGuardHealthy("healthy; restart reason normal; health at "));

    struct Fixture {
        uint8_t data[128];
        int failed;
    } fixture = {{}, -1};
    stage0_sdam_io io = {
        [](void *ctx, uint8_t reg, uint8_t *value) {
            auto *f = static_cast<Fixture *>(ctx);
            if (reg == f->failed) return -1;
            *value = f->data[reg];
            return 0;
        }, nullptr, &fixture, 0x50
    };
    BootStatus sample = {};
    assert(!readBootStatus(io, 0, sample));
    assert(!readBootStatus(io, 0x50, sample));
    assert(readBootStatus(io, 0x45, sample));
    assert(!sample.selector && !sample.trial && !sample.guard.macos && !sample.guard.boot_bin);
    for (int reg : {0x45, 0x46, 0x50, 0x51, 0x52, 0x53, 0x54, 0x55, 0x56, 0x57}) {
        fixture.failed = reg;
        assert(!readBootStatus(io, 0x45, sample));
        fixture.failed = -1;
        fixture.data[reg] = 1;
        assert(!readBootStatus(io, 0x45, sample));
        fixture.data[reg] = 0;
    }
    stage0_pair_encode(STAGE0_ID_MENU, fixture.data + 0x50);
    stage0_pair_encode(0x23, fixture.data + 0x54);
    stage0_pair_encode(1, fixture.data + 0x45);
    assert(readBootStatus(io, 0x45, sample));
    assert(sample.selector == STAGE0_ID_MENU && sample.trial == 1);
    assert(sample.guard.macos == 3 && sample.guard.boot_bin == 2);
    stage0_pair_encode(0x81, fixture.data + 0x45);
    assert(readBootStatus(io, 0x45, sample) && sample.trial == 0x81);
    stage0_pair_encode(0x80, fixture.data + 0x45);
    assert(!readBootStatus(io, 0x45, sample));
    stage0_pair_encode(1, fixture.data + 0x45);
    stage0_pair_encode(5, fixture.data + 0x50);
    assert(!readBootStatus(io, 0x45, sample));
    stage0_pair_encode(STAGE0_ID_MACOS, fixture.data + 0x50);
    stage0_pair_encode(16, fixture.data + 0x52);
    assert(!readBootStatus(io, 0x45, sample));

    uint32_t mask = 0xFFFFFFFFu;

    /* Invalid lengths and null pointers decode to 0 and return false. */
    assert(!piano_boot_decode_installed_os(nullptr, 4, &mask) && mask == 0u);
    const uint8_t short_buf[3] = { 0x0e, 0, 0 };
    assert(!piano_boot_decode_installed_os(short_buf, 3, &mask) && mask == 0u);
    const uint8_t long_buf[8] = { 0x0e, 0, 0, 0, 0, 0, 0, 0 };
    assert(!piano_boot_decode_installed_os(long_buf, 8, &mask) && mask == 0u);

    /* Little-endian u32 decoding strips unknown bits outside STAGE0_OS_ALL_MASK. */
    const uint8_t all_plus_junk[4] = { 0xFFu, 0x12u, 0x34u, 0x56u };
    assert(piano_boot_decode_installed_os(all_plus_junk, 4, &mask));
    assert(mask == STAGE0_OS_ALL_MASK);
    assert(piano_boot_have_android(mask));
    assert(piano_boot_have_linux(mask));

    /* macOS + Android only (03:43 case: linux_rootfs empty): have-linux is false,
     * have-android is true, request-next rejects linux and accepts android/macos/menu. */
    const uint8_t mac_and[4] = { static_cast<uint8_t>(STAGE0_OS_MACOS | STAGE0_OS_ANDROID), 0, 0, 0 };
    assert(piano_boot_decode_installed_os(mac_and, 4, &mask));
    assert(mask == (STAGE0_OS_MACOS | STAGE0_OS_ANDROID));
    assert(piano_boot_have_android(mask));
    assert(!piano_boot_have_linux(mask));
    assert(piano_boot_request_allowed(mask, STAGE0_ID_MACOS));
    assert(piano_boot_request_allowed(mask, STAGE0_ID_ANDROID));
    assert(!piano_boot_request_allowed(mask, STAGE0_ID_LINUX));
    assert(piano_boot_request_allowed(mask, STAGE0_ID_MENU));
    assert(!piano_boot_request_allowed(mask, STAGE0_ID_NONE));

    /* macOS + Linux only (temp boot / no Android): have-android false, have-linux true. */
    const uint8_t mac_lnx[4] = { static_cast<uint8_t>(STAGE0_OS_MACOS | STAGE0_OS_LINUX), 0, 0, 0 };
    assert(piano_boot_decode_installed_os(mac_lnx, 4, &mask));
    assert(!piano_boot_have_android(mask));
    assert(piano_boot_have_linux(mask));
    assert(piano_boot_request_allowed(mask, STAGE0_ID_MACOS));
    assert(piano_boot_request_allowed(mask, STAGE0_ID_LINUX));
    assert(!piano_boot_request_allowed(mask, STAGE0_ID_ANDROID));
    assert(piano_boot_request_allowed(mask, STAGE0_ID_MENU));

    /* Empty inventory: no OS target allowed, menu still allowed. */
    const uint8_t empty[4] = { 0, 0, 0, 0 };
    assert(piano_boot_decode_installed_os(empty, 4, &mask) && mask == 0u);
    assert(!piano_boot_have_android(mask) && !piano_boot_have_linux(mask));
    assert(!piano_boot_request_allowed(mask, STAGE0_ID_MACOS));
    assert(!piano_boot_request_allowed(mask, STAGE0_ID_LINUX));
    assert(!piano_boot_request_allowed(mask, STAGE0_ID_ANDROID));
    assert(piano_boot_request_allowed(mask, STAGE0_ID_MENU));

    /* Restart-reason byte encoding preserves bit 0 and shifts reason into bits 1..7. */
    assert(piano_boot_encode_restart_reason(0x00u, 2u) == 0x04u);
    assert(piano_boot_encode_restart_reason(0x01u, 2u) == 0x05u);
    assert(piano_boot_encode_restart_reason(0x05u, 0u) == 0x01u);
    assert(piano_boot_encode_restart_reason(0x04u, 0u) == 0x00u);

    /* request-next=fastboot marks restart started strictly before writing the restart reason. */
    {
        enum Event { kClear = 1, kMark = 2, kWrite = 3, kPublish = 4 };
        Event log[4] = {};
        unsigned n = 0;
        bool pending = false;
        const int err = piano_boot_request_fastboot(
            [&]() { log[n++] = kClear; },
            [&]() { log[n++] = kMark; return 0; },
            [&]() { log[n++] = kWrite; return 0; },
            [&]() { log[n++] = kPublish; },
            pending);
        assert(err == 0 && pending);
        assert(n == 4 && log[0] == kClear && log[1] == kMark && log[2] == kWrite && log[3] == kPublish);
    }

    /* Even when mark fails (e.g. ENOENT on older kernels), write still proceeds and publishes on success. */
    {
        enum Event { kClear = 1, kMark = 2, kWrite = 3, kPublish = 4 };
        Event log[4] = {};
        unsigned n = 0;
        bool pending = false;
        const int err = piano_boot_request_fastboot(
            [&]() { log[n++] = kClear; },
            [&]() { log[n++] = kMark; return 2; },
            [&]() { log[n++] = kWrite; return 0; },
            [&]() { log[n++] = kPublish; },
            pending);
        assert(err == 0 && pending);
        assert(n == 4 && log[0] == kClear && log[1] == kMark && log[2] == kWrite && log[3] == kPublish);
    }

    /* Failed reason write marks restart started first, but does not set pending or publish. */
    {
        enum Event { kClear = 1, kMark = 2, kWrite = 3, kPublish = 4 };
        Event log[4] = {};
        unsigned n = 0;
        bool pending = false;
        const int err = piano_boot_request_fastboot(
            [&]() { log[n++] = kClear; },
            [&]() { log[n++] = kMark; return 0; },
            [&]() { log[n++] = kWrite; return -5; },
            [&]() { log[n++] = kPublish; },
            pending);
        assert(err == -5 && !pending);
        assert(n == 3 && log[0] == kClear && log[1] == kMark && log[2] == kWrite);
    }

    /* SDAM2 range overlap helper: half-open intervals, zero-length, and u8 overflow safety. */
    assert(!stage0_sdam_ranges_overlap(0x50u, 8u, 0x4eu, 2u));
    assert(!stage0_sdam_ranges_overlap(0x50u, 8u, 0x58u, 2u));
    assert(stage0_sdam_ranges_overlap(0x50u, 8u, 0x4fu, 2u));
    assert(stage0_sdam_ranges_overlap(0x50u, 8u, 0x57u, 2u));
    assert(stage0_sdam_ranges_overlap(0x50u, 8u, 0x53u, 2u));
    assert(!stage0_sdam_ranges_overlap(0x50u, 0u, 0x50u, 8u));
    assert(!stage0_sdam_ranges_overlap(0x50u, 8u, 0x50u, 0u));
    assert(stage0_sdam_ranges_overlap(0xfeu, 4u, 0xffu, 4u));
    assert(!stage0_sdam_ranges_overlap(0xf0u, 8u, 0xf8u, 8u));

    /* Trial offset validation rejects out-of-range, >0xFF, and mailbox overlaps. */
    assert(piano_boot_sdam_trial_offset_valid(0x45u, 0x50u));
    assert(piano_boot_sdam_trial_offset_valid(0x4eu, 0x50u));
    assert(piano_boot_sdam_trial_offset_valid(0x58u, 0x50u));
    assert(!piano_boot_sdam_trial_offset_valid(0x4fu, 0x50u));
    assert(!piano_boot_sdam_trial_offset_valid(0x50u, 0x50u));
    assert(!piano_boot_sdam_trial_offset_valid(0x57u, 0x50u));
    assert(!piano_boot_sdam_trial_offset_valid(0x44u, 0x50u));
    assert(!piano_boot_sdam_trial_offset_valid(0x7fu, 0x50u));
    assert(!piano_boot_sdam_trial_offset_valid(0x100ULL, 0x50u));

    /* Stage offset validation rejects mailbox and trial collisions and accepts non-overlapping pairs. */
    assert(piano_boot_sdam_stage_offset_valid(0x4bu, 0x50u, 0x45u));   /* piano layout */
    assert(piano_boot_sdam_stage_offset_valid(0x4eu, 0x50u, 0x58u));   /* adjacent below mailbox, trial adjacent above */
    assert(piano_boot_sdam_stage_offset_valid(0x58u, 0x50u, 0x5au));   /* adjacent above mailbox and below trial */
    assert(piano_boot_sdam_stage_offset_valid(0x5cu, 0x50u, 0x5au));   /* adjacent above trial */
    assert(!piano_boot_sdam_stage_offset_valid(0x4fu, 0x50u, 0x45u));  /* overlaps mailbox start */
    assert(!piano_boot_sdam_stage_offset_valid(0x50u, 0x50u, 0x45u));  /* inside mailbox */
    assert(!piano_boot_sdam_stage_offset_valid(0x57u, 0x50u, 0x45u));  /* overlaps mailbox end */
    assert(!piano_boot_sdam_stage_offset_valid(0x46u, 0x50u, 0x47u));  /* overlaps trial start */
    assert(!piano_boot_sdam_stage_offset_valid(0x45u, 0x50u, 0x45u));  /* identical to trial */
    assert(!piano_boot_sdam_stage_offset_valid(0x46u, 0x50u, 0x45u));  /* overlaps trial end */
    assert(!piano_boot_sdam_stage_offset_valid(0x44u, 0x50u, 0x45u));  /* below valid SDAM stage range */
    assert(!piano_boot_sdam_stage_offset_valid(0x7fu, 0x50u, 0x45u));  /* past SDAM end */
    assert(!piano_boot_sdam_stage_offset_valid(0x14bULL, 0x50u, 0x45u));
    assert(piano_boot_sdam_stage_offset_valid(0x45u, 0x50u, 0x00u));   /* trial disabled (0) */

    return 0;
}
