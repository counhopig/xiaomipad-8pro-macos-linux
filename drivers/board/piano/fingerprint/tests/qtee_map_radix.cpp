// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../PianoFingerprintMemory.h"
#include "../PianoFingerprintBio.h"
#include <algorithm>
#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace pianofp {

using IOReturn = int;
using IOOptionBits = unsigned;
using IOByteCount = size_t;
constexpr int kernel_task = 0, kIOReturnSuccess = 0, kIOMemoryMapperNone = 0;
constexpr unsigned kIODirectionInOut = 1, kIOMemoryPhysicallyContiguous = 2;
constexpr uint64_t gPhysBase = 0x880000000ULL, gPhysSize = 0x380000000ULL;

bool hostOutsideRange(unsigned, uint64_t *, uint64_t *) { return false; }
bool hostOutsideValid(uint64_t) { return false; }

struct IOBufferMemoryDescriptor {
    int prepare() { return 0; }
    uint64_t getPhysicalSegment(int, IOByteCount *extent, int) { *extent = 0; return 0; }
    void *getBytesNoCopy() { return nullptr; }
    void complete() {}
    void release() {}
    static IOBufferMemoryDescriptor *inTaskWithPhysicalMask(int, unsigned, uint32_t, uint64_t) { return nullptr; }
};

struct Storage { void clear() {} };
struct ScmLock { ~ScmLock() {} };
std::vector<std::string> logs;
void IOLog(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0) logs.emplace_back(buf, size_t(n) < sizeof(buf) ? size_t(n) : sizeof(buf) - 1);
}
void sync(const void *, uint32_t) {}
void IOSleep(uint32_t) {}
using wire::SmcResult;
SmcResult smc(const wire::SmcArgs &) { return {0, 0, 0, 0, 0}; }

#include <Qtee.inc>
#include <QteeDispatch.inc>

bool Qtee::handleListener(Listener &) { return true; }
bool Qtee::run(const wire::Call &) { return true; }
void Qtee::unload() {}
void Qtee::releaseRemote(uint32_t) {}

static wire::Message makePrimordial(uint8_t (&buf)[0x100], uint32_t op, uint32_t counts,
                                    uint32_t ob0Size, uint32_t inObj) {
    memset(buf, 0, sizeof(buf));
    wire::put32(buf + 4, wire::kPrimordial);
    wire::put32(buf + 8, op);
    wire::put32(buf + 12, counts);
    const auto c = wire::Counts::decode(counts);
    const uint32_t start = wire::align8(16u + 8u * c.total());
    if (c.buffers() >= 1) {
        wire::put32(buf + 16, start);
        wire::put32(buf + 20, ob0Size);
    }
    if (c.io >= 1) wire::put32(buf + 16 + 8 * c.buffers(), inObj);
    wire::Message m;
    assert(wire::parse(buf, sizeof(buf), true, m));
    return m;
}

