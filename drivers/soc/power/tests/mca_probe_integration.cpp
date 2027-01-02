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
    bool up = true, running = true, sleepHandover, pumpBusy;
    McaUsbCProbe::NormalGet normalGet;
    McaUsbCProbe::Reply probeReply;
    Frame inbox[slots];
} runtime;
static struct { uint32_t epoch, pd; Sm8750ChargeContract contract; } session{5,7,{}};
static IOLock *loadRuntimeLock() { return &mutex; }
static void IOLockLock(IOLock *m) { assert(!*m); *m = true; }
static void IOLockUnlock(IOLock *m) { assert(*m); *m = false; }
#include "AdspIdleSend.h"
static IOLock clientLock;
static void signal() { assert(mutex); }
static struct {
    bool active() { return false; }
    bool mippsBusy() { return false; }
} mcaPump;
static McaControl control;
static McaInput busInput;
static McaUsbCProbe usbProbe;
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
}
