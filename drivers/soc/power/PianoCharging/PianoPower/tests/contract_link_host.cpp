// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 Leo Zhang.
// Integration: binary GLINK/UCSI replies -> decoded source/contract ->
// ChargeLink snapshot -> production policy -> ACK plus independent readback.
// The source model answers queries; it never assigns contract-valid bits.
#include "ChargeContract.h"
#include "ChargeLink.h"
#include "GaugeAlerts.h"
#include <cassert>
#include <cstdio>
#include <vector>
using namespace pianopower;

static uint32_t fixedPdo(unsigned mv,unsigned ma) {return mv/50<<10 | ma/10;}
static uint32_t fixedRdo(unsigned object,unsigned ma) {return object<<28 | ma/10<<10 | ma/10;}
static uint32_t ppsPdo() {return 3u<<30 | 110u<<17 | 33u<<8 | 60u;}
static uint32_t ppsRdo(uint32_t word) {return 3u<<28 | 450u<<9 | (word & 0xffff); }

struct Integration {
  PianoChargeContract contract{};
  PianoMca m{};
  ChargeLink link;
  GaugeReading packs[2]{};
  piano_board_temps board{};
  uint64_t now=1000, control=0;
  uint32_t rdo=fixedRdo(1,3000), bus=5000, icl=100, fcc=500, enable=1;
  uint32_t source[3]={fixedPdo(5000,3000),fixedPdo(9000,2000),ppsPdo()};
  std::vector<PianoChargeWrite> writes;
  unsigned voltageRequests=0;
  int32_t iclReadbackOverride=-1;
  bool connected=true, connectChange=false, connectorIndication=false;
  bool pd=true, provider=false;   // provider: UCSI says we source VBUS (a UFP partner: a USB device on the port)
  GaugeAlerts alerts;

  Integration() {
    piano_contract_init(&contract); piano_contract_link(&contract,1);
    piano_mca_init(&m,1,1); m.links=1; m.board_allowed=1; m.board_done=7;
    LinkOptions o; o.strictContract=true; o.health=true; o.hv=1; o.kick=false;
    link.configure(m,o);
    alerts.sampled(0x1e);
    board.version=PIANO_BOARD_TEMPS_VERSION; board.valid=15; board.state=PIANO_BOARD_TEMPS_RUNNING;
    for(unsigned i=0;i<4;++i) board.milli_c[i]=30000;
    for(auto &g:packs) {g.ok=true;g.socPct=25;g.tempDeciC=300;g.voltageMv=3900;g.currentMa=300;}
  }
  LinkView view() {
    auto put=[&](int field,int32_t value) {m.valid|=1u<<field;m.value[field]=value;};
    put(McaBusVoltage,int32_t(bus*1000));put(McaBusCurrent,int32_t(icl*1000));
    put(McaType,pd?PIANO_CHG_T_PD:PIANO_CHG_T_SDP);put(McaIcl,iclReadbackOverride<0?int32_t(icl):iclReadbackOverride);put(McaChargeEnable,int32_t(enable));
    put(McaTermVolt,5200);put(McaVerify,0);put(McaTbat,30);put(McaPdState,2);put(McaLpd,0);
    return snapshot();
  }
  LinkView snapshot() {
    LinkView v;v.nowMs=now;v.chargerPdUp=true;v.chargerPdUpMs=1;
    v.contract=&contract;v.safetyFresh=true;v.cpOff=true;v.dtptValid=alerts.complete();v.dtpt=alerts.active();
    v.packs=packs;v.packsFresh=true;v.packsMs=now;v.board=&board;
    return v;
  }
  void fill() {
    ChargeLink::fill(link.in,m,view(),link.cfg.own_bus != 0);
  }
  void decide() {
    fill();piano_charge_decide(&link.cfg,&link.in,&link.st,&link.plan);
    for(unsigned i=0;i<link.plan.writes;++i) {
      const auto w=link.plan.write[i];
      assert(piano_charge_write_allowed(&link.cfg,w.property,w.value,w.bytes));
      if(w.property==PIANO_CHG_PD_FIXED || (w.property==PIANO_CHG_PPS && link.st.hv==PIANO_CHG_HV_ASKED)) {
        if (!(link.st.icl_set && link.st.icl_set<=link.st.transition_ma)) std::fprintf(stderr,"barrier now=%llu prop=%x value=%u hv=%u set=%u transition=%u read=%u pending=%u valid=%u observing=%u bus=%u rdo=%x\n",(unsigned long long)now,w.property,w.value,link.st.hv,link.st.icl_set,link.st.transition_ma,icl,link.st.pending,contract.valid,contract.notify_pending,bus,rdo);
        assert(link.st.icl_set && link.st.icl_set<=link.st.transition_ma);
        assert(link.st.fcc_set && link.st.fcc_set<=500);
        assert(link.in.icl_ma>=0 && uint32_t(link.in.icl_ma)<=link.st.transition_ma); // independent readback, not the ACK cache
        assert(!(link.st.pending & ((1u<<PIANO_CHG_S_ICL)|(1u<<PIANO_CHG_S_FCC))));
        ++voltageRequests;
      }
      writes.push_back(w);
      switch(w.property) {
      case PIANO_CHG_ICL:icl=w.value;break;
      case PIANO_CHG_FCC:fcc=w.value;break;
      case PIANO_CHG_ENABLE:enable=w.value;for(auto &g:packs)g.currentMa=enable?300:0;break;
      case PIANO_CHG_PD_FIXED:bus=w.value;rdo=fixedRdo(bus==9000?2:1,bus==9000?1600:3000);break;
      case PIANO_CHG_PPS:bus=(w.value>>16)*20;rdo=ppsRdo(w.value);break;
      default:assert(false);
      }
      piano_charge_ack(&link.st,w.property,w.value,0);
    }
    assert(fcc<=1500 && icl<=1600);
  }
  int wire() {
    uint8_t request[PIANO_CONTRACT_REQUEST_MAX];auto n=piano_contract_next(&contract,now,request);
    if(!n) {now+=200;return 0;}
    const auto op=piano_contract_u32(request+8);uint8_t response[544]={};
    piano_contract_put32(response,PIANO_CONTRACT_OWNER);piano_contract_put32(response+4,1);piano_contract_put32(response+8,op);
    uint32_t length=16;
    if(op==PIANO_CONTRACT_WRITE) {
      assert(n==64);control=piano_contract_u32(request+20)|(uint64_t(piano_contract_u32(request+24))<<32);
      assert((control&255)==1 || (control&255)==5 || (control&255)==4 || (control&255)==6 || (control&255)==0x10 || (control&255)==0x12);
    } else {
      assert(n==12 && op==PIANO_CONTRACT_READ);length=64;response[12]=0x10;response[13]=1;
      // The PPM returns no CONTROL echo. CCI and serialized ACKs associate replies.
      uint32_t cci=0;uint8_t *msg=response+28;
      if(contract.stage!=PianoContractProbe) {
        const unsigned command=control&255;
        cci=command==1?1u<<27:command==4?1u<<29:1u<<31;
        if(command==6) {cci|=16u<<8;msg[0]=4;msg[4]=1;msg[5]=16;}
        else if(command==0x12) {cci|=9u<<8;piano_contract_put32(msg,uint32_t(connected)<<19|uint32_t(connectChange)<<14|(pd?3u:1u)<<16|(provider?(1u<<20|2u<<29):0u));piano_contract_put32(msg+4,pd?rdo:0);}
        else if(command==0x10) {cci|=12u<<8;for(unsigned i=0;i<3;++i)piano_contract_put32(msg+4*i,source[i]);}
      }
      if (connectorIndication) cci |= 1u << 1;
      if ((control & 255) == 4 && (control & (1u << 16))) connectorIndication = false;
      piano_contract_put32(response+16,cci);
    }
    now+=20;return link.receiveContract(m,contract,now,response,length);
  }
  void observe(bool duringGap=false) {
    auto seq=contract.seq;piano_contract_refresh(&contract);
    for(unsigned i=0;i<100 && contract.seq==seq;++i) {
      assert(wire()>=0);
      if(duringGap && !piano_contract_fresh(&contract,now)) {
        const auto requests=voltageRequests;decide();
        assert(icl<=100 && voltageRequests==requests); // no extra 9V or 5V request during bounded validation
      }
    }
    assert(contract.seq==seq+1 && contract.status_valid && bool(contract.valid)==pd);
  }
  void tick() {now+=5000;observe();decide();}
  bool wrote5(size_t after) const {
    for(size_t i=after;i<writes.size();++i)if(writes[i].property==PIANO_CHG_PD_FIXED&&writes[i].value==5000)return true;
    return false;
  }
  void notify() {
    uint8_t data[24]={};piano_contract_put32(data,PIANO_CONTRACT_OWNER);piano_contract_put32(data+4,2);
    piano_contract_put32(data+8,PIANO_CONTRACT_NOTIFY);assert(piano_contract_receive(&contract,now,data,24)==1);
  }
};

