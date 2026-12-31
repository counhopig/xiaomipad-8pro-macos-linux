/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Boot launcher, menu and DarwinBoot fallback policies over the Stage 0
 * mailbox records (boot/stage0/handoff.h).
 *
 * Freestanding C11 / C++17 with no headers beyond stage0/handoff.h, so the
 * firmware and the host tests compile the exact same logic.
 */
#ifndef PIANO_BOOT_HANDOFF_H
#define PIANO_BOOT_HANDOFF_H

#if defined(__has_include)
#  if __has_include("../../boot/stage0/handoff.h")
#    include "../../boot/stage0/handoff.h"
#  elif __has_include("stage0_handoff.h")
#    include "stage0_handoff.h"
#  else
#    include "../../../../package/UniXNUPkg/Library/UniXNULib/stage0_handoff.h"
#  endif
#else
#  include "stage0_handoff.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* An entry or payload that failed this many times in a row is not retried automatically. */
#define BOOT_GUARD_PAUSE_ATTEMPTS    STAGE0_MAX_ATTEMPTS

/* The ESP installer uses the Linux loader without owning an installed-OS bit or SDAM counter. */
#define BOOT_INSTALLER_ENTRY         "installer"

/* Launcher (UniXNULaunchDxe) execution plan from prior `launcher_attempts`. */
enum boot_launcher_timeout {
    BOOT_LAUNCHER_COLD_RESET = 0, /* first failure waits 30 s then cold-resets */
    BOOT_LAUNCHER_TERMINAL   = 1  /* repeated failure waits 30 s then enters terminal state */
};

struct boot_launcher_plan {
    int                        try_primary; /* 1: attempt \EFI\UniXNU\UniXNU.efi */
    int                        try_prev;    /* 1: attempt \EFI\UniXNU\UniXNU.prev.efi */
    enum boot_launcher_timeout on_timeout;
};

static inline struct boot_launcher_plan boot_launcher_plan_for(stage0_u32 prior_launcher_attempts)
{
    struct boot_launcher_plan p;
    /* One boot adds 1 to launcher_attempts before reaching Stop(); on the 2nd consecutive
     * failure (`prior >= 1`, so `after >= 2`), Stop() enters the terminal state after 30 s. */
    p.try_primary = prior_launcher_attempts < BOOT_GUARD_PAUSE_ATTEMPTS;
    p.try_prev    = prior_launcher_attempts < (2U * BOOT_GUARD_PAUSE_ATTEMPTS);
    p.on_timeout  = ((prior_launcher_attempts + 1U) >= BOOT_GUARD_PAUSE_ATTEMPTS)
        ? BOOT_LAUNCHER_TERMINAL
        : BOOT_LAUNCHER_COLD_RESET;
    return p;
}

/* Terminal recovery state when no automatic boot path remains. */
enum boot_vbus_state {
    BOOT_VBUS_UNKNOWN = -1, /* no HLOS SPMI VBUS register or read failed -> Fastboot */
    BOOT_VBUS_ABSENT  = 0,  /* confirmed unplugged -> power off to avoid battery drain */
    BOOT_VBUS_PRESENT = 1   /* confirmed plugged -> Fastboot */
};

enum boot_terminal_action {
    BOOT_TERMINAL_FASTBOOT = 0,
    BOOT_TERMINAL_SHUTDOWN = 1
};

static inline enum boot_terminal_action boot_terminal_action_for(enum boot_vbus_state vbus)
{
    return (vbus == BOOT_VBUS_ABSENT) ? BOOT_TERMINAL_SHUTDOWN : BOOT_TERMINAL_FASTBOOT;
}

enum boot_launcher_outcome {
    BOOT_OUTCOME_COLD_RESET = 0,
    BOOT_OUTCOME_FASTBOOT   = 1,
    BOOT_OUTCOME_SHUTDOWN   = 2
};

