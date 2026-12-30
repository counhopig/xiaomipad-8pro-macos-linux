// SPDX-License-Identifier: BSD-2-Clause-Patent
// The SM8750 DisplayPort driver: what the USB-C port has for a display and the client's wishes in, DpRuntime.h's sequences out, in the
// port's passes (Sm8750UsbcPort.h). Boot argument sm8750-dp (Sm8750DpClient.h): at 0, or on a board without an external display, it
// writes no register.
// Copyright (c) 2026 hvp4cjj6yj
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <sys/sysctl.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <Sm8750DpClient.h>
#include <Sm8750MmVotes.h>
#include <Sm8750UsbcPort.h>
#include "DpBoard.h"
#include "DpRuntime.h"
#include <Sm8750RpmhAbi.h>
#include "DpPllRail.h"

SYSCTL_DECL(_machdep);

extern "C" {   // Sm8750Gpu
extern volatile uint32_t sm8750_mm_votes_owner;
extern volatile uint32_t sm8750_mm_votes[32];
// A level on a rail beside the other votes of DRV-2, 0 to take it back (osfmk/arm64/sm8750_pm.c).
int sm8750_rpmh_proxy_arc(uint32_t voter, uint32_t addr, uint32_t level);
}

namespace {

using namespace sm8750dp;

constexpr uint64_t kCmdDb = 0x81c60000;
constexpr uint32_t kCmdDbBytes = 0x20000;
constexpr uint32_t kMmTag = 0x44505458;     // "DPTX"
constexpr uint32_t kMmcxNeed = 0x140;       // NOM_L1, the display subsystem's own (DpuSlices.cpp kMmcxNeed)
struct Window {
    uint64_t base;
    uint32_t bytes;
    uintptr_t va = 0;
};

// DpRuntime's Host.
struct DpHost {
    IOService *volatile dpu = nullptr;
    IOLock *lock = nullptr;
    Sm8750DpClient client = {};
    Sm8750DpModeClient v2{};
    DpSelections modes;
    thread_t worker = nullptr;
    uint64_t token = 0; // Pass-local fields written by the port thread.
    IOReturn publication = 0;
    bool published = false, retryPublication = false;

    void finish(uint64_t id, IOReturn result) { modes.finish(id, result, [this](auto *t) { IOLockWakeup(lock, t, false); }); }
    void invalidateLocked()
    {
        modes.table.count = 0;
        modes.choice = {};
        finish(modes.generation, kIOReturnNoDevice);
    }
    void invalidate()
    {
        IOLockLock(lock);
        invalidateLocked();
        token = 0;
        IOLockUnlock(lock);
    }
    bool owns()
    {
        IOLockLock(lock);
        const bool ok = !token || modes.owns(token);
        IOLockUnlock(lock);
        return ok;
    }
    void quiesce() { v2.quiesce(context, modes.epoch); }
    bool commit(const Sm8750DpDisplay &d, Sm8750DpState state)
    {
        IOLockLock(lock);
        if (!wanted()) { IOLockUnlock(lock); return false; }
        modes.commit(token, d, state);
        IOLockUnlock(lock);
        published = true;
        publication = v2.publish(context, modes.epoch, &d, state);
        if (publication && (!retryPublication || token)) retry(50);
        retryPublication = publication != 0;
        return !publication;
    }
    void *context = nullptr;
    Sm8750DpSoundClient soundClient = {};
    void *soundContext = nullptr;
    bool testChanged = false;   // invalidate a pass even when both HPD edges coalesce
    volatile bool soundOn = false;
    void (*withdrawn)(IOService *) = nullptr;
    IOService *owner = nullptr;
    // DpBlock's order.
    Window windows[3] = {{0x0af00000, 0x9000}, {0x088e8000, 0x4000}, {0x0af54000, 0x3000}};
    Sm8750MmArc mmcx = {};
    DpPllRail pll;
    Sm8750MmVotes votes = {};
    bool prepared = false;

