// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: mccding/Snapdragon8Elite-Hackintosh PR 18 @ e28f14af (see NOTICE)
#include "piano_fp_client.h"
#include "piano_fp_db.h"
#include <Security/AuthSession.h>
#include <OpenDirectory/OpenDirectory.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <SystemConfiguration/SystemConfiguration.h>
#include <bsm/audit.h>
#include <bsm/libbsm.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <fcntl.h>
#include <launch.h>
#include <libproc.h>
#include <mach/mach_time.h>
#include <membership.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>
#include <uuid/uuid.h>

#define DB_PATH PIANO_FP_STORAGE_BASE "metadata.v1"
#define OWNER_PATH PIANO_FP_STORAGE_BASE "owner"
#define LOCK_AGENT_PATH PIANO_FP_STORAGE_BASE "bin/piano_lock_agent"
#define PAM_PATH "/etc/pam.d/sudo_local"
#define LOCK_PAM_PATH "/etc/pam.d/screensaver"
#define PAM_LINE "auth sufficient " PIANO_FP_STORAGE_BASE "bin/pam_piano_fp.so\n"
static PianoFpClient client;
static GfEngine engine;
static uid_t owner;
static uuid_t owner_uuid;
static pthread_cond_t released = PTHREAD_COND_INITIALIZER;
static pthread_mutex_t operation = PTHREAD_MUTEX_INITIALIZER;
static atomic_bool sleeping;
static atomic_bool screen_locked = true;
// piano_lock_agent.c sends a heartbeat every two seconds. Expire after two missed samples.
static atomic_uint_least64_t console_deadline;
static uint64_t last_used;
static unsigned seen_epoch;
// PR 18 piano_fpd.c limits concurrent connections to 12 and closes after 60 s idle.
enum { MAX_CLIENTS = 12, IDLE_MS = 60000 };
static atomic_uint power_epoch;
static atomic_uint lock_epoch;
static atomic_uint clients;
static io_connect_t power_port;
typedef struct {
    int fd;
    uid_t peer, actor;
    unsigned epoch, lock_epoch;
    bool verifying, arm_committed;
    atomic_bool cancelled;
} Task;
static Task *active;
static bool deleting, maintaining;

