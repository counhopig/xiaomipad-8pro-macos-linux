// SPDX-License-Identifier: BSD-2-Clause-Patent
#define _GNU_SOURCE
#include "piano_fp_db.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

// Exercise the real publication sequence in a private non-root directory.
static int fail_sync, syncs;
static int sync_file(int fd) {
    struct stat st;
    assert(!fstat(fd, &st));
    assert((syncs % 3 != 2) ? S_ISREG(st.st_mode) : S_ISDIR(st.st_mode));
    return ++syncs == fail_sync ? -1 : fsync(fd);
}
static int owned_stat(int fd, struct stat *st) {
    int rc = fstat(fd, st);
    if (!rc && st->st_uid == geteuid()) st->st_uid = 0;
    return rc;
}
#define geteuid() 0
#define fstat owned_stat
#define fsync sync_file
#include "../piano_fp_db.c"
#undef fsync
#undef fstat
#undef geteuid
#include "ownership.inc"

#define DB_PATH "metadata.v1"
static const uid_t owner = 501;
static GfEngine engine;
static atomic_bool screen_locked, blocked, resume;
static atomic_int commands;
static bool approve, stall, pause_enroll;
static unsigned removed, next_id;
static uint64_t handoff;
static GfFinger ids[GF_MAX_FINGERS];
static size_t total;
static bool duplicate, lost_reply, skip_save;
static unsigned lists, saves, recoveries, opens, closes;
typedef int kern_return_t;
enum { KERN_SUCCESS, kIOReturnOffline, MACH_SEND_INVALID_DEST, kIOReturnNoDevice };
static atomic_uint power_epoch;
static unsigned seen_epoch;
static bool disconnect, fail_open, unbound;
typedef struct { int connection; } PianoFpClient;
static PianoFpClient client;
static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * UINT64_C(1000000000) + ts.tv_nsec;
}
static uint64_t now_ms(void) { return now_ns() / 1000000; }
static bool keep_going(void *ctx) { return !atomic_load(&((Task *)ctx)->cancelled); }
static void enter(void) { assert(atomic_fetch_add(&commands, 1) == 0); }
static void leave(void) { assert(atomic_fetch_sub(&commands, 1) == 1); }
// Model the short IRQ and cleanup intervals without two coalescible sleep
// timers consuming the dispatcher's 45 ms budget on a VM. Keep the command
// active for the full interval and measure the actual handoff independently.
static void mock_delay(unsigned ms) {
    uint64_t end = now_ns() + ms * UINT64_C(1000000);
    while (now_ns() < end) {}
}
static void wait_for_resume(void) {
    atomic_store(&blocked, true);
    while (!atomic_load(&resume)) usleep(100);
}
static int32_t mock_call(void *ctx, uint32_t selector, const void *in, size_t size,
                         void *out, size_t bytes) {
    (void)ctx; (void)out; (void)bytes;
    enter();
    assert(selector == PianoFpIrqWait && size == sizeof(PianoFpIrqWaitRequest));
    unsigned ms = ((const PianoFpIrqWaitRequest *)in)->timeoutMs;
    assert(ms && ms <= 10);
    if (stall) wait_for_resume();
    else {
        atomic_store(&blocked, true);
        mock_delay(ms);
    }
    leave();
    return 0;
}
static GfResult capture(GfEngine *e, bool enrolling, uint64_t challenge, unsigned ms,
                        GfContinue go, GfProgress cb, void *ctx, GfFinger *id) {
    (void)cb;
    assert(e == &engine && enrolling && !challenge && ms && go(ctx));
    enter();
    if (pause_enroll) wait_for_resume();
    *id = (GfFinger){GF_GROUP, next_id};
    leave();
    return GF_OK;
}
enum { COMMON = 0x6c };
#include "enrollment.inc"

