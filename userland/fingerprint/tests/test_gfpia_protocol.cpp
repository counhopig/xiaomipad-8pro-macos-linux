// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: mccding/Snapdragon8Elite-Hackintosh PR 18 @ e28f14af (see NOTICE)
#include "piano_gfpia.h"
#include "../../../drivers/board/piano/fingerprint/PianoFingerprintWire.h"
#include <map>
#include <array>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static_assert(PIANO_FP_ABI_VERSION == 2 && PIANO_FP_OPEN_TYPE == 0);
static_assert(PianoFpGetInfo == 0 && PianoFpReset == 1 && PianoFpIrqRearm == 2 && PianoFpIrqWait == 3);
static_assert(PianoFpQteeProbe == 4 && PianoFpQteeInit == 5 && PianoFpLoadTa == 6);
static_assert(PianoFpSendRequest == 7 && PianoFpConfigureStorage == 8 && PianoFpUnloadTa == 9);
static_assert(sizeof(PianoFpInfo) == 64 && sizeof(PianoFpResetRequest) == 8);
static_assert(sizeof(PianoFpIrqWaitRequest) == 8 && sizeof(PianoFpIrqStatus) == 16);
static_assert(sizeof(PianoFpQteeStatus) == 24 && sizeof(PianoFpStorageConfig) == 264);
static_assert(sizeof(PianoFpLoadRequest) == 16 && sizeof(PianoFpLoadResponse) == 32);
static_assert(sizeof(PianoFpSendRequestData) == 32 && sizeof(PianoFpSendResponse) == 100 && offsetof(PianoFpSendResponse, bindingStatus) == 96);

struct Round {
    uint32_t mask, operation, step, remaining, status, fid;
    uint64_t challenge = 0;
    uint8_t hat_version = 0;
    uint64_t auth_id = 0x353491342d4202c2ULL;
    uint32_t auth_type = 0;
};
struct Wait {
    unsigned count, level, flags;
    bool stale = false;
};
struct Fixture {
    GfEngine engine{};
    std::vector<unsigned> selectors, commands, events;
    std::vector<Round> rounds;
    std::vector<Wait> waits;
    uint64_t sequence = 0;
    unsigned generation = 7, count = 0, level = 0, init_index = 0;
    unsigned round_index = 0, wait_index = 0, failed_command = 0, fail_on_command_call = 0;
    unsigned held_level = 0, timeout_count = 0;
    uint64_t clock = 0;
    bool asset_needed = true, controller = false, bad_chip = false, corrupt_model = false;
    bool cancel_on_progress = false, proceed = true, check_continued_payload = false;
    bool wait_not_ready = false, short_reply = false;
    uint32_t fid = 42;
    std::array<uint32_t, 10> templates{};

    static uint32_t get(const uint8_t *p) {
        return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
    }
    static uint64_t get64(const uint8_t *p) {
        return uint64_t(get(p)) | (uint64_t(get(p + 4)) << 32);
    }
    static void put(uint8_t *p, uint32_t v) {
        for (unsigned i = 0; i < 4; ++i) p[i] = uint8_t(v >> (8 * i));
    }
    static void put64(uint8_t *p, uint64_t v) {
        put(p, uint32_t(v));
        put(p + 4, uint32_t(v >> 32));
    }
    std::map<std::string, std::vector<uint8_t>> files;
    uint32_t legacy_total = 0x124ff4;
    unsigned changed_total = 0, dirty_padding = 0;

    void raw_assets(unsigned asp, unsigned palm) {
        files["gfpia.mdt"].resize(64);
        files["fingerprint_version"].resize(4);
        files["cap-s-2.bin"].resize(asp);
        files["mistouch.bin"].resize(palm);
        for (auto &[name, data] : files) {
            for (size_t i = 0; i < data.size(); ++i)
                data[i] = uint8_t((i + i / 256 + name[0]) % 255 + 1);
        }
    }

