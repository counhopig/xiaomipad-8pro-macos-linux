// SPDX-License-Identifier: BSD-2-Clause-Patent
// Compile the broker dispatcher verbatim with fake OS and sensor boundaries.
#define _GNU_SOURCE
#include "piano_fp_db.h"
#include <pthread.h>
#include <time.h>
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
static FpDb fixture;
static uid_t owner = 501;
static bool approve, disconnect, installed, fail_send;
static unsigned prompts, reads, writes, sensor, sent;
static atomic_bool screen_locked;
static FpReply frames[GF_MAX_FINGERS];
static GfEngine engine;
#define DB_PATH "unused"
static bool authenticate(const FpRequest *req) {
    assert(req);
    prompts++;
    return approve;
}
static bool read_fixture(const char *path, uid_t uid, FpDb *db) {
    assert(path && uid == owner);
    reads++;
    *db = fixture;
    return true;
}
#define fp_db_read read_fixture
#define fp_db_write(path, db) (++writes != 0)
#define metadata_error(reply) FP_FAILED
#define status(reply) FP_FAILED
#define console_owner() true
#define pam_installed() installed
#define set_policy(req, db, reply) (++writes, FP_SUCCESS)
static unsigned lock_calls;
#define verify_lock(task, db, reply) (++lock_calls, FP_SUCCESS)
#define prepare_sensor(go, task) (++sensor, GF_OK)
#define report_gf(r, reply) FP_FAILED
#define gf_probe_irq(e, ms, irq) ((void)(e), memset(irq, 0, sizeof(*(irq))), GF_OK)
#define enumerate(db, reply) FP_SUCCESS
#define verify(task, db, sudo, reply) FP_SUCCESS
#define enroll(task, req, db, reply) (++writes, FP_SUCCESS)
#define remove_owned(task, db, req, reply) (++writes, FP_SUCCESS)
#include "ownership.inc"
static bool emit(Task *task, FpReply frame) {
    assert(task->fd);
    assert(sent < GF_MAX_FINGERS && frame.frame == FP_FINGER);
    frames[sent++] = frame;
    return !fail_send;
}
static bool keep_going(Task *task) {
    return task->fd && !(disconnect && prompts);
}
#include "commit.inc"
#include "dispatcher.inc"

int main(void) {
    Task task = {.fd = 1};
    fixture.owner = owner;
    fixture.count = 2;
    fixture.flags = FP_SUDO_ENABLED;
    fixture.records[0] = (FpRecord){501, {GF_GROUP, 8}, "Thumb"};
    fixture.records[1] = (FpRecord){501, {GF_GROUP, 11}, "食指"};
    FpReply reply = {.flags = FP_PAM_INSTALLED};
    FpRequest req = {.version = FP_VERSION, .action = FP_SUMMARY};
    assert(fp_authorize(&req, owner, owner) == FP_SUCCESS);
    assert(fp_authorize(&req, 0, owner) == FP_DENIED);
    assert(fp_authorize(&req, 502, owner) == FP_DENIED);
    assert(!fp_peer_policy_allows(FP_SUMMARY, true, false, true));
    assert(!fp_peer_policy_allows(FP_SUMMARY, false, false, false));
    assert(dispatch_request(&task, &req, &reply) == FP_SUCCESS);
    assert(reply.value == 2 && sent == 2 && reply.flags == (FP_SUDO_ENABLED | FP_PAM_INSTALLED));
    assert(frames[0].fid == 8 && !strcmp(frames[0].name, "Thumb"));
    assert(frames[1].fid == 11 && !strcmp(frames[1].name, "食指"));
    fail_send = true;
    assert(dispatch_request(&task, &req, &reply) == FP_CANCELLED);
    assert(!sensor && !writes && !prompts);
    req.action = FP_LOCK_SET;
    req.value = 1;
    approve = true;
    assert(dispatch_request(&task, &req, &reply) == FP_DENIED && !prompts && !writes);
    unsigned actions[] = {FP_ENROLL, FP_DELETE, FP_DELETE_ALL, FP_RENAME, FP_SUDO_SET, FP_SUDO_SET};
    for (size_t i = 0; i < sizeof(actions)/sizeof(*actions); ++i) {
        req = (FpRequest){.version = FP_VERSION, .action = actions[i], .value = i == 5};
        if (req.action == FP_DELETE || req.action == FP_RENAME) req.fid = 8;
        if (req.action == FP_RENAME) strcpy(req.name, "New");
        assert(fp_authorize(&req, owner, owner) == FP_SUCCESS);
        prompts = reads = sensor = writes = 0;
        approve = false;
        assert(dispatch_request(&task, &req, &reply) == FP_DENIED);
        assert(prompts == 1 && !reads && !sensor && !writes);
        approve = true;
        disconnect = true;
        prompts = 0;
        assert(dispatch_request(&task, &req, &reply) == FP_CANCELLED);
        assert(prompts == 1 && !reads && !sensor && !writes);
        disconnect = false;
        assert(dispatch_request(&task, &req, &reply) == FP_SUCCESS);
        assert(prompts == 2 && reads == 1 && writes == 1);
        approve = false;
        assert(dispatch_request(&task, &req, &reply) == FP_DENIED);
        assert(prompts == 3 && writes == 1);
    }
    req = (FpRequest){.version = FP_VERSION, .action = FP_LOCK_VERIFY, .uid = owner};
    reply = (FpReply){0};
    assert(dispatch_request(&task, &req, &reply) == FP_DENIED && !lock_calls);
    fixture.flags |= FP_LOCK_REQUESTED;
    assert(dispatch_request(&task, &req, &reply) == FP_DENIED && !lock_calls);
    reply.flags = FP_LOCK_READY;
    assert(dispatch_request(&task, &req, &reply) == FP_SUCCESS && lock_calls == 1);
    fixture.flags = 0;
    reply = (FpReply){0};
    req.action = FP_BIO_UNLOCK;
    assert(fp_authorize(&req, owner, owner) == FP_INVALID);
    req.uid = 0;
    assert(fp_authorize(&req, owner, owner) == FP_SUCCESS);
    assert(dispatch_request(&task, &req, &reply) == FP_SUCCESS && lock_calls == 2 && task.verifying);
    puts("PASS test_management");
}