static inline enum boot_launcher_outcome boot_launcher_timeout_outcome(
    stage0_u32 prior_launcher_attempts,
    enum boot_vbus_state vbus)
{
    struct boot_launcher_plan p = boot_launcher_plan_for(prior_launcher_attempts);
    if (p.on_timeout == BOOT_LAUNCHER_COLD_RESET) {
        return BOOT_OUTCOME_COLD_RESET;
    }
    return (boot_terminal_action_for(vbus) == BOOT_TERMINAL_SHUTDOWN)
        ? BOOT_OUTCOME_SHUTDOWN
        : BOOT_OUTCOME_FASTBOOT;
}

/* DarwinBoot bundle selection from `attempts[STAGE0_ATTEMPT_BOOT_BIN]`. */
enum boot_darwin_bundle_choice {
    BOOT_DARWIN_TRY_PRIMARY = 0, /* load BOOT.BIN (fall back to BOOT.PREV.BIN on pre-exit error) */
    BOOT_DARWIN_USE_PREV    = 1  /* BOOT.BIN failed twice in a row; load BOOT.PREV.BIN directly */
};

static inline enum boot_darwin_bundle_choice boot_darwin_select_bundle(stage0_u32 boot_bin_attempts)
{
    return (boot_bin_attempts >= BOOT_GUARD_PAUSE_ATTEMPTS)
        ? BOOT_DARWIN_USE_PREV
        : BOOT_DARWIN_TRY_PRIMARY;
}

/*
 * BOOT.NEXT.BIN prototype. No live provider. A/B are independent reserved
 * blocks, never FAT metadata, SDAM, or the primary/PREV bundles. The trusted
 * manifest comes from a verified signature outside these replayable records.
 */
struct boot_trial_manifest {
    stage0_u64 generation;
    stage0_u64 bytes;
    stage0_u8 sha256[32];
    stage0_u8 root_code_sha256[32];
};

enum boot_trial_state { BOOT_TRIAL_IDLE, BOOT_TRIAL_ARMED, BOOT_TRIAL_CONSUMED };

/* Little-endian, no padding. Both copies must match the exact canonical image. */
struct boot_trial_record {
    struct boot_trial_manifest manifest;
    stage0_u32 magic;
    stage0_u32 version;
    stage0_u32 state;
    stage0_u32 crc;
};
typedef char boot_trial_size_check[sizeof(struct boot_trial_record) == 96 ? 1 : -1];

/*
 * Serialized provider. read returns a byte count, other status codes use zero for success.
 * A separate rollback-resistant
 * selector must reserve only strictly increasing generations with no pending
 * trial, then atomically publish that reservation once. take must durably
 * revoke publication before returning the pinned manifest, even on a later
 * read error. Without this primitive replay of BOTH armed copies is undetectable.
 * load returns a fresh, structurally validated, immutable NEXT snapshot owned
 * by the provider through handoff. root is independently pinned to the install.
 */
struct boot_trial_io {
    void *ctx;
    const stage0_u8 *root;
    int (*reserve)(void *, stage0_u64);
    int (*publish)(void *, const struct boot_trial_manifest *);
    int (*take)(void *, struct boot_trial_manifest *);
    unsigned (*read)(void *, unsigned, struct boot_trial_record *);
    int (*write)(void *, unsigned, const struct boot_trial_record *);
    int (*flush)(void *);
    const void *(*load)(void *, stage0_u64 *);
    int (*sha256)(void *, const void *, stage0_u64, stage0_u8 *);
};

static inline int boot_trial_available(const struct boot_trial_io *io)
{
    return io && io->root && io->take && io->read && io->write && io->flush && io->load && io->sha256;
}

static inline int boot_trial_equal(const void *a, const void *b, unsigned bytes)
{
    const stage0_u8 *x = (const stage0_u8 *)a, *y = (const stage0_u8 *)b;
    for (unsigned i = 0; i < bytes; ++i)
        if (x[i] != y[i]) return 0;
    return 1;
}

static inline struct boot_trial_record boot_trial_record_for(
    const struct boot_trial_manifest *m, enum boot_trial_state state)
{
    struct boot_trial_record r = { *m, 0x5458454eU /* NEXT */, 1U, (stage0_u32)state, 0 };
    r.crc = stage0_crc32((const stage0_u8 *)&r, sizeof(r) - sizeof(r.crc));
    return r;
}

