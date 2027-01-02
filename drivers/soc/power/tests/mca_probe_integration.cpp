// SPDX-License-Identifier: BSD-2-Clause-Patent
// Replay the driver's actual receive and worker paths on a single live link.
#include <cassert>
#include <cstdio>
#include <cstring>
#include "PianoPowerBoard.h"
#include "McaControl.h"
#include "McaUsbCProbe.h"
#include "Sm8750AdspContract.h"

using namespace pianopower;
using sm8750power::McaProfile;
using sm8750power::McaUsbCProbe;
using IOLock = bool;
struct Frame {
    uint32_t epoch, pd, drops, size;
    uint64_t at;
    uint8_t bytes[1024];
};
static constexpr unsigned slots = 2, pdUp = 1;
static constexpr bool portEvents = false;
static constexpr auto mode = McaMode::Active;
static bool active() { return true; }
static uint64_t clockMs = 10;
static uint64_t uptimeMs() { return clockMs; }
static struct Service {
    char text[640];
    void setProperty(const char *, const char *s) { snprintf(text,sizeof text,"%s",s); }
} service;
static IOLock mutex;
static struct {
    IOLock *lock = &mutex;
    Service *service = &::service;
    Sm8750AdspChannel *channel;
    struct { bool acceptsCallbacks() { return true; } } lifecycle;
    uint32_t epoch = 5, count, head, events, dropped;
    bool up = true, running = true, sleepHandover, pumpBusy, rollbackOnly;
    McaUsbCProbe::NormalGet normalGet;
    McaUsbCProbe::Reply probeReply;
    McaTicket ticket;
    Frame inbox[slots];
} runtime;
static struct { uint32_t epoch, pd; uint64_t contractRefresh; Sm8750ChargeContract contract; } session{5,7,0,{}};
static IOLock *loadRuntimeLock() { return &mutex; }
static void IOLockLock(IOLock *m) { assert(!*m); *m = true; }
static void IOLockUnlock(IOLock *m) { assert(*m); *m = false; }
#include "AdspIdleSend.h"
static IOLock clientLock;
static void signal() { assert(mutex); }
static void IOLog(const char *, ...) {}
static struct {
    bool active() { return false; }
    bool mippsBusy() { return false; }
} mcaPump;
static McaControl control;
static McaInput busInput;
static McaProfile mcaProfile;
static McaUsbCProbe usbProbe;
static uint64_t directGaugeRefresh;
static McaDecision lastDecision{"firmware"};
static void reportPolicy(McaDecision d) { lastDecision = d; }
static bool isFloorWrite(uint32_t, uint32_t) { return false; }
static bool needsRollbackLocked() { return false; }
static const uint8_t *activeDigest;
const uint8_t *sm8750_adsp_metadata_sha256(void) { return activeDigest; }
static sm8750power::AdspIdleSend idle;
static unsigned queued;
uint32_t sm8750_qrtr_charger_pd(uint32_t *pd) { *pd = session.pd; return pdUp; }
int sm8750_adsp_send_idle(Sm8750AdspChannel *, Sm8750AdspFill fn, uint32_t token, uint32_t n) {
    assert(!mutex);
    return idle.offer(queued,fn,token,n) ? 0 : -1;
}
static int enqueueResult;
int sm8750_adsp_send(Sm8750AdspChannel *, const void *, uint32_t) {
    assert(mutex);
    return enqueueResult;
}
#include "ProbeWorker.inc"

static QcomGlink g;
static QcomGlinkChannel channel;
static uint8_t fifo[1024];
static uint32_t head, tail;
static void resetTx() {
    head = tail = 0;
    channel.remote[0] = {1,512,1,0};
}
static void wake() {
    runtime.probeReply.wake();
    serviceProbe(true);
    assert(!runtime.probeReply.id && !runtime.probeReply.size && !runtime.probeReply.duplicate);
    assert(!usbProbe.complete() && !strcmp(service.text,"rounds=0 class=unknown"));
}
static void chargingSend() {
    uint8_t request[276] = {};
    pbat_put32(request+12,kPropIcl);
    assert(!idle.fill && !channel.intent_asked && !g.retry_pending && !head);
    assert(qcom_glink_send(&g,&channel,request,sizeof request) == QcomGlinkOk);
    assert(head == 296 && pbat_le32(fifo+28) == kPropIcl);
    resetTx();
}
static int raceFill(uint32_t token, uint8_t *out, uint32_t n) {
    assert(!clientLock);
    if (!out) return fillProbe(token,out,n);
    const int ok = fillProbe(token,out,n);
    assert(ok);
    IOLockLock(&clientLock);
    ++queued;
    IOLockUnlock(&clientLock);
    return ok;
}