static void testPrimordialMap() {
    Qtee q;
    uint8_t buf[0x100];
    IOBufferMemoryDescriptor fakeDesc;
    constexpr uint32_t kObjLow = 0x81000010u, kObjHigh = 0x81000011u, kObjMmio = 0x81000012u;
    constexpr uint32_t kObjPin = 0x81000013u, kObjRet = 0x81000014u, kObjFull = 0x81000015u;
    constexpr uint64_t kLowPa = 0x89d80000ULL, kHighPa = 0x901234000ULL, kMmioPa = 0x0f000000ULL;

    q.regions_[0] = {&fakeDesc, nullptr, kLowPa, 1, 0x7e000, 0x7e000, kObjLow, 0, 0, 0,
                     Qtee::StagedKind::Payload, Qtee::AddrClass::Low32, true, false, false};
    q.regions_[1] = {&fakeDesc, nullptr, kHighPa, 2, 0x1000, 0x7e000, kObjHigh, 0, 0, 0,
                     Qtee::StagedKind::Payload, Qtee::AddrClass::High64, true, false, false};
    q.regions_[2] = {&fakeDesc, nullptr, kMmioPa, 3, 0x1000, 0x1000, kObjMmio, 0, 0, 0,
                     Qtee::StagedKind::None, Qtee::AddrClass::Low32, true, false, false};
    q.regions_[3] = {&fakeDesc, nullptr, kLowPa + 0x100000, 4, 0x1000, 0x1000, kObjPin, 0, 0, 0,
                     Qtee::StagedKind::None, Qtee::AddrClass::Low32, true, false, true};
    q.regions_[4] = {&fakeDesc, nullptr, kLowPa + 0x200000, 5, 0x1000, 0x1000, kObjRet, 0, 0, 0,
                     Qtee::StagedKind::None, Qtee::AddrClass::Low32, true, true, false};
    q.regions_[5] = {&fakeDesc, nullptr, kLowPa + 0x300000, 6, 0x1000, 0x1000, kObjFull, 0, UINT32_MAX, 0,
                     Qtee::StagedKind::None, Qtee::AddrClass::Low32, true, false, false};

    // 0. Zero-size and PA+size overflow must be rejected before mutating state.
    q.regions_[6] = {&fakeDesc, nullptr, kLowPa + 0x400000, 7, 0, 0, 0x81000016u, 0, 0, 0,
                     Qtee::StagedKind::None, Qtee::AddrClass::Unallocated, true, false, false};
    q.regions_[7] = {&fakeDesc, nullptr, UINT64_MAX - 0xfffULL, 8, 0x2000, 0x2000, 0x81000017u, 0, 0, 0,
                     Qtee::StagedKind::None, Qtee::AddrClass::Unallocated, true, false, false};
    auto m = makePrimordial(buf, 0, 0x1110, 20, 0x81000016u);
    assert(q.dispatch(m) == wire::kInvalid && q.diag().lastMapClass == Qtee::MapClass::BadArg);
    assert(!q.regions_[6].mapping && !q.regions_[6].mapRefs && !wire::get64(m.arg(2)));
    m = makePrimordial(buf, 0, 0x1110, 20, 0x81000017u);
    assert(q.dispatch(m) == wire::kInvalid && q.diag().lastMapClass == Qtee::MapClass::BadArg);
    assert(!q.regions_[7].mapping && !q.regions_[7].mapRefs && !wire::get64(m.arg(2)));

    // 1. Valid low32 mapping preserves full PA, size (126 pages), permissions (6), and handle.
    m = makePrimordial(buf, 0, 0x1110, 20, kObjLow);
    assert(q.dispatch(m) == 0);
    assert(m.size(0) == 20);
    assert(wire::get64(m.buffer(0)) == kLowPa);
    assert(wire::get64(m.buffer(0) + 8) == 0x7e000ULL);
    assert(wire::get32(m.buffer(0) + 16) == wire::kPermissions);
    assert(wire::get64(m.arg(2)) == q.regions_[0].mapping && q.regions_[0].mapRefs == 1);
    assert(q.diag().primordialMap == 3 && q.diag().lastMapOp == 0 && q.diag().lastMapResult == 0);
    assert(q.diag().lastMapClass == Qtee::MapClass::Low32 && q.diag().lastMapPages == 126);

    // Valid high64 mapping preserves full 64-bit PA without 32-bit truncation.
    m = makePrimordial(buf, 0, 0x1110, 24, kObjHigh);
    assert(q.dispatch(m) == 0);
    assert(m.size(0) == 20);
    assert(wire::get64(m.buffer(0)) == kHighPa && wire::get64(m.buffer(0) + 8) == 0x1000ULL);
    assert(q.diag().lastMapClass == Qtee::MapClass::High64 && q.diag().lastMapPages == 1);

    // mapSerial_ must skip listener callback IDs (kFsCbo=0x80003001, kGpfsCbo=0x80003002, kTimeCbo=0x80003004)
    // and any active region mapping handle.
    q.regions_[0].mapping = 0;
    q.mapSerial_ = 0x2000u; // next raw id would be 0x80003001 (kFsCbo), then 0x80003002 (kGpfsCbo)
    m = makePrimordial(buf, 0, 0x1110, 20, kObjLow);
    assert(q.dispatch(m) == 0);
    assert(q.regions_[0].mapping == 0x80003003u);

    q.regions_[1].mapping = 0x80003005u;
    q.regions_[0].mapping = 0;
    q.mapSerial_ = 0x2003u; // next raw id would be 0x80003004 (kTimeCbo), then 0x80003005 (active mapping)
    m = makePrimordial(buf, 0, 0x1110, 20, kObjLow);
    assert(q.dispatch(m) == 0);
    assert(q.regions_[0].mapping == 0x80003006u);

    // Exact MMIO boundary: 0x7ffff000 denied, 0x80000000 allowed.
    q.regions_[8] = {&fakeDesc, nullptr, 0x7ffff000ULL, 9, 0x1000, 0x1000, 0x81000018u, 0, 0, 0,
                     Qtee::StagedKind::None, Qtee::AddrClass::Low32, true, false, false};
    q.regions_[9] = {&fakeDesc, nullptr, 0x80000000ULL, 10, 0x1000, 0x1000, 0x81000019u, 0, 0, 0,
                     Qtee::StagedKind::None, Qtee::AddrClass::Low32, true, false, false};
    m = makePrimordial(buf, 0, 0x1110, 20, 0x81000018u);
    assert(q.dispatch(m) == wire::kInvalid && q.diag().lastMapClass == Qtee::MapClass::MmioDenied);
    assert(!q.regions_[8].mapping && !q.regions_[8].mapRefs && !wire::get64(m.arg(2)));
    m = makePrimordial(buf, 0, 0x1110, 20, 0x81000019u);
    assert(q.dispatch(m) == 0 && q.diag().lastMapClass == Qtee::MapClass::Low32);
    assert(wire::get64(m.buffer(0)) == 0x80000000ULL);

    // Failure cases report exact redacted map classes without exposing PAs, handles, or mutating mapRefs/outObject.
    logs.clear();
    q.diag_.diagLogs = 0;
    q.diag_.diagSuppressed = 0;
    m = makePrimordial(buf, 0, 0x1100, 20, kObjLow);
    assert(q.dispatch(m) == wire::kInvalid && q.diag().lastMapClass == Qtee::MapClass::BadArg);
    assert(q.diag().lastMapResult == wire::kInvalid && q.diag().lastMapPages == 0);

    m = makePrimordial(buf, 0, 0x1110, 19, kObjLow);
    assert(q.dispatch(m) == wire::kInvalid && q.diag().lastMapClass == Qtee::MapClass::BadArg);
    assert(!wire::get64(m.arg(2)));

    m = makePrimordial(buf, 0, 0x1110, 20, 0x81deadbeu);
    assert(q.dispatch(m) == wire::kInvalid && q.diag().lastMapClass == Qtee::MapClass::NotFound);
    assert(!wire::get64(m.arg(2)));

    m = makePrimordial(buf, 0, 0x1110, 20, kObjPin);
    assert(q.dispatch(m) == wire::kInvalid && q.diag().lastMapClass == Qtee::MapClass::Pinned);
    assert(q.diag().lastMapPages == 1 && !q.regions_[3].mapping && !q.regions_[3].mapRefs && !wire::get64(m.arg(2)));

    m = makePrimordial(buf, 0, 0x1110, 20, kObjRet);
    assert(q.dispatch(m) == wire::kInvalid && q.diag().lastMapClass == Qtee::MapClass::Retired);
    assert(!q.regions_[4].mapping && !q.regions_[4].mapRefs && !wire::get64(m.arg(2)));

    // Retired region that still holds a live objectRef remains mappable until released.
    q.regions_[4].objectRefs = 1;
    m = makePrimordial(buf, 0, 0x1110, 20, kObjRet);
    assert(q.dispatch(m) == 0 && q.diag().lastMapClass == Qtee::MapClass::Low32);
    q.regions_[4].objectRefs = 0;

    m = makePrimordial(buf, 0, 0x1110, 20, kObjFull);
    assert(q.dispatch(m) == wire::kInvalid && q.diag().lastMapClass == Qtee::MapClass::RefOverflow);
    assert(q.regions_[5].mapRefs == UINT32_MAX && !q.regions_[5].mapping && !wire::get64(m.arg(2)));

    m = makePrimordial(buf, 0, 0x1110, 20, kObjMmio);
    assert(q.dispatch(m) == wire::kInvalid && q.diag().lastMapClass == Qtee::MapClass::MmioDenied);
    assert(!q.regions_[2].mapping && !q.regions_[2].mapRefs && !wire::get64(m.arg(2)));

    // Snapshot lastRefusalMap* after a failed primordialMap followed by GoodixCall refusal.
    q.logRefusal(1000, 640, 128, 64, 0, -1);
    assert(q.diag().lastRefusalMapOp == 0 && q.diag().lastRefusalMapResult == wire::kInvalid);
    assert(q.diag().lastRefusalMapClass == Qtee::MapClass::MmioDenied && q.diag().lastRefusalMapPages == 1);
    assert(!logs.empty() && logs.back().find("mapOp=0x0 mapRes=2 mapClass=mmio-denied mapPages=1") != std::string::npos);

    // Unknown primordial op increments unknownCalls and logs op/counts without handles or PAs.
    m = makePrimordial(buf, 7, 0x1110, 20, kObjLow);
    assert(q.dispatch(m) == wire::kInvalid && q.diag().unknownCalls == 1);

    for (const auto &line : logs) {
        assert(line.find("89d80000") == std::string::npos);
        assert(line.find("901234000") == std::string::npos);
        assert(line.find("0f000000") == std::string::npos);
        assert(line.find("7ffff000") == std::string::npos);
        assert(line.find("81deadbe") == std::string::npos);
        assert(line.find("81000010") == std::string::npos);
    }
    assert(logs.size() == 9);

    // Rate-limit primordialMap failure logs cleanly (1 refusal log is in logs separately).
    for (unsigned i = 0; i < 20; ++i) {
        m = makePrimordial(buf, 0, 0x1110, 20, kObjMmio);
        assert(q.dispatch(m) == wire::kInvalid);
    }
    assert(logs.size() == Qtee::kDiagLogLimit + 1u);
    assert(q.diag().diagLogs == Qtee::kDiagLogLimit && q.diag().diagSuppressed == 12);

    // Zero out fake descriptor pointers so destructor/cleanup never touches stack memory.
    for (auto &r : q.regions_) r = {};
}

} // namespace pianofp

