// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: mccding/Snapdragon8Elite-Hackintosh PR 18 @ e28f14af (see NOTICE)
#include "piano_ipc.h"
#include "piano_gfpia.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const struct { const char *name; FpAction action; int operands; uint32_t value; } commands[] = {
    {"summary", FP_SUMMARY, 0, 0},
    {"daemon-ping", FP_PING, 0, 0}, {"status", FP_STATUS, 0, 0}, {"init", FP_INIT, 0, 0},
    {"probe-irq", FP_PROBE_IRQ, 0, 0}, {"enroll", FP_ENROLL, -1, 0}, {"verify", FP_VERIFY, 0, 0},
    {"list", FP_LIST, 0, 0}, {"delete", FP_DELETE, 1, 0}, {"delete-all", FP_DELETE_ALL, 0, 0},
    {"rename", FP_RENAME, 2, 0}, {"cancel", FP_CANCEL, 0, 0},
    {"sudo-on", FP_SUDO_SET, 0, 1}, {"sudo-off", FP_SUDO_SET, 0, 0},
    {"bio-unlock", FP_BIO_UNLOCK, 0, 0}, {"lock-off", FP_LOCK_SET, 0, 0},
};
static void event(const FpReply *reply, void *frames) {
    if (frames) { fwrite(reply, sizeof(*reply), 1, stdout); fflush(stdout); return; }
    if (reply->frame == FP_FINGER) printf("%u\t%u\t%s\n", reply->gid, reply->fid, reply->name);
    else if (reply->message[0]) fprintf(stderr, "%s\n", reply->message);
    fflush(stdout);
}
static bool parse_id(const char *s, uint32_t *id) {
    if (*s < '0' || *s > '9') return false;
    char *end;
    errno = 0;
    unsigned long value = strtoul(s, &end, 0);
    if (errno || *end || !value || value > UINT32_MAX) return false;
    *id = (uint32_t)value;
    return true;
}
#ifndef FP_PAM_MODULE
#define FP_PAM_MODULE PIANO_FP_STORAGE_BASE "bin/pam_piano_fp.so"
#endif

typedef struct {
    uint32_t ids[GF_MAX_FINGERS];
    unsigned count;
    bool invalid;
} DoctorRecords;

// Never pass metadata through event(), including prompts and diagnostic text.
static void doctor_record(const FpReply *frame, void *context) {
    DoctorRecords *records = context;
    if (frame->frame != FP_FINGER || frame->code != FP_SUCCESS ||
        frame->gid != GF_GROUP || !frame->fid || !frame->name[0] ||
        frame->flags || frame->value || records->count >= GF_MAX_FINGERS) {
        records->invalid = true;
        return;
    }
    for (unsigned i = 0; i < records->count; ++i) {
        if (records->ids[i] == frame->fid) records->invalid = true;
    }
    records->ids[records->count++] = frame->fid;
}

