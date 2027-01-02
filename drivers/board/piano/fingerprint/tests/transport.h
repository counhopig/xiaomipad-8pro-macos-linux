// SPDX-License-Identifier: BSD-2-Clause-Patent
// Fake only the QTEE transport beneath production send and copyin/copyout.
using sm8750irq::nowMs;
inline uint64_t continuousMs() { return nowMs(); }
void thread_call_enter1_delayed(uint64_t &expiry, void *, uint64_t deadline) { expiry = deadline; }
auto IOMallocData(size_t n) { return new uint8_t[n]; }
void IOFreeData(uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; ++i) assert(!p[i]);
    delete[] p;
}
int copyin(uint64_t addr, void *p, size_t n) { memcpy(p, reinterpret_cast<void *>(addr), n); return 0; }
int copyout(void *p, uint64_t addr, size_t n) { memcpy(reinterpret_cast<void *>(addr), p, n); return 0; }

struct Qtee {
    unsigned invalidations = 0;
    bool ready = true, failed = false, stale = false;
    uint32_t controller_ = 1, sequence_ = 0, error = 0, fid = 42, op = 1;
    int32_t lastScm_ = 0, lastResult_ = 0;
    const char *storageRoot_ = PIANO_FP_STORAGE_DEFAULT;
    uint32_t controller() const { return ready ? controller_ : 0; }
    void invalidateController() { ++invalidations; }
    void logRefusal(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, int32_t) {}
    void init() { assert(false); }
    void probe() { assert(false); }
    void unload() { assert(false); }
    int configure(const PianoFpStorageConfig &) { return kIOReturnUnsupported; }
    int load(const PianoFpLoadRequest &, PianoFpLoadResponse &) { return kIOReturnUnsupported; }
    PianoFpQteeStatus status() { return {lastScm_, lastResult_, 1, 3, ready, 0}; }
    enum class Usage { Payload };
    struct Region { uint8_t *va; uint32_t size, object; bool retired; } region{};
    Region *makeObject(uint32_t size, Usage) {
        region = {new uint8_t[size]{}, size, 1, false};
        return &region;
    }
    void sync(void *, size_t) {}
    void reap() { assert(region.retired); delete[] region.va; }
    bool run(w::Call call) {
        if (failed) { lastScm_ = -1; return false; }
        call.outLengths[1] = w::kGoodixResponseBytes;
        w::put32(static_cast<uint8_t *>(call.buffers[5].out), error);
        auto *p = region.va;
        p[0] = stale;
        if (region.size == w::goodixSpan(w::goodixPayloadSize(PianoFpServiceIrq))) {
            w::put32(p + 0x6c, 0x80);
            w::put32(p + 0x70, op);
            w::put32(p + 0x84, fid);
            w::put64(p + 0x2ad, 123);
            w::put64(p + 0x2bd, 19);
        }
        return true;
    }
    int sendBounce(uint32_t, uint8_t *, uint32_t, uint64_t, PianoFpSendResponse &, Bio *, bool &);
    int sendKernel(uint32_t, uint8_t *, uint32_t, uint64_t, PianoFpSendResponse &, Bio *);
    int send(const PianoFpSendRequestData &, PianoFpSendResponse &, Bio *);
};
#include <FingerprintSend.inc>