// Host harness compiling the exact vm_page_find_contiguous_radix() extracted from
// kernel/patches/xnu-12377.121.6/local/vm-find-contiguous-radix-pages.patch.
namespace radix_host {

using boolean_t = bool;
using kern_return_t = int;
using ppnum_t = uint32_t;
using vm_object_offset_t = uint64_t;
using vm_object_t = int *;
using vm_grab_options_t = unsigned;
constexpr int KERN_SUCCESS = 0, KERN_FAILURE = 5;
constexpr boolean_t TRUE = true, FALSE = false;
constexpr int VM_PAGE_ON_FREE_Q = 1, VM_PAGE_NOT_ON_Q = 0, VM_PAGE_IS_WIRED = 2;
constexpr int VM_PAGE_USED_BY_COMPRESSOR = 3, VM_PAGE_ON_INACTIVE_Q = 4;
constexpr int VM_PAGE_SPECIAL_Q_BG = 1, VM_RELOCATE_REASON_CONTIGUOUS = 1;
constexpr int VM_PAGE_GRAB_OPTIONS_NONE = 0;
constexpr int ZONE_GC_TRIM = 0, ZONE_GC_DRAIN = 1;
constexpr unsigned MAX_CONSIDERED_BEFORE_YIELD = 1000;
#define XNU_VM_HAS_LINEAR_PAGES_ARRAY 1
#define VM_PAGE_FIND_CONTIGUOUS_CAN_STEAL 1
#define __unused __attribute__((unused))
#define MACH_ASSERT 0
#define HAS_MTE 0
#define VM_PAGE_NULL nullptr
#define VM_OBJECT_NULL nullptr
#define VM_PAGE_OBJECT(m) ((m)->vmp_object)
#define VM_PAGE_GET_PHYS_PAGE(m) ((m)->pnum)
#define VM_PAGE_CHECK(m) ((void)(m))
#define VM_PAGE_ZERO_PAGEQ_ENTRY(m) ((void)(m))
#define RESET_STATE_OF_RUN() do { prevcontaddr = ppnum_t(-2); start_pnum = ppnum_t(-1); \
    free_considered = 0; substitute_needed = 0; npages = 0; } while (0)