    void check_packet(const PianoFpSendRequestData &req, const uint8_t *p) {
        static const unsigned ids[] = {1000,1001,1113,1113,1113,1113,1113,1113,1005,1014};
        unsigned i = commands.size();
        assert(req.command == ids[i]);
        assert(pianofp::wire::validGoodixPayload(req.command, p, req.payloadBytes));
        std::vector<uint8_t> expected(req.payloadBytes);
        expected[0x44] = i;
        if (i == 0) expected[0x278] = 4;
        if (i >= 2 && i <= 7) {
            // Build the complete inner 1111 request independently of the sender's slicing.
            const bool palm = i >= 5;
            const auto &raw = files.at(palm ? "mistouch.bin" : "cap-s-2.bin");
            assert(raw.size() <= 0x124800);
            std::vector<uint8_t> model(0x124ff4);
            put(model.data() + 0x6c, palm ? 1 : 0);
            std::memcpy(model.data() + 0x70, raw.data(), raw.size());
            if (palm) put(model.data() + 0x124ff0, (raw.size() + 3) / 4);
            else put(model.data() + 0x1248b8, raw.size());
            unsigned chunk = (i - 2) % 3;
            size_t bytes = chunk == 2 ? 0x2b0bc : 0x7cf9c;
            std::memcpy(expected.data() + 0x6c, model.data() + chunk * 0x7cf9c, bytes);
            put(expected.data() + 0x7d008, chunk);
            put(expected.data() + 0x7d00c, model.size());
            put(expected.data() + 0x7d010, 1111);
        }
        if (i == 9) {
            expected[0x6c] = GF_GROUP;
            std::strcpy(reinterpret_cast<char *>(expected.data() + 0x70), "/data/vendor_de/0/fpdata");
        }
        assert(!std::memcmp(p, expected.data(), expected.size()));
    }