    uint32_t rd(DpBlock block, uint32_t offset)
    {
        uint32_t v;
        __asm__ volatile("ldr %w0, [%1]\n dsb ld" : "=r"(v) : "r"(windows[unsigned(block)].va + offset) : "memory");
        return v;
    }
    void wr(DpBlock block, uint32_t offset, uint32_t v)
    {
        __asm__ volatile("str %w0, [%1]\n dsb sy" ::"r"(v), "r"(windows[unsigned(block)].va + offset) : "memory");
    }
    void retry(unsigned ms) { sm8750_port_retry(ms); }
    uint64_t nowUs()
    {
        uint64_t ns;
        absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
        return ns / 1000;
    }
    // dp_ctrl.c delays are in microseconds. Round up to IOSleep's whole milliseconds.
    void delayUs(unsigned us) { us < 1000 ? IODelay(us) : IOSleep((us + 999) / 1000); }
    void sleepMs(unsigned ms) { IOSleep(ms); }
    bool wanted() { return !__atomic_load_n(&testChanged, __ATOMIC_ACQUIRE) && !sm8750_port_stale(); }
    bool phy(bool on, uint8_t lanes, bool reverse) { return sm8750_port_phy(on, lanes, reverse); }
    bool pllRail(bool turbo)
    {
        return pll.set(turbo, sm8750_rpmh_proxy_arc);
    }