struct vm_page {
    ppnum_t pnum = 0;
    vm_object_t vmp_object = nullptr;
    vm_object_offset_t vmp_offset = vm_object_offset_t(-1);
    int vmp_q_state = VM_PAGE_ON_FREE_Q;
    unsigned vmp_wire_count = 0;
    bool vmp_busy = true, vmp_wanted = false, vmp_laundry = false;
    bool vmp_gobbled = false, vmp_pmapped = false, vmp_dirty = false, vmp_precious = false;
    bool vmp_canonical = true, relocatable = true, lockFail = false, relocFail = false;
    vm_page *vmp_snext = nullptr;
};
using vm_page_t = vm_page *;

struct vm_page_list_t {
    vm_page_t vmpl_head = nullptr;
    unsigned int vmpl_count = 0;
};

static ppnum_t pmap_first_pnum = 0x80000u;
static ppnum_t vm_pages_first_pnum = 0x880000u; // 16 GiB piano linear span above 4 GiB
static uint32_t vm_pages_radix_count = 0;
static int vm_page_free_count = 0, vm_page_free_reserved = 10;
static int vm_page_gobble_count = 0, vm_page_wire_count = 0;
static bool qLocked = false, freeLocked = false, replAllowed = false;
static unsigned yieldCount = 0, gcCalls = 0, freedBack = 0, relocCalls = 0;
static std::map<ppnum_t, vm_page> radix;
static int (*consider_buffer_cache_collect)(int) = nullptr;

