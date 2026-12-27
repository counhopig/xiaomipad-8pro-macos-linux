// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the DSP thread's actual proxy bookkeeping with a failed RPMh withdrawal.
#include <cassert>
#include <cstring>
#include <initializer_list>
#include "QcomRpmh.h"

using kern_return_t = int;
constexpr uint32_t kPasSoccp = 51, kCmdDbSize = 1;
constexpr kern_return_t KERN_SUCCESS = 0, KERN_OPERATION_TIMED_OUT = 49;
static QcomRpmhResource gCx, gMx;
static uint8_t db;
static void *IOMallocData(size_t) { return &db; }
static void IOFreeData(void *, size_t) {}
static bool readCmdDb(uint8_t *) { return true; }
static void say(const char *, ...) {}

struct Rail {
    uint32_t address, level, failures, drops;
    uint32_t active(uint32_t own) const { return level > own ? level : own; }
};
static Rail cx, mx;

int qcom_cmd_db_find(const uint8_t *, size_t, const char *name, QcomRpmhResource *out) {
    out->address = !strcmp(name, "cx.lvl") ? cx.address : mx.address;
    return 0;
}
int qcom_rpmh_level_index(const QcomRpmhResource *r, uint32_t, uint32_t *level) {
    *level = r->address == cx.address ? 9 : 8;
    return 0;
}
static kern_return_t sm8750_rpmh_proxy_arc(uint32_t voter, uint32_t addr, uint32_t level) {
    assert(voter == kPasSoccp && (addr == cx.address || addr == mx.address));
    Rail &rail = addr == cx.address ? cx : mx;
    if (!level) {
        assert((addr == cx.address ? gCx : gMx).address == addr);
        ++rail.drops;
        if (rail.failures) {
            --rail.failures;
            return KERN_OPERATION_TIMED_OUT; // The kernel rolls back to the old vote.
        }
    }
    rail.level = level;
    return KERN_SUCCESS;
}

#include "proxy.inc"

int main() {
    for (unsigned failed = 1; failed <= 3; ++failed) {
        cx = {0x30000, 0, failed & 1u, 0};
        mx = {0x30010, 0, failed >> 1, 0};
        assert(soccpProxy(true) && cx.level == 9 && mx.level == 8);
        assert(soccpProxy(false));
        assert(!gCx.address && !gMx.address && !cx.level && !mx.level);
        assert(cx.drops == 1 + (failed & 1u) && mx.drops == 1 + (failed >> 1));
    }

    // A second timeout must leave just that rail pending, even when CX has cleared.
    for (auto *pending : {&cx, &mx}) {
        assert(soccpProxy(true));
        cx.drops = mx.drops = 0;
        pending->failures = 2;
        assert(!soccpProxy(false));
        assert(gCx.address == (pending == &cx ? cx.address : 0));
        assert(gMx.address == (pending == &mx ? mx.address : 0));
        assert(cx.active(2) == (pending == &cx ? 9u : 2u));
        assert(mx.active(2) == (pending == &mx ? 8u : 2u));
        assert(soccpProxy(false) && !gCx.address && !gMx.address && !cx.level && !mx.level);
        assert(cx.active(2) == 2 && mx.active(2) == 2);
        assert(cx.drops == (pending == &cx ? 3u : 1u) && mx.drops == (pending == &mx ? 3u : 1u));
    }
}