static inline int boot_trial_verify(const struct boot_trial_io *io, const struct boot_trial_record *expected)
{
    struct boot_trial_record actual;
    for (unsigned slot = 0; slot < 2; ++slot) {
        if (io->read(io->ctx, slot, &actual) != sizeof(actual) ||
            !boot_trial_equal(&actual, expected, sizeof(actual))) return 0;
    }
    return 1;
}

static inline int boot_trial_store(const struct boot_trial_io *io, const struct boot_trial_record *r)
{
    for (unsigned slot = 0; slot < 2; ++slot) {
        if (io->write(io->ctx, slot, r) || io->flush(io->ctx)) return 0;
    }
    /* Fresh reads of both blocks after the final barrier also catch alias damage. */
    return boot_trial_verify(io, r);
}

static inline const void *boot_trial_snapshot(const struct boot_trial_io *io,
                                               const struct boot_trial_manifest *m)
{
    stage0_u64 bytes = 0;
    stage0_u8 digest[32];
    if (!m->generation || !m->bytes ||
        !boot_trial_equal(m->root_code_sha256, io->root, sizeof(m->root_code_sha256))) return 0;
    const void *image = io->load(io->ctx, &bytes);
    if (!image || bytes != m->bytes || io->sha256(io->ctx, image, bytes, digest) ||
        !boot_trial_equal(digest, m->sha256, sizeof(digest))) return 0;
    return image;
}

static inline int boot_trial_arm(const struct boot_trial_io *io, const struct boot_trial_manifest *m)
{
    if (!boot_trial_available(io) || !io->reserve || !io->publish || !m) return 0;
    if (!boot_trial_snapshot(io, m) || io->reserve(io->ctx, m->generation)) return 0;
    struct boot_trial_record armed = boot_trial_record_for(m, BOOT_TRIAL_ARMED);
    return boot_trial_store(io, &armed) && !io->publish(io->ctx, m);
}

/* Keep the verified length with the immutable buffer through handoff. */
struct boot_trial_image {
    const void *data;
    stage0_u64 bytes;
};

static inline struct boot_trial_image boot_darwin_take_trial(const struct boot_trial_io *io)
{
    struct boot_trial_image result = { 0, 0 };
    struct boot_trial_manifest m;
    if (!boot_trial_available(io) || io->take(io->ctx, &m)) return result;
    struct boot_trial_record armed = boot_trial_record_for(&m, BOOT_TRIAL_ARMED);
    if (!boot_trial_verify(io, &armed)) return result;
    const void *image = boot_trial_snapshot(io, &m);
    struct boot_trial_record consumed = boot_trial_record_for(&m, BOOT_TRIAL_CONSUMED);
    if (image && boot_trial_store(io, &consumed)) {
        result.data = image;
        result.bytes = m.bytes;
    }
    return result;
}

/*
 * Record a DarwinBoot launch in PMIC SDAM2 right before ExitBootServices:
 *   - Clears `launcher` because UniXNU.efi reached OS handoff;
 *   - Increments `boot_bin` when booting primary BOOT.BIN, or latches it to
 *     at least BOOT_GUARD_PAUSE_ATTEMPTS when falling back to BOOT.PREV.BIN;
 *   - Increments `macos` on every macOS boot attempt.
 */
static inline int boot_darwin_record_attempt(const struct stage0_sdam_io *sdam, int used_prev)
{
    struct stage0_guard g;

    if (!sdam) {
        return -1;
    }
    if (stage0_sdam_guard_read(sdam, &g) < 0) {
        return -1;
    }
    g.launcher = 0U;
    if (used_prev) {
        if (g.boot_bin < BOOT_GUARD_PAUSE_ATTEMPTS) {
            g.boot_bin = BOOT_GUARD_PAUSE_ATTEMPTS;
        }
    } else {
        g.boot_bin = stage0_sat_inc_u8(g.boot_bin);
    }
    g.macos = stage0_sat_inc_u8(g.macos);
    return stage0_sdam_guard_write(sdam, &g);
}