    static GfAssetResult read(void *ctx, const char *path, uint32_t maximum, uint8_t **data, uint32_t *bytes) {
        auto &f = *static_cast<Fixture *>(ctx);
        if (!f.files.empty()) {
            auto it = f.files.find(path);
            if (it == f.files.end()) return GF_ASSET_MISSING;
            if (it->second.empty() || it->second.size() > maximum) return GF_ASSET_ERROR;
            *bytes = it->second.size();
            *data = static_cast<uint8_t *>(std::malloc(*bytes));
            assert(*data);
            std::memcpy(*data, it->second.data(), *bytes);
            return GF_ASSET_OK;
        }
        if (!std::strcmp(path, "firmware/gfpia.mdt")) {
            assert(maximum == PIANO_FP_IMAGE_MAX);
            *bytes = 64;
            *data = static_cast<uint8_t *>(std::calloc(1, 64));
            return *data ? GF_ASSET_OK : GF_ASSET_ERROR;
        }
        static const char *paths[] = {"1000", "1001", "1113-asp-0", "1113-asp-1", "1113-asp-2",
                                    "1113-palm-0", "1113-palm-1", "1113-palm-2", "1005", "1014"};
        unsigned index = f.init_index++ % 10;
        std::string expectation = std::string("init/payload-") + paths[index] + ".bin";
        assert(expectation == path);
        static const uint32_t sizes[] = {0x280, 0x168, 0x7d014, 0x7d014, 0x7d014, 0x7d014,
                                         0x7d014, 0x7d014, 0x74, 0x270};
        assert(maximum == sizes[index]);
        *bytes = maximum;
        auto *p = static_cast<uint8_t *>(std::calloc(1, maximum));
        assert(p);
        *data = p;
        put(p + 0x44, index);
        if (index == 0) p[0x278] = 4;
        if (index >= 2 && index <= 7) {
            put(p + 0x7d008, (index - 2) % 3);
            put(p + 0x7d00c, index == f.changed_total ? 0x124ff0 : f.legacy_total);
            if (index == f.dirty_padding) p[0x6c + (index == 2 ? 4096 : 0)] = 1;
            put(p + 0x7d010, f.corrupt_model ? 1112 : 1111);
        }
        if (index == 9) std::strcpy(reinterpret_cast<char *>(p + 0x70), "/data/vendor_de/0/fpdata");
        return GF_ASSET_OK;
    }
    int32_t send(const PianoFpSendRequestData &req, PianoFpSendResponse &out) {
        assert(controller && req.localTimeMs == 84000);
        assert(req.payloadInAddress == req.payloadOutAddress);
        auto *p = reinterpret_cast<uint8_t *>(req.payloadOutAddress);
        if (!files.empty() && commands.size() < 10) check_packet(req, p);
        commands.push_back(req.command);
        out = {{0, 0, 1, 3, 1, 0}, 0x40, req.payloadBytes, 0, 0, {}, 0};
        if (short_reply) --out.payloadBytes;
        if (req.command == failed_command && (!fail_on_command_call || commands.size() == fail_on_command_call)) {
            out.commandStatus = 1003;
            return 0;
        }
        switch (req.command) {
            case 1000: p[0x70] = bad_chip ? 0x30 : 0x31; break;
            case 1006: put(p + 0x70, 0x12345678); put(p + 0x74, 0xfedcba09); break;
            case 1007:
                assert(req.payloadBytes == 0xbc && get(p + 0x6c) == 0);
                assert(get(p + 0x77) == 0x12345678 && get(p + 0x7b) == 0xfedcba09);
                break;
            case 1010:
                assert(req.payloadBytes == 0x80 && get(p + 0x6c) == 0 && get(p + 0x78) == UINT32_MAX);
                sequence = get64(p + 0x70);
                break;
            case 1012:
                assert(req.payloadBytes == 0x78 && get(p + 0x70) == fid);
                templates[0] = fid;
                out.bindingStatus = PianoFpBindingUnbound;
                break;
            case 1013:
                assert(req.payloadBytes == 0xcc && get(p + 0x6c) == 0 && get(p + 0x70));
                for (auto &id : templates) if (id == get(p + 0x70)) id = 0;
                break;
            case 1015:
                assert(req.payloadBytes == 0xc0);
                for (unsigned i = 0; i < templates.size(); ++i) put(p + 0x98 + 4 * i, templates[i]);
                break;
            case 1016: {
                assert(req.payloadBytes == GF_IRQ_BYTES && round_index < rounds.size());
                auto round = rounds[round_index];
                assert(get(p + 0xa8) == 0x200);
                if (!round_index || (rounds[round_index - 1].step != 2 &&
                    rounds[round_index - 1].step != 4 && rounds[round_index - 1].step != 8)) {
                    assert(get(p + 0x98) == 1 && !p[0x79]);
                    for (unsigned i = 0; i < 0x45; ++i) assert(!p[0x2ac + i]);
                } else {
                    auto previous = rounds[round_index - 1].step;
                    assert(get(p + 0x98) == previous && p[0x79] == 0x5a);
                    if (previous == 8) {
                        for (unsigned n = 0; n < 0x5a20; ++n) assert(p[0x2f4 + n] == 0);
                    }
                    check_continued_payload = true;
                }
                ++round_index;
                put(p + 0x6c, round.mask);
                put(p + 0x70, round.operation);
                put(p + 0x98, round.step);
                put(p + 0x88, round.remaining);
                put(p + 0x84, round.fid);
                p[0x79] = 0x5a;
                p[0x2f4] = 0x55;
                if (round.challenge) {
                    p[0x2ac] = round.hat_version;
                    put64(p + 0x2ad, round.challenge == 1 ? sequence : round.challenge);
                    put64(p + 0x2bd, round.auth_id);
                    put(p + 0x2c5, round.auth_type);
                }
                out.commandStatus = round.status;
                break;
            }
        }
        return 0;
    }
    static int32_t call(void *ctx, uint32_t selector, const void *input, size_t in_size, void *out, size_t out_size) {
        auto &f = *static_cast<Fixture *>(ctx);
        f.selectors.push_back(selector);
        auto qtee = PianoFpQteeStatus{0, 0, 1, 3, 1, 0};
        switch (selector) {
            case PianoFpUnloadTa:
                assert(!input && !in_size && out_size == sizeof(PianoFpQteeStatus));
                f.controller = false;
                *static_cast<PianoFpQteeStatus *>(out) = qtee;
                break;
            case PianoFpGetInfo: {
                assert(!in_size && out_size == sizeof(PianoFpInfo));
                auto &info = *static_cast<PianoFpInfo *>(out);
                info = {PIANO_FP_ABI_VERSION, 1, PianoFpPowered | PianoFpSensorReady | PianoFpQteeReady,
                        3, f.generation, f.count, f.level, 0, PIANO_FP_IMAGE_MAX,
                        PIANO_FP_PAYLOAD_MAX, 0, 0, 0, 0, 0, 0};
                if (f.controller) { info.controller = 7; info.state |= PianoFpControllerReady; }
                break;
            }
            case PianoFpConfigureStorage: {
                const auto &req = *static_cast<const PianoFpStorageConfig *>(input);
                assert(in_size == sizeof(req) && req.listenerMask == 3 && !req.reserved);
                assert(!std::strcmp(req.root, PIANO_FP_STORAGE_DEFAULT));
                [[fallthrough]];
            }
            case PianoFpQteeProbe:
            case PianoFpQteeInit: *static_cast<PianoFpQteeStatus *>(out) = qtee; break;
            case PianoFpLoadTa: {
                const auto &req = *static_cast<const PianoFpLoadRequest *>(input);
                assert(in_size == sizeof(req) && out_size == sizeof(PianoFpLoadResponse));
                if (f.asset_needed && !req.imageBytes) {
                    qtee.qteeResult = 0x17;
                    *static_cast<PianoFpLoadResponse *>(out) = {qtee, 0, 0};
                } else {
                    if (req.imageBytes) assert(req.imageBytes == 64 && req.imageAddress);
                    f.controller = true;
                    f.asset_needed = false;
                    *static_cast<PianoFpLoadResponse *>(out) = {qtee, 7, req.imageBytes != 0};
                }
                break;
            }
            case PianoFpReset: {
                const auto &req = *static_cast<const PianoFpResetRequest *>(input);
                assert(in_size == sizeof(req) && req.action == PianoFpResetPulse && !req.reserved);
                f.controller = false;
                ++f.generation;
                *static_cast<PianoFpIrqStatus *>(out) = {f.count, 0, 0, f.generation};
                break;
            }
            case PianoFpIrqRearm:
                *static_cast<PianoFpIrqStatus *>(out) = {f.count, f.held_level, PianoFpIrqArmed, f.generation};
                break;
            case PianoFpIrqWait: {
                if (f.wait_not_ready) {
                    f.wait_not_ready = false;
                    return (int32_t)0xe00002d8u; // kIOReturnNotReady (kext entered sleep)
                }
                const auto &req = *static_cast<const PianoFpIrqWaitRequest *>(input);
                assert(req.lastCount == f.count && req.timeoutMs <= PIANO_FP_IRQ_WAIT_MAX_MS);
                Wait item{f.count, f.held_level, PianoFpIrqTimedOut | PianoFpIrqArmed};
                if (f.wait_index < f.waits.size()) item = f.waits[f.wait_index++];
                if (item.flags & PianoFpIrqChanged) {
                    assert(!(item.flags & PianoFpIrqArmed)); // The driver disarms on each rising edge.
                    f.clock += 1;
                } else {
                    f.clock += req.timeoutMs;
                    ++f.timeout_count;
                }
                f.count = item.count;
                f.level = item.level;
                *static_cast<PianoFpIrqStatus *>(out) = {f.count, f.level, item.flags,
                                                        f.generation + unsigned(item.stale)};
                break;
            }
            case PianoFpSendRequest: return f.send(*static_cast<const PianoFpSendRequestData *>(input),
                                                    *static_cast<PianoFpSendResponse *>(out));
            default: assert(false);
        }
        return 0;
    }
    static bool go(void *ctx) { return static_cast<Fixture *>(ctx)->proceed; }
    static void progress(void *ctx, GfEvent event) {
        auto &f = *static_cast<Fixture *>(ctx);
        f.events.push_back(event.kind);
        if (f.cancel_on_progress && event.kind == GF_EVENT_PROGRESS) f.proceed = false;
    }
    Fixture() {
        engine.io = {this, call, read, [](void *ctx) { return static_cast<Fixture *>(ctx)->clock; },
                     [](void *) -> uint64_t { return 84000; }};
    }
    void init() { assert(gf_init(&engine, go, this) == GF_OK); }
    void edge() { waits.push_back({unsigned(waits.size()) + count + 1, 1, PianoFpIrqChanged}); }
};

