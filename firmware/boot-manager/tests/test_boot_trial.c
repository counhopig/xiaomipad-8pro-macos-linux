/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <openssl/sha.h>
#include "../BootHandoff.h"

typedef struct boot_trial_record record;
typedef struct boot_trial_manifest manifest;

struct disk {
    unsigned char primary[16], prev[16], id[16];
    record blocks[2], cache;
    unsigned dirty;
    /* Protected selector state, outside the replayable media. */
    stage0_u64 floor, reserved;
    manifest published;
    unsigned char root[32], next[16];
    stage0_u64 length;
    unsigned step, fail, tear, writes, reads;
    char trace[32], lose_reply;
};

/* Capture durable state at each operation boundary without running cleanup. */
static struct disk cuts[32];
static unsigned capture;

static int fault(struct disk *d, char event)
{
    assert(d->step < sizeof(d->trace) - 1);
    if (capture) cuts[d->step] = *d;
    d->trace[d->step++] = event;
    return d->step == d->fail;
}

/* Atomic selector independent of A/B. A failed take burns the ticket too. */
static int reserve(void *ctx, stage0_u64 generation)
{
    struct disk *d = ctx;
    if (fault(d, 'R') || d->published.generation || generation <= d->floor) return -1;
    d->floor = generation;
    d->reserved = generation;
    return d->lose_reply == 'R' ? -1 : 0;
}

static int publish(void *ctx, const manifest *m)
{
    struct disk *d = ctx;
    if (!d->reserved || m->generation != d->reserved || d->published.generation) return -1;
    assert(!d->dirty);
    d->reserved = 0;
    if (fault(d, 'P')) return -1;
    d->published = *m;
    return d->lose_reply == 'P' ? -1 : 0;
}

static int take(void *ctx, manifest *m)
{
    struct disk *d = ctx;
    *m = d->published;
    d->published = (manifest){0};
    return fault(d, 'T') || d->lose_reply == 'T' || !m->generation || m->generation != d->floor ? -1 : 0;
}

static unsigned read_block(void *ctx, unsigned slot, record *out)
{
    struct disk *d = ctx;
    assert(slot < 2 && !d->dirty);
    if (fault(d, "ab"[slot])) {
        unsigned n = d->tear ? d->tear - 1 : 0;
        memcpy(out, &d->blocks[slot], n);
        return n;
    }
    *out = d->blocks[slot];
    ++d->reads;
    return sizeof(*out);
}

static int write_block(void *ctx, unsigned slot, const record *r)
{
    struct disk *d = ctx;
    assert(slot < 2 && !d->dirty);
    ++d->writes;
    if (fault(d, "AB"[slot])) {
        if (!d->tear) return -1;
        /* A silent prefix write that reports success, including a zero-byte write. */
        d->cache = d->blocks[slot];
        memcpy(&d->cache, r, d->tear - 1);
    } else {
        d->cache = *r;
    }
    d->dirty = slot + 1;
    return 0;
}

static int flush(void *ctx)
{
    struct disk *d = ctx;
    assert(d->dirty && d->dirty <= 2);
    if (fault(d, 'F')) return -1;
    d->blocks[d->dirty - 1] = d->cache;
    d->dirty = 0;
    return 0;
}

static const void *load(void *ctx, stage0_u64 *length)
{
    struct disk *d = ctx;
    *length = d->length;
    return fault(d, 'L') ? NULL : d->next;
}

static int hash(void *ctx, const void *data, stage0_u64 n, stage0_u8 *digest)
{
    struct disk *d = ctx;
    assert(data == d->next && n <= sizeof(d->next));
    if (fault(d, 'H')) return -1;
    return SHA256(data, n, digest) ? 0 : -1;
}

static struct boot_trial_io provider(struct disk *d)
{
    return (struct boot_trial_io){d, d->root, reserve, publish, take, read_block, write_block, flush, load, hash};
}

static void reboot(struct disk *d)
{
    static const unsigned char primary[16] = "primary", prev[16] = "previous", id[16] = "root";
    assert(!memcmp(d->primary, primary, sizeof(primary)));
    assert(!memcmp(d->prev, prev, sizeof(prev)));
    assert(!memcmp(d->id, id, sizeof(id)));
    d->step = d->fail = d->tear = d->writes = d->reads = d->dirty = 0;
    d->lose_reply = 0;
    memset(d->trace, 0, sizeof(d->trace));
}

static void fallback(struct disk *d)
{
    reboot(d);
    struct boot_trial_io io = provider(d);
    assert(!boot_darwin_take_trial(&io).data);
    assert(!d->writes && boot_darwin_select_bundle(0) == BOOT_DARWIN_TRY_PRIMARY);
    reboot(d);
    assert(!boot_darwin_take_trial(&io).data && !d->writes);
}

/* Only these UFS bytes can be rolled back together. The selector and pinned
 * install root survive independently. Primary/PREV are checked on every reset. */
struct media_snapshot {
    record blocks[2];
    unsigned char next[16];
    stage0_u64 length;
};