static void pd_cc2_rp_cc1_replug_no_zero() {
  Integration s;
  PortState port;
  port.ok = port.attached = port.sourceSeen = true;
  port.cc = 2;
  port.rpBits = 0x2;
  s.observe();
  auto v = s.view();
  v.port = &port;
  LinkOutcome o;
  s.link.step(s.m, v, o);
  assert(o.decided && (o.events & PIANO_CHG_EV_ATTACH) && s.link.in.rp_ma == 3000);

  // The pending status request times out, then MCA loses VBUS, ICL, type and the PDO list.
  uint8_t request[PIANO_CONTRACT_REQUEST_MAX];
  piano_contract_refresh(&s.contract);
  assert(piano_contract_next(&s.contract, s.now + 200, request));
  s.now += 1700;
  assert(!piano_contract_next(&s.contract, s.now, request));
  s.m.valid = 0;
  v.nowMs = v.packsMs = s.now;
  v.mippsPending = true;
  const unsigned mcaPdos = piano_mca_has(&s.m, McaPdos) ? unsigned(s.m.pdos) : 255u;
  assert(s.contract.last_error == 8 && s.contract.quarantined && !s.contract.rdo && mcaPdos == 255);
  const auto staleAt = s.now;
  const auto cycle = s.m.cycles;
  const auto checkFallback = [&] {
    assert(o.decided && s.link.in.mipps_pending && s.link.st.attached && !(o.events & PIANO_CHG_EV_DETACH));
    assert(s.link.plan.icl_ma >= 1500 && s.link.plan.icl_ma <= 3000 && s.link.plan.fcc_ma > 0);
    assert(s.link.plan.ladder == PIANO_CHG_LAD_5V);
  };
  s.link.step(s.m, v, o);
  checkFallback();
  assert(!o.resync && s.link.wedgeDeadline() == staleAt + 30000);

  // The worker samples the port before the next decision. A replug can change CC between samples.
  port.cc = 1;
  ++s.m.cycles;
  v.nowMs = v.packsMs = staleAt + 10000;
  s.link.step(s.m, v, o);
  checkFallback();
  assert(!o.resync);

  // No further MCA cycle completed, but the worker's deadline still triggers the re-link.
  v.nowMs = v.packsMs = staleAt + 30000;
  s.link.step(s.m, v, o);
  checkFallback();
  assert(s.m.cycles == cycle + 1 && o.resync && (o.events & PIANO_CHG_EV_WEDGE_RESYNC));
  const auto generation = s.contract.generation;
  s.now = v.nowMs;
  piano_mca_link(&s.m, 0);
  piano_mca_link(&s.m, 1);
  piano_contract_link(&s.contract, 1);
  assert(!s.contract.quarantined && s.contract.generation == generation + 1);
  s.observe();
  assert(s.contract.valid && s.contract.last_error == PIANO_CONTRACT_OK && s.contract.rdo == s.rdo);
  std::puts("pd_cc2_rp_cc1_replug_no_zero: stale status and PDOs, 5 V fallback and UCSI re-link PASS");
}