static void lostTag(uint8_t *frame, uint32_t id) {
    uint8_t request[276] = {};
    memcpy(request,frame,16);
    const auto masked = id & 0x7fffffff;
    const auto normal = (id & 0x3fffffff) + 100;
    pbat_put32(request+16,normal);
    enqueueResult = -1;
    assert(sendMcaGet(request,sizeof request) == -1);
    pbat_put32(frame+20,normal);
    receive(nullptr,frame,280);
    assert(!runtime.count);
    enqueueResult = 0;
    for (unsigned live = 0; live < 2; ++live) {
        if (live) assert(!sendMcaGet(request,sizeof request));
        pbat_put32(frame+20,masked);
        receive(nullptr,frame,280);
        pbat_put32(frame+20,id & 0x3fffffff);
        receive(nullptr,frame,280);
        pbat_put32(frame+20,0);
        receive(nullptr,frame,280);
        receive(nullptr,frame,280);
        assert(!runtime.count && !runtime.events && !runtime.dropped);
    }
    pbat_put32(frame+20,normal);
    receive(nullptr,frame,280);
    receive(nullptr,frame,280);
    assert(runtime.count == 1 && !runtime.events && !runtime.dropped);
    runtime.count = 0;
    assert(!sendMcaGet(request,sizeof request));
    ++runtime.epoch;
    receive(nullptr,frame,280);
    --runtime.epoch;
    ++session.pd;
    receive(nullptr,frame,280);
    --session.pd;
    clockMs += 1000;
    receive(nullptr,frame,280);
    assert(!runtime.count && !runtime.events && !runtime.dropped);
    pbat_put32(frame+20,id);
}

static uint32_t reply(unsigned slot, uint8_t (&frame)[280], bool deliver = true) {
    constexpr unsigned props[] = {0x2100c,0x2100d,0x2100e,0x21011};
    serviceProbe(false);
    assert(idle.take(queued).attempt(&g,&channel,&clientLock,queued));
    const auto *get = fifo+16;
    assert(pbat_le32(get+12) == props[slot%4]);
    memcpy(frame,get,16);
    const auto id = pbat_le32(get+16);
    assert((id >> 30) == 3);
    pbat_put32(frame+20,id);
    pbat_put32(frame+24,slot%4 == 2 ? 3 : slot%4 == 1 ? 1 : 0);
    resetTx();
    if (deliver) {
        receive(nullptr,frame,sizeof frame);
        serviceProbe(true);
    }
    return id;
}

static void rounds() {
    uint8_t frame[280] = {};
    for (unsigned i = 0; i < 8; ++i) reply(i,frame);
    assert(usbProbe.complete() && strstr(service.text,"rounds=2 class=unknown r1.2100c=ok/0/280"));
    assert(strstr(service.text,"r2.2100e=ok/0/280/3,0,0 r2.21011=ok/0/280"));
    assert(!strstr(service.text,"send") && !strstr(service.text,"timeout"));
}