static void c_page_replacement_allowed_start() { assert(!replAllowed); replAllowed = true; }
static void c_page_replacement_allowed_end() { assert(replAllowed); replAllowed = false; }
static void vm_page_lock_queues() { assert(!qLocked); qLocked = true; }
static void vm_page_unlock_queues() { assert(qLocked); qLocked = false; }
static void vm_free_page_lock() { assert(!freeLocked && qLocked); freeLocked = true; }
static void vm_free_page_unlock() { assert(freeLocked); freeLocked = false; }
static void mutex_pause(int) { assert(!qLocked && !freeLocked && !replAllowed); ++yieldCount; }
static bool vm_page_is_canonical(vm_page_t m) { return m && m->vmp_canonical; }
static bool vm_page_is_relocatable(vm_page_t m, int) {
    return m->relocatable && !m->vmp_wire_count &&
           (m->vmp_q_state == VM_PAGE_ON_FREE_Q || !m->vmp_busy);
}
static void vm_page_assign_special_state(vm_page_t, int) {}
enum { relaxed = 0 };
template <class T> static T os_atomic_load(const T *p, int) { return *p; }
static void vm_page_list_push(vm_page_list_t *l, vm_page_t m) {
    m->vmp_snext = l->vmpl_head;
    l->vmpl_head = m;
    ++l->vmpl_count;
}
#define vm_page_list_foreach(m, l) for (m = (l).vmpl_head; m != nullptr; m = m->vmp_snext)

static vm_page_t vm_pages_radix_next(uint32_t *cursor, ppnum_t *out) {
    const ppnum_t minPnum = pmap_first_pnum + *cursor;
    auto it = radix.lower_bound(minPnum);
    if (it == radix.end() || it->first >= vm_pages_first_pnum) {
        if (out) *out = 0;
        return nullptr;
    }
    *cursor = it->first - pmap_first_pnum + 1;
    if (out) *out = it->first;
    return &it->second;
}

static vm_page_t vm_page_find_canonical(ppnum_t pnum) {
    auto it = radix.find(pnum);
    return it == radix.end() ? nullptr : &it->second;
}

static void vm_page_free_queue_steal(vm_grab_options_t, vm_page_t m) {
    assert(freeLocked && m->vmp_q_state == VM_PAGE_ON_FREE_Q);
    m->vmp_q_state = VM_PAGE_NOT_ON_Q;
    m->vmp_offset = vm_object_offset_t(-1);
    m->vmp_busy = true;
    --vm_page_free_count;
}

static void vm_page_free_list(vm_page_t head, boolean_t) {
    assert(!qLocked && !freeLocked);
    while (head) {
        vm_page_t next = head->vmp_snext;
        head->vmp_snext = nullptr;
        head->vmp_q_state = VM_PAGE_ON_FREE_Q;
        head->vmp_object = nullptr;
        head->vmp_busy = true;
        ++vm_page_free_count;
        ++freedBack;
        head = next;
    }
}

static int lockedObjCount = 0;
static bool vm_object_lock_try(vm_object_t o) {
    if (*o < 0) return false;
    ++lockedObjCount;
    return true;
}
static void vm_object_unlock(vm_object_t) { assert(lockedObjCount > 0); --lockedObjCount; }
static kern_return_t vm_page_relocate(vm_page_t m, int *, int, void *) {
    ++relocCalls;
    if (m->relocFail) return KERN_FAILURE;
    m->vmp_object = nullptr;
    m->vmp_q_state = VM_PAGE_NOT_ON_Q;
    m->vmp_offset = vm_object_offset_t(-1);
    m->vmp_busy = true;
    return KERN_SUCCESS;
}