    bool scanout(Sm8750DpuOutputOp op, const Sm8750DpuTiming *timing, const Sm8750DpuDscConfig &dsc = {})
    {
        return request(op, timing, dsc) == kIOReturnSuccess;
    }
    // Let the port serve USB while the panel path is coming up.
    bool hold()
    {
        const IOReturn r = request(kSm8750DpuOutputHold, nullptr);
        if (r == kIOReturnNotReady) retry(50);
        return r == kIOReturnSuccess;
    }
    IOReturn request(Sm8750DpuOutputOp op, const Sm8750DpuTiming *timing, const Sm8750DpuDscConfig &dsc = {})
    {
        IOService *service = __atomic_load_n(&dpu, __ATOMIC_ACQUIRE);
        if (!service) return kIOReturnNoDevice;
        Sm8750DpuOutputRequest r = {};
        r.size = sizeof r;
        r.version = kSm8750DpuOutputVersion;
        r.op = op;
        if (op == kSm8750DpuOutputStart) r.recover = sm8750_port_kick;
        if (timing) r.timing = *timing;
        r.dsc = dsc;
        return service->callPlatformFunction(kSm8750DpuOutputFunction, false, &r, nullptr, nullptr, nullptr);
    }
    bool power(bool on);
    bool prepare();
    void plugged(const Sm8750DpDisplay &display) { client.plugged(context, &display); }
    void unplugged()
    {
        if (v2.disconnect) {
            invalidate();
            v2.disconnect(context, modes.epoch);
        } else client.unplugged(context);
        withdrawn(owner);
    }
    bool soundAsked() { return __atomic_load_n(&soundOn, __ATOMIC_ACQUIRE); }
    void sound(Sm8750DpSound sound, const Sm8750DpDisplay &display)
    {
        IOLockLock(lock);
        const Sm8750DpSoundClient to = soundClient;
        IOLockUnlock(lock);
        if (to.changed) to.changed(soundContext, sound, &display);
    }
};

const Sm8750MmVotesOps kMmOps = {
    nullptr,
    [](void *context, unsigned r) { return r == SM8750_MM_MMCX ? static_cast<DpHost *>(context)->mmcx.addr : 0; },
    [](void *context, unsigned r, uint32_t vlvl, uint32_t *hlvl) {
        return r == SM8750_MM_MMCX ? sm8750_mm_arc_level(&static_cast<DpHost *>(context)->mmcx, vlvl, hlvl) : -3;
    },
    [](void *, const Sm8750MmCmd *cmds, unsigned count) {
        sm8750_rpmh_cmd c[SM8750_MM_RESOURCES];
        for (unsigned i = 0; i < count; ++i) c[i] = {cmds[i].addr, cmds[i].data, 1};
        return sm8750_rpmh_write_batch(0, c, count) ? -5 : 0;
    },
    [](void *, uint32_t ms) { IOSleep(ms); },
    nullptr,
};

// Once: the register windows, and the rails' levels from AOP's command database.
bool DpHost::prepare()
{
    for (Window &w : windows) {
        if (w.va) continue;
        IODeviceMemory *memory = IODeviceMemory::withRange(w.base, w.bytes);
        IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;   // kept
        OSSafeReleaseNULL(memory);
        if (!map) return false;
        w.va = uintptr_t(map->getVirtualAddress());
    }
    IODeviceMemory *memory = IODeviceMemory::withRange(kCmdDb, kCmdDbBytes);
    IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    OSSafeReleaseNULL(memory);
    uint8_t *db = map ? static_cast<uint8_t *>(IOMallocData(kCmdDbBytes)) : nullptr;
    bool found = db;
    if (db) {
        const auto *words = reinterpret_cast<const volatile uint32_t *>(map->getVirtualAddress());
        for (uint32_t i = 0; i < kCmdDbBytes / 4; ++i) reinterpret_cast<uint32_t *>(db)[i] = words[i];
        found = !sm8750_mm_cmd_db_arc(db, kCmdDbBytes, "mmcx.lvl", &mmcx) && !sm8750_mm_cmd_db_arc(db, kCmdDbBytes, "mx.lvl", &pll.mx);
        IOFreeData(db, kCmdDbBytes);
    }
    OSSafeReleaseNULL(map);
    votes = {.words = sm8750_mm_votes, .lock = &sm8750_mm_votes_owner, .tag = kMmTag, .client = SM8750_MM_DP};
    votes.floor[SM8750_MM_MMCX] = kMmcxNeed;
    static Sm8750MmVotesOps ops = kMmOps;
    ops.context = this;
    votes.ops = &ops;
    return found;
}

// MMCX, the controller's and DISPCC's domain, while the display runs.
bool DpHost::power(bool on)
{
    if (on && !prepared && !(prepared = prepare())) return false;
    if (!prepared) return true;
    const uint32_t need[SM8750_MM_RESOURCES] = {0, on ? kMmcxNeed : 0, 0};
    return !sm8750_mm_votes_update(&votes, 1u << SM8750_MM_MMCX, need);
}

const char *name(DpHotplugStatus status)
{
    switch (status) {
        case DpHotplugStatus::Disconnected: return "off";
        case DpHotplugStatus::Active: return "active";
        case DpHotplugStatus::InvalidPinLanes: return "no lanes";
        case DpHotplugStatus::EdidAuxError: return "EDID not read";
        case DpHotplugStatus::BadEdid: return "EDID not understood";
        case DpHotplugStatus::TrainFailed: return "link not trained";
        case DpHotplugStatus::NoMode: return "no mode fits";
        case DpHotplugStatus::StreamFailed: return "stream not started";
        case DpHotplugStatus::UnsupportedTopology: return "multiple sinks";
        case DpHotplugStatus::NoSink: return "adapter without a display";
    }
    return "?";
}

}  // namespace

class Sm8750Dp : public IOService {
    OSDeclareDefaultStructors(Sm8750Dp)

public:
    bool start(IOService *provider) override;
    IOReturn callPlatformFunction(const OSSymbol *function, bool wait, void *p1, void *p2, void *p3, void *p4) override;

private:
    Sm8750DpMode mode;
    DpHost host;
    DpRuntime<DpHost> *output;
    // Under host.lock.
    DpDemand demand;
    bool clientFresh, soundClientFresh;

