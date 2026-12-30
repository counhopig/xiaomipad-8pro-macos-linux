// SPDX-License-Identifier: BSD-2-Clause-Patent
// Run the driver's open, retry and start paths with counted handles in place of XNU.
#include <cassert>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include "Sm8750Adsp.h"
#include "QcomMdt.h"

struct File {
    unsigned char bytes[150];
    bool live;
} files[2];
int opens, closes, iocount, error;
bool modem;

int sm8750_fw_open(const char *path, void **handle, uint64_t *size) {
    const char *paths[] = {modem ? "modem:adsp_dtb" : "/fw/adsp_dtb.mbn", modem ? "modem:adsp" : "/fw/adsp.mbn"};
    assert(opens < 2 && !strcmp(path, paths[opens]));
    File &file = files[opens++];
    assert(!file.live);
    file.live = true;
    if (!modem) ++iocount;
    *handle = &file;
    *size = sizeof file.bytes;
    return 0;
}
void sm8750_fw_close(void *handle) {
    auto &file = *static_cast<File *>(handle);
    assert(file.live);
    file.live = false;
    ++closes;
    if (!modem) --iocount;
}
int sm8750_fw_read(void *handle, uint64_t at, void *to, size_t n) {
    auto &file = *static_cast<File *>(handle);
    assert(file.live && at <= sizeof file.bytes && n <= sizeof file.bytes - at);
    memcpy(to, file.bytes + at, n);
    return 0;
}
struct IOBufferMemoryDescriptor {
    void release() {delete this;}
    void *getBytesNoCopy() {return this;}
};
void say(const char *, ...) {}
void IOSleep(unsigned) {abort();}
#include "open.inc"

// Keep the real placement check. Skip PAS, register accesses and the optional QMP and rail votes.
int startImage(Image &image, const char *, int, uint64_t base, uint64_t size, int) {
    assert(static_cast<File *>(image.file)->live);
    image.meta = new IOBufferMemoryDescriptor;
    uint64_t offset;
    return qcom_mdt_place(&image.mdt, 2, base, size, &offset) ? -7 : 0;
}
bool PE_parse_boot_argn(const char *, char *dir, size_t) {strcpy(dir, "/fw"); return !modem;}
void fail(int, int rc) {error = rc;}
bool begin(int, const char *) {return true;}
void note(const char *, const char *) {}
void stage(int) {}
void noteCrash() {}
void dropVotes() {}
void shutdownDsp(bool, bool) {}
int gSlaveBits, gStopEntry, gCurrent, gAdspKib, gReadyMs;
bool gHandedOver;
constexpr int kReady = 2, kFatal = 1, gSlave = kReady;
constexpr int kPasDtb = 36, kPasAdsp = 1, kDtbBase = 0, kAdspBase = 0, kDtbSize = 1, kAdspSize = 1;
struct {bool qmp, rpmh;} gKnobs;
struct {int state;} gQmp;
constexpr int QcomQmpOpen = 1;
#define allocItem(...) 0
#define qcom_smp2p_init_out(...) ((void)0)
#define qcom_smp2p_add_entry(...) 0
#define enableDoorbells() true
#define ipccWrite(...) ((void)0)
#define qcom_qmp_init(...) abort()
#define qcom_qmp_step(...) 0
#define qcom_qmp_send(...) abort()
#define qcom_qmp_abandon(...) abort()
#define sm8750_adsp_stage_name(...) ""
#define IOMallocData(...) nullptr
#define IOFreeData(...) abort()
#define readCmdDb(...) false
#define qcom_cmd_db_find(...) 0
#define qcom_rpmh_level_index(...) 0
int vote(unsigned, unsigned, const char *) {abort();}
struct {unsigned address, level_count, levels[1];} gLcx, gLmx;
bool gVoted;
template<typename F> bool waitUntil(int, F f) {return f();}
uint64_t mach_absolute_time() {return 0;}
void absolutetime_to_nanoseconds(uint64_t, uint64_t *) {}
struct SHA256_CTX {};
void SHA256_Init(SHA256_CTX *) {}
void SHA256_Update(SHA256_CTX *, void *, size_t) {}
void SHA256_Final(uint8_t *, SHA256_CTX *) {}
#include "start.inc"

bool run(int badHeader, int badSegment, bool fat = false) {
    opens = closes = iocount = error = 0;
    modem = fat;
    for (int i = 0; i < 2; ++i) {
        files[i] = {};
        auto p = files[i].bytes;
        // ELF32 with three program headers, one hash byte and one loadable byte.
        memcpy(p, "\177ELF\1\1", 6);
        p[28] = 52; p[42] = 32; p[44] = 3;
        p[52 + 16] = 148;
        p[84 + 27] = QCOM_MDT_TYPE_HASH >> 24;
        p[84 + 4] = 148; p[84 + 16] = 1;
        p[116] = 1; p[116 + 4] = 149; p[116 + 16] = p[116 + 20] = 1;
        if (i == badHeader) p[0] = 0;
        if (i == badSegment) p[116 + 12] = 1; // outside the one-byte carveout
    }
    int expected = badHeader >= 0 ? 1000 - QcomMdtNotElf : badSegment >= 0 ? -7 : 0;
    bool ok = start();
    printf("%s header=%d segment=%d rc=%d opens=%d closes=%d iocount=%d\n",
           modem ? "modem" : "file", badHeader, badSegment, error, opens, closes, iocount);
    assert(ok == !expected && error == expected && opens == (badHeader == 0 ? 1 : 2));
    return opens == closes && !iocount && !gDtbImage.file && !gAdspImage.file && !gDtbImage.meta && !gAdspImage.meta;
}
int main() {
    bool ok = run(0, -1);
    ok &= run(1, -1);
    ok &= run(-1, 0);
    ok &= run(-1, 1);
    ok &= run(-1, -1);
    ok &= run(1, -1, true);
    ok &= run(-1, -1, true);
    return !ok;
}