static bool vm_page_verify_contiguous(vm_page_t head, unsigned int count) {
    unsigned int n = 0;
    ppnum_t prev = 0;
    for (vm_page_t m = head; m; m = m->vmp_snext) {
        if (n && m->pnum != prev + 1) return false;
        prev = m->pnum;
        ++n;
    }
    return n == count;
}

static void zone_gc(int) { ++gcCalls; }

#include <RadixContig.inc>

static void resetState() {
    radix.clear();
    vm_pages_radix_count = 0;
    vm_page_free_count = 0;
    vm_page_free_reserved = 10;
    vm_page_gobble_count = 0;
    vm_page_wire_count = 0;
    yieldCount = gcCalls = freedBack = relocCalls = 0;
    lockedObjCount = 0;
    qLocked = freeLocked = replAllowed = false;
    pmap_first_pnum = 0x80000u;
    vm_pages_first_pnum = 0x880000u;
}

static void addSpan(uint64_t basePa, unsigned pages) {
    for (unsigned i = 0; i < pages; ++i) {
        const ppnum_t pn = ppnum_t((basePa >> 12) + i);
        vm_page pg;
        pg.pnum = pn;
        radix[pn] = pg;
        ++vm_pages_radix_count;
        ++vm_page_free_count;
    }
}