    static int testPlug(struct sysctl_oid *oid, void *self, int, struct sysctl_req *req);
    void registerTestPlug();
    static bool dpuPublished(void *self, void *, IOService *dpu, IONotifier *);
    static void withdrawn(IOService *self);
    static bool pass(void *self, const Sm8750PortDisplay *port);
    void publish();
    IOReturn select(Sm8750DpModeRequest *r);
};
OSDefineMetaClassAndStructors(Sm8750Dp, IOService)

bool Sm8750Dp::dpuPublished(void *context, void *, IOService *dpu, IONotifier *)
{
    auto *self = static_cast<Sm8750Dp *>(context);
    IOService *none = nullptr;
    dpu->retain();
    if (__atomic_compare_exchange_n(&self->host.dpu, &none, dpu, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) sm8750_port_kick();
    else dpu->release();
    return true;
}

// The client's wishes went with its display.
void Sm8750Dp::withdrawn(IOService *service)
{
    auto *self = static_cast<Sm8750Dp *>(service);
    IOLockLock(self->host.lock);
    self->demand.on = true;
    self->demand.mode = {};
    IOLockUnlock(self->host.lock);
}

int Sm8750Dp::testPlug(struct sysctl_oid *oid, void *context, int, struct sysctl_req *req)
{
    auto *self = static_cast<Sm8750Dp *>(context);
    IOLockLock(self->host.lock);
    int in = self->demand.port.hpd;
    IOLockUnlock(self->host.lock);
    const int error = sysctl_handle_int(oid, &in, 0, req);
    if (error || !req->newptr) return error;
    if (in != 0 && in != 1) return EINVAL;
    IOLockLock(self->host.lock);
    if (self->demand.port.hpd != bool(in)) {
        self->demand.testPlug(in);
        if (!in) self->host.invalidateLocked();
        __atomic_store_n(&self->host.testChanged, true, __ATOMIC_RELEASE);
    }
    IOLockUnlock(self->host.lock);
    sm8750_port_kick();
    return 0;
}

void Sm8750Dp::registerTestPlug()
{
    static struct sysctl_oid oid;   // filled in here: its parent and handler are signed pointers
    oid.oid_parent = &sysctl__machdep_children;
    oid.oid_number = OID_AUTO;
    oid.oid_kind = int(CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2);
    oid.oid_arg1 = this;
    oid.oid_name = "sm8750_dp_test_plug";
    oid.oid_handler = testPlug;
    oid.oid_fmt = "I";
    oid.oid_descr = "Test only (sm8750-dp=2 or 3): 0 pulls the made-up display, 1 plugs it in";
    oid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&oid);
}

// On the port's thread.
bool Sm8750Dp::pass(void *context, const Sm8750PortDisplay *port)
{
    auto *self = static_cast<Sm8750Dp *>(context);
    IOLockLock(self->host.lock);
    DpDemand demand = self->demand;
    if (self->output->test) {
        demand.port.awake = port->awake;
        __atomic_store_n(&self->host.testChanged, false, __ATOMIC_RELEASE);
    } else demand.port = *port;
    auto &h = self->host;
    h.worker = current_thread();
    demand.confirm = h.v2.publish;
    demand.client = h.client.plugged || demand.confirm;
    h.published = false;
    demand.token = h.token = h.modes.pending ? h.modes.generation : 0;
    if (demand.confirm) demand.mode = h.token ? h.modes.pending->target : h.modes.choice;
    const bool fresh = self->clientFresh, soundFresh = self->soundClientFresh;
    self->clientFresh = self->soundClientFresh = false;
    IOLockUnlock(self->host.lock);
    if (fresh) self->output->clientChanged();
    if (soundFresh) self->output->soundClientChanged();
    self->output->reconcile(demand);
    IOLockLock(h.lock);
    if (h.published && h.modes.owns(h.token) && h.wanted()) {
        auto &t = *h.modes.pending;
        h.finish(h.token, h.publication ? h.publication : t.actual == t.target ? kIOReturnSuccess : kIOReturnIOError);
    }
    IOLockUnlock(h.lock);
    self->publish();
    return !self->output->quarantined();
}