static uint64_t now_ms(void) {
    return clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) / 1000000;
}
static bool same_owner(void) {
    uuid_t current;
    return !mbr_uid_to_uuid(owner, current) && !uuid_compare(owner_uuid, current);
}
static bool dir_safe(const char *path) {
    struct stat st;
    return !lstat(path, &st) && S_ISDIR(st.st_mode) && !st.st_uid && !(st.st_mode & 0022);
}
static bool storage_tree_safe(void) {
    return dir_safe("/private/var/piano") &&
           dir_safe("/private/var/piano/fingerprint") &&
           dir_safe("/private/var/piano/fingerprint/bin");
}
static bool read_owner(void) {
    int fd = open(OWNER_PATH, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return false;
    char text[80] = {0}, uuid_text[37] = {0}, extra;
    struct stat st;
    bool ok = !fstat(fd, &st) && S_ISREG(st.st_mode) && !st.st_uid &&
              st.st_nlink == 1 && (st.st_mode & 0777) == 0600 &&
              st.st_size > 0 && st.st_size < (off_t)sizeof(text) &&
              read(fd, text, (size_t)st.st_size) == st.st_size;
    close(fd);
    unsigned configured;
    if (!ok || sscanf(text, "%u %36s %c", &configured, uuid_text, &extra) != 2 ||
        configured < 500 || configured == UINT32_MAX || uuid_parse(uuid_text, owner_uuid)) return false;
    owner = configured;
    return same_owner();
}
static bool console_owner(void) {
    uid_t uid = (uid_t)-1;
    CFStringRef name = SCDynamicStoreCopyConsoleUser(NULL, &uid, NULL);
    if (!name) return false;
    CFRelease(name);
    return uid == owner;
}
static void peer_inspect(int fd, uid_t peer, bool *local_gui, bool *is_lock_agent) {
    *local_gui = false;
    *is_lock_agent = false;
    audit_token_t tok;
    socklen_t len = sizeof(tok);
    if (getsockopt(fd, SOL_LOCAL, LOCAL_PEERTOKEN, &tok, &len) != 0 || len != sizeof(tok)) return;
    // getpeereid reads LOCAL_PEERCRED. Require the same effective UID in the audit token.
    if (audit_token_to_euid(tok) != peer) return;
    SecuritySessionId session = audit_token_to_asid(tok), actual = 0;
    SessionAttributeBits flags = 0;
    if (!session || session == callerSecuritySession ||
        SessionGetInfo(session, &actual, &flags) || actual != session ||
        (flags & sessionIsRemote) || !(flags & sessionHasGraphicAccess)) return;
    *local_gui = true;
    pid_t pid = audit_token_to_pid(tok);
    if (pid > 0 && storage_tree_safe()) {
        char path[PROC_PIDPATHINFO_MAXSIZE];
        struct stat st;
        if (proc_pidpath(pid, path, (uint32_t)sizeof(path)) > 0 &&
            strcmp(path, LOCK_AGENT_PATH) == 0 &&
            lstat(LOCK_AGENT_PATH, &st) == 0 &&
            S_ISREG(st.st_mode) && st.st_uid == 0 && !(st.st_mode & 0022)) {
            *is_lock_agent = true;
        }
    }
}
static bool pam_entry_installed(const char *path) {
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return false;
    struct stat st;
    bool safe = !fstat(fd, &st) && S_ISREG(st.st_mode) && !st.st_uid &&
                st.st_nlink == 1 && !(st.st_mode & 022) && st.st_size <= 16384;
    FILE *file = safe ? fdopen(fd, "r") : NULL;
    if (!file) {
        close(fd);
        return false;
    }
    char line[256];
    bool found = false;
    while (fgets(line, sizeof(line), file)) {
        if (!strcmp(line, PAM_LINE)) { found = true; break; }
        if (!strchr(line, '\n')) {
            int c;
            do { c = fgetc(file); } while (c != '\n' && c != EOF);
        }
    }
    fclose(file);
    return found;
}
static bool pam_installed(void) {
    return pam_entry_installed(PAM_PATH);
}
static bool lock_pam_installed(void) {
    return pam_entry_installed(LOCK_PAM_PATH) || pam_entry_installed("/etc/pam.d/screensaver_new");
}
static void new_challenge(uint64_t *challenge) {
    do { arc4random_buf(challenge, sizeof(*challenge)); } while (!*challenge);
}
static bool emit(Task *task, FpReply reply) {
    reply.version = FP_VERSION;
    return fp_write_packet(task->fd, &reply, sizeof(reply), 750);
}
static bool keep_going(void *opaque) {
    Task *task = opaque;
    return now_ms() < atomic_load(&console_deadline) &&
           task->lock_epoch == atomic_load(&lock_epoch) && !atomic_load(&sleeping) && task->epoch == atomic_load(&power_epoch) &&
           !atomic_load(&task->cancelled) && !fp_disconnected(task->fd);
}
static void progress(void *opaque, GfEvent event) {
    Task *task = opaque;
    if (event.kind != GF_EVENT_PROGRESS && event.kind != GF_EVENT_RETRY && event.kind != GF_EVENT_ENROLLED)
        return;
    FpReply reply = {.frame = FP_PROGRESS, .value = event.remaining};
    reply.flags = event.kind == GF_EVENT_RETRY ? FP_RETRY : event.kind == GF_EVENT_ENROLLED ? FP_SAVING : 0;
    if (event.kind == GF_EVENT_RETRY)
        snprintf(reply.message, sizeof(reply.message), "Try a different area of your finger (Goodix %u).", event.error);
    else if (event.kind == GF_EVENT_ENROLLED)
        strlcpy(reply.message, "Saving fingerprint…", sizeof(reply.message));
    else
        snprintf(reply.message, sizeof(reply.message), "Lift your finger. %u samples remaining.", event.remaining);
    if (!emit(task, reply)) atomic_store(&task->cancelled, true);
}
static GfResult prepare_sensor(GfContinue go, void *context) {
    if (!go(context)) return GF_CANCELLED;
    unsigned epoch = atomic_load(&power_epoch);
    if (seen_epoch != epoch) {
        engine.ready = false;
        seen_epoch = epoch;
    }
    kern_return_t r = piano_fp_open(&client);
    if (r != KERN_SUCCESS) {
        engine.last_io = r;
        return GF_IO;
    }
    GfResult result = gf_init(&engine, go, context);
    if (result == GF_IO && !engine.ready &&
        (engine.last_io == kIOReturnOffline || engine.last_io == MACH_SEND_INVALID_DEST ||
         engine.last_io == kIOReturnNoDevice))
        piano_fp_close(&client);
    return result;
}
static FpCode report_gf(GfResult r, FpReply *reply) {
    switch (r) {
        case GF_OK: return FP_SUCCESS;
        case GF_TIMEOUT: return FP_TIMEOUT;
        case GF_CANCELLED: return FP_CANCELLED;
        case GF_NO_MATCH: return FP_NO_MATCH;
        case GF_FULL: return FP_FULL;
        case GF_STALE:
        case GF_IO:
        case GF_PROTOCOL:
        case GF_DEVICE:
            if (engine.init_step_valid) {
                const char *source = engine.init_source == GF_INIT_SYNTH ? "synth"
                                   : engine.init_source == GF_INIT_LEGACY ? "legacy" : "none";
                if (engine.init_step >= 2 && engine.init_step <= 7) {
                    const char *model = engine.init_step < 5 ? "asp" : "palm";
                    snprintf(reply->message, sizeof(reply->message),
                             "Sensor error %u (command %u, init %u %s %s c%u %u/%u, IOKit 0x%08x, SCM %d, QTEE %d, refusal %d, Goodix %u).",
                             r, engine.last_command, engine.init_step, source, model,
                             engine.init_chunk, engine.init_model_bytes, engine.init_model_total,
                             (uint32_t)engine.last_io, engine.last_scm, engine.last_qtee,
                             engine.last_refusal, engine.last_goodix);
                } else {
                    snprintf(reply->message, sizeof(reply->message),
                             "Sensor error %u (command %u, init %u %s, IOKit 0x%08x, SCM %d, QTEE %d, refusal %d, Goodix %u).",
                             r, engine.last_command, engine.init_step, source,
                             (uint32_t)engine.last_io, engine.last_scm, engine.last_qtee,
                             engine.last_refusal, engine.last_goodix);
                }
            } else {
                snprintf(reply->message, sizeof(reply->message),
                         "Sensor error %u (command %u, IOKit 0x%08x, SCM %d, QTEE %d, refusal %d, Goodix %u).",
                         r, engine.last_command, (uint32_t)engine.last_io, engine.last_scm,
                         engine.last_qtee, engine.last_refusal, engine.last_goodix);
            }
            return FP_UNAVAILABLE;
    }
    return FP_FAILED;
}
static FpCode metadata_error(FpReply *reply) {
    strlcpy(reply->message, "Could not read or commit fingerprint metadata.", sizeof(reply->message));
    return FP_FAILED;
}
// Only the engine owner reads or advances this process-local high-water mark.
static uint64_t metadata_generation;
static bool commit_metadata(FpDb *db) {
    bool durable = fp_db_write(DB_PATH, db);
    metadata_generation = db->generation;
    return durable;
}
static FpCode set_policy(const FpRequest *req, FpDb *db, FpReply *reply) {
    if (!console_owner() || atomic_load(&screen_locked)) return FP_DENIED;
    uint32_t flag = req->action == FP_SUDO_SET ? FP_SUDO_ENABLED
                  : FP_LOCK_REQUESTED;
    if (req->value && flag == FP_SUDO_ENABLED && (!db->count || !pam_installed())) {
        strlcpy(reply->message, "Enroll a finger and install the opt-in sudo_local entry first.", sizeof(reply->message));
        return FP_UNAVAILABLE;
    }
    bool lock_installed = (reply->flags & FP_LOCK_READY) != 0;
    if (req->value && flag == FP_LOCK_REQUESTED && (!lock_installed || !db->count)) {
        strlcpy(reply->message, "Enroll a finger and install the lock-screen PAM entry first.", sizeof(reply->message));
        return FP_UNAVAILABLE;
    }
    FpDb updated = *db;
    if (req->value) updated.flags |= flag;
    else updated.flags &= ~flag;
    if (!commit_metadata(&updated)) return metadata_error(reply);
    *db = updated;
    return FP_SUCCESS;
}
static FpCode enumerate(const FpDb *db, FpReply *reply) {
    size_t count;
    GfFinger ids[GF_MAX_FINGERS];
    GfResult r = gf_list(&engine, ids, &count);
    if (r != GF_OK) return report_gf(r, reply);
    if (!fp_db_matches(db, ids, count)) return metadata_error(reply);
    return FP_SUCCESS;
}
static FpCode verify(Task *task, FpDb *db, bool sudo_auth, FpReply *reply) {
    if (!db->count || !console_owner() || atomic_load(&screen_locked) ||
        (sudo_auth && (!(db->flags & FP_SUDO_ENABLED) || !pam_installed()))) return FP_DENIED;
    if (!emit(task, (FpReply){.frame = FP_PROMPT, .message = "Touch the fingerprint sensor."}))
        return FP_CANCELLED;
    GfFinger matched;
    uint64_t challenge;
    new_challenge(&challenge);
    GfResult r = gf_verify(&engine, sudo_auth ? 8000 : 25000, challenge, keep_going,
                           sudo_auth ? NULL : progress, task, &matched);
    *(volatile uint64_t *)&challenge = 0;
    if (r != GF_OK) return report_gf(r, reply);
    if (!keep_going(task) || !same_owner() || !console_owner() || atomic_load(&screen_locked))
        return FP_CANCELLED;
    FpRecord *finger = fp_db_find(db, matched);
    if (!finger) return FP_NO_MATCH;
    if (!sudo_auth) {
        reply->gid = matched.gid;
        reply->fid = matched.fid;
        memcpy(reply->name, finger->name, sizeof(reply->name));
    }
    return FP_SUCCESS;
}
static FpCode verify_lock(Task *task, FpDb *db, FpReply *reply) {
    if (!atomic_load(&screen_locked) || !db->count || !console_owner()) return FP_DENIED;
    if (!keep_going(task)) return FP_CANCELLED;
    GfResult r = prepare_sensor(keep_going, task);
    if (r != GF_OK) return report_gf(r, reply);
    FpCode code = enumerate(db, reply);
    if (code != FP_SUCCESS) return code;
    GfFinger matched;
    PianoFpBioRequest bio = {.uid = owner};
    new_challenge(&bio.challenge);
    r = gf_verify(&engine, 10000, bio.challenge, keep_going, NULL, task, &matched);
    if (r != GF_OK) code = report_gf(r, reply);
    else if (!fp_db_find(db, matched)) code = FP_NO_MATCH;
    else if (!same_owner() || !console_owner() || !atomic_load(&screen_locked) || !keep_going(task))
        code = FP_CANCELLED;
    if (code == FP_SUCCESS) {
        // Serialize the last cancellation check with FP_CANCEL and delete.
        // Keep the selector itself outside the ownership lock.
        pthread_mutex_lock(&operation);
        if (atomic_load(&task->cancelled)) code = FP_CANCELLED;
        else task->arm_committed = true;
        pthread_mutex_unlock(&operation);
    }
    if (code != FP_SUCCESS) {
        piano_fp_wipe_bio_request(&bio);
        return code;
    }

    // The kernel retains the match across gf_verify's final Cancel. No retry.
    bio.fid = matched.fid;
    kern_return_t result = piano_fp_arm_bio_unlock(&client, &bio);
    reply->value = (uint32_t)result;
    const char *message;
    switch (result) {
        case KERN_SUCCESS: message = "Native biometric unlock armed."; break;
        case kIOReturnUnsupported:
            message = "Native biometric unlock unsupported. Check driver and piano-fp-native=1.";
            code = FP_UNAVAILABLE;
            break;
        case kIOReturnNotPermitted:
            message = "Native biometric unlock denied. Use your password.";
            code = FP_DENIED;
            break;
        case kIOReturnNotReady:
            message = "Native biometric unlock not ready. Use your password.";
            code = FP_UNAVAILABLE;
            break;
        default: message = "Native biometric unlock failed."; code = FP_FAILED; break;
    }
    snprintf(reply->message, sizeof(reply->message), "%s", message);
    return code;
}
// Reconciliation remains under exclusive ownership even if the peer left.
static bool rollback_owner(void *ctx) {
    (void)ctx;
    return same_owner();
}
static GfResult recover_enrollment(bool *reopened) {
    bool connected = client.connection != 0;
    GfResult r = prepare_sensor(rollback_owner, NULL);
    // DbSave may have reached the sensor before the old handle died.
    // Only retry if preparation closed that handle, once per enrollment.
    if (r == GF_IO && connected && !client.connection && !*reopened) {
        *reopened = true;
        return prepare_sensor(rollback_owner, NULL);
    }
    return r;
}
static FpCode enroll(Task *task, const FpRequest *req, FpDb *db, FpReply *reply) {
    if (db->count >= GF_MAX_FINGERS) return FP_FULL;
    if (!console_owner()) return FP_DENIED;
    if (!emit(task, (FpReply){.frame = FP_PROMPT, .message = "Touch and lift your finger repeatedly."}))
        return FP_CANCELLED;
    // enumerate() established an exact baseline under exclusive ownership.
    GfFinger id = {0};
    engine.last_command = 0;
    GfResult r = gf_enroll(&engine, 180000, keep_going, progress, task, &id);
    // Recovery may reinitialize the engine before metadata is committed.
    const bool unbound = engine.binding_status == PianoFpBindingUnbound;
    FpCode failure = r == GF_OK ? FP_SUCCESS : report_gf(r, reply);
    // gf_enroll checks its own list before DbSave. finish_operation preserves
    // the failing command across cancel, even when capture already filled id.
    if (engine.last_command != PianoFpDbSave || !id.fid || id.gid != GF_GROUP || fp_db_find(db, id))
        return r == GF_OK ? report_gf(GF_PROTOCOL, reply) : failure;

    FpDb updated = *db;
    FpRecord *record = &updated.records[updated.count++];
    record->uid = owner;
    record->id = id;
    if (req->name[0]) memcpy(record->name, req->name, sizeof(record->name));
    else snprintf(record->name, sizeof(record->name), "Fingerprint %u", id.fid);

    // A failed save command may still have reached the TA. Compensate only
    // when the entire observed delta is the one new enrollment.
    bool reopened = false;
    if (!engine.ready) {
        GfResult recovery = recover_enrollment(&reopened);
        if (recovery != GF_OK) return r == GF_OK ? report_gf(recovery, reply) : failure;
    }
    FpCode code = enumerate(&updated, reply);
    if (code != FP_SUCCESS && !engine.ready && recover_enrollment(&reopened) == GF_OK)
        code = enumerate(&updated, reply);
    if (code != FP_SUCCESS) return r == GF_OK ? code : failure;
    if (r == GF_OK) {
        if (!keep_going(task) || !same_owner() || !console_owner() || atomic_load(&screen_locked))
            failure = FP_CANCELLED;
        else if (!commit_metadata(&updated)) {
            failure = metadata_error(reply);
            // Never undo a published record after a directory fsync failure.
            if (updated.generation != db->generation) return failure;
        }
    }
    if (failure != FP_SUCCESS) {
        FpDb current;
        if (!same_owner() || !fp_db_read(DB_PATH, owner, &current) ||
            current.generation != db->generation || fp_db_find(&current, id) ||
            gf_delete(&engine, id) != GF_OK || enumerate(db, reply) != FP_SUCCESS)
            syslog(LOG_WARNING, "Could not confirm enrollment rollback for FID %u", id.fid);
        return failure;
    }
    *db = updated;
    if (unbound) {
        syslog(LOG_WARNING, "Fingerprint saved without native unlock binding");
        snprintf(reply->message, sizeof(reply->message), "Fingerprint saved. Native unlock unavailable.");
    }
    reply->gid = id.gid;
    reply->fid = id.fid;
    memcpy(reply->name, record->name, sizeof(reply->name));
    return FP_SUCCESS;
}
static FpCode remove_owned(Task *task, FpDb *db, const FpRequest *req, FpReply *reply) {
    if (!console_owner() || atomic_load(&screen_locked)) return FP_DENIED;
    for (size_t i = db->count; i > 0; --i) {
        GfFinger id;
        if (!fp_db_owned_id(db, owner, i - 1, &id)) return FP_DENIED;
        if (req->action == FP_DELETE && id.fid != req->fid) continue;
        if (!keep_going(task) || !console_owner()) return FP_CANCELLED;
        GfResult r = gf_delete(&engine, id);
        if (r != GF_OK) return report_gf(r, reply);
        fp_db_remove(db, i - 1);
        FpCode code = enumerate(db, reply);
        if (code != FP_SUCCESS) return code;
        if (!commit_metadata(db)) return metadata_error(reply);
        if (req->action == FP_DELETE) return FP_SUCCESS;
    }
    return req->action == FP_DELETE ? FP_NOT_FOUND : FP_SUCCESS;
}
static FpCode status(FpReply *reply) {
    PianoFpInfo info;
    kern_return_t open = piano_fp_open(&client);
    if (open != KERN_SUCCESS) {
        engine.last_io = open;
        return report_gf(GF_IO, reply);
    }
    GfResult r = gf_info(&engine, &info);
    if (r != GF_OK) return report_gf(r, reply);
    snprintf(reply->message, sizeof(reply->message),
             "ABI %u state 0x%x generation %u controller 0x%x chip 0x%02x GPIO85 level %u edges %u SCM %d QTEE %d fs %u",
             info.abiVersion, info.state, info.generation, info.controller, engine.chip, info.irqLevel,
             info.irqCount, info.lastScm, info.lastQtee, info.lastStorageError);
    return FP_SUCCESS;
}

static FpCode send_fingers(Task *task, const FpDb *db) {
    for (size_t i = 0; i < db->count; ++i) {
        const FpRecord *record = &db->records[i];
        FpReply frame = {.frame = FP_FINGER, .gid = record->id.gid, .fid = record->id.fid};
        memcpy(frame.name, record->name, sizeof(frame.name));
        if (!emit(task, frame)) return FP_CANCELLED;
    }
    return FP_SUCCESS;
}
// Prompt in the broker. Neither the CLI nor the socket handles the owner password.
static bool authenticate(const FpRequest *req) {
    uid_t uid;
    CFStringRef name = SCDynamicStoreCopyConsoleUser(NULL, &uid, NULL);
    if (!name) return false;
    ODNodeRef node = uid == owner ? ODNodeCreateWithNodeType(NULL, NULL, kODNodeTypeLocalNodes, NULL) : NULL;
    ODRecordRef record = node ? ODNodeCopyRecord(node, kODRecordTypeUsers, name, NULL, NULL) : NULL;
    CFRelease(name);
    if (node) CFRelease(node);
    if (!record) return false;
    CFArrayRef ids = ODRecordCopyValues(record, kODAttributeTypeGUID, NULL);
    uuid_string_t guid;
    uuid_unparse_upper(owner_uuid, guid);
    CFStringRef expected = CFStringCreateWithCString(NULL, guid, kCFStringEncodingASCII);
    bool valid = ids && expected && CFArrayGetCount(ids) == 1 &&
        CFGetTypeID(CFArrayGetValueAtIndex(ids, 0)) == CFStringGetTypeID() &&
        CFStringCompare(CFArrayGetValueAtIndex(ids, 0), expected, kCFCompareCaseInsensitive) == kCFCompareEqualTo;
    if (ids) CFRelease(ids);
    if (expected) CFRelease(expected);
    if (!valid) { CFRelease(record); return false; }
    CFStringRef action = req->action == FP_ENROLL ? CFSTR("Enroll fingerprint · 录入指纹 · 錄入指紋") :
        req->action == FP_DELETE_ALL ? CFSTR("Delete all fingerprints · 删除全部指纹 · 刪除全部指紋") :
        req->action == FP_DELETE ? CFSTR("Delete fingerprint · 删除指纹 · 刪除指紋") :
        req->action == FP_RENAME ? CFSTR("Rename fingerprint · 重命名指纹 · 重新命名指紋") :
        req->value ? CFSTR("Enable sudo fingerprint · 启用 sudo 指纹 · 啟用 sudo 指紋") :
        CFSTR("Disable fingerprint policy · 停用指纹策略 · 停用指紋政策");
    const void *keys[] = {kCFUserNotificationAlertHeaderKey, kCFUserNotificationTextFieldTitlesKey,
                          kCFUserNotificationAlternateButtonTitleKey};
    const void *values[] = {action, CFSTR("macOS password · 密码 · 密碼"), CFSTR("Cancel · 取消")};
    CFDictionaryRef options = CFDictionaryCreate(NULL, keys, values, 3, NULL, NULL);
    CFUserNotificationRef prompt = options ? CFUserNotificationCreate(NULL, FP_AUTH_SECONDS,
        CFUserNotificationSecureTextField(0), NULL, options) : NULL;
    if (options) CFRelease(options);
    CFOptionFlags flags;
    bool ok = false;
    if (prompt && !CFUserNotificationReceiveResponse(prompt, FP_AUTH_SECONDS, &flags) &&
        flags == kCFUserNotificationDefaultResponse) {
        CFStringRef password = CFUserNotificationGetResponseValue(prompt, kCFUserNotificationTextFieldValuesKey, 0);
        ok = password && CFStringGetLength(password) && ODRecordVerifyPassword(record, password, NULL);
    }
    if (prompt) CFRelease(prompt);
    CFRelease(record);
    return ok && same_owner() && console_owner() && !atomic_load(&screen_locked);
}
static bool is_delete(uint32_t action) {
    return action == FP_DELETE || action == FP_DELETE_ALL;
}

static FpCode perform(Task *task, const FpRequest *req, FpReply *reply) {
    if (!keep_going(task)) return FP_CANCELLED;
    if (req->action == FP_LOCK_SET && req->value) return FP_DENIED;
    if (!is_delete(req->action) && fp_requires_auth(req->action) && !authenticate(req)) return FP_DENIED;
    if (!keep_going(task)) return FP_CANCELLED;
    if (req->action == FP_STATUS) return status(reply);
    FpDb db;
    if (!fp_db_read(DB_PATH, owner, &db) || db.generation < metadata_generation)
        return metadata_error(reply);
    metadata_generation = db.generation;
    reply->flags |= db.flags;
    if (req->action == FP_SUMMARY) {
        reply->value = db.count;
        return send_fingers(task, &db);
    }
    if (req->action == FP_SUDO_CHECK)
        return (db.flags & FP_SUDO_ENABLED) && db.count && pam_installed() ? FP_SUCCESS : FP_DENIED;
    if (req->action == FP_SUDO_SET || req->action == FP_LOCK_SET) {
        FpCode code = set_policy(req, &db, reply);
        reply->flags = db.flags | (reply->flags & (FP_PAM_INSTALLED | FP_LOCK_READY));
        return code;
    }
    if (req->action == FP_LOCK_VERIFY && (!(reply->flags & FP_LOCK_READY) || !(db.flags & FP_LOCK_REQUESTED)))
        return FP_DENIED;
    if (req->action == FP_LOCK_VERIFY || req->action == FP_BIO_UNLOCK)
        return verify_lock(task, &db, reply);
    if (req->action == FP_SUDO_VERIFY && (!(db.flags & FP_SUDO_ENABLED) || !db.count ||
                                          !pam_installed())) return FP_DENIED;
    GfResult r = prepare_sensor(keep_going, task);
    if (r != GF_OK) return report_gf(r, reply);
    if (req->action == FP_INIT) return status(reply);
    if (req->action == FP_PROBE_IRQ) {
        PianoFpIrqStatus irq;
        r = gf_probe_irq(&engine, 1000, &irq);
        if (r == GF_OK) snprintf(reply->message, sizeof(reply->message), "GPIO85 level %u count %u flags 0x%x generation %u",
                                 irq.level, irq.count, irq.flags, irq.generation);
        return report_gf(r, reply);
    }
    FpCode code = enumerate(&db, reply);
    if (code != FP_SUCCESS) return code;
    reply->flags = db.flags | (reply->flags & (FP_PAM_INSTALLED | FP_LOCK_READY));
    switch (req->action) {
        case FP_LIST:
            return send_fingers(task, &db);
        case FP_VERIFY: return verify(task, &db, false, reply);
        case FP_SUDO_VERIFY: return verify(task, &db, true, reply);
        case FP_ENROLL: return enroll(task, req, &db, reply);
        case FP_DELETE:
        case FP_DELETE_ALL: {
            FpCode result = remove_owned(task, &db, req, reply);
            reply->flags = db.flags | (reply->flags & (FP_PAM_INSTALLED | FP_LOCK_READY));
            return result;
        }
        case FP_RENAME: {
            if (!console_owner() || atomic_load(&screen_locked)) return FP_DENIED;
            FpRecord *record = fp_db_find(&db, (GfFinger){GF_GROUP, req->fid});
            if (!record) return FP_NOT_FOUND;
            memcpy(record->name, req->name, sizeof(record->name));
            return commit_metadata(&db) ? FP_SUCCESS : metadata_error(reply);
        }
        default: return FP_INVALID;
    }
}
// The verify loop normally sleeps for up to 200 ms. Shorten only its IRQ
// waits, leaving cancellation and all cleanup on the engine owner thread.
static GfTransport transport;
static int32_t sensor_call(void *ctx, uint32_t selector, const void *in, size_t in_size,
                           void *out, size_t out_size) {
    // piano_gfpia.c capture() checks cancellation between waits. Reserve
    // the rest of the 45 ms budget for finish_operation() and scheduling.
    enum { VERIFY_POLL_MS = 10 };
    PianoFpIrqWaitRequest wait;
    if (selector == PianoFpIrqWait && in_size == sizeof(wait) && active && active->verifying) {
        memcpy(&wait, in, sizeof(wait));
        if (wait.timeoutMs > VERIFY_POLL_MS) wait.timeoutMs = VERIFY_POLL_MS;
        in = &wait;
    }
    return transport.call(ctx, selector, in, in_size, out, out_size);
}

// operation protects ownership, never held across I/O or password prompts.
// Reserve the next turn before prompting so enrollment cannot race a delete.
static bool preempt_verify(void) {
    uint64_t deadline = now_ms() + 45;
    if (!active->arm_committed) atomic_store(&active->cancelled, true);
    while (active) {
        uint64_t now = now_ms();
        if (now >= deadline) return false;
#ifdef __APPLE__
        struct timespec delay = {0, (long)(deadline - now) * 1000000};
        int rc = pthread_cond_timedwait_relative_np(&released, &operation, &delay);
#else
        struct timespec end = {deadline / 1000, (long)(deadline % 1000) * 1000000};
        int rc = pthread_cond_clockwait(&released, &operation, CLOCK_MONOTONIC, &end);
#endif
        if (rc) return false;
    }
    return now_ms() <= deadline;
}

static FpCode dispatch_request(Task *task, const FpRequest *req, FpReply *reply) {
    bool remove = is_delete(req->action);
    pthread_mutex_lock(&operation);
    if (maintaining || deleting || (active && !(remove && active->verifying))) {
        pthread_mutex_unlock(&operation);
        return FP_BUSY;
    }
    if (remove) {
        deleting = true;
        pthread_mutex_unlock(&operation);
        FpCode code = FP_SUCCESS;
        if (!keep_going(task)) code = FP_CANCELLED;
        else if (!authenticate(req)) code = FP_DENIED;
        else if (!keep_going(task)) code = FP_CANCELLED;
        pthread_mutex_lock(&operation);
        if (code == FP_SUCCESS && active && !preempt_verify()) code = FP_TIMEOUT;
        deleting = false;
        if (code != FP_SUCCESS) {
            pthread_mutex_unlock(&operation);
            return code;
        }
    }
    bool pam = req->action == FP_SUDO_VERIFY || req->action == FP_LOCK_VERIFY;
    task->actor = pam ? owner : task->peer;
    task->verifying = pam || req->action == FP_VERIFY || req->action == FP_BIO_UNLOCK;
    task->arm_committed = false;
    active = task;
    pthread_mutex_unlock(&operation);

    FpCode code = perform(task, req, reply);
    if (task->verifying && !task->arm_committed && code == FP_SUCCESS && !keep_going(task)) code = FP_CANCELLED;
    pthread_mutex_lock(&operation);
    if (task->verifying && !task->arm_committed && atomic_load(&task->cancelled)) code = FP_CANCELLED;
    if (req->action != FP_SUMMARY) last_used = now_ms();
    active = NULL;
    pthread_cond_signal(&released);
    pthread_mutex_unlock(&operation);
    return code;
}

static FpCode cancel_active(uid_t peer) {
    FpCode code = FP_NOT_FOUND;
    pthread_mutex_lock(&operation);
    if (active && !active->arm_committed && fp_cancel_allowed(peer, active->actor, true)) {
        atomic_store(&active->cancelled, true);
        code = FP_SUCCESS;
    }
    pthread_mutex_unlock(&operation);
    return code;
}

static void *serve(void *descriptor) {
    int fd = (int)(intptr_t)descriptor;
    Task task = {.fd = fd, .epoch = atomic_load(&power_epoch), .lock_epoch = atomic_load(&lock_epoch)};
    gid_t group;
    FpRequest req;
    if (getpeereid(fd, &task.peer, &group) ||
        !fp_read_packet(fd, &req, sizeof(req), 1200)) goto done;
    FpReply reply = {.frame = FP_RESULT};
    reply.flags = (pam_installed() ? FP_PAM_INSTALLED : 0) | (lock_pam_installed() ? FP_LOCK_READY : 0);
    reply.code = same_owner() ? fp_authorize(&req, task.peer, owner) : FP_DENIED;
    if (reply.code == FP_SUCCESS) {
        bool local_gui = false, is_lock_agent = false;
        peer_inspect(fd, task.peer, &local_gui, &is_lock_agent);
        if (!console_owner() || !fp_peer_policy_allows((FpAction)req.action, local_gui, is_lock_agent, atomic_load(&screen_locked))) {
            reply.code = FP_DENIED;
        }
    }
    if (reply.code == FP_SUCCESS && req.action == FP_CANCEL) {
        reply.code = cancel_active(task.peer);
    } else if (reply.code == FP_SUCCESS && req.action == FP_PING) {
        strlcpy(reply.message, "piano-fpd is reachable.", sizeof(reply.message));
    } else if (reply.code == FP_SUCCESS && req.action == FP_LOCK_EVENT) {
        if (!console_owner()) {
            reply.code = FP_DENIED;
        } else {
            bool locked = req.value != 0;
            atomic_store(&console_deadline, now_ms() + 5000);
            bool prev = atomic_exchange(&screen_locked, locked);
            if (prev != locked)
                atomic_fetch_add(&lock_epoch, 1);
        }
    } else if (reply.code == FP_SUCCESS) {
        reply.code = dispatch_request(&task, &req, &reply);
    }
    (void)emit(&task, reply);
done:
    close(fd);
    atomic_fetch_sub(&clients, 1);
    return NULL;
}

static void power_changed(void *ref, io_service_t service, natural_t type, void *arg) {
    (void)ref;
    (void)service;
    switch (type) {
        case kIOMessageCanSystemSleep:
            IOAllowPowerChange(power_port, (long)arg);
            break;
        case kIOMessageSystemWillSleep: {
            atomic_store(&sleeping, true);
            atomic_store(&screen_locked, true);
            atomic_store(&console_deadline, 0);
            atomic_fetch_add(&power_epoch, 1);
            IOAllowPowerChange(power_port, (long)arg);
            break;
        }
        case kIOMessageSystemHasPoweredOn: {
            atomic_fetch_add(&power_epoch, 1);
            atomic_store(&sleeping, false);
            break;
        }
        default: break;
    }
}
static void maintain(void) {
    pthread_mutex_lock(&operation);
    if (active || deleting || maintaining) {
        pthread_mutex_unlock(&operation);
        return;
    }
    maintaining = true;
    pthread_mutex_unlock(&operation);
    uint64_t now = now_ms();
    if (client.connection && now - last_used >= IDLE_MS) {
        if (engine.ready && !atomic_load(&sleeping) && gf_release(&engine) != GF_OK)
            syslog(LOG_WARNING, "Idle sensor release failed, closing the user client");
        piano_fp_close(&client);
        engine.ready = false;
    }
    pthread_mutex_lock(&operation);
    maintaining = false;
    pthread_mutex_unlock(&operation);
}

int main(void) {
    openlog("piano-fpd", LOG_PID, LOG_AUTH);
    if (geteuid() || !storage_tree_safe() || !read_owner()) {
        syslog(LOG_ERR, "Root-owned /private/var/piano/fingerprint directory chain and owner file are required");
        return 1;
    }
    int *listeners = NULL;
    size_t count = 0;
    int error = launch_activate_socket("Fingerprint", &listeners, &count);
    if (error || count != 1) {
        syslog(LOG_ERR, "Socket activation failed: %d", error);
        free(listeners);
        return 1;
    }
    int listener = listeners[0];
    free(listeners);
    if (fcntl(listener, F_SETFD, FD_CLOEXEC) || fcntl(listener, F_SETFL, O_NONBLOCK)) return 1;
    transport = piano_fp_transport(&client);
    engine.io = transport;
    engine.io.call = sensor_call;
    IONotificationPortRef notify = NULL;
    io_object_t registration = IO_OBJECT_NULL;
    power_port = IORegisterForSystemPower(NULL, &notify, power_changed, &registration);
    if (!power_port || !notify) {
        syslog(LOG_ERR, "Could not register for system power notifications");
        return 1;
    }
    dispatch_queue_t power_queue = dispatch_queue_create("org.unixnu.piano-fingerprint.power", DISPATCH_QUEUE_SERIAL);
    IONotificationPortSetDispatchQueue(notify, power_queue);
    for (;;) {
        struct pollfd waiting = {listener, POLLIN, 0};
        int rc = poll(&waiting, 1, 1000);
        if (rc < 0 && errno == EINTR) continue;
        if (rc < 0 || (waiting.revents & (POLLERR | POLLHUP | POLLNVAL))) return 1;
        if (rc > 0) {
            int fd = accept(listener, NULL, NULL), on = 1;
            if (fd >= 0) {
                if (atomic_load(&clients) >= MAX_CLIENTS || fcntl(fd, F_SETFD, FD_CLOEXEC) ||
                    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on))) close(fd);
                else {
                    pthread_t thread;
                    atomic_fetch_add(&clients, 1);
                    if (!pthread_create(&thread, NULL, serve, (void *)(intptr_t)fd)) pthread_detach(thread);
                    else { close(fd); atomic_fetch_sub(&clients, 1); }
                }
            }
        }
        maintain();
    }
}