static void quarantine_recovery()
{
  Integration s;
  PortState port;
  port.ok = port.attached = port.sourceSeen = true;
  port.cc = 2; port.rpBits = 2;
  for (unsigned i = 0; i < 15; ++i) s.tick();
  assert(s.link.plan.ladder == PIANO_CHG_LAD_9V);
  const auto priorRequests = s.voltageRequests;
  auto v = s.view();
  assert(!s.link.cableRestart(s.m, s.contract, &port));
  piano_contract_timeout(&s.contract, s.now);
  s.notify();
  assert(!s.link.cableRestart(s.m, s.contract, &port) && s.contract.quarantined);
  port.cc = 1;
  assert(s.link.cableRestart(s.m, s.contract, &port));
  piano_mca_link(&s.m, 0); piano_mca_link(&s.m, 1);
  piano_contract_link(&s.contract, 1);
  assert(!s.contract.valid && !s.contract.offer_n && !s.contract.quarantined);
  s.m.board_done = 7;
  s.bus = 5000; s.rdo = fixedRdo(1, 3000);
  s.decide();
  assert(s.voltageRequests == priorRequests && s.link.plan.ladder == PIANO_CHG_LAD_5V);
  for (unsigned i = 0; i < 15; ++i) s.tick();
  assert(s.voltageRequests > priorRequests && s.bus == 9000 && s.link.plan.ladder == PIANO_CHG_LAD_9V);

  // Cached status-change bits on a periodic read must never clear a pump fault budget.
  s.connectChange = true;
  s.observe();
  assert(!s.link.cableRestart(s.m, s.contract, &port));
  s.connectorIndication = true;
  s.observe();
  assert(s.link.cableRestart(s.m, s.contract, &port) && !s.connectorIndication);
  s.connectChange = false;

  // The UCSI notifier can commit an offline and online status between two worker polls.
  s.connected = s.pd = false;
  s.observe();
  s.connected = s.pd = true;
  s.observe();
  assert(s.link.cableRestart(s.m, s.contract, &port));
  assert(!s.link.cableRestart(s.m, s.contract, &port));

  // While VBUS is retained by the firmware, a real CC detach supplies zero.
  port = PortState(); port.ok = true;
  v = s.view(); v.port = &port;
  assert(!s.link.cableRestart(s.m, s.contract, &port));
  LinkOutcome o;
  s.link.step(s.m, v, o);
  assert(o.decided && !s.link.st.attached && s.link.plan.icl_ma == 0);
  assert(s.link.plan.ladder == PIANO_CHG_LAD_NONE);

  piano_contract_timeout(&s.contract, s.now);
  s.m.value[McaBusVoltage] = 0;
  assert(!s.link.cableRestart(s.m, s.contract, nullptr) && !s.contract.quarantined);
  uint8_t req[PIANO_CONTRACT_REQUEST_MAX];
  piano_contract_timeout(&s.contract, s.now);
  assert(!piano_contract_next(&s.contract, s.now + 59999, req));
  assert(piano_contract_next(&s.contract, s.now + 60000, req) == 12);
  assert(!s.contract.valid && !s.contract.status_valid && !s.contract.quarantined);
}

// ownBus (ChargeLink.h, piano-power-own-bus): an Rp always wins; a fresh UCSI status decides; without one, the PMIC's sink Rd.
static void ownBusWitnesses() {
  PortState p; PianoChargeContract c{};
  assert(!ownBus(nullptr,nullptr,0) && !ownBus(&c,nullptr,0));          // nothing known: never ours
  p.ok=true; p.attached=true; p.sinkSeen=true;
  assert(ownBus(nullptr,&p,0) && ownBus(&c,&p,0));                      // the PMIC: a sink's Rd (no fresh UCSI status)
  p.sourceSeen=true; assert(!ownBus(nullptr,&p,0));                     // a source's Rp: a charger, a computer, a dock
  p.sourceSeen=false;
  c.status_valid=1; c.updated_ms=100; c.connected=1; c.sink=1;
  assert(!ownBus(&c,&p,200));                                           // fresh UCSI: we sink
  c.sink=0; assert(ownBus(&c,&p,200) && ownBus(&c,nullptr,200));        // fresh UCSI: we are the provider
  p.sourceSeen=true; assert(!ownBus(&c,&p,200)); p.sourceSeen=false;    // contradicted by an Rp: not ours
  c.connected=0; assert(!ownBus(&c,&p,200) && !ownBus(&c,nullptr,200)); // fresh UCSI: nothing connected
  c.connected=1; c.notify_pending=1; assert(ownBus(&c,&p,200) && !ownBus(&c,nullptr,200)); // a change pending: the PMIC decides
  c.notify_pending=0; assert(!ownBus(&c,nullptr,100+PIANO_CONTRACT_FRESH_MS+1));          // stale: no UCSI witness
}

static void testReverseCodec()
{
  uint8_t notify[16 + PIANO_MCA_DATA]{};
  piano_contract_put32(notify, PIANO_MCA_OWNER);
  piano_contract_put32(notify + 4, PIANO_MCA_TYPE_NOTIFY);
  piano_contract_put32(notify + 8, 10); // only the ID in the body selects an action
  assert(piano_mca_otg_notify(notify, sizeof notify) == McaOtgNone);
  piano_contract_put32(notify + 12, 10);
  assert(piano_mca_otg_notify(notify, sizeof notify) == McaOtgOff);
  piano_contract_put32(notify + 16, 1);
  assert(piano_mca_otg_notify(notify, sizeof notify) == McaOtgOn);
  assert(piano_mca_otg_notify(notify, sizeof notify - 1) == McaOtgNone);
  piano_contract_put32(notify + 16, 2);
  assert(piano_mca_otg_notify(notify, sizeof notify) == McaOtgNone);
  piano_contract_put32(notify + 12, 3);
  assert(piano_mca_otg_notify(notify, sizeof notify) == McaOtgBoostChanged);
  piano_contract_put32(notify + 12, 4);
  assert(piano_mca_otg_notify(notify, sizeof notify) == McaOtgWet);
  piano_contract_put32(notify + 16, 0);
  assert(piano_mca_otg_notify(notify, sizeof notify) == McaOtgNone);
  PianoMca m;
  uint8_t out[PIANO_MCA_REQUEST_BYTES]{};
  piano_mca_init(&m, 1, 0);
  piano_mca_use_external_policy(&m, 1, 0, 0);
  assert(!m.source_reads);
  assert(!piano_mca_queue(&m, PIANO_MCA_CHARGE_ENABLE, 0, 1));
  assert(piano_mca_next(&m, out) && m.in_flight && m.sent_write);
  m.source_blocks_writes = 1;
  piano_mca_timeout(&m);
  assert(m.late_pending && !m.sent_write);
  assert(!piano_mca_queue(&m, PIANO_MCA_CHARGE_ENABLE, 1, 1));
  while (piano_mca_next(&m, out)) {
    assert(!m.sent_write && m.sent_property != PIANO_MCA_PEN_BOOST);
    piano_mca_timeout(&m);
  }
  assert(m.queued == 1 && m.late_pending);
  m.source_blocks_writes = 0;
  assert(piano_mca_next(&m, out) && m.sent_write);
}