/* Result of applying the handoff record to the loaded menu configuration. */
struct boot_menu_decision {
    unsigned    default_index;
    int         menu_countdown_sec; /* <0 waits in the menu, 0 boots at once, >0 counts down */
    const char *notice;             /* NULL if none */
};

static inline int bh_str_eq(const char *a, const char *b)
{
    if (!a || !b) {
        return 0;
    }
    while (*a && *a == *b) {
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

/* Consecutive unconfirmed attempts of `entry_id` ([0]=BOOT.BIN, [2]=macOS, [3]=Linux; Android is not counted). */
static inline unsigned boot_entry_attempts(const char *entry_id, const struct stage0_record *handoff)
{
    if (!entry_id || !handoff) {
        return 0U;
    }
    if (bh_str_eq(entry_id, "macos")) {
        stage0_u32 m = handoff->attempts[STAGE0_ID_MACOS];
        stage0_u32 b = handoff->attempts[STAGE0_ATTEMPT_BOOT_BIN];
        return (unsigned)(m >= b ? m : b);
    }
    if (bh_str_eq(entry_id, "linux")) {
        return (unsigned)handoff->attempts[STAGE0_ID_LINUX];
    }
    return 0U;
}

/*
 * Whether `entry_id` has exhausted its automatic boot budget:
 *   - Linux pauses after 2 consecutive unconfirmed boots;
 *   - macOS without BOOT.PREV.BIN pauses after 2 consecutive unconfirmed boots;
 *   - macOS with BOOT.PREV.BIN lets DarwinBoot fall back on attempts 3..4 and
 *     pauses after 4 consecutive unconfirmed boots (2 on BOOT.BIN + 2 on BOOT.PREV.BIN);
 *   - Android is never counted and never paused here.
 */
static inline int boot_entry_should_pause(
    const char *entry_id,
    const struct stage0_record *handoff,
    int has_macos_prev)
{
    if (!entry_id || !handoff) {
        return 0;
    }
    if (bh_str_eq(entry_id, "macos") && has_macos_prev) {
        return handoff->attempts[STAGE0_ID_MACOS] >= (2U * BOOT_GUARD_PAUSE_ATTEMPTS);
    }
    return boot_entry_attempts(entry_id, handoff) >= BOOT_GUARD_PAUSE_ATTEMPTS;
}

/* Cancelling a confirmation returns to the menu without marking the entry
 * failed. Hide manual-only choices from both handoff and timeout selection,
 * retaining the original indices for the picker and failed mask. */
static inline const char *boot_auto_entry_id(const char *id, int needs_confirmation)
{
    return needs_confirmation ? (const char *)0 : id;
}

static inline unsigned boot_entry_index(const char *const *entry_ids, unsigned count, const char *id)
{
    for (unsigned i = 0; i < count; ++i) {
        if (bh_str_eq(entry_ids[i], id)) return i;
    }
    return count;
}

/* UniXNUNormalizePath has already converted ESP paths to UTF-16 with backslashes.
 * All parts must come from one generation. Do not accept firmware DTBs or a
 * missing initrd/cmdline (both optional for regular Linux entries). */
static inline int boot_installer_paths_match(const stage0_u16 *image, const stage0_u16 *initrd,
                                             const stage0_u16 *dtb, const stage0_u16 *args)
{
    static const char prefix[] = "\\EFI\\installer\\";
    static const char *const names[] = { "Image", "initramfs.img", "piano.dtb", "cmdline" };
    const stage0_u16 *paths[] = { image, initrd, dtb, args };
    if (!image || !initrd || !dtb || !args) return 0;
    unsigned n = 0;
    for (; prefix[n]; ++n) {
        if (image[n] != (stage0_u16)prefix[n]) return 0;
    }
    if (!image[n] || image[n] == '.' || image[n] == '\\') return 0;
    while (image[n] && image[n] != '\\') ++n;
    if (!image[n]) return 0;
    for (unsigned i = 0; i < 4; ++i) {
        for (unsigned j = 0; j <= n; ++j) {
            if (paths[i][j] != image[j]) return 0;
        }
        unsigned k = 0;
        for (; names[i][k]; ++k) {
            if (paths[i][n + 1 + k] != (stage0_u16)names[i][k]) return 0;
        }
        if (paths[i][n + 1 + k]) return 0;
    }
    return 1;
}

static inline const char *boot_entry_pause_notice(const char *entry_id)
{
    if (bh_str_eq(entry_id, "macos")) {
        return "macOS failed twice in a row; automatic boot paused";
    }
    if (bh_str_eq(entry_id, "linux")) {
        return "Linux failed twice in a row; automatic boot paused";
    }
    return "Boot failed twice in a row; automatic boot paused";
}

static inline const char *boot_target_id(stage0_u32 target)
{
    switch (target) {
    case STAGE0_ID_MACOS:
        return "macos";
    case STAGE0_ID_LINUX:
        return "linux";
    case STAGE0_ID_ANDROID:
        return "android";
    default:
        return (const char *)0;
    }
}

/*
 * Map (entries, configured default and countdown, a valid handoff record, and
 * whether BOOT.PREV.BIN exists on the ESP) to the effective default, countdown
 * and notice.
 */
static inline struct boot_menu_decision boot_apply_handoff_policy_ex(
    const char *const *entry_ids,
    unsigned entry_count,
    unsigned current_default,
    int current_countdown_sec,
    const struct stage0_record *handoff,
    int has_macos_prev)
{
    struct boot_menu_decision d;
    d.default_index      = (entry_count > 0U && current_default < entry_count) ? current_default : 0U;
    d.menu_countdown_sec = current_countdown_sec;
    d.notice             = (const char *)0;

    if (!handoff) {
        return d;
    }

    int clear_err  = (handoff->flags & STAGE0_HF_REQ_CLEAR_ERR) != 0U;
    int force_menu = handoff->target == STAGE0_ID_MENU ||
                     (handoff->keys & STAGE0_KEY_VOL_MASK) != 0U ||
                     (handoff->flags & STAGE0_HF_FORCE_MENU) != 0U;

    if (clear_err) {
        d.menu_countdown_sec = -1;
        d.notice             = "One-shot request could not be cleared";
    } else {
        const char *wanted = boot_target_id(handoff->target);
        if (wanted) {
            unsigned found = boot_entry_index(entry_ids, entry_count, wanted);
            if (found < entry_count) {
                d.default_index      = found;
                d.menu_countdown_sec = force_menu ? -1 : 0;
            } else {
                d.menu_countdown_sec = -1;
                d.notice             = "Requested system is not installed";
            }
        } else if (force_menu) {
            d.menu_countdown_sec = -1;
        }
    }

    if (entry_count > 0U) {
        const char *chosen_id = entry_ids[d.default_index];
        if (boot_entry_should_pause(chosen_id, handoff, has_macos_prev)) {
            d.menu_countdown_sec = -1;
            unsigned installer = boot_entry_index(entry_ids, entry_count, BOOT_INSTALLER_ENTRY);
            if (bh_str_eq(chosen_id, "macos") && installer < entry_count && installer < 64U) {
                d.default_index = installer;
                if (!d.notice) d.notice = "macOS paused. Install and update selected";
            } else if (!d.notice) {
                d.notice = boot_entry_pause_notice(chosen_id);
            }
        } else if (bh_str_eq(chosen_id, "macos") && has_macos_prev &&
                   handoff->attempts[STAGE0_ATTEMPT_BOOT_BIN] >= BOOT_GUARD_PAUSE_ATTEMPTS &&
                   d.notice == (const char *)0) {
            d.notice = "BOOT.BIN failed twice; loading previous BOOT.BIN";
        }
    }

    return d;
}

static inline struct boot_menu_decision boot_apply_handoff_policy(
    const char *const *entry_ids,
    unsigned entry_count,
    unsigned current_default,
    int current_countdown_sec,
    const struct stage0_record *handoff)
{
    return boot_apply_handoff_policy_ex(
        entry_ids, entry_count, current_default, current_countdown_sec, handoff, 0);
}

/* Inputs observed by UEFI after driver injection to compute the installed-OS bitmap. */
struct boot_os_probe {
    int have_android;      /* Stage 0 STAGE0_HF_HAVE_ANDROID flag */
    int has_macos_ram;     /* embedded RAM Darwin bundle present in SEC handoff */
    int has_macos_bin;     /* ESP \EFI\DARWIN\BOOT.BIN readable */
    int has_macos_prev;    /* ESP \EFI\DARWIN\BOOT.PREV.BIN readable */
    int has_linux_part;    /* linux_rootfs partition handle present */
    int has_linux_kernel;  /* linux entry Path (vmlinuz) readable */
    int has_linux_initrd;  /* linux entry Initrd (initrd.img) readable */
    int has_linux_dtb;     /* linux entry Dtb (dtb) readable */
    int has_linux_cmdline; /* linux entry ArgsFile (cmdline) readable */
};

static inline stage0_u32 boot_compute_installed_os(const struct boot_os_probe *p)
{
    stage0_u32 mask = 0U;
    if (!p) {
        return 0U;
    }
    if (p->have_android) {
        mask |= STAGE0_OS_ANDROID;
    }
    if (p->has_macos_ram || p->has_macos_bin || p->has_macos_prev) {
        mask |= STAGE0_OS_MACOS;
    }
    if (p->has_linux_part && p->has_linux_kernel && p->has_linux_initrd &&
        p->has_linux_dtb && p->has_linux_cmdline) {
        mask |= STAGE0_OS_LINUX;
    }
    return mask;
}

static inline unsigned boot_entry_os_id(const char *entry_id)
{
    if (bh_str_eq(entry_id, "macos")) {
        return STAGE0_ID_MACOS;
    }
    if (bh_str_eq(entry_id, "linux")) {
        return STAGE0_ID_LINUX;
    }
    if (bh_str_eq(entry_id, "android")) {
        return STAGE0_ID_ANDROID;
    }
    return STAGE0_ID_NONE;
}

static inline int boot_entry_is_installed(const char *entry_id, stage0_u32 installed_os)
{
    unsigned os_id = boot_entry_os_id(entry_id);
    if (os_id == STAGE0_ID_NONE) {
        return 1;
    }
    return stage0_os_installed(installed_os, os_id);
}

/*
 * Filter `entry_ids[0..entry_count-1]` against `installed_os`, dropping any OS
 * entry whose bit is clear while keeping non-OS utility actions. Updates
 * `*default_index` to follow the original default if kept, or 0 if dropped.
 */
static inline unsigned boot_filter_installed_indices(
    const char *const *entry_ids,
    unsigned entry_count,
    stage0_u32 installed_os,
    unsigned *default_index,
    unsigned *keep_indices_out)
{
    unsigned out      = 0U;
    unsigned def      = (default_index != (unsigned *)0) ? *default_index : 0U;
    unsigned new_def  = 0U;
    int      def_kept = 0;

    for (unsigned i = 0U; i < entry_count; ++i) {
        if (!boot_entry_is_installed(entry_ids[i], installed_os)) {
            continue;
        }
        if (i == def) {
            new_def  = out;
            def_kept = 1;
        }
        if (keep_indices_out != (unsigned *)0) {
            keep_indices_out[out] = i;
        }
        ++out;
    }
    if (default_index != (unsigned *)0) {
        *default_index = def_kept ? new_def : 0U;
    }
    return out;
}

static inline int boot_entry_is_counted_os(const char *entry_id)
{
    return bh_str_eq(entry_id, "macos") ||
           bh_str_eq(entry_id, "linux");
}

static inline int boot_entry_is_bootable_os(
    const char *entry_id,
    unsigned index,
    stage0_u64 failed_mask,
    const struct stage0_record *handoff,
    int has_macos_prev,
    stage0_u32 installed_os)
{
    /* Automatic retries are safe only for entries tracked by PianoHandleEntryFailed. */
    if (!entry_id || index >= 64U || (failed_mask & (1ULL << index)) != 0ULL) {
        return 0;
    }
    if (bh_str_eq(entry_id, BOOT_INSTALLER_ENTRY)) {
        return 1;
    }
    unsigned os_id = boot_entry_os_id(entry_id);
    return os_id != STAGE0_ID_NONE && stage0_os_installed(installed_os, os_id) &&
           !boot_entry_should_pause(entry_id, handoff, has_macos_prev);
}

enum boot_auto_kind {
    BOOT_AUTO_ENTRY    = 0,
    BOOT_AUTO_TERMINAL = 1
};

struct boot_auto_target {
    enum boot_auto_kind kind;
    unsigned            entry_index;
};

/*
 * Select the automatic boot target when countdown expires or resumes after an
 * idle menu wait: prefer `default_index` if it is an installed, bootable OS
 * (not failed this boot and not paused by cross-reset guard counters),
 * or the unfailed installer. Otherwise take the first such entry in menu
 * order, or terminal recovery when none remain.
 */
static inline struct boot_auto_target boot_select_auto_target(
    const char *const *entry_ids,
    unsigned entry_count,
    unsigned default_index,
    stage0_u64 failed_mask,
    const struct stage0_record *handoff,
    int has_macos_prev,
    stage0_u32 installed_os)
{
    struct boot_auto_target out;
    out.kind        = BOOT_AUTO_TERMINAL;
    out.entry_index = 0U;

    if (!entry_ids || entry_count == 0U) {
        return out;
    }
    if (default_index < entry_count &&
        boot_entry_is_bootable_os(entry_ids[default_index], default_index, failed_mask,
                                  handoff, has_macos_prev, installed_os)) {
        out.kind        = BOOT_AUTO_ENTRY;
        out.entry_index = default_index;
        return out;
    }
    for (unsigned i = 0U; i < entry_count; ++i) {
        if (boot_entry_is_bootable_os(entry_ids[i], i, failed_mask,
                                      handoff, has_macos_prev, installed_os)) {
            out.kind        = BOOT_AUTO_ENTRY;
            out.entry_index = i;
            return out;
        }
    }
    return out;
}

enum boot_failure_action {
    BOOT_FAIL_MENU_FALLBACK = 0,
    BOOT_FAIL_COLD_RESET    = 1
};

static inline enum boot_failure_action boot_decide_after_failure(
    const char *entry_id,
    unsigned failed_index,
    unsigned default_index,
    int is_action_entry,
    int was_paused)
{
    if (!is_action_entry && !was_paused &&
        failed_index == default_index &&
        boot_entry_is_counted_os(entry_id)) {
        return BOOT_FAIL_COLD_RESET;
    }
    return BOOT_FAIL_MENU_FALLBACK;
}

/* StartImage is shared by Linux and the installer. Only Ubuntu owns the Linux counter.
 * Other EFI payloads still acknowledge that the launcher reached the handoff. */
static inline int boot_before_start_image(const struct stage0_sdam_io *sdam, const char *entry_id, int counted)
{
    if (bh_str_eq(entry_id, "linux")) {
        return counted || stage0_sdam_guard_note_linux(sdam) != 0U;
    }
    (void)stage0_sdam_guard_clear_launcher(sdam);
    return 0;
}

static inline int boot_record_entry_failure(
    const struct stage0_sdam_io *sdam,
    const char *entry_id,
    int already_counted)
{
    if (!sdam || !entry_id || already_counted) {
        return 0;
    }
    if (bh_str_eq(entry_id, "linux")) {
        return stage0_sdam_guard_note_linux(sdam) != 0U ? 0 : -1;
    }
    if (bh_str_eq(entry_id, "macos")) {
        struct stage0_guard g;
        if (stage0_sdam_guard_read(sdam, &g) < 0) {
            return -1;
        }
        int used_prev = (boot_darwin_select_bundle(g.boot_bin) == BOOT_DARWIN_USE_PREV) ? 1 : 0;
        return boot_darwin_record_attempt(sdam, used_prev);
    }
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* PIANO_BOOT_HANDOFF_H */
