// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "piano_ipc.h"
#include <assert.h>
#include <pwd.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define PIANO_PAM_TEST
#define PAM_EXTERN
enum { PAM_SUCCESS, PAM_IGNORE, PAM_SERVICE, PAM_RHOST, PAM_USER, PAM_RUSER, PAM_TEXT_INFO, PAM_CONV };
enum { AU_SESSION_FLAG_IS_REMOTE = 1, AU_SESSION_FLAG_HAS_GRAPHIC_ACCESS = 2, PAM_SILENT = 4 };
struct auditinfo_addr { unsigned ai_flags; };
struct pam_message { int style; const char *text; };
struct pam_response { char *resp; };
struct pam_conv {
    int (*conv)(int, const struct pam_message **, struct pam_response **, void *);
    void *appdata_ptr;
};
typedef struct { const char *items[8]; } pam_handle_t;
static uid_t uid = 501, mock_caller;
static unsigned session = AU_SESSION_FLAG_HAS_GRAPHIC_ACCESS;
static FpCode result;
static int calls;
#define getuid() mock_caller
#define geteuid() 0
static int pam_get_item(pam_handle_t *h, int key, const void **item) {
    *item = h->items[key];
    return PAM_SUCCESS;
}
static int getaudit_addr(struct auditinfo_addr *info, size_t size) {
    assert(size == sizeof(*info));
    info->ai_flags = session;
    return 0;
}
static int lookup(const char *name, struct passwd *entry, char *buf, size_t n, struct passwd **out) {
    (void)buf; (void)n;
    assert(!strcmp(name, "owner"));
    entry->pw_uid = uid;
    *out = entry;
    return 0;
}
#define getpwnam_r lookup
FpCode fp_exchange(const FpRequest *req, FpObserver observer, void *ctx, FpReply *reply) {
    (void)observer; (void)ctx;
    assert(req->uid == 501);
    ++calls;
    *reply = (FpReply){0};
    return result;
}
#include "../pam_piano_fp.c"

int main(void) {
    pam_handle_t h = {.items = {[PAM_SERVICE]="sudo", [PAM_USER]="owner", [PAM_RUSER]="owner"}};
#define auth() pam_sm_authenticate(&h, 0, 0, NULL)
    h.items[PAM_RHOST] = "remote";
    assert(auth() == PAM_IGNORE);
    h.items[PAM_RHOST] = NULL;
    session = 3;
    assert(auth() == PAM_IGNORE);
    session = 0;
    assert(auth() == PAM_IGNORE);
    session = 2;
    h.items[PAM_RUSER] = "other";
    assert(auth() == PAM_IGNORE);
    h.items[PAM_RUSER] = NULL;
    assert(auth() == PAM_IGNORE);
    h.items[PAM_RUSER] = "owner";
    uid = 499;
    assert(auth() == PAM_IGNORE);
    uid = 501;
    mock_caller = 502;
    assert(auth() == PAM_IGNORE);
    mock_caller = 501;
    assert(!calls);
    for (result = FP_INVALID; result <= FP_FAILED; ++result) assert(auth() == PAM_IGNORE);
    result = FP_SUCCESS;
    assert(auth() == PAM_SUCCESS);
    h.items[PAM_SERVICE] = "screensaver_new";
    assert(auth() == PAM_SUCCESS);
    session = 3;
    assert(auth() == PAM_IGNORE);
    puts("PASS test_pam_policy");
}
