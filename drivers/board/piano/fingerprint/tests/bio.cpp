// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../PianoFingerprintBio.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <map>
#include <string>
#include <vector>

static int live, attached;
static bool allow = true;
static bool failProp = false;
static constexpr int kDtPlaneId = 1;
static constexpr const int *gIODTPlane = &kDtPlaneId;
struct IORegistryEntry {
    std::map<std::string, std::vector<uint8_t>> props;
    std::map<int, std::string> names;
    IORegistryEntry() { ++live; }
    static IORegistryEntry *fromPath(const char *path, const int *plane) {
        assert(plane == gIODTPlane);
        return attached || !strcmp(path, "/arm-io") ? new IORegistryEntry : nullptr;
    }
    void release() { --live; delete this; }
    void setName(const char *name, const int *plane) {
        assert(!strcmp(name, "mesa"));
        names[plane ? *plane : 0] = name;
    }
    bool init() { return true; }
    bool setProperty(const char *key, void *bytes, unsigned len) {
        if (failProp) return false;
        const auto *p = static_cast<const uint8_t *>(bytes);
        props[key] = std::vector<uint8_t>(p, p + len);
        return true;
    }
    bool attachToParent(IORegistryEntry *, const int *plane) {
        assert(plane == gIODTPlane);
        attached = allow;
        return allow;
    }
    void detachAbove(const int *plane) {
        assert(plane == gIODTPlane && attached);
        attached = 0;
    }
};
#include "../PianoFingerprintMesa.h"

