// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the real broker verify paths and client wire call with synthetic inputs.
#define _GNU_SOURCE
#include "piano_fp_db.h"
#include <limits.h>
#include <pthread.h>
#include <assert.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

typedef int kern_return_t;
typedef struct { int connection; } PianoFpClient;
enum { KERN_SUCCESS, kIOReturnUnsupported, kIOReturnNotPermitted, kIOReturnNotReady, kIOReturnBadMessageID };
static PianoFpClient client = {17};
static const uid_t owner = 502;
static const uint64_t nonce = UINT64_C(0xfedcba9876543210);
#include "ownership.inc"
static FpCode cancel_active(uid_t peer);
static unsigned arms, wipes;
static bool cancel_before, disconnected;
static int status;
static size_t returned;
static int IOConnectCallStructMethod(int connection, uint32_t selector, const void *in,
                                     size_t size, void *out, size_t *out_size) {
    assert(connection == 17 && selector == 10 && size == 16 && !out && !*out_size);
    const PianoFpBioRequest *bio = in;
    assert(bio->challenge == nonce && bio->fid == 71 && bio->uid == owner);
    ++arms;
    if (active) {
        assert(cancel_active(owner) == FP_NOT_FOUND && !active->cancelled);
        disconnected = true; // Force the post-perform keep_going check to fail.
    }
    *out_size = returned;
    return status;
}
#include "client.inc"
#include "wipe.inc"

static void check_wipe(PianoFpBioRequest *bio) {
    assert(bio->challenge == nonce && bio->uid == owner);
    piano_fp_wipe_bio_request(bio);
    assert(!bio->challenge && !bio->fid && !bio->uid);
    ++wipes;
}
#define piano_fp_wipe_bio_request check_wipe
#include "arm.inc"
static GfEngine engine;
static atomic_bool screen_locked;
static GfResult scan;
static bool current = true;
static uint32_t fid = 71;
static bool after_scan;
static bool keep_going(void *ctx) {
    bool valid = !((Task *)ctx)->cancelled && !disconnected;
    if (after_scan && cancel_before) {
        // Accept cancellation after sampling validity, just before the cutoff.
        assert(valid && cancel_active(owner) == FP_SUCCESS);
        cancel_before = false;
    }
    return valid;
}
static void new_challenge(uint64_t *challenge) { *challenge = nonce; }
static void progress(void *ctx, GfEvent event) { (void)ctx; (void)event; }
static GfResult scan_finger(GfEngine *e, unsigned ms, uint64_t challenge, GfContinue go,
                            GfProgress observer, void *ctx, GfFinger *id) {
    assert(e == &engine && ms && challenge == nonce && go(ctx));
    assert(!screen_locked || !observer);
    after_scan = true;
    *id = (GfFinger){GF_GROUP, fid};
    return scan;
}
#define gf_verify scan_finger
#define prepare_sensor(go, ctx) GF_OK
#define enumerate(db, reply) FP_SUCCESS
#define emit(task, ...) ((void)(task), true)
#define console_owner() true
#define same_owner() current
#define pam_installed() true
#include "verify.inc"

static FpDb fixture;
static uint64_t metadata_generation;
static uint64_t now_ms(void) { return 0; }
#define authenticate(req) false
#define fp_db_read(path, uid, db) (*(db) = fixture, true)
#define metadata_error(reply) FP_FAILED
#define status(reply) FP_FAILED
#define set_policy(req, db, reply) FP_FAILED
#define enroll(task, req, db, reply) FP_FAILED
#define remove_owned(task, db, req, reply) FP_FAILED
#define commit_metadata(db) false
#include "dispatcher.inc"

static FpCode unlock(FpAction action, FpReply *reply) {
    Task task = {.peer = action == FP_LOCK_VERIFY ? 0 : owner};
    FpRequest req = {.action = action};
    *reply = (FpReply){.flags = FP_LOCK_READY};
    after_scan = disconnected = false;
    unsigned before = wipes;
    FpCode code = dispatch_request(&task, &req, reply);
    assert(wipes == before + 1);
    return code;
}