static void init_and_recovery() {
    Fixture f;
    f.init();
    assert(f.engine.chip == 0x31 && f.engine.ready);
    assert((f.commands == std::vector<unsigned>{1000,1001,1113,1113,1113,1113,1113,1113,1005,1014,1017}));
    assert((std::vector<unsigned>(f.selectors.begin(), f.selectors.begin() + 7) ==
            std::vector<unsigned>{PianoFpGetInfo, PianoFpConfigureStorage, PianoFpQteeProbe, PianoFpQteeInit,
                                  PianoFpReset, PianoFpLoadTa, PianoFpLoadTa}));
    f.init();
    assert(f.init_index == 10);
    f.controller = false;
    ++f.generation;
    f.init();
    assert(f.init_index == 20 && f.engine.generation == f.generation);
    assert(gf_release(&f.engine) == GF_OK && f.commands.back() == 1018);
    assert(f.selectors.back() == PianoFpUnloadTa && !f.controller && !f.engine.ready);
    Fixture truncated;
    truncated.short_reply = true;
    assert(gf_init(&truncated.engine, nullptr, nullptr) == GF_IO && !truncated.engine.ready);
    Fixture wrong_chip;
    wrong_chip.bad_chip = true;
    assert(gf_init(&wrong_chip.engine, nullptr, nullptr) == GF_PROTOCOL && wrong_chip.commands.size() == 1);
    Fixture corrupted;
    corrupted.corrupt_model = true;
    assert(gf_init(&corrupted.engine, nullptr, nullptr) == GF_PROTOCOL && corrupted.commands.size() == 2);
}