static void testDefaultHealth()
{
  Integration s;
  assert(!s.m.source_reads && !s.m.source_blocks_writes);
  for (auto &pack : s.packs) pack.socPct = 80;
  s.observe();
  for (unsigned i = 0; i < 4; ++i) s.tick();
  assert(s.link.cfg.stop_pct == 80 && s.link.cfg.resume_pct == 75 && s.link.st.hold && !s.enable);
  for (auto &pack : s.packs) pack.socPct = 76;
  s.tick();
  assert(s.link.st.hold && !s.enable);
  for (auto &pack : s.packs) pack.socPct = 75;
  for (unsigned i = 0; i < 4; ++i) s.tick();
  assert(!s.link.st.hold && s.enable);
}

// The OS4 transport serializes 0x800a writes between complete MCA cycles.
// Use Integration for UCSI only. No assignment to an MCA value or valid bit.
struct FixedSession : Integration {
  enum Change {
    stable, wet, sleep, shutdown, pdDown, stale, highIcl, pumpOn, alert, stop, missedIcl, negativeIcl, pumpOwner,
    verifying, noPacks, busNine, sag, missingNine, lowerFirst, badList, listError, wetError, noBus, busyBoard,
    pumpFirst, busyMipps, pdWrong, pdError, lowEdge, highEdge, noReturn, clipped, frozenInput, sourcing, wrongType,
    noEnable, statusBad, noThermistor, hot, noAdc, zeroAdc, excessAdc
  };
  uint32_t rating, lastSerial = 0, fv = 5200, adcMa = 0;
  unsigned asks = 0, returns = 0;
  explicit FixedSession(unsigned options, uint32_t ma = 2000) : rating(ma) {
    source[1] = fixedPdo(9000,rating);
    LinkOptions o;
    o.strictContract = true; o.hv = 1; o.health = true; o.kick = false;
    o.hvCaps = options & 1;
    o.sourceMax = o.rp = (options & 2) != 0;
    link.configure(m,o);
  }

  uint32_t next(uint8_t *reply, bool write, uint32_t &value) {
    uint8_t req[276];
    assert(piano_mca_next(&m,req) == 276);
    assert(piano_contract_u32(req) == 0x800a && piano_contract_u32(req+4) == 1);
    assert(piano_contract_u32(req+8) == (write ? 2u : 1u));
    assert(piano_contract_u32(req+16) == ++lastSerial);
    for (unsigned i = write ? 24 : 20; i < 276; ++i) assert(!req[i]);
    for (unsigned i = 0; i < 16; ++i) reply[i] = req[i];
    piano_contract_put32(reply+20,lastSerial);
    value = piano_contract_u32(req+20);
    return piano_contract_u32(req+12);
  }

  void sample(Change c = stable) {
    piano_mca_clamp_pdos(&m,c == clipped);
    if (m.cursor >= McaFields) piano_mca_refresh(&m);
    const auto before = m.cycles;
    for (unsigned i = 0; m.cycles == before; ++i) {
      assert(i < McaFields);
      uint8_t reply[280]{};
      uint32_t v = 0;
      const uint32_t prop = next(reply,false,v);
      if ((c == noEnable && prop == 0x2003) || (c == noAdc && prop == 0x20004) ||
          (c == noThermistor && prop == 0x202a) || (c == missedIcl && prop == 0x2008) || (c == listError && prop == 0x21012) ||
          (c == pdError && prop == 0x2100e) ||
          (c == wetError && prop == 0x2000a) || (c == noBus && prop == 0x20002))
        piano_contract_put32(reply+16,1);
      switch (prop) {
      case 0x20002:
        v = c == lowEdge ? 4749999 : c == highEdge ? 5500001 : (c == sag ? 4300 : c == busNine ? 9000 : bus) * 1000;
        break;
      case 0x20004: v = c == noAdc || c == zeroAdc ? 0 : c == excessAdc ? 500001 : (adcMa ? adcMa : icl) * 1000; break;
      case 0x2019: v = c == frozenInput; break;
      case 0x21021: v = c == sourcing; break;
      case 0x2000c: v = c == wrongType ? 1 : 10; break;
      case 0x2100e: v = c == pdWrong ? 1 : 2; break;
      case 0x21012: {
        // OS4 groups the APDO first. UCSI puts fixed 9 V second and the APDO last.
        const uint32_t rows[] = {3300,11000,3000,5000,5000,3000,9000,9000,
                                 c == lowerFirst ? 800u : c == badList ? 0u : c == clipped ? 6000u : rating,9000,9000,rating};
        const unsigned n = c == missingNine ? 6 : (c == lowerFirst || c == badList) ? 12 : 9;
        for (unsigned j = 1; j < n; ++j) {
          if (c == noReturn && j >= 3 && j < 6) continue;
          piano_contract_put32(reply+24+4*j,rows[j]);
        }
        v = rows[0]; break;
      }
      case 0x2008: v = c == negativeIcl ? UINT32_MAX : c == highIcl ? 1500 : icl; break;
      case 0x2001: v = c == statusBad ? 0 : 3; break;
      case 0x2003: v = enable; break;
      case 0x2007: v = fv; break;
      case 0x202a: v = c == hot ? 46 : 30; break;
      case 0x21002: v = c == verifying; break;
      case 0x2000a: v = c == wet; break;
      default: break;
      }
      piano_contract_put32(reply+24,v);
      auto rc = piano_mca_receive(&m,reply,sizeof(reply));
      assert(rc == McaAnswer || rc == McaCycleDone);
    }
  }

