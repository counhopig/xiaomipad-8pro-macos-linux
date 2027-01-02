// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: mccding/Snapdragon8Elite-Hackintosh PR 18 @ e28f14af (see NOTICE)
#include "piano_fp_client.h"
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

kern_return_t piano_fp_open(PianoFpClient *client) {
    if (client->connection) return KERN_SUCCESS;
    io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(PIANO_FP_SERVICE));
    if (!service) return kIOReturnNotFound;
    kern_return_t r = IOServiceOpen(service, mach_task_self(), PIANO_FP_OPEN_TYPE, &client->connection);
    IOObjectRelease(service);
    return r;
}

void piano_fp_close(PianoFpClient *client) {
    if (client->connection) IOServiceClose(client->connection);
    client->connection = IO_OBJECT_NULL;
}

static int32_t call(void *ctx, uint32_t selector, const void *in, size_t in_size,
                    void *out, size_t out_size) {
    PianoFpClient *client = ctx;
    size_t size = out_size;
    kern_return_t r = IOConnectCallStructMethod(client->connection, selector, in, in_size, out, &size);
    // Legacy ABI 2 returns only the TA result. Never replay a completed command.
    if (r == KERN_SUCCESS && selector == PianoFpSendRequest && out &&
        out_size == sizeof(PianoFpSendResponse) && size == offsetof(PianoFpSendResponse, bindingStatus)) {
        ((PianoFpSendResponse *)out)->bindingStatus = PianoFpBindingNone;
        return KERN_SUCCESS;
    }
    return r == KERN_SUCCESS && size != out_size ? kIOReturnBadMessageID : r;
}

void piano_fp_wipe_bio_request(PianoFpBioRequest *request) {
    volatile uint8_t *bytes = (volatile uint8_t *)request;
    for (size_t i = 0; i < sizeof(*request); ++i) bytes[i] = 0;
}

kern_return_t piano_fp_arm_bio_unlock(PianoFpClient *client, PianoFpBioRequest *request) {
    _Static_assert(sizeof(PianoFpBioRequest) == 16 && offsetof(PianoFpBioRequest, challenge) == 0 &&
                   offsetof(PianoFpBioRequest, fid) == 8 && offsetof(PianoFpBioRequest, uid) == 12,
                   "selector 10 request layout");
    // No output structure. The receipt is single-use, including on refusal.
    kern_return_t result = call(client, PianoFpArmBioUnlock, request, sizeof(*request), NULL, 0);
    piano_fp_wipe_bio_request(request);
    return result;
}

static GfAssetResult read_asset(void *ctx, const char *relative, uint32_t limit, uint8_t **out, uint32_t *bytes) {
    (void)ctx;
    char path[PIANO_FP_PATH_BYTES];
    int n = snprintf(path, sizeof(path), "%s%s", PIANO_FP_STORAGE_BASE, relative);
    if (n < 0 || (size_t)n >= sizeof(path)) return GF_ASSET_ERROR;
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return errno == ENOENT ? GF_ASSET_MISSING : GF_ASSET_ERROR;
    struct stat st;
    bool ok = !fstat(fd, &st) && S_ISREG(st.st_mode) && !st.st_uid && st.st_nlink == 1 &&
              !(st.st_mode & 022) && st.st_size > 0 && st.st_size <= limit;
    size_t size = ok ? (size_t)st.st_size : 0, offset = 0;
    uint8_t *data = size ? malloc(size) : NULL;
    while (data && offset < size) {
        ssize_t amount = read(fd, data + offset, size - offset);
        if (amount < 0 && errno == EINTR) continue;
        if (amount <= 0) break;
        offset += (size_t)amount;
    }
    close(fd);
    if (!data || offset != size) {
        gf_free_asset(data, (uint32_t)offset);
        return GF_ASSET_ERROR;
    }
    *out = data;
    *bytes = (uint32_t)size;
    return GF_ASSET_OK;
}
static uint64_t monotonic_ms(void *ctx) {
    (void)ctx;
    return clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) / 1000000;
}
static uint64_t local_ms(void *ctx) {
    (void)ctx;
    struct timespec now;
    struct tm local;
    if (clock_gettime(CLOCK_REALTIME, &now) || !localtime_r(&now.tv_sec, &local)) return 0;
    return (((local.tm_hour * 60ULL + local.tm_min) * 60 + local.tm_sec) * 1000 +
             (uint64_t)now.tv_nsec / 1000000) % 86400000;
}
GfTransport piano_fp_transport(PianoFpClient *client) {
    return (GfTransport){client, call, read_asset, monotonic_ms, local_ms};
}