static void enroll_and_delete() {
    Fixture f;
    f.init();
    f.edge(); f.edge(); f.edge();
    f.rounds = {{2,0,2,0,0,0}, {0x80,0,7,25,0,f.fid},
                {0x80,0,7,25,1045,f.fid}, {0x80,0,7,0,0,f.fid}};
    GfFinger finger;
    assert(gf_enroll(&f.engine, 2000, Fixture::go, Fixture::progress, &f, &finger) == GF_OK);
    assert(f.engine.binding_status == PianoFpBindingUnbound);
    assert(finger.fid == f.fid && f.check_continued_payload);
    assert((f.events == std::vector<unsigned>{GF_EVENT_PROGRESS, GF_EVENT_RETRY, GF_EVENT_ENROLLED}));
    assert(f.commands[f.commands.size() - 2] == 1008 && f.commands.back() == 1012);
    f.templates[9] = f.fid + 1;
    GfFinger records[GF_MAX_FINGERS];
    size_t count;
    assert(gf_list(&f.engine, records, &count) == GF_OK && count == 2);
    assert(gf_delete(&f.engine, {0, 0}) == GF_PROTOCOL);
    assert(gf_delete(&f.engine, finger) == GF_OK && !f.templates[0]);
    assert(f.templates[9]); // Unrelated templates survive scoped deletion.
}

static void verify_and_cancel() {
    constexpr uint64_t kChallenge = 0x1c6abe0297d92d53ULL;
    Fixture f;
    f.init();
    f.edge();
    // Real-hardware macOS HAT: version==0, full 64-bit challenge, non-zero auth_id, auth_type==0, zero HMAC.
    f.rounds = {{2,2,8,0,0,0}, {0x80,2,7,0,0,f.fid,1,0,0x353491342d4202c2ULL,0}};
    GfFinger finger;
    assert(gf_verify(&f.engine, 2000, kChallenge, Fixture::go, Fixture::progress, &f, &finger) == GF_OK);
    assert((f.events == std::vector<unsigned>{GF_EVENT_DOWN, GF_EVENT_MATCH}));
    assert(finger.fid == f.fid && f.sequence == kChallenge && f.commands.back() == 1009);
    for (unsigned i = 0; i < 0x45; ++i) assert(!f.engine.irq_payload[0x2ac + i]);
    // KeyMint-populated HAT (auth_type == BE 2) is also accepted.
    Fixture km;
    km.init();
    km.edge();
    km.rounds = {{0x80,2,7,0,0,f.fid,1,0,0x353491342d4202c2ULL,0x02000000u}};
    assert(gf_verify(&km.engine, 2000, kChallenge, nullptr, nullptr, nullptr, &finger) == GF_OK);
    Fixture mismatch;
    mismatch.init();
    mismatch.edge();
    mismatch.rounds = {{0x80,2,7,0,1064,0}};
    assert(gf_verify(&mismatch.engine, 2000, 123, nullptr, nullptr, nullptr, &finger) == GF_NO_MATCH);
    // Mismatched upper 32 bits of 64-bit challenge must fail.
    Fixture replay;
    replay.init();
    replay.edge();
    replay.rounds = {{0x80,2,7,0,0,f.fid,kChallenge ^ (1ULL << 40)}};
    assert(gf_verify(&replay.engine, 2000, kChallenge, nullptr, nullptr, nullptr, &finger) == GF_PROTOCOL);
    // Non-zero HAT version, zero authenticator_id, and bogus authenticator_type must fail.
    Fixture bad_ver;
    bad_ver.init();
    bad_ver.edge();
    bad_ver.rounds = {{0x80,2,7,0,0,f.fid,1,1,0x353491342d4202c2ULL,0}};
    assert(gf_verify(&bad_ver.engine, 2000, kChallenge, nullptr, nullptr, nullptr, &finger) == GF_PROTOCOL);
    Fixture zero_auth;
    zero_auth.init();
    zero_auth.edge();
    zero_auth.rounds = {{0x80,2,7,0,0,f.fid,1,0,0,0}};
    assert(gf_verify(&zero_auth.engine, 2000, kChallenge, nullptr, nullptr, nullptr, &finger) == GF_PROTOCOL);
    Fixture bad_type;
    bad_type.init();
    bad_type.edge();
    bad_type.rounds = {{0x80,2,7,0,0,f.fid,1,0,0x353491342d4202c2ULL,0x01000000u}};
    assert(gf_verify(&bad_type.engine, 2000, kChallenge, nullptr, nullptr, nullptr, &finger) == GF_PROTOCOL);
    Fixture stop;
    stop.init();
    stop.edge();
    stop.rounds = {{0x80,0,7,25,0,f.fid}};
    stop.cancel_on_progress = true;
    assert(gf_enroll(&stop.engine, 2000, Fixture::go, Fixture::progress, &stop, &finger) == GF_CANCELLED);
    assert(stop.commands.back() == 1009 && !stop.templates[0]);
}