static int doctor(void) {
    // fp_exchange collapses malformed replies and connection failures into
    // FP_UNAVAILABLE. Read the single ping result with the IPC packet helpers
    // and the same write/read budgets as fp_exchange for FP_PING.
    FpRequest req = {.version = FP_VERSION, .action = FP_PING};
    FpReply reply;
    int fd = fp_connect();
    bool received = fd >= 0 && fp_write_packet(fd, &req, sizeof(req), 1000) &&
                    fp_read_packet(fd, &reply, sizeof(reply), 12000);
    if (fd >= 0) close(fd);
    if (!received) {
        puts("state=unreachable");
        return FP_UNAVAILABLE;
    }
    if (reply.version != FP_VERSION || reply.frame != FP_RESULT || reply.code != FP_SUCCESS ||
        reply.gid || reply.fid || reply.value || reply.flags & ~(FP_PAM_INSTALLED | FP_LOCK_READY) ||
        !fp_name_valid(reply.name) || !memchr(reply.message, 0, sizeof(reply.message)))
        goto unavailable;

    req.action = FP_SUMMARY;
    DoctorRecords records = {0};
    if (fp_exchange(&req, doctor_record, &records, &reply) != FP_SUCCESS ||
        records.invalid || records.count != reply.value || reply.gid || reply.fid ||
        reply.flags & ~(FP_SUDO_ENABLED | FP_LOCK_REQUESTED | FP_LOCK_READY | FP_PAM_INSTALLED))
        goto unavailable;

    // The broker checks sudo_local. File presence alone cannot attest a live match.
    struct stat st;
    bool module = !lstat(FP_PAM_MODULE, &st) && S_ISREG(st.st_mode) && st.st_size > 0;
    bool pam = reply.flags & FP_PAM_INSTALLED;
    bool sudo_enabled = reply.flags & FP_SUDO_ENABLED;
    bool disabled = !records.count || !sudo_enabled;
    bool available = pam && module;
    const char *state = disabled ? "disabled" : available ? "ready-for-live-test" : "unavailable";
    printf("state=%s count=%u sudo=%u lock=%u pam=%u module=%u\n", state, records.count,
           sudo_enabled, !!(reply.flags & FP_LOCK_REQUESTED), pam, module);
    return disabled || available ? FP_SUCCESS : FP_UNAVAILABLE;

unavailable:
    puts("state=unavailable");
    return FP_UNAVAILABLE;
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "doctor")) return doctor();
    bool frames = argc > 1 && !strcmp(argv[1], "--frames");
    if (frames) { --argc; ++argv; }
    FpRequest req = {.version = FP_VERSION};
    for (size_t i = 0; argc > 1 && i < sizeof(commands) / sizeof(*commands); ++i) {
        if (strcmp(argv[1], commands[i].name)) continue;
        int args = argc - 2, expected = commands[i].operands;
        if (expected == -1 ? args <= 1 : args == expected) {
            req.action = commands[i].action;
            req.value = commands[i].value;
        }
        break;
    }
    if (!req.action) {
        fprintf(stderr, "usage: piano-fp-cli {doctor|summary|daemon-ping|status|init|probe-irq|enroll [name]|verify|bio-unlock|list|delete fid|delete-all|rename fid name|cancel|sudo-on|sudo-off|lock-off}\n");
        return 2;
    }
    if ((req.action == FP_DELETE || req.action == FP_RENAME) && !parse_id(argv[2], &req.fid)) {
        fprintf(stderr, "Invalid fingerprint ID.\n");
        return 2;
    }
    if ((req.action == FP_ENROLL && argc == 3) || req.action == FP_RENAME) {
        if (strlcpy(req.name, argv[argc - 1], sizeof(req.name)) >= sizeof(req.name) || !fp_name_valid(req.name)) {
            fprintf(stderr, "Fingerprint name must fit in 63 UTF-8 bytes.\n");
            return 2;
        }
    }
    FpReply reply;
    FpCode code = fp_exchange(&req, event, frames ? &frames : NULL, &reply);
    if (frames) { if (reply.version) event(&reply, &frames); return code; }
    if (req.action == FP_SUMMARY && code == FP_SUCCESS)
        printf("ready count=%u sudo=%u pam=%u\n", reply.value, !!(reply.flags & FP_SUDO_ENABLED),
               !!(reply.flags & FP_PAM_INSTALLED));
    if (code != FP_SUCCESS) {
        static const char *const messages[] = {
            "", "Invalid request.", "Access denied or authentication disabled.", "Fingerprint sensor is busy.",
            "Fingerprint service unavailable.", "Fingerprint scan timed out.", "Operation cancelled.",
            "No matching fingerprint.", "Fingerprint or active operation could not be found.",
            "Fingerprint storage is full.", "Fingerprint operation failed."
        };
        fprintf(stderr, "%s\n", reply.message[0] ? reply.message : messages[code]);
        return code;
    }
    if (reply.message[0]) puts(reply.message);
    else if (req.action == FP_VERIFY || req.action == FP_ENROLL)
        printf("%s %u:%u %s\n", req.action == FP_VERIFY ? "Matched" : "Enrolled", reply.gid, reply.fid, reply.name);
    else if (req.action == FP_LIST && reply.value)
        fprintf(stderr, "%u on-sensor template(s) do not belong to the configured account.\n", reply.value);
    else if (req.action == FP_SUDO_SET || req.action == FP_LOCK_SET)
        printf("Policy updated (flags=0x%x).\n", reply.flags);
    return 0;
}