  void evaluate(Change c = stable) {
    auto v = snapshot();
    v.willSleep = c == sleep; v.shutdown = c == shutdown;
    v.chargerPdUp = c != pdDown; v.safetyFresh = c != stale;
    v.cpOff = c != pumpOn; v.cpBuckOwned = c == pumpOwner;
    v.cpFirst = c == pumpFirst; v.mippsBusy = c == busyMipps;
    v.dtpt = c == alert; v.packsFresh = c != noPacks;
    link.cfg.admin_stop = c == stop;
    if (c == busyBoard) m.board_done = 0;
    LinkOutcome o;
    link.step(m,v,o);
    assert(o.decided || o.waitingBoard || o.waitingPd || c == busyBoard || c == pdDown);
  }

  void tickWire(Change c = stable) {
    now += 5000;
    observe();
    link.checkContract(m,contract,now);
    sample(c);
    evaluate(c);
  }
  bool queuedNine() const {
    for (unsigned i = m.sent_write ? 1 : 0; i < m.queued; ++i)
      if (m.queue[i].property == 0x21019 && m.queue[i].value == 9000) return true;
    return false;
  }
  void replyTo(uint8_t *r, bool late = false) {
    assert(piano_mca_receive(&m,r,280) == (late ? McaLateWritten : McaWritten));
    link.answered(m,now,late);
  }

  void drain(bool move = true) {
    while (m.queued) {
      uint8_t reply[280]{};
      uint32_t word;
      const auto id = next(reply,true,word);
      link.sent(m);
      switch (id) {
      case 0x2008: icl = word; break;
      case 0x2005: fcc = word; break;
      case 0x2003: enable = word; break;
      case 0x2007: fv = 2 * word - 3600; break;
      case 0x21019: {
        const bool high = word == 9000;
        assert(high || word == 5000);
        assert(icl <= 500 && fcc <= 500);
        if (high) ++asks; else ++returns;
        // Simulate only the fixed-voltage helper's argument and a matching source.
        // A successful reply need not change either the RDO or the measured voltage.
        const uint32_t offer = high ? rating : 3000;
        if (move) {bus = word; rdo = fixedRdo(high ? 2 : 1,offer < 1600 ? offer : 1600);}
        break;
      }
      default: std::fprintf(stderr,"unexpected word %x/%u\n",id,word); assert(false);
      }
      replyTo(reply);
    }
  }

  void awaitRequest() {
    for (unsigned i = 0; i < 12; ++i) {
      tickWire();
      if (queuedNine()) {
        assert(contract.mv == 5000 && contract.ma == 3000 && bus == 5000);
        assert(icl <= 500 && fcc <= 500 && link.in.icl_ma == int(icl));
        assert(m.pdos == 3 && m.pdo[2][0] == 9000 && link.in.fixed9_object == 2);
        return;
      }
      drain();
    }
    assert(false);
  }
};

static void fixedInFlight(unsigned options) {
  using S = FixedSession;
  for (bool late : {false,true}) for (bool refused : {false,true}) {
    S run(options);
    run.awaitRequest();
    uint8_t reply[280]{};
    uint32_t word;
    assert(run.next(reply,true,word) == 0x21019 && word == 9000);
    run.link.sent(run.m);
    piano_contract_put32(reply+20,run.lastSerial+1);
    assert(piano_mca_receive(&run.m,reply,280) == McaIgnored);
    piano_contract_put32(reply+20,run.lastSerial);
    run.now += 100;
    run.link.requestDecision();
    run.evaluate(S::stop);
    assert(run.m.sent_write && run.m.queued && run.m.queue[0].value == 9000 && !run.queuedNine());
    assert(run.link.st.pending & (1u << PIANO_CHG_S_VOLT));
    piano_contract_put32(reply+16,refused ? 7 : 0);
    if (late) run.link.timeout(run.m);
    else run.replyTo(reply);
    run.drain();
    if (!refused) {
      run.bus = 9000;
      run.rdo = fixedRdo(2,1600);
    }
    for (unsigned i = 0; i < 5 && !run.returns; ++i) {
      run.tickWire(S::stop);
      if (!i && late) {
        const bool pending = run.link.st.pending & (1u << PIANO_CHG_S_VOLT);
        run.replyTo(reply,true);
        assert(bool(run.link.st.pending & (1u << PIANO_CHG_S_VOLT)) == pending);
      }
      assert(!run.queuedNine());
      run.drain();
    }
    assert(!run.asks && run.returns == 1 && run.bus == 5000);
    run.tickWire(S::stop);
    assert(run.link.st.volt_set_value == 5000 && run.contract.mv == 5000);
  }
  // A success with neither, or just one, of the two observations at 9 V.
  for (int change : {0,1,2}) {
    S run(options);
    run.awaitRequest();
    run.drain(false);
    assert(run.asks == 1 && run.link.st.volt_set_value == 9000);
    if (change == 1) run.rdo = fixedRdo(2,1600);
    if (change == 2) run.bus = 9000;
    for (unsigned i = 0; i < 6 && !run.returns; ++i) {
      run.tickWire();
      assert(run.link.st.hv != PIANO_CHG_HV_ON && !run.queuedNine());
      run.drain();
      assert(run.icl <= 500 && run.fcc <= 500);
    }
    assert(run.returns == 1 && run.bus == 5000);
  }
}

static void fixedNeighbours(unsigned options) {
  using S = FixedSession;
  S run(options);
  run.awaitRequest();
  // A cache failure cancels just the fixed raise, leaving lower limits and a stop in order.
  assert(!piano_mca_queue(&run.m,0x2008,100,4));
  assert(!piano_mca_queue(&run.m,0x2005,500,4));
  assert(!piano_mca_queue(&run.m,0x2003,0,1));
  run.now += 100;
  run.sample(S::listError);
  run.evaluate();
  assert(!run.queuedNine() && run.m.queued == 3);
  assert(run.m.queue[0].property == 0x2008 && run.m.queue[1].property == 0x2005 && run.m.queue[2].property == 0x2003);
  run.drain();
  assert(!run.asks && run.icl == 100 && run.fcc == 500 && !run.enable);

  S returning(options);
  returning.awaitRequest();
  returning.drain();
  returning.tickWire();
  returning.drain();
  assert(returning.link.st.hv == PIANO_CHG_HV_ON);
  for (unsigned i = 0; i < 6 && !returning.returns; ++i) {
    returning.now += 5000;
    returning.observe();
    returning.link.checkContract(returning.m,returning.contract,returning.now);
    returning.sample(S::listError);
    returning.evaluate(S::stop);
    returning.drain(false);
  }
  assert(returning.returns == 1 && returning.bus == 9000 && returning.icl <= 500);
}