static uint64_t local_ms(void *ctx) { (void)ctx; return now_ms(); }
static int32_t sensor_rpc(void *ctx, uint32_t selector, const void *in, size_t size,
                          void *out, size_t bytes) {
    (void)ctx;
    enter();
    assert(engine.ready);
    if (selector == PianoFpIrqRearm) {
        assert(bytes == sizeof(PianoFpIrqStatus));
        ((PianoFpIrqStatus *)out)->flags = PianoFpIrqArmed;
        leave();
        return 0;
    }
    assert(selector == PianoFpSendRequest && size == sizeof(PianoFpSendRequestData));
    const PianoFpSendRequestData *req = in;
    PianoFpSendResponse *response = out;
    assert(bytes == sizeof(*response));
    response->qtee.ready = 1;
    response->responseBytes = 0x40;
    response->payloadBytes = req->payloadBytes;
    uint8_t *p = (uint8_t *)(uintptr_t)req->payloadInAddress;
    int32_t result = 0;
    switch (req->command) {
        case PianoFpListTemplates:
            if (unbound && client.connection == -1) {
                result = MACH_SEND_INVALID_DEST;
                break;
            }
            if (active && !active->verifying && !handoff) handoff = now_ns();
            if (duplicate && ++lists == 2) ids[total++] = (GfFinger){GF_GROUP, 8};
            put32(p + COMMON, total);
            for (size_t i = 0; i < total; ++i) put32(p + 0x98 + i * 4, ids[i].fid);
            break;
        case PianoFpDbSave:
            assert(get32(p + 0x70) == next_id);
            ++saves;
            if (unbound) response->bindingStatus = PianoFpBindingUnbound;
            if (!skip_save) ids[total++] = (GfFinger){GF_GROUP, next_id};
            if (lost_reply) result = -1;
            if (disconnect) client.connection = -1;
            break;
        case PianoFpRemoveTemplate:
            removed = get32(p + 0x70);
            assert(total && removed == ids[total - 1].fid);
            --total;
            break;
        default: break;
    }
    leave();
    return result;
}
static kern_return_t piano_fp_open(PianoFpClient *c) {
    assert(active && !commands);
    if (c->connection) return KERN_SUCCESS;
    ++opens;
    if (fail_open) return kIOReturnOffline;
    c->connection = 1;
    return KERN_SUCCESS;
}
static void piano_fp_close(PianoFpClient *c) {
    assert(active && !commands && c->connection == -1);
    ++closes;
    c->connection = 0;
}
GfResult gf_init(GfEngine *e, GfContinue go, void *ctx) {
    assert(active && !commands && go(ctx) && client.connection);
    if (client.connection == -1) {
        e->last_io = MACH_SEND_INVALID_DEST;
        return GF_IO;
    }
    if (!e->ready) {
        ++recoveries;
        e->binding_status = PianoFpBindingNone;
    }
    e->ready = true;
    return GF_OK;
}
#define authenticate(req) approve
#define same_owner() true
#define console_owner() true
#define emit(task, ...) ((void)(task), true)
#define progress NULL
#define metadata_error(reply) ((void)(reply), FP_FAILED)
#define report_gf(r, reply) ((void)(reply), (r) == GF_OK ? FP_SUCCESS : FP_FAILED)
#include "commit.inc"
#include "sensor.inc"

static FpCode mock_verify(Task *task) {
    while (keep_going(task)) {
        PianoFpIrqWaitRequest wait = {0, 200};
        sensor_call(NULL, PianoFpIrqWait, &wait, sizeof(wait), NULL, 0);
    }
    enter();
    mock_delay(1); // Synchronous cancel cleanup before ownership can pass.
    leave();
    return FP_CANCELLED;
}
#define status(reply) FP_FAILED
#define pam_installed() true
#define set_policy(req, db, reply) FP_FAILED
#define verify_lock(task, db, reply) FP_FAILED
#define gf_probe_irq(e, ms, irq) (memset(irq, 0, sizeof(*(irq))), GF_OK)
#define verify(task, db, sudo, reply) mock_verify(task)
#include "dispatcher.inc"