static void testRadixContig() {
    // 1. 16 GiB piano topology: linear span above 4 GiB, radix holds adopted low32 spans.
    resetState();
    addSpan(0x89d80000ULL, 160);
    vm_page_t res = vm_page_find_contiguous_radix(126, 0xfffffu, 0, FALSE, 0, 0);
    assert(res && vm_page_verify_contiguous(res, 126));
    assert(res->pnum == 0x89d80u && vm_page_gobble_count == 126 && vm_page_wire_count == 126);
    assert(!qLocked && !freeLocked && !replAllowed && gcCalls == 0);
    for (vm_page_t m = res; m; m = m->vmp_snext) assert(m->vmp_gobbled && !m->vmp_wire_count);

    // 2. Alignment mask (64 KiB = pnum_mask 0xf) and wire=TRUE.
    resetState();
    addSpan(0x89d81000ULL, 160); // intentionally unaligned by 1 page
    res = vm_page_find_contiguous_radix(126, 0xfffffu, 0xfu, TRUE, 0, 0);
    assert(res && res->pnum == 0x89d90u && vm_page_verify_contiguous(res, 126));
    assert(vm_page_gobble_count == 0 && vm_page_wire_count == 126);
    for (vm_page_t m = res; m; m = m->vmp_snext)
        assert(!m->vmp_gobbled && m->vmp_wire_count == 1 && m->vmp_q_state == VM_PAGE_IS_WIRED);

    // 3. Rejects runs crossing max_pnum or vm_pages_first_pnum, and skips holes.
    resetState();
    addSpan(0xffffe000ULL, 4); // crosses 4 GiB boundary (0xfffff)
    assert(vm_page_find_contiguous_radix(4, 0xfffffu, 0, FALSE, 0, 0) == nullptr && gcCalls == 2);

    // 4. vm_pages_radix_count < contig_pages, contig_pages==0, vm_pages_first_pnum<=pmap_first_pnum,
    //    and max_pnum<pmap_first_pnum all exit immediately without zone_gc.
    resetState();
    addSpan(0x89d80000ULL, 10);
    assert(vm_page_find_contiguous_radix(126, 0xfffffu, 0, FALSE, 0, 0) == nullptr && gcCalls == 0);
    assert(vm_page_find_contiguous_radix(0, 0xfffffu, 0, FALSE, 0, 0) == nullptr && gcCalls == 0);
    vm_pages_first_pnum = pmap_first_pnum;
    assert(vm_page_find_contiguous_radix(1, 0xfffffu, 0, FALSE, 0, 0) == nullptr && gcCalls == 0);
    vm_pages_first_pnum = 0x880000u;
    assert(vm_page_find_contiguous_radix(1, pmap_first_pnum - 1u, 0, FALSE, 0, 0) == nullptr && gcCalls == 0);

    // 5. Free-reserve limit (and free_available < 0) prevents dipping below vm_page_free_reserved.
    resetState();
    addSpan(0x89d80000ULL, 126);
    vm_page_free_reserved = 100;
    assert(vm_page_find_contiguous_radix(126, 0xfffffu, 0, FALSE, 0, 0) == nullptr && gcCalls == 2);
    assert(vm_page_free_count == 126 && vm_page_wire_count == 0);
    gcCalls = 0;
    vm_page_free_reserved = 200; // free_available = -74 < 0
    assert(vm_page_find_contiguous_radix(4, 0xfffffu, 0, FALSE, 0, 0) == nullptr && gcCalls == 2);
    assert(vm_page_free_count == 126 && vm_page_wire_count == 0);

    // 6. abort_run on vm_object_lock_try failure frees stolen free pages and finds next run.
    resetState();
    int failObj = -1, okObj = 1;
    addSpan(0x89d80000ULL, 20);
    radix[0x89d85u].vmp_object = &failObj;
    radix[0x89d85u].vmp_q_state = VM_PAGE_ON_INACTIVE_Q;
    radix[0x89d85u].vmp_busy = false;
    --vm_page_free_count;
    radix[0x89d8cu].vmp_object = &okObj;
    radix[0x89d8cu].vmp_q_state = VM_PAGE_ON_INACTIVE_Q;
    radix[0x89d8cu].vmp_busy = false;
    radix[0x89d8cu].vmp_pmapped = true;
    --vm_page_free_count;
    vm_page_free_reserved = 0;
    res = vm_page_find_contiguous_radix(8, 0xfffffu, 0, FALSE, 0, 0);
    assert(res && vm_page_verify_contiguous(res, 8) && res->pnum == 0x89d86u);
    assert(freedBack == 7 && relocCalls == 1 && lockedObjCount == 0);

    // 7. abort_run on vm_page_relocate failure also rolls back cleanly.
    resetState();
    addSpan(0x89d80000ULL, 16);
    radix[0x89d84u].vmp_object = &okObj;
    radix[0x89d84u].vmp_q_state = VM_PAGE_ON_INACTIVE_Q;
    radix[0x89d84u].vmp_busy = false;
    radix[0x89d84u].relocFail = true;
    --vm_page_free_count;
    vm_page_free_reserved = 0;
    res = vm_page_find_contiguous_radix(6, 0xfffffu, 0, FALSE, 0, 0);
    assert(res && vm_page_verify_contiguous(res, 6) && res->pnum == 0x89d85u);
    assert(freedBack == 5 && relocCalls == 1 && lockedObjCount == 0);

    // 8. Yield path triggers after MAX_CONSIDERED_BEFORE_YIELD unrelocatable pages and still succeeds.
    resetState();
    addSpan(0x89d80000ULL, MAX_CONSIDERED_BEFORE_YIELD + 20);
    for (unsigned i = 0; i < MAX_CONSIDERED_BEFORE_YIELD + 5; ++i)
        radix[0x89d80u + i].relocatable = false;
    res = vm_page_find_contiguous_radix(4, 0xfffffu, 0, FALSE, 0, 0);
    assert(res && vm_page_verify_contiguous(res, 4) && res->pnum == 0x89d80u + MAX_CONSIDERED_BEFORE_YIELD + 5);
    assert(yieldCount >= 1 && !qLocked && !freeLocked && !replAllowed);

    // 9. Exact upper-bound alignment: run ending at max_pnum succeeds.
    resetState();
    addSpan(0xfff82000ULL, 126); // ends at 0x100000000 (last pnum == 0xfffff)
    vm_page_free_reserved = 0;
    res = vm_page_find_contiguous_radix(126, 0xfffffu, 0, FALSE, 0, 0);
    assert(res && res->pnum == 0xfff82u && vm_page_verify_contiguous(res, 126));

    // 10. F1 regression: sole valid run starting right at index MAX_CONSIDERED_BEFORE_YIELD + 1 (1001)
    //     must be re-evaluated after yielding, not skipped (contig=1, contig=126, aligned contig=16).
    const unsigned yieldIdx = MAX_CONSIDERED_BEFORE_YIELD + 1u;
    // Choose base so basePnum + yieldIdx is 64 KiB aligned (0x89d80 + 1001 = 0x8a169 -> +7 = 0x89d87).
    const uint64_t yieldBasePa = 0x89d87000ULL;
    const ppnum_t yieldTargetPnum = ppnum_t((yieldBasePa >> 12) + yieldIdx);
    assert((yieldTargetPnum & 0xfu) == 0);
    for (auto [n, mask] : {std::pair{1u, 0u}, std::pair{126u, 0u}, std::pair{16u, 0xfu}}) {
        resetState();
        addSpan(yieldBasePa, yieldIdx + n);
        for (unsigned i = 0; i < yieldIdx; ++i)
            radix[ppnum_t(yieldBasePa >> 12) + i].relocatable = false;
        vm_page_free_reserved = 0;
        res = vm_page_find_contiguous_radix(n, 0xfffffu, mask, FALSE, 0, 0);
        assert(res && res->pnum == yieldTargetPnum && vm_page_verify_contiguous(res, n));
        assert(yieldCount == 1 && gcCalls == 0 && !qLocked && !freeLocked && !replAllowed);
    }

    // 11. F2 regression: fallback invocation with zone_gc_called=2 must never run zone_gc again.
    resetState();
    addSpan(0xffffe000ULL, 4);
    assert(vm_page_find_contiguous_radix(4, 0xfffffu, 0, FALSE, 0, 2) == nullptr && gcCalls == 0);

    // 12. Holes, wired, and non-free busy pages mid-run reset and advance to next valid run.
    resetState();
    addSpan(0x89d80000ULL, 4);      // hole at 0x89d84
    addSpan(0x89d85000ULL, 6);      // wired page at +2 (0x89d87), hole at 0x89d8b
    radix[0x89d87u].vmp_wire_count = 1;
    addSpan(0x89d8c000ULL, 6);      // non-free busy page at +2 (0x89d8e), hole at 0x89d92
    radix[0x89d8eu].vmp_q_state = VM_PAGE_ON_INACTIVE_Q;
    radix[0x89d8eu].vmp_busy = true;
    addSpan(0x89d93000ULL, 6);      // valid 6-page run at 0x89d93
    vm_page_free_reserved = 0;
    res = vm_page_find_contiguous_radix(6, 0xfffffu, 0, FALSE, 0, 0);
    assert(res && res->pnum == 0x89d93u && vm_page_verify_contiguous(res, 6));

    // 13. pnum_mask alignment across holes and abort_run.
    resetState();
    addSpan(0x89d80000ULL, 8);       // too short for 16
    addSpan(0x89d90000ULL, 40);      // 0x89d90..0x89db7; lock-fail at 0x89d95 forces aligned resume at 0x89da0
    radix[0x89d95u].vmp_object = &failObj;
    radix[0x89d95u].vmp_q_state = VM_PAGE_ON_INACTIVE_Q;
    radix[0x89d95u].vmp_busy = false;
    --vm_page_free_count;
    vm_page_free_reserved = 0;
    res = vm_page_find_contiguous_radix(16, 0xfffffu, 0xfu, FALSE, 0, 0);
    assert(res && res->pnum == 0x89da0u && vm_page_verify_contiguous(res, 16));
    assert(freedBack == 15 && lockedObjCount == 0);

    // 14. abort_run where resume_pnum exceeds max_pnum (and vm_pages_first_pnum) frees stolen pages cleanly.
    resetState();
    addSpan(0xfff82000ULL, 126); // ends at max_pnum == 0xfffff
    radix[0xfffffu].vmp_object = &failObj;
    radix[0xfffffu].vmp_q_state = VM_PAGE_ON_INACTIVE_Q;
    radix[0xfffffu].vmp_busy = false;
    --vm_page_free_count;
    vm_page_free_reserved = 0;
    assert(vm_page_find_contiguous_radix(126, 0xfffffu, 0, FALSE, 0, 2) == nullptr);
    assert(freedBack == 125 && gcCalls == 0 && !qLocked && !freeLocked && !replAllowed);

    resetState();
    vm_pages_first_pnum = 0x8a000u;
    addSpan(0x89ff0000ULL, 16); // ends at 0x89fff (just below vm_pages_first_pnum)
    radix[0x89fffu].vmp_object = &failObj;
    radix[0x89fffu].vmp_q_state = VM_PAGE_ON_INACTIVE_Q;
    radix[0x89fffu].vmp_busy = false;
    --vm_page_free_count;
    vm_page_free_reserved = 0;
    assert(vm_page_find_contiguous_radix(16, 0xfffffu, 0, FALSE, 0, 2) == nullptr);
    assert(freedBack == 15 && gcCalls == 0 && !qLocked && !freeLocked && !replAllowed);
}

} // namespace radix_host

int main() {
    pianofp::testPrimordialMap();
    radix_host::testRadixContig();
    puts("PianoFingerprint primordialMap and radix contiguous allocation: PASS");
}