int main() {
    using namespace pianofp;
    using namespace wire;
    for (bool fail : {true, false}) {
        sm8750bio::Event local{sm8750bio::Action::Unlock, 501, 42, 9, 19};
        alignas(8) uint8_t copy[sizeof(PianoFpStorageConfig)];
        memset(copy, 0xa5, sizeof(copy));
        auto dispatch = [&] {
            ScopedWipe<decltype(copy)> wipeCopy{copy};
            ScopedWipe<decltype(local)> wipeEvent{local};
            if (fail) return false;
            return true;
        };
        assert(dispatch() == !fail);
        for (auto byte : copy) assert(!byte);
        assert(!local.uid && !local.fid && !local.session && !local.authenticator);
    }
    constexpr auto args = "piano-fp=1 piano-fp-native=1";
    for (auto bad : {"", "piano-fp=1", "piano-fp-native=1", "piano-fp=1 piano-fp-native=01",
                     "piano-fp=1 piano-fp-native=1 piano-fp-native=0"})
        assert(!publishMesa(bad) && !live);
    allow = false;
    assert(!publishMesa(args) && !live);
    allow = true;
    failProp = true;
    assert(!publishMesa(args) && !live && !attached);
    failProp = false;
    auto *node = publishMesa(args);
    assert(node && attached && !publishMesa(args) && live == 1);
    assert(node->names.size() == 2 && node->names[0] == "mesa" && node->names[*gIODTPlane] == "mesa");
    assert(node->props.size() == 5);
    assert(node->props["name"] == (std::vector<uint8_t>{'m', 'e', 's', 'a', 0}));
    assert(node->props["device_type"] == (std::vector<uint8_t>{'m', 'e', 's', 'a', 0}));
    const char compat[] = "biosensor,mesa";
    assert(node->props["compatible"] == std::vector<uint8_t>(compat, compat + sizeof(compat)));
    assert(node->props["mesaType"] == (std::vector<uint8_t>{1, 0, 0, 0}));
    assert(node->props["sensor-id"] == (std::vector<uint8_t>{'V', '3', 0, 0}));
    detachMesa(node);
    detachMesa(node);
    assert(!live && !attached);

    constexpr PianoFpBioRequest request{0x123456789abcdef0, 42, 501};
    sm8750bio::Event out{};
    auto session = [](auto &event) { event.uid = 501; event.session = 5; return true; };
    Bio b;
    uint8_t p[0xd134] = {};
    auto start = [&] {
        b.begin(PianoFpIdentify, 4, session);
        put64(p + 0x70, request.challenge);
        b.input(PianoFpIdentify, p);
        b.input(PianoFpServiceIrq, p);
        assert(!get64(p + 0x2ad) && !get32(p + 0x84) && !get32(p + 0x6c));
        put32(p + 0x6c, 0x80);
        put32(p + 0x70, 1);
        put32(p + 0x84, 42);
        put64(p + 0x2ad, request.challenge);
        put64(p + 0x2bd, 19);
    };
    assert(!b.consume(request, 4, 1, out));
    for (int offset : {0x6c, 0x70, 0x80, 0x84, 0x2ac, 0x2ad, 0x2bd, 0x2c5}) {
        start();
        p[offset] = p[offset] ? 0 : 1;
        b.irq(p, 1);
        assert(!b.consume(request, 4, 2, out));
    }
    start();
    b.begin(PianoFpCancel, 4, session);
    b.irq(p, 1);
    assert(!b.consume(request, 4, 2, out));
    for (auto cmd : {PianoFpIdentify, PianoFpEnrollStart, PianoFpEnrollStep}) {
        start();
        b.irq(p, 1);
        b.begin(cmd, 4, session);
        assert(!b.consume(request, 4, 2, out));
    }
    for (int failure = 0; failure < 5; ++failure) {
        start();
        b.irq(p, 1);
        auto r = request;
        if (failure == 0) ++r.uid;
        if (failure == 1) ++r.fid;
        if (failure == 2) ++r.challenge;
        assert(!b.consume(r, failure == 3 ? 5 : 4, failure == 4 ? 10001 : 2, out));
        assert(!b.consume(request, 4, 2, out));
    }
    start();
    put32(p + 0x70, 2);
    put32(p + 0x2c5, 0x02000000);
    b.irq(p, 1);
    b.begin(PianoFpCancel, 4, session);
    assert(b.consume(request, 4, 10000, out) && out.authenticator == 19 && out.session == 5);
    assert(!b.consume(request, 4, 10000, out));
    for (unsigned fid : {41u, 42u}) {
        b.begin(PianoFpEnrollStart, 4, session);
        b.begin(PianoFpEnrollStep, 4, session);
        b.input(PianoFpServiceIrq, p);
        put32(p + 0x6c, 0x80);
        put32(p + 0x84, 42);
        b.irq(p, 1);
        b.begin(PianoFpEnrollFinish, 4, session);
        b.begin(PianoFpDbSave, 4, session);
        put32(p + 0x6c, 0);
        put32(p + 0x70, fid);
        b.input(PianoFpDbSave, p);
        assert((b.stage == Bio::Finished) == (fid == 42));
    }
    bool revoked = false;
    auto remove = [&](const auto &e) {
        revoked = e.action == sm8750bio::Action::Remove && e.fid == 42;
        return revoked;
    };
    assert(!b.prepare(PianoFpRemoveTemplate, p, "/wrong", remove) && !revoked);
    assert(b.prepare(PianoFpRemoveTemplate, p, PIANO_FP_STORAGE_DEFAULT, remove) && revoked);
    put32(p + 0x6c, 1);
    assert(!b.prepare(PianoFpDbSave, p, PIANO_FP_STORAGE_DEFAULT, remove));
    // Unified GF_GROUP = 0 contract on PianoFpDbLoad (cmd 1014).
    constexpr char dbPath[] = "/data/vendor_de/0/fpdata";
    uint8_t load[0x270] = {};
    memcpy(load + 0x70, dbPath, sizeof(dbPath));
    assert(b.prepare(PianoFpDbLoad, load, PIANO_FP_STORAGE_DEFAULT, remove));
    assert(!b.prepare(PianoFpDbLoad, load, "/wrong", remove));
    put32(load + 0x6c, 1);
    assert(!b.prepare(PianoFpDbLoad, load, PIANO_FP_STORAGE_DEFAULT, remove));
    put32(load + 0x6c, 0);
    memcpy(load + 0x70, "/data/vendor_de/1/fpdata", sizeof(dbPath));
    assert(!b.prepare(PianoFpDbLoad, load, PIANO_FP_STORAGE_DEFAULT, remove));
    puts("PianoFingerprint mesa lifecycle and Goodix receipt checks: PASS");
}