void Sm8750Dp::publish()
{
    const DpHotplugStatus status = output->status();
    const bool active = status == DpHotplugStatus::Active;
    const DpLink link = output->link();
    const Sm8750DpDisplay &d = output->display();
    const char *failure = output->source().failure;
    const auto &fault = output->source().auxFault;
    char text[200];
    if (active) {
        const Sm8750DpuTiming &t = d.modes[d.current].timing;
        snprintf(text, sizeof text, "%s: %s %ux%u, %u kHz%s, %u lanes at %u Mbit/s", name(status), d.name,
                 t.width, t.height, t.pixelKhz, output->source().dsc().slices ? " compressed" : "", link.lanes, link.rateKhz / 100);
    } else if (status == DpHotplugStatus::Disconnected && !failure && !fault.address) {
        snprintf(text, sizeof text, "%s", name(status));
    } else {
        snprintf(text, sizeof text, "%s: %s, AUX %#x %#x", name(status), failure ? failure : "no step", fault.address, fault.interrupts);
    }
    OSObject *was = copyProperty("sm8750-dp");
    OSString *before = OSDynamicCast(OSString, was);
    if (!before || !before->isEqualTo(text)) IOLog("Sm8750Dp: %s\n", text);
    OSSafeReleaseNULL(was);
    setProperty("sm8750-dp", text);
    constexpr const char *kSound[] = {"none", "silent", "ready", "on"};
    if (output->sound() == kSm8750DpSoundOn) {
        const auto word = [this](uint32_t offset) { return host.rd(DpBlock::Dp, kLink + offset); };
        snprintf(text, sizeof text, "on: config %x, status %x, clock %x, packets %x, levels %x", word(kLinkAudioConfig), word(kLinkAudioStatus),
                 word(kLinkAudioAcr), word(kLinkSdpConfig), word(kLinkLevels));
    }
    setProperty("sm8750-dp-sound", output->sound() == kSm8750DpSoundOn ? text : kSound[output->sound()]);
    setProperty("sm8750-dp-aux", output->source().auxTransfers, 32);
    setProperty("sm8750-dp-aux-errors", output->source().auxErrors, 32);
}

IOReturn Sm8750Dp::select(Sm8750DpModeRequest *r)
{
    if (!r || r->size != sizeof *r || r->version != 2) return kIOReturnBadArgument;
    if (!output) return kIOReturnUnsupported;
    auto &m = host.modes;
    IOReturn result = kIOReturnSuccess;
    IOLockLock(host.lock);
    if (r->op == kSm8750DpAttach) {
        if (!r->client.publish || !r->client.quiesce || !r->client.disconnect) result = kIOReturnBadArgument;
        else if (host.client.plugged || host.v2.publish) result = kIOReturnExclusiveAccess;
        else {
            host.v2 = r->client;
            host.context = r->context;
            clientFresh = true;
        }
    } else if (r->op != kSm8750DpSelect) result = kIOReturnBadArgument;
    else if (!host.worker || host.worker == current_thread()) result = kIOReturnNotReady;
    else if (!host.v2.publish || host.context != r->context || !m.table.count || m.epoch != r->epoch) result = kIOReturnNoDevice;
    else if (!sm8750DpNewer(r->sequence, m.sequence)) result = kIOReturnAborted;
    else if (!m.admits(*r)) result = kIOReturnBadArgument;
    else {
        DpSelections::Ticket ticket;
        host.finish(m.generation, kIOReturnAborted);
        m.begin(ticket, *r);
        const auto id = m.generation;
        uint64_t deadline;
        // Cover the 6.35 s Stop ladder plus probe and training.
        clock_interval_to_deadline(10000, kMillisecondScale, &deadline);
        IOLockUnlock(host.lock);
        sm8750_port_kick();
        IOLockLock(host.lock);
        while (!ticket.done)
            if (IOLockSleepDeadline(host.lock, &ticket, deadline, THREAD_UNINT) == THREAD_TIMED_OUT && !ticket.done)
                host.finish(id, kIOReturnTimeout);
        IOLockUnlock(host.lock);
        if (ticket.result == kIOReturnTimeout) sm8750_port_kick();
        r->actual = ticket.actual;
        r->state = ticket.state;
        return ticket.result;
    }
    IOLockUnlock(host.lock);
    if (!result) sm8750_port_kick();
    return result;
}