static void irq_bounds() {
    Fixture f;
    f.init();
    f.edge();
    f.held_level = 1;
    f.rounds.resize(4, {2,2,7,0,0,0});
    GfFinger finger;
    assert(gf_verify(&f.engine, 1500, 123, nullptr, nullptr, nullptr, &finger) == GF_TIMEOUT);
    assert(f.round_index == 4 && f.timeout_count > 1 && f.commands.back() == 1009);
    Fixture sleep;
    sleep.init();
    sleep.wait_not_ready = true;
    assert(gf_verify(&sleep.engine, 2000, 0, nullptr, nullptr, nullptr, &finger) == GF_PROTOCOL);
    assert(gf_verify(&sleep.engine, 2000, 123, nullptr, nullptr, nullptr, &finger) == GF_IO);
    assert(!sleep.engine.ready && !sleep.engine.active);
    Fixture stale;
    stale.init();
    stale.waits = {{1,1,PianoFpIrqChanged,true}};
    assert(gf_verify(&stale.engine, 2000, 123, nullptr, nullptr, nullptr, &finger) == GF_STALE);
    assert(!stale.engine.ready && !stale.engine.active);
    Fixture probe;
    probe.init();
    probe.edge();
    PianoFpIrqStatus irq;
    assert(gf_probe_irq(&probe.engine, 1001, &irq) == GF_PROTOCOL);
    assert(gf_probe_irq(&probe.engine, 1000, &irq) == GF_OK && (irq.flags & PianoFpIrqChanged));
    assert(probe.engine.irq.flags & PianoFpIrqArmed);

}