static void fixedCurrentQueue() {
  using S = FixedSession;
  unsigned missed = 0;
  for (unsigned options = 0; options < 4; ++options) for (unsigned sent = 0; sent <= 2; ++sent) {
    S run(options);
    for (unsigned i = 0; i < 12 && (run.icl != 500 || run.fcc != 500); ++i) {
      run.tickWire();
      assert(!run.queuedNine());
      run.drain();
    }
    assert(run.icl == 500 && run.fcc == 500);
    // While VERIFY_PROCESS blocks the voltage step the 5 V plan queues its ordinary 1500 mA pair.
    run.tickWire(S::verifying);
    assert(run.m.queued == 2 && run.m.queue[0].property == 0x2008 && run.m.queue[1].property == 0x2005);
    for (unsigned i = 0; i < 2; ++i) assert(run.m.queue[i].value == 1500);
    run.now += 10001; // beyond ChargePolicy.c PENDING_MS, before the source snapshot expires
    run.sample();
    uint8_t reply[280]{};
    if (sent) {
      uint32_t word;
      assert(run.next(reply,true,word) == 0x2008 && word == 1500);
      run.link.sent(run.m);
      if (sent == 2) run.link.timeout(run.m);
    }
    run.evaluate();
    assert(piano_contract_fresh(&run.contract,run.now));
    if (run.queuedNine() || run.m.queued != unsigned(sent == 1)) {
      std::fprintf(stderr,"stale currents options=%u sent=%u queued=%u nine=%d\n",
                   options,sent,run.m.queued,run.queuedNine());
      ++missed;
      continue;
    }
    if (sent) {
      assert((sent == 1) == bool(run.m.sent_write));
      if (sent == 2) {
        run.tickWire();
        assert(run.m.late_pending && !run.queuedNine());
      }
      run.replyTo(reply,sent == 2);
      assert(run.link.st.icl_set == 1500 && !run.queuedNine());
      run.icl = 1500;
      run.tickWire();
      assert(!run.queuedNine());
      run.drain();
      assert(run.icl <= 500 && !run.asks);
    } else {
      run.tickWire();
      assert(run.queuedNine());
      run.drain();
      assert(run.asks == 1);
    }
  }
  assert(!missed);
}

static void fixedRestart() {
  using S = FixedSession;
  S run(1);
  run.link.cfg.kick = 1;
  run.adcMa = 300;
  for (auto &pack : run.packs) pack.currentMa = 0;
  for (unsigned i = 0; i < 12 && run.enable; ++i) {
    run.tickWire(S::verifying);
    run.drain();
  }
  assert(!run.enable && run.link.st.kick_stage == PIANO_CHG_KICK_STOPPING);
  run.tickWire();
  run.drain();
  assert(run.enable && run.icl == 500 && run.fcc == 500 && !run.asks);
  run.tickWire();
  assert(run.link.plan.kick_events & PIANO_CHG_KICK_EV_RESUMED);
  // Enabling the charger can lose its FCC. kick() invalidated the last ACK during this very decision.
  assert(!run.link.st.fcc_set && !run.queuedNine() && !run.link.plan.fixed9_ready);
  run.drain();
  run.tickWire();
  assert(!run.queuedNine());
  run.drain();
  assert(run.link.st.fcc_set == 500);
  run.tickWire();
  assert(run.queuedNine());
}

static void fixedReducedContract() {
  using S = FixedSession;
  for (bool highLimit : {false,true}) {
    S run(0);
    auto step = [&] {
      run.now += 1000;
      run.observe();
      run.link.checkContract(run.m,run.contract,run.now);
      run.sample();
      run.evaluate();
    };
    run.awaitRequest();
    assert(run.link.st.transition_ma == 500);
    run.rdo = fixedRdo(1,100);
    step();
    assert(!run.queuedNine() && !run.link.plan.fixed9_ready && run.contract.ma == 100 && run.link.st.transition_ma == 100);
    run.drain();
    assert(run.icl == 100 && !run.asks);
    if (highLimit) run.icl = 500;
    run.adcMa = 500;
    step();
    assert(!run.queuedNine() && run.link.st.transition_ma == 100 && run.link.plan.fixed9_ready == !highLimit);
    // Widening the 5 V contract again while waiting must not relax the tightened transition bound.
    run.rdo = fixedRdo(1,3000);
    step();
    assert(!run.queuedNine() && run.link.st.transition_ma == 100 && run.link.plan.fixed9_ready == !highLimit);
    if (highLimit) {
      run.drain();
      assert(run.icl == 100 && !run.asks);
    }
    run.adcMa = 100;
    step();
    assert(run.link.plan.fixed9_ready && run.queuedNine() && run.link.st.transition_ma == 100);
  }
}