static void transitions() {
    auto &c = session.contract;
    c.status_valid = 1;
    c.updated_ms = clockMs;
    wake();
    queued = 1;
    serviceProbe(false);
    assert(!idle.fill && !head && queued == 1);
    queued = 0;
    clockMs += 100;
    serviceProbe(false);
    const auto token = idle.token;
    assert(token == 0xc0000002u); // r1.2100c was refused at offer.
    auto job = idle.take(0);
    job.fill = raceFill;
    assert(!job.attempt(&g,&channel,&clientLock,queued));
    assert(runtime.probeReply.busy && queued == 1);
    chargingSend();
    queued = 0;
    clockMs += 100;
    rounds();
    assert(pbat_le32(fifo+32) == token+8);
    puts("PASS offer and dispatch refusal, fresh serials and conservative RC3 classification");

    c.connected = c.sink = 1;
    c.status_flags = 1u << 16;
    serviceProbe(false);
    assert(!idle.fill && !strcmp(service.text,"rounds=0 class=unknown"));
    clockMs += 8000;
    uint8_t frame[280] = {};
    reply(0,frame);
    reply(1,frame);
    const auto old = reply(2,frame,false);
    c.status_flags = 3u << 16;
    c.updated_ms = clockMs;
    serviceProbe(true);
    assert(!runtime.probeReply.id && !strcmp(service.text,"rounds=0 class=unknown"));
    receive(nullptr,frame,sizeof frame);
    lostTag(frame,old);
    clockMs += 7000;
    rounds();
    receive(nullptr,frame,sizeof frame);
    assert(!runtime.count && !runtime.probeReply.size);
    c.valid = 1;
    serviceProbe(false);
    assert(!usbProbe.complete() && !idle.fill);
    // Spaced transitions respect the start limit even after debounce.
    clockMs += 2000;
    serviceProbe(false);
    assert(!idle.fill);
    for (unsigned i = 0; i < 200; ++i) {
        c.sink ^= 1;
        c.updated_ms = clockMs += 100;
        serviceProbe(false);
        assert(!idle.fill && !runtime.probeReply.id);
    }
    clockMs += 999;
    serviceProbe(false);
    assert(!idle.fill);
    ++clockMs;
    rounds();
    serviceProbe(false);
    assert(!idle.fill);
    puts("PASS battery, USB, PD, contract, late replies and 200 sink flaps");
}

static void contractTransitions() {
    auto &c = session.contract;
    sm8750_contract_init(&c);
    sm8750_contract_link(&c,1);
    c.initialized = 1;
    c.version = 0x110;
    c.features = 16;
    c.stage_connected = c.stage_sink = c.stage_pd = c.stage_pdos = 1;
    c.stage_flags = 11u << 16;
    c.stage_rdo = (1u << 28) | (100u << 10) | 100u; // Request 1 A throughout.
    c.stage_pdo[0] = (100u << 10) | 300u;
    sm8750_contract_publish(&c,clockMs);
    assert(c.valid && c.mv == 5000 && c.source_ma == 3000 && c.generation == 1);
    wake();
    uint8_t stale[280] = {};
    const auto old = reply(0,stale,false);
    assert(runtime.probeReply.id == old);
    c.stage_pdo[0] = (100u << 10) | 200u;
    sm8750_contract_publish(&c,++clockMs);
    assert(c.valid && c.mv == 5000 && c.source_ma == 2000 && c.generation == 2);
    serviceProbe(true);
    assert(!runtime.probeReply.id);
    receive(nullptr,stale,sizeof stale);
    assert(!runtime.count && !runtime.probeReply.size);
    clockMs += 8000;
    serviceProbe(false);
    assert(idle.fill && idle.token != old && runtime.probeReply.prop == 0x2100c);
    receive(nullptr,stale,sizeof stale);
    assert(!runtime.count && !runtime.probeReply.size);
    rounds();
    puts("PASS 5 V PDO 3 A to 2 A retires generation 1 GET and completes generation 2");

    char summary[640];
    memcpy(summary,service.text,sizeof summary);
    uint8_t data[64] = {};
    pbat_put32(data,SM8750_CONTRACT_OWNER);
    pbat_put32(data+4,2);
    pbat_put32(data+8,SM8750_CONTRACT_NOTIFY);
    assert(sm8750_contract_receive(&c,++clockMs,data,24) == 1 && c.notify_pending);
    serviceProbe(false);
    assert(usbProbe.complete() && !strcmp(service.text,summary) && !idle.fill);
    uint8_t request[SM8750_CONTRACT_REQUEST_MAX];
    assert(sm8750_contract_next(&c,clockMs,request) == 12);
    pbat_put32(data+4,1);
    pbat_put32(data+8,SM8750_CONTRACT_READ);
    pbat_put32(data+12,c.version);
    assert(sm8750_contract_receive(&c,++clockMs,data,sizeof data) == 2);
    assert(!c.notify_pending && !c.cci && c.generation == 2);
    serviceProbe(false);
    assert(usbProbe.complete() && !strcmp(service.text,summary) && !idle.fill);
    clockMs += 8000;
    serviceProbe(false);
    assert(usbProbe.complete() && !strcmp(service.text,summary) && !idle.fill);
    puts("PASS routine notify and CCI=0 preserve summary without a new probe after 8 s");
}