int main(void) {
    Task task = {0};
    FpDb db = {.owner = owner, .count = 1, .flags = FP_SUDO_ENABLED,
               .records = {{owner, {GF_GROUP, 71}, "Thumb"}}};
    FpReply reply = {0};
    status = kIOReturnUnsupported;
    assert(verify(&task, &db, false, &reply) == FP_SUCCESS && reply.fid == 71);
    reply = (FpReply){0};
    assert(verify(&task, &db, true, &reply) == FP_SUCCESS && !reply.fid && !arms);
    assert(verify_lock(&task, &db, &reply) == FP_DENIED && !arms);
    screen_locked = true;
    fixture = db;
    fixture.flags |= FP_LOCK_REQUESTED;
    const struct { GfResult result; FpCode code; } failures[] = {
        {GF_NO_MATCH, FP_NO_MATCH}, {GF_CANCELLED, FP_CANCELLED}, {GF_TIMEOUT, FP_TIMEOUT}
    };
    for (size_t i = 0; i < sizeof(failures)/sizeof(*failures); ++i) {
        scan = failures[i].result;
        assert(unlock(FP_BIO_UNLOCK, &reply) == failures[i].code && !arms);
    }
    scan = GF_OK;
    fid = 72;
    assert(unlock(FP_BIO_UNLOCK, &reply) == FP_NO_MATCH && !arms);
    fid = 71;
    current = false;
    assert(unlock(FP_BIO_UNLOCK, &reply) == FP_CANCELLED && !arms);
    current = true;
    const struct { int io; FpCode code; const char *message; } cases[] = {
        {KERN_SUCCESS, FP_SUCCESS, "armed"}, {kIOReturnUnsupported, FP_UNAVAILABLE, "unsupported"},
        {kIOReturnNotPermitted, FP_DENIED, "denied"}, {kIOReturnNotReady, FP_UNAVAILABLE, "not ready"}
    };
    assert(wipes == 5);
    puts("PASS full request wiped on scan mismatch, cancellation, timeout, unknown FID and owner change");
    const FpAction actions[] = {FP_BIO_UNLOCK, FP_LOCK_VERIFY};
    for (size_t j = 0; j < sizeof(actions)/sizeof(*actions); ++j) {
        unsigned before = arms;
        cancel_before = true;
        assert(unlock(actions[j], &reply) == FP_CANCELLED && !cancel_before && arms == before);
        for (size_t i = 0; i < sizeof(cases)/sizeof(*cases); ++i) {
            status = cases[i].io;
            assert(unlock(actions[j], &reply) == cases[i].code && arms == before + i + 1);
            assert(reply.value == (uint32_t)status && strstr(reply.message, cases[i].message));
            assert(!reply.fid && !reply.gid && !reply.name[0]);
        }
        printf("PASS %s pre-commit cancel accepted, zero calls, full wipe; in-arm cancel rejected, "
               "success/unsupported/denied/not-ready preserved after disconnect\n",
               j ? "lock PAM" : "bio-unlock");
    }
    status = KERN_SUCCESS;
    returned = 1;
    PianoFpBioRequest bio = {nonce, 71, owner};
    assert(piano_fp_arm_bio_unlock(&client, &bio) == kIOReturnBadMessageID);
    assert(!bio.challenge && !bio.fid && !bio.uid && arms == 9);
    // Verify report_gf() formatting for classic, init non-model, init model, and worst-case widths.
    engine = (GfEngine){.last_command = 1113, .last_goodix = 1003};
    reply = (FpReply){0};
    assert(report_gf(GF_DEVICE, &reply) == FP_UNAVAILABLE);
    assert(!strcmp(reply.message,
                   "Sensor error 3 (command 1113, IOKit 0x00000000, SCM 0, QTEE 0, refusal 0, Goodix 1003)."));
    engine.init_step_valid = true;
    engine.init_step = 8;
    engine.init_source = GF_INIT_SYNTH;
    engine.last_command = 1005;
    reply = (FpReply){0};
    assert(report_gf(GF_DEVICE, &reply) == FP_UNAVAILABLE);
    assert(!strcmp(reply.message,
                   "Sensor error 3 (command 1005, init 8 synth, IOKit 0x00000000, SCM 0, QTEE 0, refusal 0, Goodix 1003)."));
    engine.init_step = 3;
    engine.init_chunk = 1;
    engine.init_model_bytes = 308544;
    engine.init_model_total = 0x124ff4;
    engine.last_command = 1113;
    reply = (FpReply){0};
    assert(report_gf(GF_DEVICE, &reply) == FP_UNAVAILABLE);
    assert(!strcmp(reply.message,
                   "Sensor error 3 (command 1113, init 3 synth asp c1 308544/1200116, IOKit 0x00000000, SCM 0, QTEE 0, refusal 0, Goodix 1003)."));
    engine.init_step = 6;
    engine.init_source = GF_INIT_LEGACY;
    engine.init_chunk = 1;
    engine.init_model_bytes = 0;
    engine.init_model_total = 0x124ff4;
    reply = (FpReply){0};
    assert(report_gf(GF_DEVICE, &reply) == FP_UNAVAILABLE);
    assert(!strcmp(reply.message,
                   "Sensor error 3 (command 1113, init 6 legacy palm c1 0/1200116, IOKit 0x00000000, SCM 0, QTEE 0, refusal 0, Goodix 1003)."));
    engine = (GfEngine){
        .last_command = UINT32_MAX, .last_io = -1, .last_scm = INT_MIN,
        .last_qtee = INT_MIN, .last_refusal = INT_MIN, .last_goodix = UINT32_MAX,
        .init_model_bytes = UINT32_MAX, .init_model_total = UINT32_MAX,
        .init_step = 7, .init_source = GF_INIT_LEGACY, .init_chunk = 2, .init_step_valid = true
    };
    reply = (FpReply){0};
    assert(report_gf(GF_DEVICE, &reply) == FP_UNAVAILABLE);
    assert(strlen(reply.message) < FP_MESSAGE_BYTES - 1 &&
           strstr(reply.message, "Goodix 4294967295).") != NULL);
    puts("PASS native unlock tuple, refusals, wipe, no retry, failed scans, Route B isolation and report_gf");
}