static void fixedSession() {
  fixedReducedContract();
  fixedRestart();
  fixedCurrentQueue();
  using S = FixedSession;
  unsigned missed = 0;
  for (unsigned options = 0; options < 4; ++options) {
    fixedInFlight(options);
    for (unsigned change = S::wet; change <= S::excessAdc; ++change) {
      S run(options,change == S::clipped ? 5000 : 2000);
      run.awaitRequest();
      const auto gen = run.contract.generation;
      const auto c = S::Change(change);
      // A new cycle runs ahead of the already queued voltage word.
      run.now += 100;
      run.sample(c);
      run.evaluate(c);
      assert(run.contract.generation == gen && run.contract.mv == 5000);
      if (run.queuedNine()) {
        std::fprintf(stderr,"stale OS4 fixed request options=%u change=%u\n",options,change);
        ++missed;
        continue;
      }
      run.drain();
      assert(!run.asks);
      // Another full cycle with the same failing input must not resurrect the cancelled request.
      // On board loss setup owns the next cycle instead.
      for (unsigned i = 0; c != S::busyBoard && i < 3; ++i) {
        run.tickWire(c);
        assert(!run.queuedNine());
        run.drain();
        assert(!run.asks);
      }
    }
    for (auto c : {S::missingNine,S::lowerFirst,S::badList,S::listError,S::noReturn,S::clipped,S::pdError,S::pdWrong}) {
      S run(options,c == S::clipped ? 5000 : 2000);
      for (unsigned i = 0; i < 8; ++i) {
        run.tickWire(c);
        if (run.queuedNine()) {
          std::fprintf(stderr,"new OS4 fixed request options=%u change=%u\n",options,unsigned(c));
          ++missed;
          break;
        }
        run.drain();
      }
      assert(!run.asks);
    }
    for (uint32_t ma : {1200u,1600u,2000u,3000u}) {
      S run(options,ma);
      run.awaitRequest();
      run.now += 100; run.sample(); run.evaluate();
      assert(run.queuedNine());
      const auto decisions = run.link.decisions;
      pianopower::LinkOutcome o;
      run.link.step(run.m,run.snapshot(),o);
      assert(!o.decided && decisions == run.link.decisions && run.queuedNine());
      run.drain();
      assert(run.asks == 1 && run.link.st.hv == PIANO_CHG_HV_ASKED);
      run.tickWire(); run.drain();
      assert(run.contract.ma == (ma < 1600 ? ma : 1600));
      assert(run.link.st.hv == PIANO_CHG_HV_ON && run.icl <= run.contract.ma);
      for (unsigned i = 0; i < 6 && !run.returns; ++i) {run.tickWire(S::stop); run.drain();}
      assert(run.returns == 1 && run.bus == 5000);
      run.tickWire(S::stop);
      assert(run.contract.mv == 5000 && !run.queuedNine());
    }
  }
  assert(!missed);
  for (unsigned options = 0; options < 4; ++options) fixedNeighbours(options);
  std::puts("OS4 fixed: binary source and barrier changes, ordered dispatch, independent contract and voltage, withdrawal PASS");
}