IOReturn Sm8750Dp::callPlatformFunction(const OSSymbol *function, bool wait, void *p1, void *p2, void *p3, void *p4)
{
    if (function && function->isEqualTo(kSm8750DpModeFunction)) return select(static_cast<Sm8750DpModeRequest *>(p1));
    if (!function || !function->isEqualTo(kSm8750DpDisplayFunction)) return IOService::callPlatformFunction(function, wait, p1, p2, p3, p4);
    const auto *r = static_cast<const Sm8750DpDisplayRequest *>(p1);
    if (!r || r->size != sizeof *r || r->version != kSm8750DpDisplayVersion) return kIOReturnBadArgument;
    if (!output) return kIOReturnUnsupported;
    IOReturn result = kIOReturnSuccess;
    IOLockLock(host.lock);
    switch (r->op) {
        case kSm8750DpAttach:
            if (!r->client || !r->client->plugged || !r->client->unplugged) { result = kIOReturnBadArgument; break; }
            if (host.client.plugged || host.v2.publish) { result = kIOReturnExclusiveAccess; break; }
            host.client = *r->client;
            host.context = r->context;
            clientFresh = true;
            break;
        case kSm8750DpSelect:
            if (host.v2.publish) result = kIOReturnExclusiveAccess;
            else demand.mode = r->timing;
            break;
        case kSm8750DpPower: demand.on = r->on; break;
        case kSm8750DpAttachSound:
            if (!r->soundClient || !r->soundClient->changed) { result = kIOReturnBadArgument; break; }
            if (host.soundClient.changed) { result = kIOReturnExclusiveAccess; break; }
            host.soundClient = *r->soundClient;
            host.soundContext = r->context;
            soundClientFresh = true;
            break;
        case kSm8750DpSoundRun:
            if (!host.soundClient.changed) { result = kIOReturnNotReady; break; }
            __atomic_store_n(&host.soundOn, r->on, __ATOMIC_RELEASE); break;
        default: result = kIOReturnBadArgument;
    }
    IOLockUnlock(host.lock);
    if (result == kIOReturnSuccess) sm8750_port_kick();
    return result;
}

bool Sm8750Dp::start(IOService *provider)
{
    if (!IOService::start(provider)) return false;
    mode = kExternalDisplay ? sm8750DpMode() : kSm8750DpOff;
    if (mode != kSm8750DpOff) {
        host.lock = IOLockAlloc();
        host.owner = this;
        host.withdrawn = withdrawn;
        if (!host.lock) return false;
        output = IONewZero(DpRuntime<DpHost>, 1);
        if (!output) {
            IOLockFree(host.lock);
            host.lock = nullptr;
            return false;
        }
        new (output) DpRuntime<DpHost>(host);
        if (mode == kSm8750DpTest1440p60 || mode == kSm8750DpTest2160p60) {
            output->test = mode == kSm8750DpTest1440p60 ? &kTest1440p60 : &kTest2160p60;
            demand.testPlug(true);
            registerTestPlug();
        }
        retain();   // the port's passes have no end
        sm8750_port_display(pass, this);
        if (OSDictionary *dpu = serviceMatching("Sm8750Dpu")) {
            addMatchingNotification(gIOPublishNotification, dpu, dpuPublished, this);
            dpu->release();
        }
    }
    registerService();
    return true;
}