int main() {
    g.tx = {&head,&tail,fifo,sizeof fifo};
    channel.up = 1;
    resetTx();
    transitions();
    contractTransitions();
    // Busy FIFO at offer or at dispatch, no intent, full TX, and expired offer.
    for (unsigned i = 0; i < 5; ++i) {
        wake();
        queued = i == 0;
        serviceProbe(false);
        assert(bool(idle.fill) == (i != 0));
        queued = i == 1;
        if (i == 2) channel.remote[0].busy = 1;
        if (i == 3) tail = 64;
        if (i == 4) clockMs += 1000;
        assert(!idle.take(queued).attempt(&g,&channel,&clientLock,queued));
        if (i == 2) channel.remote[0].busy = 0;
        if (i == 3) tail = 0;
        chargingSend();
        queued = 0;
    }
    puts("PASS probe backpressure and charging TX");
    for (unsigned duringFill = 0; duringFill < 2; ++duringFill) {
        wake();
        serviceProbe(false);
        auto job = idle.take(0);
        if (duringFill) job.fill = raceFill;
        else queued = 1;
        assert(!job.attempt(&g,&channel,&clientLock,queued));
        assert(queued == 1 && !clientLock && !head && !channel.remote[0].busy);
        chargingSend();
        queued = 0;
    }
    puts("PASS reliable enqueue after take and during fill wins sole intent");

    wake();
    serviceProbe(false);
    auto stale = idle.take(0);
    wake();
    serviceProbe(false);
    assert(!stale.attempt(&g,&channel,&clientLock,queued));
    uint8_t frame[280] = {};
    for (unsigned i = 0; i < 8; ++i) {
        if (i) {
            serviceProbe(false);
            receive(nullptr,frame,sizeof frame); // previous slot, next GET armed
            assert(!runtime.count && !runtime.probeReply.size);
        }
        assert(idle.take(0).attempt(&g,&channel,&clientLock,queued));
        const auto *get = fifo+16;
        constexpr unsigned props[] = {0x2100c,0x2100d,0x2100e,0x21011};
        assert(pbat_le32(get+12) == props[i%4]);
        memcpy(frame,get,16);
        const auto id = pbat_le32(get+16);
        pbat_put32(frame+20,id);
        resetTx();
        if (i == 2 || i == 3) clockMs += 1000;
        else {
            receive(nullptr,frame,sizeof frame);
            receive(nullptr,frame,sizeof frame);
            assert(runtime.probeReply.duplicate);
        }
        serviceProbe(true);
        receive(nullptr,frame,sizeof frame);
        if (i%4 >= 2) {
            assert(!runtime.count && !runtime.events && !runtime.dropped);
            lostTag(frame,id);
        }
    }
    assert(usbProbe.complete() && strstr(service.text,"rounds=2"));
    puts("PASS masked and zero serial retired 0x2100e and Active 0x21011 replies");
    puts("PASS expired and duplicate source and active control replies");
    wake();
    serviceProbe(false);
    assert(runtime.probeReply.prop == 0x2100c);
    receive(nullptr,frame,sizeof frame);
    assert(!runtime.count && !runtime.probeReply.size);
    assert(idle.take(0).attempt(&g,&channel,&clientLock,queued));
    memcpy(frame,fifo+16,16);
    pbat_put32(frame+20,pbat_le32(fifo+32));
    receive(nullptr,frame,sizeof frame);
    assert(runtime.probeReply.size);
    wake();
    serviceProbe(false);
    receive(nullptr,frame,sizeof frame);
    assert(runtime.probeReply.prop == 0x2100c && !runtime.probeReply.size);
    puts("PASS same-link wake during partial and complete rounds");

    // End-to-end serviceProbe promotion and contradiction on Global OS4.0.1.0.XPYMIXM.
    const uint8_t globalOs4[32] = {
        0xfa,0xe1,0xae,0x0d,0x68,0x09,0x1f,0xc3,0x6a,0x43,0xc7,0xc0,0xa3,0xcc,0xe9,0x2e,
        0x8d,0xfc,0xd2,0x9e,0x0f,0xa9,0x36,0x63,0x94,0x08,0xa3,0x37,0x44,0xed,0x08,0xd8
    };
    auto replyValues = [&](unsigned slot, const uint32_t vals[4], const uint32_t pdos[5] = nullptr) {
        constexpr unsigned props[] = {0x2100c,0x2100d,0x2100e,0x21011};
        serviceProbe(false);
        assert(idle.take(queued).attempt(&g,&channel,&clientLock,queued));
        const auto *get = fifo+16;
        assert(pbat_le32(get+12) == props[slot%4]);
        memset(frame,0,sizeof frame);
        memcpy(frame,get,16);
        pbat_put32(frame+20,pbat_le32(get+16));
        pbat_put32(frame+24,vals[slot%4]);
        if (pdos && slot%4 == 3)
            for (unsigned j = 0; j < 5; ++j) pbat_put32(frame+28+4*j,pdos[j]);
        resetTx();
        receive(nullptr,frame,sizeof frame);
        serviceProbe(true);
    };
    resetTx();
    activeDigest = globalOs4;
    mcaProfile = {};
    assert(mcaProfile.observeDigest(globalOs4) == McaProfile::Event::None && !mcaProfile.isOs4());
    lastDecision = {"firmware"};
    auto &c = session.contract;
    sm8750_contract_init(&c);
    sm8750_contract_allow_firmware_pdos(&c,1);
    sm8750_contract_link(&c,1);
    c.initialized = c.status_valid = 1;
    c.generation = 1;
    c.updated_ms = clockMs;
    wake();
    // Unplugged: 0/0/1/0 -> ambiguous, stays fail-closed.
    const uint32_t unpluggedVals[4] = {0,0,1,0};
    for (unsigned i = 0; i < 8; ++i) replyValues(i,unpluggedVals);
    assert(usbProbe.complete() && strstr(service.text,"class=ambiguous"));
    assert(!mcaProfile.isOs4() && !strcmp(mcaProfile.sourceName(),"none"));
    assert(!strcmp(lastDecision.reason,"firmware") && !control.dirty());

    // Plugged Xiaomi original charger: ActiveRDO=319074604 (0x1304b12c), UCSIError=6.
    c.connected = c.sink = c.pd = 1;
    c.rdo = 319074604u;
    c.status_flags = 3u << 16; // USBPowerOperationMode=3 (PD)
    c.last_error = SM8750_CONTRACT_RDO;
    c.generation = 2;
    c.updated_ms = clockMs += 100;
    session.contractRefresh = 5000;
    directGaugeRefresh = 5000;
    // Also verify McaSource stays disarmed before promotion and arms after promotion.
    c.stage_connected = c.stage_sink = c.stage_pd = 1;
    c.stage_rdo = c.rdo;
    c.stage = Sm8750ContractStatus;
    busInput.source.begin(c,clockMs,0,mcaProfile.isOs4());
    c.stage = Sm8750ContractVerify;
    assert(!busInput.source.busy() && !busInput.readSource(c,clockMs,[](const uint8_t *, unsigned) { return 0; }));
    c.stage = Sm8750ContractIdle;
    serviceProbe(false);
    assert(!usbProbe.complete() && !mcaProfile.isOs4());
    clockMs += 8000;
    c.updated_ms = clockMs;
    const uint32_t pluggedVals[4] = {0,1,2,0};
    for (unsigned i = 0; i < 8; ++i) replyValues(i,pluggedVals);
    assert(usbProbe.complete() && strstr(service.text,"class=os4-candidate"));
    assert(mcaProfile.source() == McaProfile::Source::ProbeOs4 && mcaProfile.isOs4());
    assert(c.wanted && !session.contractRefresh && !directGaugeRefresh);
    assert(!strcmp(lastDecision.reason,"source") && !lastDecision.fault);
    c.stage = Sm8750ContractStatus;
    busInput.source.begin(c,clockMs,0,mcaProfile.isOs4());
    c.stage = Sm8750ContractVerify;
    unsigned sourceGets = 0;
    assert(busInput.readSource(c,clockMs,[&](const uint8_t *p, unsigned n) {
        assert(n == 276 && pbat_le32(p+12) == 0x2100eu);
        ++sourceGets;
        return 0;
    }) && sourceGets == 1);
    busInput.source.revoke(c);
    busInput.cancel(c);
    c.stage = Sm8750ContractIdle;

    // Unplug/replug after promotion stays probe-os4.
    c.connected = c.sink = c.pd = 0;
    c.rdo = 0;
    c.status_flags = 0;
    c.last_error = SM8750_CONTRACT_OK;
    ++c.generation;
    c.updated_ms = clockMs += 100;
    serviceProbe(false);
    clockMs += 8000;
    c.updated_ms = clockMs;
    for (unsigned i = 0; i < 8; ++i) replyValues(i,unpluggedVals);
    assert(usbProbe.complete() && strstr(service.text,"class=ambiguous"));
    assert(mcaProfile.source() == McaProfile::Source::ProbeOs4 && mcaProfile.isOs4());

    // Contradictory clean os3-candidate round revokes probe-os4 immediately.
    c.connected = c.sink = c.pd = 1;
    c.status_flags = 3u << 16;
    ++c.generation;
    c.updated_ms = clockMs += 100;
    serviceProbe(false);
    clockMs += 8000;
    c.updated_ms = clockMs;
    const uint32_t os3Vals[4] = {1,2,0,5000};
    const uint32_t os3Pdos[5] = {5000,3000,9000,9000,3000};
    for (unsigned i = 0; i < 8; ++i) replyValues(i,os3Vals,os3Pdos);
    assert(usbProbe.complete() && strstr(service.text,"class=os3-candidate"));
    assert(mcaProfile.source() == McaProfile::Source::None && !mcaProfile.isOs4());
    assert(!strcmp(lastDecision.reason,"firmware"));
    ++c.generation;
    c.updated_ms = clockMs += 100;
    serviceProbe(false);
    clockMs += 8000;
    c.updated_ms = clockMs;
    for (unsigned i = 0; i < 8; ++i) replyValues(i,pluggedVals);
    assert(usbProbe.complete() && strstr(service.text,"class=os4-candidate"));
    assert(mcaProfile.source() == McaProfile::Source::None && !mcaProfile.isOs4());
    // Regression: completed os4-candidate waiting for a fresh PD snapshot must not
    // promote while non-idle, and contradiction still revokes while non-idle.
    {
        wake();
        mcaProfile = {};
        assert(mcaProfile.observeDigest(globalOs4) == McaProfile::Event::None);
        c.connected = c.sink = c.pd = 1;
        c.rdo = 319074604u;
        c.status_flags = 3u << 16;
        c.last_error = SM8750_CONTRACT_RDO;
        c.notify_pending = 1; // Defer promotion until snapshot becomes fresh.
        ++c.generation;
        c.updated_ms = clockMs += 100;
        serviceProbe(false);
        clockMs += 8000;
        c.updated_ms = clockMs;
        for (unsigned i = 0; i < 8; ++i) replyValues(i,pluggedVals);
        assert(usbProbe.complete() && strstr(service.text,"class=os4-candidate"));
        assert(!mcaProfile.isOs4());
        c.notify_pending = 0;
        c.updated_ms = clockMs;
        for (int blocker = 0; blocker < 3; ++blocker) {
            runtime.sleepHandover = blocker == 0;
            runtime.pumpBusy = blocker == 1;
            runtime.running = blocker != 2;
            serviceProbe(false);
            assert(!mcaProfile.isOs4() && !idle.fill);
        }
        runtime.sleepHandover = runtime.pumpBusy = false;
        runtime.running = true;
        serviceProbe(false);
        assert(mcaProfile.source() == McaProfile::Source::ProbeOs4 && mcaProfile.isOs4());

        // Arm slot 8 while idle, then make non-idle before delivering contradictory reply.
        ++c.generation;
        c.updated_ms = clockMs += 100;
        serviceProbe(false);
        clockMs += 8000;
        c.updated_ms = clockMs;
        for (unsigned i = 0; i < 7; ++i) replyValues(i,os3Vals,os3Pdos);
        assert(mcaProfile.isOs4());
        serviceProbe(false);
        assert(idle.take(queued).attempt(&g,&channel,&clientLock,queued));
        const auto *get = fifo+16;
        assert(pbat_le32(get+12) == 0x21011);
        memset(frame,0,sizeof frame);
        memcpy(frame,get,16);
        pbat_put32(frame+20,pbat_le32(get+16));
        pbat_put32(frame+24,os3Vals[3]);
        for (unsigned j = 0; j < 5; ++j) pbat_put32(frame+28+4*j,os3Pdos[j]);
        resetTx();
        runtime.sleepHandover = true;
        runtime.pumpBusy = true;
        runtime.running = false;
        receive(nullptr,frame,sizeof frame);
        serviceProbe(true);
        assert(mcaProfile.source() == McaProfile::Source::None && !mcaProfile.isOs4());
        assert(!strcmp(lastDecision.reason,"firmware"));
        runtime.sleepHandover = runtime.pumpBusy = false;
        runtime.running = true;
    }
    puts("PASS dynamic probe-os4 promotion, persistence and contradiction revocation");
}