static FpCode request(FpAction action) {
    Task task = {.peer = owner};
    FpRequest req = {.action = action, .fid = 5};
    FpReply reply = {0};
    FpCode code = dispatch_request(&task, &req, &reply);
    if (action == FP_ENROLL)
        assert((strstr(reply.message, "Native unlock unavailable") != NULL) == (unbound && code == FP_SUCCESS));
    return code;
}
static void *run(void *arg) {
    FpAction action = *(FpAction *)arg;
    assert(request(action) == (action == FP_VERIFY ? FP_CANCELLED : FP_SUCCESS));
    return NULL;
}
static void concurrent(FpAction action, bool stuck) {
    removed = 0;
    stall = stuck;
    pause_enroll = action == FP_ENROLL;
    blocked = resume = false;
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, run, &action));
    while (!atomic_load(&blocked)) usleep(100);
    approve = false;
    if (!pause_enroll) assert(request(FP_DELETE) == FP_DENIED);
    approve = true;
    handoff = 0;
    uint64_t start = now_ns();
    FpCode result = request(FP_DELETE);
    double elapsed = (now_ns() - start) / 1e6;
    if (pause_enroll) assert(result == FP_BUSY && !handoff);
    else if (stuck) {
        assert(!handoff && result == FP_TIMEOUT && elapsed >= 40 && elapsed < 150);
        assert(request(FP_LIST) == FP_BUSY);
    } else {
        if (result != FP_SUCCESS || handoff < start || removed != 5)
            fprintf(stderr, "delete result=%u handoff=%llu start=%llu removed=%u elapsed=%.3f ms\n",
                    result, (unsigned long long)handoff, (unsigned long long)start, removed, elapsed);
        assert(result == FP_SUCCESS && handoff >= start && removed == 5);
        elapsed = (handoff - start) / 1e6;
        assert(elapsed <= 50);
    }
    resume = true;
    assert(!pthread_join(thread, NULL));
    assert(!commands);
    printf("PASS %s delete result=%u elapsed=%.3f ms concurrent commands=0\n",
           pause_enroll ? "enrolling" : stuck ? "stalled" : "blocked verify handoff", result, elapsed);
}
int main(void) {
    alarm(10);
    char dir[] = "/tmp/piano-preempt.XXXXXX";
    assert(mkdtemp(dir) && !chdir(dir));
    transport.call = mock_call;
    engine.ready = true;
    engine.io.call = sensor_rpc;
    engine.io.local_ms = local_ms;
    approve = true;
    FpDb db = {.version = 1, .owner = owner, .count = 1,
               .records = {{501, {GF_GROUP, 5}, "Index"}}};
    ids[total++] = db.records[0].id;
    FILE *file = fopen(DB_PATH, "wb");
    assert(file && fwrite(&db, LEGACY_SIZE, 1, file) == 1 && !fclose(file));
    assert(!chmod(DB_PATH, 0600));
    assert(fp_db_read(DB_PATH, owner, &db) && db.generation == 1);
    FpDb stale = db;
    assert(fp_db_write(DB_PATH, &db) && db.generation == 2 && syncs == 3);
    assert(!fp_db_write(DB_PATH, &stale));
    file = fopen(DB_PATH ".abcdef", "wb");
    assert(file && fputc(1, file) == 1 && !fclose(file));
    assert(fp_db_read(DB_PATH, owner, &db) && db.generation == 2);
    assert(!unlink(DB_PATH ".abcdef"));
    next_id = 5;
    assert(request(FP_ENROLL) == FP_FAILED && !removed && total == 1);
    next_id = 8;
    duplicate = true;
    assert(request(FP_ENROLL) == FP_FAILED && !removed && !saves);
    assert(lists == 2 && total == 2 && ids[1].fid == 8);
    puts("PASS inner duplicate FID 8 preserved, DbSave=0 delete=0");
    duplicate = false;
    total = 1;
    lost_reply = skip_save = true;
    assert(request(FP_ENROLL) == FP_FAILED && !removed && total == 1 && recoveries == 1);
    skip_save = false;
    assert(request(FP_ENROLL) == FP_FAILED && removed == 8 && total == 1);
    assert(engine.ready && recoveries == 2 && saves == 2 && ids[0].fid == 5);
    assert(request(FP_LIST) == FP_SUCCESS);
    puts("PASS GF_IO cleared readiness, recovered twice, only effective save removed FID 8, list=[5]");
    disconnect = true;
    removed = 0;
    assert(request(FP_ENROLL) == FP_FAILED);
    assert(closes == 1 && opens == 2 && recoveries == 3 && saves == 3);
    assert(removed == 8 && total == 1 && ids[0].fid == 5 && engine.ready);
    assert(request(FP_LIST) == FP_SUCCESS);
    puts("PASS dead connection closed, reopened once, DbSave=1 removed=8 list=[5]");

    fail_open = true;
    removed = 0;
    assert(request(FP_ENROLL) == FP_FAILED);
    assert(closes == 2 && opens == 3 && saves == 4 && !client.connection);
    assert(!active && !commands && !engine.ready && !removed && total == 2);
    fail_open = disconnect = false;
    assert(request(FP_LIST) == FP_FAILED && total == 2 && ids[1].fid == 8);
    puts("PASS failed reopen bounded, ownership released, divergent list rejected");
    total = 1; // Restore the fixture after simulating unavailable hardware.
    lost_reply = false;
    unbound = true;
    next_id = 9;
    syncs = 0;
    fail_sync = 1;
    assert(request(FP_ENROLL) == FP_FAILED && removed == 9 && total == 1);
    assert(fp_db_read(DB_PATH, owner, &db) && db.generation == 2 && db.count == 1);
    assert(db.records[0].id.fid == 5 && !strcmp(db.records[0].name, "Index"));
    syncs = 0;
    fail_sync = 2;
    removed = 0;
    assert(request(FP_ENROLL) == FP_FAILED && removed == 9 && total == 1);
    assert(fp_db_read(DB_PATH, owner, &db) && db.generation == 2 && db.count == 1);
    syncs = 0;
    fail_sync = 3;
    next_id = 10;
    assert(request(FP_ENROLL) == FP_FAILED && total == 2 && removed == 9);
    assert(fp_db_read(DB_PATH, owner, &db) && db.count == 2 && db.generation == 3);
    fail_sync = 0;
    assert(request(FP_DELETE_ALL) == FP_SUCCESS && !total);
    disconnect = true;
    unsigned before = opens;
    assert(request(FP_ENROLL) == FP_SUCCESS && opens == before + 1);
    assert(engine.binding_status == PianoFpBindingNone && total == 1);
    assert(fp_db_read(DB_PATH, owner, &db) && db.count == 1 && db.records[0].id.fid == next_id);
    puts("PASS unbound warning survived reopen and commit, suppressed on failed publication");
    disconnect = unbound = false;
    assert(request(FP_DELETE_ALL) == FP_SUCCESS && !total);
    next_id = 5;
    ids[total++] = (GfFinger){GF_GROUP, 5};
    assert(request(FP_LIST) == FP_FAILED);
    assert(fp_db_read(DB_PATH, owner, &db) && !db.count);
    db.records[db.count++] = (FpRecord){owner, ids[0], "Index"};
    assert(fp_db_write(DB_PATH, &db));
    concurrent(FP_VERIFY, true);
    concurrent(FP_VERIFY, false);
    next_id = 12;
    concurrent(FP_ENROLL, false);
    assert(total == 1 && ids[0].fid == 12);
    assert(!rename(DB_PATH, "current"));
    assert(request(FP_SUMMARY) == FP_FAILED);
    assert(!rename("current", DB_PATH));
    assert(fp_db_read(DB_PATH, owner, &db));
    db.flags = FP_SUDO_ENABLED;
    assert(fp_db_write(DB_PATH, &db) && request(FP_SUDO_CHECK) == FP_SUCCESS);
    DiskDb old;
    file = fopen(DB_PATH, "rb");
    assert(file && fread(&old, sizeof(old), 1, file) == 1 && !fclose(file));
    db.flags = 0;
    assert(fp_db_write(DB_PATH, &db) && request(FP_SUDO_CHECK) == FP_DENIED);
    assert(db.generation == old.db.generation + 1 && fp_db_matches(&old.db, ids, total));
    assert(!rename(DB_PATH, "current"));
    file = fopen(DB_PATH, "wb");
    assert(file && fwrite(&old, sizeof(old), 1, file) == 1 && !fclose(file));
    assert(!chmod(DB_PATH, 0600));
    metadata_generation = 0;
    assert(request(FP_SUDO_CHECK) == FP_FAILED && request(FP_LIST) == FP_FAILED);
    assert(!fp_db_write(DB_PATH, &old.db));
    assert(!rename("current", DB_PATH) && request(FP_SUDO_CHECK) == FP_DENIED);
    puts("PASS restart rejected older same-ID sudo-enabled snapshot and stale writer");
    assert(!rename(DB_PATH ".generation", "floor"));
    metadata_generation = 0;
    assert(request(FP_LIST) == FP_FAILED);
    assert(!rename("floor", DB_PATH ".generation"));
    assert(request(FP_LIST) == FP_SUCCESS);
    DiskDb corrupt;
    file = fopen(DB_PATH, "r+b");
    assert(file && fread(&corrupt, sizeof(corrupt), 1, file) == 1);
    corrupt.db.records[0].id.fid++;
    rewind(file);
    assert(fwrite(&corrupt, sizeof(corrupt), 1, file) == 1 && !fflush(file));
    assert(!fp_db_read(DB_PATH, owner, &db));
    corrupt.db.count = 2;
    corrupt.db.records[1] = corrupt.db.records[0];
    corrupt.checksum = checksum(&corrupt.db);
    rewind(file);
    assert(fwrite(&corrupt, sizeof(corrupt), 1, file) == 1 && !fclose(file));
    assert(!fp_db_read(DB_PATH, owner, &db));
    assert(!truncate(DB_PATH, LEGACY_SIZE));
    assert(!fp_db_read(DB_PATH, owner, &db) && !fp_db_write(DB_PATH, &db));
    assert(!unlink(DB_PATH ".generation") && !unlink(DB_PATH) && !chdir("/") && !rmdir(dir));
    puts("PASS enrollment rollback, generation, migration, fsync and divergence");
}