static struct media_snapshot snapshot_media(const struct disk *d)
{
    struct media_snapshot image = {.length = d->length};
    memcpy(image.blocks, d->blocks, sizeof(image.blocks));
    memcpy(image.next, d->next, sizeof(image.next));
    return image;
}

static void restart(struct disk *d, const struct media_snapshot *image, stage0_u64 floor)
{
    reboot(d);
    if (image) {
        memcpy(d->blocks, image->blocks, sizeof(d->blocks));
        memcpy(d->next, image->next, sizeof(d->next));
        d->length = image->length;
    }
    assert(d->floor == floor);
}

static void interrupted(struct disk d, manifest m, char commit, int restore)
{
    struct boot_trial_io io = provider(&d);
    const struct media_snapshot old = snapshot_media(&d);
    /* Save a genuinely bootable older generation, then spend its ticket. */
    assert(boot_darwin_take_trial(&io).data == d.next);
    restart(&d, NULL, m.generation);
    ++m.generation;
    d.next[0] ^= 1;
    m.bytes = ++d.length;
    assert(m.bytes <= sizeof(d.next) && SHA256(d.next, m.bytes, m.sha256));

    /* Lose the reply only after the selector has committed the operation. */
    d.lose_reply = commit;
    if (commit == 'T') {
        assert(boot_trial_arm(&io, &m));
        assert(!boot_darwin_take_trial(&io).data);
        assert(!strcmp(d.trace, "LHRAFBFabPT"));
    } else {
        assert(!boot_trial_arm(&io, &m));
        assert(!strcmp(d.trace, commit == 'R' ? "LHR" : "LHRAFBFabP"));
    }
    assert(d.floor == m.generation);
    assert(d.reserved == (commit == 'R' ? m.generation : 0));
    assert(d.published.generation == (commit == 'P' ? m.generation : 0));
    const struct media_snapshot current = snapshot_media(&d);
    restart(&d, restore ? &old : NULL, m.generation);
    if (restore) {
        assert(!memcmp(d.blocks, old.blocks, sizeof(d.blocks)));
        assert(d.length == old.length && !memcmp(d.next, old.next, sizeof(d.next)));
    }

    /* Retrying the interrupted request must not reissue the generation. */
    assert(io.reserve(io.ctx, m.generation - 1) != 0);
    assert(io.reserve(io.ctx, m.generation) != 0);
    if (commit == 'P') {
        assert(io.publish(io.ctx, &m) != 0);
        assert(io.reserve(io.ctx, m.generation + 1) != 0);
    }
    restart(&d, NULL, m.generation);
    struct boot_trial_image result = boot_darwin_take_trial(&io);
    if (commit == 'P' && !restore) {
        assert(result.data == d.next && result.bytes == m.bytes);
        assert(!strcmp(d.trace, "TabLHAFBFab"));
    } else {
        assert(!result.data && !d.writes);
        assert(!strcmp(d.trace, commit == 'P' ? "Ta" : "T"));
    }
    /* Even putting back the exact matching ARMED image cannot grant another
     * handoff after a lost take, a good boot or a rejected stale read. */
    restart(&d, &current, m.generation);
    assert(!boot_darwin_take_trial(&io).data && !strcmp(d.trace, "T"));
    restart(&d, &old, m.generation);
    assert(!boot_darwin_take_trial(&io).data && !strcmp(d.trace, "T"));
    assert(io.reserve(io.ctx, m.generation) != 0);
    restart(&d, &current, m.generation);

    /* A fresh generation can supersede an orphaned reservation. */
    ++m.generation;
    assert(boot_trial_arm(&io, &m));
    const struct media_snapshot armed = snapshot_media(&d);
    restart(&d, NULL, m.generation);
    assert(boot_darwin_take_trial(&io).data == d.next);
    restart(&d, &armed, m.generation);
    fallback(&d);
    assert(d.floor == m.generation);
}

static void reject_replay(struct disk d, const struct disk *armed, const manifest *m)
{
    struct boot_trial_io io = provider(&d);
    reboot(&d);
    memcpy(d.blocks, armed->blocks, sizeof(d.blocks));
    assert(io.publish(io.ctx, m) != 0);
    assert(!boot_darwin_take_trial(&io).data && !strcmp(d.trace, "T"));
    assert(io.reserve(io.ctx, m->generation) != 0);
    fallback(&d);
}

static void failures(struct disk initial, const manifest *m, const char *trace, int arm)
{
    for (unsigned i = 0; trace[i]; ++i) {
        unsigned cuts = strchr("ABab", trace[i]) ? sizeof(record) : 0;
        for (unsigned tear = 0; tear <= cuts; ++tear) {
            struct disk d = initial;
            struct boot_trial_io io = provider(&d);
            d.fail = i + 1;
            d.tear = tear;
            if (arm) assert(!boot_trial_arm(&io, m));
            else assert(!boot_darwin_take_trial(&io).data);
            assert(d.step >= d.fail && !memcmp(d.trace, trace, d.fail));
            if (!tear) assert(d.step == d.fail);
            fallback(&d);
        }
    }
}