int main() {
  fixedSession();
  pd_cc2_rp_cc1_replug_no_zero();
  quarantine_recovery();
  testReverseCodec();
  testDefaultHealth();
  ownBusWitnesses();
  // UCSI says we are the provider (an OTG device, our boost's 5 V on the bus): the old rule attaches a source (SDP, 500 mA asked);
  // piano-power-own-bus decides nothing attached, writes nothing, raises nothing.
  for(int guard=0;guard<2;++guard) {
    Integration o;o.pd=false;o.provider=true;o.link.cfg.own_bus=uint8_t(guard);o.observe();o.decide();
    assert(o.contract.connected && !o.contract.sink);
    assert(bool(o.link.in.valid & PIANO_CHG_IN_OWN_BUS) == bool(guard));
    assert(!(o.link.in.valid & PIANO_CHG_IN_NONPD));
    for(unsigned i=0;i<6;++i)o.tick();
    if(guard) assert(o.link.plan.own_bus && !o.link.st.attached && o.icl==100 && o.fcc==500 && o.writes.empty() && !o.voltageRequests);
    else assert(!o.link.plan.own_bus && o.link.st.attached && o.icl==500);
  }
  { Integration o;o.link.cfg.own_bus=1;o.observe();o.decide(); assert(!(o.link.in.valid & PIANO_CHG_IN_OWN_BUS)); }
  { Integration o;o.pd=false;o.link.cfg.own_bus=1;o.observe();o.decide();
    assert((o.link.in.valid & PIANO_CHG_IN_NONPD) && !(o.link.in.valid & PIANO_CHG_IN_OWN_BUS)); }
  {
    // An input rise and a PPS refresh can still be waiting in the codec queue at a role change.
    Integration o;
    o.pd=false;
    o.provider=true;
    o.link.cfg.own_bus=1;
    o.link.cfg.hv=2;
    o.link.syncPpsOption(o.m);
    o.observe();
    const uint32_t pps = piano_charge_pps_word(9000, 1600);
    assert(piano_mca_queue(&o.m, PIANO_CHG_ICL, 1500, 4) == 0);
    assert(piano_mca_queue(&o.m, PIANO_CHG_PPS, pps, 4) == 0);
    o.link.st.started = 1;
    o.link.st.generation = o.m.links;
    o.link.st.attached = 1;
    o.link.st.hv = PIANO_CHG_HV_ON;
    o.link.st.hv_pps = o.link.st.pps_acked = 1;
    o.link.st.volt_want_prop = PIANO_CHG_PPS;
    o.link.st.volt_want_value = pps;
    o.link.st.pending = (1u << PIANO_CHG_S_ICL) | (1u << PIANO_CHG_S_VOLT);
    o.link.st.pending_ms[PIANO_CHG_S_ICL] = o.link.st.pending_ms[PIANO_CHG_S_VOLT] = o.now;
    piano_skin_temps skin{};
    skin.version = PIANO_SKIN_TEMPS_VERSION;
    skin.virtual_valid = 1;
    skin.virtual_milli_c = 35000;
    LinkView view = o.view();
    view.skin = &skin;
    PianoChargeInput unguarded{};
    ChargeLink::fill(unguarded, o.m, view);
    assert((unguarded.valid & PIANO_CHG_IN_SKIN) && !(unguarded.valid & PIANO_CHG_IN_OWN_BUS));
    o.link.requestDecision();
    LinkOutcome outcome;
    o.link.step(o.m, view, outcome);
    assert(outcome.decided && o.link.plan.own_bus && !o.m.queued && !o.link.st.pending);
    assert((o.link.in.valid & PIANO_CHG_IN_SKIN) && o.link.in.t_skin_dc == 350);
    assert(!o.link.st.attached && !o.link.st.pps_acked && !o.link.st.volt_want_prop);
  }
  Integration unknown; unknown.alerts.isc[1]=255;unknown.alerts.sampled(0x1e);
  unknown.observe();unknown.decide();
  for(unsigned i=0;i<12;++i)unknown.tick();
  assert(!unknown.voltageRequests && unknown.fcc<=500 && unknown.bus==5000 && unknown.enable==1);
  unknown.alerts.isc[0]=3;unknown.alerts.sampled(2);unknown.tick();
  assert(!unknown.enable && unknown.link.plan.why_off==PIANO_CHG_OFF_FAULT && !unknown.voltageRequests);
  unknown.alerts.isc[0]=255;unknown.alerts.sampled(0x1e);unknown.tick();
  assert(!unknown.enable && unknown.alerts.active() && !unknown.voltageRequests);
  Integration sdp;sdp.pd=false;sdp.observe();sdp.decide();
  assert(sdp.contract.connected && sdp.contract.sink && !sdp.contract.pd && !sdp.contract.last_error);
  assert(sdp.link.in.valid & PIANO_CHG_IN_GAUGES);
  assert(!sdp.voltageRequests && !sdp.link.in.contract_ma && sdp.icl<=500);
  auto sample=sdp.contract.updated_ms; auto seq=sdp.contract.seq;
  sdp.tick();assert(sdp.contract.seq==seq+1 && sdp.contract.updated_ms>sample && !sdp.voltageRequests);
  // A failed next report stays invalid; only a new valid pair restores the input.
  sdp.packs[1].ok=false;sdp.packs[1].voltageMv=65535;sdp.fill();
  assert(!(sdp.link.in.valid & PIANO_CHG_IN_GAUGES));
  sdp.now+=30000;sdp.packs[1].ok=true;sdp.packs[1].voltageMv=3900;sdp.observe();sdp.fill();
  assert(sdp.link.in.valid & PIANO_CHG_IN_GAUGES);
  assert(sdp.packs[0].socPct==25 && sdp.packs[1].socPct==25 && !sdp.voltageRequests);

  Integration s;s.observe();s.fill();
  assert(s.link.in.contract_mv==5000 && s.link.in.contract_ma==3000);
  assert(s.link.in.fixed9_ma==2000 && s.link.in.pps9_ma==3000);
  s.decide();s.now+=20000;s.observe();s.iclReadbackOverride=1500;s.decide();
  assert(s.icl<=500 && s.link.st.icl_set<=500 && s.fcc<=500 && !s.voltageRequests);
  s.now+=100;s.decide(); // both current ACKs arrived, but the independent ICL readback disagrees
  assert(s.link.in.icl_ma==1500 && s.bus==5000 && !s.voltageRequests);
  s.iclReadbackOverride=-1;
  for(unsigned i=0;i<12 && s.bus!=9000;++i)s.tick();
  assert(s.bus==9000 && s.link.st.hv==PIANO_CHG_HV_ASKED);
  s.observe(true); // actual binary RDO changes to object2, with a partial-validation gap
  assert(s.contract.mv==9000 && s.contract.ma==1600 && s.contract.protocol==PIANO_CONTRACT_FIXED);
  for(unsigned i=0;i<6 && s.link.st.hv!=PIANO_CHG_HV_ON;++i)s.tick();
  assert(s.link.st.hv==PIANO_CHG_HV_ON && s.icl==1600 && s.fcc<=1500);

  for(unsigned active=0;active<2;++active) {
    const auto gen=s.contract.generation, seq=s.contract.seq;const auto timestamp=s.contract.updated_ms;
    if(active) {piano_contract_refresh(&s.contract);assert(s.wire()==1);}
    const auto requests=s.voltageRequests;const auto start=s.writes.size();
    // T-14b: the completion of our own GET in flight holds the limits in force (y10 dropped to 100 mA here, then the next fresh
    // snapshot armed the recheck barrier at 500 mA: the 0 / 1.5 A cycle seen live on 2026-11-23)
    s.notify();s.decide();assert(s.icl==1600 && s.link.st.notify_holds==1 && s.voltageRequests==requests && !s.wrote5(start));
    assert(s.wire()==2); // CCI says completion, not a connector event
    assert(!s.contract.notify_pending && s.contract.generation==gen && s.contract.seq==seq && s.contract.updated_ms==timestamp);
    if(active) {for(unsigned i=0;i<100 && s.contract.seq==seq;++i)assert(s.wire()>=0);}
    s.decide();assert(!s.wrote5(start) && s.link.st.hv==PIANO_CHG_HV_ON && s.icl==1600);
  }

  const auto modeStart=s.writes.size();
  assert(!piano_charge_config_transaction(&s.link.cfg,1,80,75,2,0));
  s.decide();
  for(unsigned i=0;i<18 && s.contract.protocol!=PIANO_CONTRACT_PPS;++i)s.tick();
  assert(s.contract.protocol==PIANO_CONTRACT_PPS && s.contract.mv==9000 && s.wrote5(modeStart));
  bool fiveBeforePps=false;
  for(size_t i=modeStart;i<s.writes.size();++i) {
    if(s.writes[i].property==PIANO_CHG_PD_FIXED && s.writes[i].value==5000)fiveBeforePps=true;
    if(s.writes[i].property==PIANO_CHG_PPS)assert(fiveBeforePps);
  }
  assert(fiveBeforePps);
  // The legal actuator test at SOC25 uses the bounded administrator inhibit;
  // threshold validation remains 50/40 minimum and neither gauge is replaced.
  assert(s.packs[0].socPct==25 && s.packs[1].socPct==25);
  assert(piano_charge_config_transaction(&s.link.cfg,1,25,20,1,0)!=0);
  assert(!piano_charge_config_transaction(&s.link.cfg,1,80,75,1,1));
  for(unsigned i=0;i<4 && (s.enable || s.bus!=5000);++i) {s.decide();s.observe();}
  assert(!s.enable && s.bus==5000 && s.packs[0].currentMa==0 && s.packs[1].currentMa==0);
  assert(!piano_charge_config_transaction(&s.link.cfg,1,80,75,1,0));
  for(unsigned i=0;i<5 && !s.enable;++i) {s.decide();s.observe();}
  assert(s.enable && s.packs[0].socPct==25 && s.packs[1].socPct==25);
  assert(s.link.cfg.limit && s.link.cfg.stop_pct==80 && s.link.cfg.resume_pct==75 && !s.link.cfg.admin_stop);
  std::puts("charge integration: binary UCSI -> ChargeLink -> bounded buck, notification stability, mode transition, SOC25 stop/resume PASS");
}