static void synthesized_init() {
    Fixture piano;
    piano.raw_assets(308544, 298120);
    piano.init();
    assert(piano.engine.ready && piano.commands.size() == 11 && !piano.engine.init_step_valid);
    // End exactly on each slice boundary, then cross it by one word.
    constexpr unsigned first = 0x7cf9c - 0x70, second = 2 * 0x7cf9c - 0x70;
    for (auto size : {4096u, first, first + 4, 0x7cf9cu, second, second + 4,
                      0xf9f38u, 0x100000u, 0x124800u}) {
        Fixture f;
        f.raw_assets(size, size);
        f.init();
        assert(f.engine.ready && f.commands.size() == 11 && f.commands.back() == 1017);
    }
    for (auto size : {4097u, first + 1, 0x7cf9du, second + 1, 0xf9f39u, 0x1247ffu}) {
        Fixture f;
        f.raw_assets(0x124800, size);
        f.init();
        assert(f.engine.ready && f.commands.size() == 11);
    }
    auto reject = [](Fixture &f) {
        assert(gf_init(&f.engine, nullptr, nullptr) != GF_OK);
        assert(!f.engine.ready && f.commands.empty());
    };
    for (auto name : {"cap-s-2.bin", "mistouch.bin"}) {
        for (auto size : {4095u, 0x124801u, 0x124804u, 0x124ff4u, 0x124ff5u}) {
            Fixture f;
            f.raw_assets(4096, 4096);
            f.files[name].resize(size);
            reject(f);
        }
    }
    for (auto name : {"cap-s-2.bin", "mistouch.bin", "gfpia.mdt"}) {
        Fixture f;
        f.raw_assets(4096, 4096);
        f.files.erase(name);
        reject(f);
    }
    Fixture odd;
    odd.raw_assets(4097, 4096);
    reject(odd);
    Fixture partial;
    partial.raw_assets(4096, 4096);
    partial.files["init/payload-1001.bin"].resize(0x168);
    reject(partial);
    Fixture invalid;
    invalid.raw_assets(4096, 4096);
    invalid.files["init/payload-1000.bin"].clear();
    reject(invalid);
    Fixture failure;
    failure.raw_assets(4096, 4097);
    failure.failed_command = 1113;
    assert(gf_init(&failure.engine, nullptr, nullptr) == GF_DEVICE && !failure.engine.ready);
    assert(failure.engine.init_step_valid && failure.engine.init_step == 2 &&
           failure.engine.init_source == GF_INIT_SYNTH && failure.engine.init_chunk == 0 &&
           failure.engine.init_model_bytes == 4096 && failure.engine.init_model_total == 0x124ff4 &&
           failure.engine.last_goodix == 1003);
    // Re-running gf_init() and failing before initialize() clears stale init step state.
    failure.controller = false;
    failure.asset_needed = true;
    failure.files.erase("gfpia.mdt");
    assert(gf_init(&failure.engine, nullptr, nullptr) == GF_IO && !failure.engine.init_step_valid);
    for (unsigned step = 0; step < 10; ++step) {
        static const unsigned ids[] = {1000,1001,1113,1113,1113,1113,1113,1113,1005,1014};
        Fixture f;
        f.raw_assets(0x4b540, 0x48c88);
        f.failed_command = ids[step];
        f.fail_on_command_call = step + 1;
        assert(gf_init(&f.engine, nullptr, nullptr) == GF_DEVICE && !f.engine.ready);
        assert(f.engine.init_step_valid && f.engine.init_step == step &&
               f.engine.init_source == GF_INIT_SYNTH && f.engine.last_command == ids[step] &&
               f.engine.last_goodix == 1003);
        if (step >= 2 && step <= 7) {
            uint32_t expected_bytes = step < 5 ? 0x4b540u : 0x48c88u;
            assert(f.engine.init_chunk == (step - 2) % 3 &&
                   f.engine.init_model_bytes == expected_bytes &&
                   f.engine.init_model_total == 0x124ff4);
        } else {
            assert(f.engine.init_chunk == 0 && f.engine.init_model_bytes == 0 &&
                   f.engine.init_model_total == 0);
        }
    }
    Fixture unaligned_palm;
    unaligned_palm.raw_assets(4096, 4097);
    unaligned_palm.failed_command = 1113;
    unaligned_palm.fail_on_command_call = 6;
    assert(gf_init(&unaligned_palm.engine, nullptr, nullptr) == GF_DEVICE &&
           unaligned_palm.engine.init_step_valid && unaligned_palm.engine.init_step == 5 &&
           unaligned_palm.engine.init_source == GF_INIT_SYNTH &&
           unaligned_palm.engine.init_chunk == 0 &&
           unaligned_palm.engine.init_model_bytes == 4097 &&
           unaligned_palm.engine.init_model_total == 0x124ff4);
    Fixture screen_on_fail;
    screen_on_fail.raw_assets(0x4b540, 0x48c88);
    screen_on_fail.failed_command = 1017;
    assert(gf_init(&screen_on_fail.engine, nullptr, nullptr) == GF_DEVICE &&
           !screen_on_fail.engine.ready && !screen_on_fail.engine.init_step_valid &&
           screen_on_fail.engine.last_command == 1017);
    Fixture legacy_fail;
    legacy_fail.failed_command = 1113;
    legacy_fail.fail_on_command_call = 5;
    assert(gf_init(&legacy_fail.engine, nullptr, nullptr) == GF_DEVICE &&
           legacy_fail.engine.init_step_valid && legacy_fail.engine.init_step == 4 &&
           legacy_fail.engine.init_source == GF_INIT_LEGACY &&
           legacy_fail.engine.init_chunk == 2 &&
           legacy_fail.engine.init_model_bytes == 0 &&
           legacy_fail.engine.init_model_total == 0x124ff4);
    Fixture missing_asp;
    missing_asp.raw_assets(4096, 4096);
    missing_asp.files.erase("cap-s-2.bin");
    reject(missing_asp);
    assert(missing_asp.engine.init_step_valid && missing_asp.engine.init_step == 2 &&
           missing_asp.engine.init_source == GF_INIT_SYNTH &&
           missing_asp.engine.init_model_bytes == 0 &&
           missing_asp.engine.init_model_total == 0 &&
           missing_asp.engine.last_command == 1113);
    Fixture missing_palm;
    missing_palm.raw_assets(4096, 4096);
    missing_palm.files.erase("mistouch.bin");
    reject(missing_palm);
    assert(missing_palm.engine.init_step_valid && missing_palm.engine.init_step == 5 &&
           missing_palm.engine.init_source == GF_INIT_SYNTH &&
           missing_palm.engine.init_model_bytes == 0 &&
           missing_palm.engine.init_model_total == 0 &&
           missing_palm.engine.last_command == 1113);
    Fixture odd_diag;
    odd_diag.raw_assets(4097, 4096);
    reject(odd_diag);
    assert(odd_diag.engine.init_step_valid && odd_diag.engine.init_step == 2 &&
           odd_diag.engine.init_source == GF_INIT_SYNTH &&
           odd_diag.engine.init_model_bytes == 4097 &&
           odd_diag.engine.last_command == 1113);
    Fixture bad_palm_size;
    bad_palm_size.raw_assets(4096, 4095);
    reject(bad_palm_size);
    assert(bad_palm_size.engine.init_step_valid && bad_palm_size.engine.init_step == 5 &&
           bad_palm_size.engine.init_source == GF_INIT_SYNTH &&
           bad_palm_size.engine.init_model_bytes == 4095 &&
           bad_palm_size.engine.last_command == 1113);
    Fixture partial_diag;
    partial_diag.raw_assets(4096, 4096);
    partial_diag.files["init/payload-1001.bin"].resize(0x168);
    reject(partial_diag);
    assert(partial_diag.engine.init_step_valid && partial_diag.engine.init_step == 1 &&
           partial_diag.engine.init_source == GF_INIT_LEGACY &&
           partial_diag.engine.last_command == 1001);
    Fixture invalid_diag;
    invalid_diag.raw_assets(4096, 4096);
    invalid_diag.files["init/payload-1000.bin"].clear();
    reject(invalid_diag);
    assert(invalid_diag.engine.init_step_valid && invalid_diag.engine.init_step == 0 &&
           invalid_diag.engine.init_source == GF_INIT_LEGACY &&
           invalid_diag.engine.last_command == 1000);
    Fixture cancelled;
    cancelled.raw_assets(4096, 4097);
    assert(gf_init(&cancelled.engine, [](void *ctx) {
        return static_cast<Fixture *>(ctx)->commands.size() < 3;
    }, &cancelled) == GF_CANCELLED);
    Fixture legacy;
    legacy.legacy_total = 0x124800;
    legacy.init();
    assert(!legacy.engine.init_step_valid);
    for (unsigned index = 2; index <= 7; ++index) {
        Fixture f;
        f.changed_total = index;
        assert(gf_init(&f.engine, nullptr, nullptr) == GF_PROTOCOL && !f.engine.ready);
        // A changed first chunk becomes inconsistent at the second chunk.
        unsigned expected_step = index + ((index - 2) % 3 == 0);
        assert(f.commands.size() == expected_step);
        assert(f.engine.init_step_valid && f.engine.init_step == expected_step &&
               f.engine.init_source == GF_INIT_LEGACY &&
               f.engine.init_chunk == (expected_step - 2) % 3 &&
               f.engine.init_model_bytes == 0 &&
               f.engine.init_model_total == (expected_step == index ? 0x124ff0u : 0x124ff4u));
    }
    for (unsigned index : {2u, 3u, 7u}) {
        Fixture f;
        f.legacy_total = 4096;
        f.dirty_padding = index;
        assert(gf_init(&f.engine, nullptr, nullptr) == GF_PROTOCOL && !f.engine.ready);
        assert(f.commands.size() == index);
        assert(f.engine.init_step_valid && f.engine.init_step == index &&
               f.engine.init_source == GF_INIT_LEGACY &&
               f.engine.init_chunk == (index - 2) % 3 &&
               f.engine.init_model_total == 4096);
    }
    for (auto total : {4092u, 4097u, 0x124ff8u}) {
        Fixture f;
        f.legacy_total = total;
        assert(gf_init(&f.engine, nullptr, nullptr) == GF_PROTOCOL && f.commands.size() == 2);
        assert(f.engine.init_step_valid && f.engine.init_step == 2 &&
               f.engine.init_source == GF_INIT_LEGACY &&
               f.engine.init_chunk == 0 &&
               f.engine.init_model_total == total);
    }
}

int main() {
    synthesized_init();
    init_and_recovery();
    enroll_and_delete();
    verify_and_cancel();
    irq_bounds();
    std::puts("PASS test_gfpia_protocol");
}