int main(void)
{
    struct disk empty = {.primary = "primary", .prev = "previous", .id = "root",
                         .root = "installed", .next = "candidate", .length = 9};
    manifest m = {.generation = 42, .bytes = empty.length};
    memcpy(m.root_code_sha256, empty.root, 32);
    assert(SHA256(empty.next, m.bytes, m.sha256));
    /* DarwinLoader supplies no live selector by default. */
    assert(!boot_trial_available(NULL) && !boot_trial_arm(NULL, &m));
    assert(!boot_darwin_take_trial(NULL).data);
    assert(boot_darwin_select_bundle(0) == BOOT_DARWIN_TRY_PRIMARY);
    struct disk d = empty;
    struct boot_trial_io io = provider(&d);
    fallback(&d);
    reboot(&d);
    capture = 1;
    assert(boot_trial_arm(&io, &m));
    capture = 0;
    assert(!strcmp(d.trace, "LHRAFBFabP"));
    for (unsigned i = 0; i < d.step; ++i) fallback(&cuts[i]);
    reboot(&d);
    const struct disk armed = d;
    for (int restore = 0; restore <= 1; ++restore) {
        interrupted(armed, m, 'R', restore);
        interrupted(armed, m, 'P', restore);
        interrupted(armed, m, 'T', restore);
    }
    assert(io.publish(io.ctx, &m) != 0); /* A pending publication cannot be replaced. */
    reboot(&d);
    capture = 1;
    assert(boot_darwin_take_trial(&io).data == d.next);
    capture = 0;
    assert(!strcmp(d.trace, "TabLHAFBFab"));
    for (unsigned i = 0; i < d.step; ++i) fallback(&cuts[i]);
    for (unsigned i = 0; i < 2; ++i) {
        assert(d.blocks[i].state == BOOT_TRIAL_CONSUMED);
        assert(d.blocks[i].crc == stage0_crc32((const stage0_u8 *)&d.blocks[i], 92));
    }
    const struct disk consumed = d;
    reject_replay(consumed, &armed, &m);
    d = armed;
    d.fail = 1; /* Selector take fails before touching A/B but still burns the ticket. */
    assert(!boot_darwin_take_trial(&io).data && !strcmp(d.trace, "T"));
    assert(!d.published.generation && d.floor == m.generation);
    reject_replay(d, &armed, &m);
    d = consumed;
    fallback(&d); /* Panic, hang, watchdog and manual reset have the same persistent state. */
    for (unsigned slot = 0; slot < 2; ++slot) {
        d = armed;
        d.blocks[slot] = consumed.blocks[slot];
        fallback(&d);
    }
    failures(empty, &m, "LHRAFBFabP", 1);
    failures(armed, &m, "TabLHAFBFab", 0);

    for (unsigned bit = 0; bit < sizeof(d.blocks) * 8; ++bit) {
        d = armed;
        ((unsigned char *)&d.blocks)[bit / 8] ^= 1u << (bit % 8);
        fallback(&d);
    }
    for (unsigned state = 0; state <= 3; ++state) {
        if (state == BOOT_TRIAL_ARMED) continue;
        d = armed;
        d.blocks[0] = d.blocks[1] = boot_trial_record_for(&m, (enum boot_trial_state)state);
        fallback(&d);
    }
    for (unsigned i = 0; i < 7; ++i) {
        d = armed;
        switch (i) {
        case 0: --d.length; break;
        case 1: ++d.length; break;
        case 2: d.next[0] ^= 1; break;
        case 3: d.root[0] ^= 1; break;
        case 4: d.length = ~(stage0_u64)0; break;
        case 5: d.length = 0; break;
        case 6: d.next[8] ^= 1; break;
        }
        fallback(&d);
        d.floor = 0;
        assert(!boot_trial_arm(&io, &m) && !d.writes);
    }
    /* Valid CRC cannot override a signed manifest, even with matching forged copies. */
    for (unsigned i = 0; i < sizeof(m); ++i) {
        d = armed;
        manifest other = m;
        ((unsigned char *)&other)[i] ^= 1;
        d.blocks[0] = d.blocks[1] = boot_trial_record_for(&other, BOOT_TRIAL_ARMED);
        fallback(&d);
    }
    /* Replaying both armed blocks alone must still select primary BOOT.BIN. */
    d = consumed;
    memcpy(d.blocks, armed.blocks, sizeof(d.blocks));
    fallback(&d);
    assert(!boot_trial_arm(&io, &m) && !d.writes);
    --m.generation;
    assert(!boot_trial_arm(&io, &m) && !d.writes);
    m.generation = 43;
    assert(boot_trial_arm(&io, &m));
    memcpy(d.blocks, armed.blocks, sizeof(d.blocks));
    fallback(&d);
    m.generation = ~(stage0_u64)0;
    assert(boot_trial_arm(&io, &m));
    assert(boot_darwin_take_trial(&io).data == d.next);
    reboot(&d);
    m.generation = 0;
    assert(!boot_trial_arm(&io, &m) && !d.writes);
    m.generation = 1;
    assert(!boot_trial_arm(&io, &m) && !d.writes);
    puts("boot trial: one-shot, 21 power cuts, 21 step errors, 384 torn records, 576 short reads, 1536 bit flips, binding and replay passed");
    return 0;
}
