// SPDX-License-Identifier: BSD-2-Clause-Patent
// charge/cp-sess: the SC8541 pump session (ChargePumpSession.c) against a model of the worker, the pump and the source. Every gate,
// every transition, every exit (the pump off first, the source handed back only once CHG_EN reads clear), the latch, the derate,
// the QC3 path, the allowlist, the sleep handover, and the buck side's hand-back through the strict session's barrier.
#include "ChargePumpSession.h"
#include <cstdio>
#include <algorithm>
#include <cstring>
#include <vector>

static unsigned checks, failures;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; std::printf("FAIL line %u: %s\n", __LINE__, #x); } } while (0)

// The worker + pump + source model. The pump carries ~7 mA per mV above 2 x VBAT + 280 mV on the bus (about 140 mA per 20 mV).
struct Bench {
  PianoCpConfig c{};
  PianoCpSys y{};
  piano_cp_in d{};
  PianoCpState s{};
  PianoCpPlan p{};
  uint64_t now = 1000000;
  bool autoAck = true, autoBuck = true, pumpObeys = true, contractLive = true;
  bool staleAdc = false;
  bool busLag = false;   // charge/mipps2: the firmware takes the word but the bus does not follow (the step stays unconfirmed)
  int32_t busDroopMv = 60;
  int32_t pumpOffsetMv = 280;
  std::vector<uint32_t> ppsWords;   // every PPS word asked
  std::vector<int> actions;         // every non-NONE action
  unsigned startsWhileUnarmed = 0, writesWhilePending = 0, raisesAboveCeiling = 0;
  uint32_t lastReqMv = 0;

  Bench() {piano_cp_config_default(&c); piano_cp_init(&s); healthy();}
  void healthy() {
    std::memset(&y, 0, sizeof y);
    y.attach_seq = 1; y.attached = 1; y.awake = 1;
    y.src_kind = PIANO_CPS_SRC_PPS; y.apdo_min_mv = 3300; y.apdo_max_mv = 11000; y.apdo_ma = 5000;
    y.contract_valid = 1; y.contract_pps = 0; y.contract_mv = 9000; y.contract_ma = 1600;
    y.bus_valid = 1; y.vbus_mv = 9000; y.ibus_ma = 1500;
    y.buck_icl_set_ma = 1600; y.buck_fcc_set_ma = 3000;
    y.gauges_valid = 1; y.cells_valid = 1; y.soc_pct = 40;
    y.vbat_max_mv = 3900; y.vbat_min_mv = 3890; y.ibat_a_ma = 600; y.ibat_b_ma = 600;
    y.t_cool_dc = 250; y.t_warm_dc = 260; y.conn_valid = 1; y.t_conn_dc = 300;
    std::memset(&d, 0, sizeof d);
    d.armed = 1; d.present = 1; d.mipps_done = 1; d.source_budget_ma = 5000;
  }
  void model() {
    if (d.switching && pumpObeys) {
      const int32_t bus = lastReqMv ? (int32_t)lastReqMv - busDroopMv : y.vbus_mv;
      int32_t ibus = 7 * (bus - (2 * y.vbat_max_mv + pumpOffsetMv));
      if (ibus < 0) ibus = 0;
      d.adc.valid = (1u << PIANO_CP_ADC_IBUS) | (1u << PIANO_CP_ADC_VBUS) | (1u << PIANO_CP_ADC_TDIE) | (1u << PIANO_CP_ADC_VBAT);
      d.adc.ibus_ma = ibus; d.adc.vbus_mv = bus; d.adc.vbat_mv = y.vbat_max_mv;
      if (!d.adc.tdie_dc) d.adc.tdie_dc = 600;
      y.ibat_a_ma = y.ibat_b_ma = ibus * 95 / 100;   // 2:1, two packs
    }
  }
  void run() {
    y.now_ms = now;
    if (!staleAdc) d.now_ms = now;
    model();
    piano_cp_decide(&c, &y, &d, &s, &p);
    d.faults = 0;
    exec();
  }
  void exec() {
    if (p.out.action != PIANO_CP_ACT_NONE) actions.push_back(p.out.action);
    if (p.out.action == PIANO_CP_ACT_START) {
      if (!d.armed) ++startsWhileUnarmed;
      d.switching = 1; d.busocp_ma = p.out.busocp_ma;
    }
    if (p.out.action == PIANO_CP_ACT_SET_BUSOCP) d.busocp_ma = p.out.busocp_ma;
    if (p.out.action == PIANO_CP_ACT_STOP && pumpObeys) {d.switching = 0; d.stop_proven = 1;}   // the mca path's stop proof
    if (p.out.req_valid & PIANO_CP_REQ_PPS) {
      if (y.volt_pending || y.mipps_cleanup_pending) ++writesWhilePending;
      const uint32_t ceiling = std::min<uint32_t>({y.apdo_max_mv, 2u * (uint32_t)y.vbat_max_mv + 1180u, 11000u});
      if (p.out.pps_mv > ceiling) ++raisesAboveCeiling;
      ppsWords.push_back(p.pps_word);
      CHECK(piano_cp_write_allowed(&c, PIANO_CHG_PPS, p.pps_word, 4));
      if (autoAck) {
        y.pps_taken_word = p.pps_word; lastReqMv = p.out.pps_mv;
        if (contractLive) {y.contract_valid = 1; y.contract_pps = 1; y.contract_mv = p.out.pps_mv; y.contract_ma = p.out.pps_ma;}
        y.vbus_mv = (int32_t)p.out.pps_mv - (busLag ? 1500 : busDroopMv);
        if (c.mca) {y.pps_ack_ms = now; y.pps_bus_ms = now;}   // the codec answered, and the bus read after the answer
      } else {
        y.volt_pending = 1;
      }
    }
    if (p.out.req_valid & PIANO_CPS_REQ_QC_PULSE) {
      CHECK(piano_cp_write_allowed(&c, PIANO_CHG_QC_PULSE, p.qc_pulse, 1));
      const int32_t step = y.src_kind == PIANO_CPS_SRC_QC3B ? 200 : 20;
      y.qc_pulses_taken += p.qc_pulse == PIANO_CHG_QC_UP ? 1 : -1;
      y.vbus_mv += p.qc_pulse == PIANO_CHG_QC_UP ? step : -step;
      lastReqMv = (uint32_t)y.vbus_mv + 60;
    }
    if (autoBuck && (p.out.req_valid & PIANO_CP_REQ_BUCK)) {
      y.buck_icl_set_ma = std::min<uint32_t>(y.buck_icl_set_ma, p.out.buck_icl_ma);
      y.buck_fcc_set_ma = std::min<uint32_t>(y.buck_fcc_set_ma, p.out.buck_fcc_ma);
    }
  }
  void tick(uint64_t ms) {now += ms; run();}
  void ticks(unsigned n, uint64_t ms = 100) {for (unsigned i = 0; i < n; i++) tick(ms);}
  // drive to a state (100 ms calls), at most ms of time
  bool until(uint8_t state, uint64_t ms = 30000) {
    for (uint64_t t = 0; t < ms; t += 100) {tick(100); if (s.state == state) return true;}
    return false;
  }
  bool toCC() {
    run();
    return until(PIANO_CPS_CC, 40000);
  }
};

static void wakePps() {
  Bench b;
  b.c.mca = b.c.fast = b.c.full_charge = 1;
  b.d.ctrl2_valid = b.d.stat_valid = 1;
  b.y.mca_entry = b.y.mca_ready = b.y.buck_readback = b.y.physical_sink = 1;
  b.y.buck_icl_set_ma = 500;
  b.y.vbus_mv = b.y.contract_mv = 5000;
  b.now = (1ull << 32) + 9000;
  b.y.awake = 0;
  b.run();
  CHECK(!b.s.was_awake && !b.p.wake_only);
  b.y.awake = 1;
  Bench control = b;
  control.y.mca_entry = 0; // suppress just the wake probe before the real gate opens
  const auto woke = ++b.now;
  for (unsigned t : {0u, 1000u, 2999u}) {
    control.now = b.now = woke + t;
    control.run();
    b.run();
    CHECK(b.p.wake_only && !control.p.wake_only);
    CHECK(b.s.awake_since_ms == woke && !b.s.sessions && b.ppsWords.empty());
    CHECK(!std::memcmp(&b.s, &control.s, sizeof b.s));
  }
  for (auto change : {
      +[](Bench &x){x.y.mca_ready = 0;}, +[](Bench &x){x.y.buck_pending = 1;},
      +[](Bench &x){x.y.mca_blocked = 1;}, +[](Bench &x){x.y.volt_pending = 1;},
      +[](Bench &x){x.y.bus_valid = 0;}, +[](Bench &x){x.y.vbus_mv = 4649;},
      +[](Bench &x){x.y.vbus_mv = 6000;}, +[](Bench &x){x.d.ctrl2_valid = 0;},
      +[](Bench &x){x.y.soc_pct = 91;}, +[](Bench &x){x.y.safety_stop = 1;},
      +[](Bench &x){x.y.apdo_max_mv = 6000;}, +[](Bench &x){x.y.t_warm_dc = 420;},
      +[](Bench &x){x.y.src_kind = PIANO_CPS_SRC_QC35;}, +[](Bench &x){x.y.apdo_ma = 500;}}) {
    Bench denied = b;
    change(denied);
    denied.run();
    CHECK(!denied.p.wake_only && !denied.s.sessions);
  }
  Bench warm = b;
  warm.y.attached = 0;
  warm.tick(1);
  warm.y.attached = 1;
  ++warm.y.attach_seq;
  warm.tick(1);
  CHECK(warm.s.awake_since_ms == woke && !warm.p.wake_only && (warm.p.events & PIANO_CPS_EV_START));
  control.y.mca_entry = 1;
  b.tick(1);
  control.tick(1);
  CHECK(!b.p.wake_only && (b.p.events & PIANO_CPS_EV_START));
  CHECK(!std::memcmp(&b.s, &control.s, sizeof b.s));
  for (unsigned i = 0; i < 60 && b.s.state != PIANO_CPS_CC; ++i) {
    b.tick(250);
    control.tick(250);
    CHECK(!b.p.wake_only && !std::memcmp(&b.s, &control.s, sizeof b.s));
  }
  CHECK(b.s.state == PIANO_CPS_CC && b.ppsWords == control.ppsWords);
}

static void startDiagnostics() {
  auto prepare = [](Bench &b) {
    b.c.mca = b.c.fast = b.c.full_charge = b.c.qc3 = 1;
    b.d.ctrl2_valid = b.d.stat_valid = 1;
    b.y.mca_entry = b.y.mca_ready = b.y.buck_readback = 1;
    b.y.soc_pct = 83; b.y.vbat_max_mv = 4178; b.y.vbat_min_mv = 4176;
    b.y.t_cool_dc = 392; b.y.t_warm_dc = 412;
    b.y.now_ms = b.now;
    // Preflight sees the previous wake clock. The actual decision starts the settle interval.
    CHECK(piano_cp_may_start(&b.c, &b.y, &b.d, &b.s));
    b.run();
    CHECK(b.p.start_block && !std::strcmp(b.p.start_block, "wake-settle"));
    b.now += PIANO_CPS_MCA_WAKE_SETTLE_MS;
    b.y.now_ms = b.now;
  };
  struct Case {const char *reason; void (*change)(Bench &);};
  const Case cases[] = {
    {"soc", [](Bench &b){b.y.soc_pct = 91; b.y.t_warm_dc = 420;}},
    {"tbat-high", [](Bench &b){b.y.t_warm_dc = 420;}},
    {"tbat-low", [](Bench &b){b.y.t_cool_dc = -10;}},
    {"ctrl2", [](Bench &b){b.d.ctrl2_valid = 0;}},
    {"safety", [](Bench &b){b.y.safety_stop = 1;}},
    {"driver", [](Bench &b){b.d.faults = PIANO_CP_FAULT_HW;}},
    {"source-loan", [](Bench &b){b.y.source_loan = 1;}},
    {"qc-bus", [](Bench &b){b.y.src_kind = PIANO_CPS_SRC_QC3B; b.y.vbus_mv = 7999;}},
    {"apdo", [](Bench &b){b.y.apdo_max_mv = 6000;}},
    {"pending", [](Bench &b){b.y.volt_pending = 1;}},
    {"gauges", [](Bench &b){b.y.cells_valid = 0;}},
    {"connector", [](Bench &b){b.y.conn_valid = 0;}},
    {"ladder", [](Bench &b){b.y.mca_ready = 0;}},
    {"detached", [](Bench &b){b.y.attached = 0;}},
    {"no-pump", [](Bench &b){b.d.present = 0;}},
    {"retry", [](Bench &b){b.s.retry_ms = b.now+1;}},
  };
  for (const auto &test : cases) {
    Bench b; prepare(b); test.change(b);
    CHECK(!piano_cp_may_start(&b.c, &b.y, &b.d, &b.s));
    b.run();
    CHECK(b.p.start_block && !std::strcmp(b.p.start_block, test.reason));
    CHECK(!b.s.sessions && !(b.p.events & PIANO_CPS_EV_START));
  }
  for (unsigned limit : {80u, 85u, 100u}) {
    Bench b; prepare(b);
    b.y.soc_entry_max = (uint8_t)std::min(limit-3, (unsigned)PIANO_CPS_SOC_ENTRY);
    b.y.soc_pct = b.y.soc_entry_max;
    b.run();
    CHECK(b.p.start_block && !std::strcmp(b.p.start_block, "soc"));
    --b.y.soc_pct;
    b.y.t_warm_dc = 419;
    b.tick(1);
    CHECK(!b.p.start_block && (b.p.events & PIANO_CPS_EV_START));
  }
  {Bench b; prepare(b);
   b.s.retry_ms = b.now+10000; ++b.y.attach_seq;
   CHECK(!piano_cp_may_start(&b.c, &b.y, &b.d, &b.s));
   b.run();
   CHECK(!b.p.start_block && (b.p.events & PIANO_CPS_EV_START) && b.s.sessions == 1);
   b.y.attached = 0; b.tick(1);
   CHECK(!b.p.start_block && !(b.p.events & PIANO_CPS_EV_START) && (b.p.events & PIANO_CPS_EV_EXIT));}
  for (bool lost : {false, true}) {
    Bench b; prepare(b); b.d.lost = lost; b.d.switching = !lost;
    b.run();
    CHECK(!b.p.start_block && !(b.p.events & PIANO_CPS_EV_START));
    CHECK(b.p.events & (lost ? PIANO_CPS_EV_LATCHED : PIANO_CPS_EV_STUCK));
  }
}

static void gates() {
  // the healthy bench starts (after the 10 s wake settle)
  {Bench b; b.run(); b.ticks(5); CHECK(b.s.state == PIANO_CPS_IDLE); CHECK(b.until(PIANO_CPS_BUCK_HOLD, 12000));
   CHECK(b.p.events & PIANO_CPS_EV_START);}
  // each gate alone keeps it idle for 30 s
  struct G {const char *what; void (*f)(Bench &);};
  const G g[] = {
    {"unarmed", [](Bench &b) {b.d.armed = 0;}},
    {"absent", [](Bench &b) {b.d.present = 0;}},
    {"lost", [](Bench &b) {b.d.lost = 1;}},
    {"detached", [](Bench &b) {b.y.attached = 0;}},
    {"asleep", [](Bench &b) {b.y.awake = 0;}},
    {"sleep pending", [](Bench &b) {b.y.sleep_pending = 1;}},
    {"health hold", [](Bench &b) {b.y.health_hold = 1;}},
    {"soc 91", [](Bench &b) {b.y.soc_pct = 91;}},
    {"soc at the entry limit", [](Bench &b) {b.y.soc_entry_max = 77; b.y.soc_pct = 77;}},
    {"gauges", [](Bench &b) {b.y.gauges_valid = 0;}},
    {"cells", [](Bench &b) {b.y.cells_valid = 0;}},
    {"vbat min 3449", [](Bench &b) {b.y.vbat_min_mv = 3449;}},
    {"vbat max near CV", [](Bench &b) {b.y.vbat_max_mv = 4350;}},
    {"cool 14.9", [](Bench &b) {b.y.t_cool_dc = 149;}},
    {"warm 37.1", [](Bench &b) {b.y.t_warm_dc = 371;}},
    {"connector unknown", [](Bench &b) {b.y.conn_valid = 0;}},
    {"connector 50", [](Bench &b) {b.y.t_conn_dc = 495;}},
    {"tdie 115", [](Bench &b) {b.d.adc.valid = 1u << PIANO_CP_ADC_TDIE; b.d.adc.tdie_dc = 1145;}},
    {"no contract", [](Bench &b) {b.y.contract_valid = 0;}},
    {"no source", [](Bench &b) {b.y.src_kind = PIANO_CPS_SRC_NONE;}},
    {"APDO too low", [](Bench &b) {b.y.apdo_max_mv = 8500;}},
    {"APDO below 2 A", [](Bench &b) {b.y.apdo_ma = 1950;}},
    {"APDO starts above the start", [](Bench &b) {b.y.apdo_min_mv = 8500;}},
    {"QC without cfg.qc3", [](Bench &b) {b.y.src_kind = PIANO_CPS_SRC_QC3B;}},
    {"MiPPS not done", [](Bench &b) {b.c.mipps = 1; b.d.mipps_done = 0;}},
    {"MiPPS cleanup", [](Bench &b) {b.y.mipps_cleanup_pending = 1;}},
    {"voltage pending", [](Bench &b) {b.y.volt_pending = 1;}},
    {"pump already on", [](Bench &b) {b.d.switching = 1; b.pumpObeys = false;}},
    {"cell current", [](Bench &b) {b.y.ibat_a_ma = 7000;}},
  };
  for (const G &one : g) {
    Bench b; one.f(b); b.run();
    bool started = false;
    for (int i = 0; i < 300; i++) {b.tick(100); if (b.s.state != PIANO_CPS_IDLE && b.s.state != PIANO_CPS_LATCHED) started = true;}
    if (started) std::printf("  gate not held: %s\n", one.what);
    CHECK(!started);
    CHECK(b.ppsWords.empty());
  }
  // the wake settle: awake again 9 s ago is not enough, 10 s is
  {Bench b; b.y.awake = 0; b.run(); b.tick(100); b.y.awake = 1; b.tick(100); b.ticks(89); CHECK(b.s.state == PIANO_CPS_IDLE);
   b.ticks(15); CHECK(b.s.state != PIANO_CPS_IDLE);}
}

static void happyPath() {
  Bench b;
  b.run();
  CHECK(b.until(PIANO_CPS_BUCK_HOLD, 12000));
  CHECK(b.p.owns_volt);
  CHECK(b.p.out.req_valid & PIANO_CP_REQ_BUCK);
  CHECK(b.p.out.buck_icl_ma == 500 && b.p.out.buck_fcc_ma == 500);
  CHECK(!b.p.sleep_ready);
  CHECK(b.ppsWords.empty());   // nothing asked before the buck's barrier is taken
  b.tick(100);                 // the buck took 500 / 500 (autoBuck)
  CHECK(b.s.state == PIANO_CPS_SET_START);
  b.tick(100);
  CHECK(b.ppsWords.size() == 1);
  // 2 x 3900 + 300 = 8100 mV at min(APDO 5000, the standard budget 5000)
  CHECK(b.ppsWords[0] == ((8100u / 20) << 16 | 5000u / 50));
  b.tick(100);
  CHECK(b.s.state == PIANO_CPS_ENABLING);
  b.tick(100);
  CHECK(b.actions.size() && b.actions.back() == PIANO_CP_ACT_START);
  CHECK(b.d.busocp_ma == PIANO_CP_BUSOCP_START_MA);
  b.tick(100);
  CHECK(b.s.state == PIANO_CPS_OPENING);
  CHECK(b.p.events & PIANO_CPS_EV_ENABLED);
  // opening: 140 mA at the start, +280 mA per 40 mV step: two steps, 200 ms apart, the first 300 ms after the enable
  const size_t before = b.ppsWords.size();
  CHECK(b.until(PIANO_CPS_CC, 3000));
  CHECK(b.ppsWords.size() - before >= 1 && b.ppsWords.size() - before <= 10);
  CHECK(b.p.events & PIANO_CPS_EV_OPENED);
  // CC: regulate towards the target (normal table 8000 mA, the stage limit 3800 on the bus)
  b.ticks(200);
  CHECK(b.s.state == PIANO_CPS_CC);
  CHECK(b.s.ibus_target_ma == PIANO_CPS_STAGE_IBUS_MA);
  CHECK(b.d.adc.ibus_ma >= 3800 - 200 - 140 && b.d.adc.ibus_ma <= 3800 + 100 + 140);
  CHECK(b.d.busocp_ma == 4750);   // 3800 + 1000, on the 250 mA register step
  CHECK(b.raisesAboveCeiling == 0);
  // CV and the taper: the higher pack rises to the limit
  b.y.vbat_max_mv = 4350; b.y.vbat_min_mv = 4340;
  CHECK(b.until(PIANO_CPS_CV, 2000));
  b.y.vbat_max_mv = 4380;
  bool stopped = false;
  for (int i = 0; i < 600 && !stopped; i++) {b.tick(100); if (b.s.state == PIANO_CPS_STOPPING || b.s.state == PIANO_CPS_IDLE) stopped = true;}
  CHECK(stopped);
  CHECK(b.s.exit_reason == PIANO_CPS_EXIT_TAPER);
  // the pump is off before the source is handed back; the hand-back carries the last word taken
  bool handback = b.p.handback;
  for (int i = 0; i < 10 && !handback; i++) {b.tick(100); handback = b.p.handback;}
  CHECK(handback);
  CHECK(b.p.handback_prop == PIANO_CHG_PPS && b.p.handback_value == b.y.pps_taken_word);
  CHECK(!b.d.switching);
  CHECK(b.s.state == PIANO_CPS_IDLE);
  b.tick(100);
  CHECK(!b.p.owns_volt && b.p.sleep_ready);
  // no new session for 300 s after a taper
  for (int i = 0; i < 200; i++) b.tick(1000);
  CHECK(b.s.state == PIANO_CPS_IDLE);
  CHECK(b.writesWhilePending == 0 && b.startsWhileUnarmed == 0);
}

// a session in CC, then one condition: the reason, STOP first, the hand-back only once the pump reads off
static void oneExit(const char *what, uint8_t want, bool fault, void (*f)(Bench &)) {
  Bench b;
  CHECK(b.toCC());
  f(b);
  b.contractLive = false;
  b.tick(100);
  b.pumpObeys = true;   // the frozen readings did their job; the pump obeys the STOP from here
  const bool stoppedFirst = b.s.state == PIANO_CPS_STOPPING || (b.s.state != PIANO_CPS_CC && !b.d.switching);
  if (b.s.exit_reason != want) std::printf("  %s: exit %s, want %s\n", what, piano_cp_exit_name(b.s.exit_reason), piano_cp_exit_name(want));
  CHECK(b.s.exit_reason == want);
  CHECK(stoppedFirst);
  CHECK(std::find(b.actions.begin(), b.actions.end(), PIANO_CP_ACT_STOP) != b.actions.end());
  bool handback = false;
  for (int i = 0; i < 30 && !handback; i++) {if (b.p.handback) handback = true; else b.tick(100);}
  if (!handback) std::printf("  %s: no hand-back (state %s)\n", what, piano_cp_state_name(b.s.state));
  CHECK(handback);
  CHECK(!b.d.switching);
  CHECK(fault ? b.s.faults_this_attach == 1 : b.s.faults_this_attach == 0);
}

static void exits() {
  oneExit("detach", PIANO_CPS_EXIT_DETACH, false, [](Bench &b) {b.y.attached = 0;});
  oneExit("sleep", PIANO_CPS_EXIT_SLEEP, false, [](Bench &b) {b.y.sleep_pending = 1;});
  oneExit("disarm", PIANO_CPS_EXIT_DISARM, false, [](Bench &b) {b.d.armed = 0;});
  oneExit("health", PIANO_CPS_EXIT_HEALTH, false, [](Bench &b) {b.y.health_hold = 1;});
  oneExit("gauge", PIANO_CPS_EXIT_GAUGE, false, [](Bench &b) {b.y.gauges_valid = 0;});
  oneExit("cells", PIANO_CPS_EXIT_GAUGE, false, [](Bench &b) {b.y.cells_valid = 0;});
  oneExit("warm 45", PIANO_CPS_EXIT_TBAT, false, [](Bench &b) {b.y.t_warm_dc = 445;});
  oneExit("cool 14", PIANO_CPS_EXIT_TBAT, false, [](Bench &b) {b.y.t_cool_dc = 149;});
  oneExit("connector 50", PIANO_CPS_EXIT_CONN, false, [](Bench &b) {b.y.t_conn_dc = 495;});
  oneExit("connector lost", PIANO_CPS_EXIT_CONN, false, [](Bench &b) {b.y.conn_valid = 0;});
  oneExit("MiPPS cleanup", PIANO_CPS_EXIT_CONTRACT, false, [](Bench &b) {b.y.mipps_cleanup_pending = 1;});
  oneExit("not PPS", PIANO_CPS_EXIT_CONTRACT, false, [](Bench &b) {b.y.contract_pps = 0;});
  oneExit("pump fault", PIANO_CPS_EXIT_PUMP_FAULT, true, [](Bench &b) {b.d.faults = PIANO_CP_FAULT_HW;});
  oneExit("bus fault", PIANO_CPS_EXIT_PUMP_FAULT, true, [](Bench &b) {b.d.faults = PIANO_CP_FAULT_BUS;});
  oneExit("late kick", PIANO_CPS_EXIT_WATCHDOG, true, [](Bench &b) {b.d.faults = PIANO_CP_FAULT_KICK_LATE;});
  oneExit("tdie 125", PIANO_CPS_EXIT_TDIE, true, [](Bench &b) {b.d.adc.tdie_dc = 1245; b.pumpObeys = true;});
  oneExit("cell 7 A", PIANO_CPS_EXIT_CELL_OCP, true, [](Bench &b) {b.pumpObeys = false; b.y.ibat_b_ma = 7000;});
  oneExit("bus high", PIANO_CPS_EXIT_BUS_HIGH, true, [](Bench &b) {b.pumpObeys = false; b.d.adc.vbus_mv = 2 * 3900 + 2001;});
  oneExit("pump stopped itself", PIANO_CPS_EXIT_PUMP_FAULT, true, [](Bench &b) {b.d.switching = 0;});
  oneExit("pump readings lost", PIANO_CPS_EXIT_GAUGE, false, [](Bench &b) {b.pumpObeys = false; b.d.adc.valid = 0;});
  // the input lost, seen only on the pump's own VBUS (the stale system view still attached): a detach, STOP at once
  oneExit("input lost on the pump ADC", PIANO_CPS_EXIT_DETACH, false, [](Bench &b) {b.pumpObeys = false; b.d.adc.vbus_mv = 300;});
  // the contract lost for 3 s
  {Bench b; CHECK(b.toCC()); b.contractLive = false; b.y.contract_valid = 0; b.ticks(20); CHECK(b.s.state == PIANO_CPS_CC); b.ticks(15);
   CHECK(b.s.exit_reason == PIANO_CPS_EXIT_CONTRACT);}
  // soft cell OCP: one pack 2 A above its share, two polls
  {Bench b; CHECK(b.toCC()); b.pumpObeys = false; b.y.ibat_a_ma = 3800 + 2001; b.y.ibat_b_ma = 1000;
   b.ticks(8); CHECK(b.s.state == PIANO_CPS_CC || b.s.state == PIANO_CPS_STOPPING || b.s.state == PIANO_CPS_IDLE);
   b.ticks(10); CHECK(b.s.exit_reason == PIANO_CPS_EXIT_CELL_OCP);}
  // the pump lost by the driver: latched at once, not unlatched by a new attach while it stays lost
  {Bench b; CHECK(b.toCC()); b.d.lost = 1; b.ticks(10); CHECK(b.s.state == PIANO_CPS_LATCHED); CHECK(b.s.exit_reason == PIANO_CPS_EXIT_LOST);
   b.y.attach_seq = 2; b.ticks(3); CHECK(b.s.state == PIANO_CPS_LATCHED);}
  // errors: a request never answered, 11 times
  {Bench b; CHECK(b.toCC()); b.autoAck = false; b.ticks(400);
   CHECK(b.s.exit_reason == PIANO_CPS_EXIT_ERRORS || b.s.exit_reason == PIANO_CPS_EXIT_CONTRACT);
   CHECK(b.s.state != PIANO_CPS_CC);}
}

static void startFailures() {
  // the start word never taken: two tries, then START_FAIL (a fault), the source handed back (the word was asked)
  {Bench b; b.autoAck = false; b.run(); CHECK(b.until(PIANO_CPS_SET_START, 12000)); b.ticks(80);
   CHECK(b.s.exit_reason == PIANO_CPS_EXIT_START_FAIL); CHECK(b.s.faults_this_attach == 1);
   CHECK(b.actions.empty());}   // never a START
  // CHG_EN never reads set: ENABLE_FAIL, STOP asked
  {Bench b; b.pumpObeys = false; b.run(); CHECK(b.until(PIANO_CPS_ENABLING, 15000)); b.tick(100); b.d.switching = 0; b.ticks(15);
   CHECK(b.s.exit_reason == PIANO_CPS_EXIT_ENABLE_FAIL);}
  // the opening never reaches 600 mA: 10 tries
  {Bench b; b.pumpOffsetMv = 2000; b.run(); CHECK(b.until(PIANO_CPS_OPENING, 15000)); b.ticks(40);
   CHECK(b.s.exit_reason == PIANO_CPS_EXIT_OPEN_FAIL);}
  // the buck never takes its barrier: BUCK (no fault), nothing asked
  {Bench b; b.autoBuck = false; b.run(); CHECK(b.until(PIANO_CPS_BUCK_HOLD, 12000)); b.ticks(210);
   CHECK(b.s.exit_reason == PIANO_CPS_EXIT_BUCK); CHECK(b.ppsWords.empty()); CHECK(b.s.faults_this_attach == 0);}
}

// chgfast floor a (2026-12-01): the parallel-managed buck keeps its input row (the fixed 9 V row here) while the PPS start word
// waits in SET_START instead of the 0 mA barrier, and two START_FAILs latch the pump for the attach (a new attach clears it).
static void chgfastStartFail() {
  Bench b;
  b.c.mca = 1; b.c.fast = 1;
  b.d.ctrl2_valid = 1;   // the mca path's live-safety read
  b.y.mca_entry = b.y.mca_ready = 1;
  b.y.buck_icl_set_ma = 1600; b.y.buck_fcc_set_ma = 3000;   // HV_PD_ROW_MA's row, as the policy holds it at 9 V
  b.y.buck_readback = 1;
  b.autoAck = false;   // the word is queued but never taken: tonight's live signature
  b.run();
  CHECK(b.until(PIANO_CPS_SET_START, 15000));
  b.tick(100);   // the first SET_START call asks the word
  CHECK(b.ppsWords.size() == 1);
  bool held = false;
  for (int i = 0; i < 20 && !held; i++) {
    held = (b.p.out.req_valid & PIANO_CP_REQ_BUCK) && b.p.out.buck_icl_ma == 1600 && b.p.out.buck_fcc_ma == 3000;
    if (!held) b.tick(100);
  }
  CHECK(held);   // the row, not 0/500: the input stays up while the word waits
  b.ticks(80);
  CHECK(b.s.exit_reason == PIANO_CPS_EXIT_START_FAIL);
  CHECK(b.s.start_fails == 1);
  CHECK(b.s.state == PIANO_CPS_IDLE);   // one failure: retryable, not latched
  // the policy re-applies its row while the session is idle, then the session starts again
  b.y.volt_pending = 0;   // the filter's drop cleared the queued word (the real worker's behavior)
  b.y.buck_icl_set_ma = 1600; b.y.buck_fcc_set_ma = 3000; b.y.buck_readback = 1;
  b.now += 61000;   // past the retry
  b.run();
  CHECK(b.until(PIANO_CPS_SET_START, 15000));
  bool latchSeen = false;
  for (int i = 0; i < 80 && !latchSeen; i++) {
    b.tick(100);
    latchSeen = b.s.state == PIANO_CPS_LATCHED && (b.p.events & PIANO_CPS_EV_LATCHED) != 0;
  }
  CHECK(b.s.exit_reason == PIANO_CPS_EXIT_START_FAIL);
  CHECK(b.s.start_fails == 2);
  CHECK(b.s.state == PIANO_CPS_LATCHED);   // two: the pump is off for this attach
  CHECK(latchSeen);
  b.ticks(400);
  CHECK(b.s.state == PIANO_CPS_LATCHED);   // it stays latched
  ++b.y.service_generation;   // timed re-link with the same cable: preserve the fault budget
  b.y.mca_entry = b.y.mca_ready = b.y.contract_valid = 0;
  b.tick(100);
  CHECK(b.s.state == PIANO_CPS_LATCHED && b.s.start_fails == 2);
  ++b.y.attach_seq;   // the worker saw a physical replug while UCSI was quarantined
  const size_t previous = b.ppsWords.size();
  b.tick(100);
  CHECK(b.s.start_fails == 0 && b.s.state == PIANO_CPS_IDLE);
  b.ticks(40);
  CHECK(b.ppsWords.size() == previous);
  b.healthy(); b.y.attach_seq = 2; b.y.service_generation = 1;
  b.y.mca_entry = b.y.mca_ready = b.y.buck_readback = 1;
  b.d.ctrl2_valid = 1; b.autoAck = true;
  CHECK(b.until(PIANO_CPS_SET_START, 15000));
  b.tick(100);
  CHECK(b.ppsWords.size() == previous + 1);
}

// chgalign round 3 item 2 (2026-12-01): the 6 A words go only after a post-start PD verified re-read from the firmware.
// The session opens at the standard 5000 mA even fully verified; the first word above 5 A is a later step once the re-read
// (post_start_verified) lands; a re-read gone 0/absent steps the word back to 5000 mA (the renewal clamps to the cap); a
// genuine 0 above 5 A ends the session auth-lost (Ubuntu: stop above 5 A when verified != 1). Every word's current stays
// within min(APDO, 6000, 67 W / mV).
static void authStep() {
  Bench b;
  b.c.mca = 1; b.c.fast = 1;
  b.d.ctrl2_valid = 1; b.d.stat_valid = 1;   // the mca path's live-safety reads
  b.y.mca_entry = b.y.mca_ready = 1;
  b.y.buck_icl_set_ma = 1600; b.y.buck_fcc_set_ma = 3000;
  b.y.buck_readback = 1;
  b.y.apdo_ma = 6000;
  b.d.mipps_verified = 1; b.d.source_budget_ma = 6000;
  b.d.post_start_verified = 0;   // no re-read after the start yet: tonight's clamped start
  b.run();
  CHECK(b.until(PIANO_CPS_CC, 40000));
  for (uint32_t w : b.ppsWords) CHECK((w & 0xffffu) * 50u <= 5000u);   // nothing above the standard budget before the re-read
  b.d.post_start_verified = 1;   // the fresh re-read answered verified = 1
  bool six = false;
  for (int i = 0; i < 600 && !six; i++) {
    b.tick(100);
    for (uint32_t w : b.ppsWords) if ((w & 0xffffu) * 50u == 6000u) six = true;
  }
  CHECK(six);   // the first step above 5 A came after the re-read
  CHECK(b.s.req_ma == PIANO_CP_BUDGET_VERIFIED_MA);
  for (uint32_t w : b.ppsWords) CHECK((w & 0xffffu) * 50u <= 6000u);   // never above min(APDO, 6000, 67 W / mV)
  b.d.post_start_verified = 0;   // the re-read gone absent (a hiccuped read): the budget is back at the standard
  bool back = false;
  for (int i = 0; i < 900 && !back; i++) {
    b.tick(100);
    if (!b.ppsWords.empty() && (b.ppsWords.back() & 0xffffu) * 50u == 5000u && b.s.req_ma == PIANO_CP_BUDGET_STANDARD_MA) back = true;
  }
  CHECK(back);   // the renewal stepped the word back to 5000 mA instead of letting the 6 A word sit
  b.d.post_start_verified = 1;
  bool six2 = false;
  for (int i = 0; i < 600 && !six2; i++) {
    b.tick(100);
    if (!b.ppsWords.empty() && (b.ppsWords.back() & 0xffffu) * 50u == 6000u) six2 = true;
  }
  CHECK(six2);
  b.d.mipps_verified = 0;   // a genuine PD_VERIFIED = 0 above 5 A
  bool lost = false;
  for (int i = 0; i < 100 && !lost; i++) {b.tick(100); lost = b.s.exit_reason == PIANO_CPS_EXIT_AUTH_LOST;}
  CHECK(lost);
  CHECK(b.s.state != PIANO_CPS_CC);
  CHECK(b.s.faults_this_attach == 0);   // auth-lost is not a fault exit
}

static void latch() {
  Bench b;
  for (int n = 0; n < 3; n++) {
    CHECK(b.toCC() || b.s.state == PIANO_CPS_LATCHED);
    b.d.faults = PIANO_CP_FAULT_HW;
    b.ticks(10);
    if (n < 2) {CHECK(b.s.state == PIANO_CPS_IDLE); b.now += 61000;}
  }
  CHECK(b.s.state == PIANO_CPS_LATCHED);
  CHECK(b.p.latched);
  b.ticks(400);
  CHECK(b.s.state == PIANO_CPS_LATCHED);
  b.y.attach_seq = 2;   // a new attach
  b.tick(100);
  CHECK(b.s.state != PIANO_CPS_LATCHED);
  CHECK(b.p.events & PIANO_CPS_EV_UNLATCHED);
}

static void stuck() {
  Bench b;
  CHECK(b.toCC());
  b.pumpObeys = false;   // CHG_EN keeps reading set
  b.y.attached = 1; b.y.health_hold = 1;
  b.tick(100);
  CHECK(b.s.state == PIANO_CPS_STOPPING);
  CHECK(!b.p.handback);
  CHECK(!b.p.sleep_ready);
  b.ticks(10);
  CHECK(b.s.state == PIANO_CPS_STOPPING);
  CHECK(!b.p.handback);   // the source is held while the pump may still switch
  b.ticks(12);
  CHECK(b.s.state == PIANO_CPS_LATCHED);
  CHECK(b.s.exit_reason == PIANO_CPS_EXIT_STUCK);
  unsigned stops = 0;
  for (int a : b.actions) stops += a == PIANO_CP_ACT_STOP;
  CHECK(stops >= 3);   // asked again every 500 ms
}

static void guardStuck() {
  Bench b;
  CHECK(b.toCC());
  b.y.health_hold = 1;
  b.tick(100);
  CHECK(b.s.state == PIANO_CPS_STOPPING);
  b.ticks(3);
  b.d.faults = PIANO_CP_FAULT_STOP_STUCK;   // the guard found CHG_EN still set (and stopped it again)
  b.tick(100);
  CHECK(b.s.state == PIANO_CPS_LATCHED);
  CHECK(b.s.exit_reason == PIANO_CPS_EXIT_STUCK);
}

static void derateTdie() {
  Bench b;
  CHECK(b.toCC());
  b.ticks(100);
  const uint32_t full = b.s.ibat_target_ma;
  b.d.adc.tdie_dc = 1205;
  b.ticks(7);    // one CC step (700 ms)
  CHECK(b.s.ibat_target_ma <= full - 200);
  CHECK(b.p.events & PIANO_CPS_EV_DERATE || b.s.derate_ma < PIANO_CPS_IBAT_MAX_MA);
  // held hot, the target keeps coming down 200 mA a poll; below the 2500 mA exit current the buck takes over (no fault)
  uint32_t last = b.s.ibat_target_ma;
  bool monotone = true;
  for (int i = 0; i < 700 && b.s.state == PIANO_CPS_CC; i++) {b.tick(100); if (b.s.ibat_target_ma > last) monotone = false; last = b.s.ibat_target_ma;}
  CHECK(monotone);
  CHECK(b.s.exit_reason == PIANO_CPS_EXIT_TAPER);
  CHECK(b.s.faults_this_attach == 0);
  Bench r;
  CHECK(r.toCC());
  r.d.adc.tdie_dc = 1205; r.ticks(14);
  const uint32_t low = r.s.derate_ma;
  r.d.adc.tdie_dc = 1140; r.ticks(7);
  CHECK(r.s.derate_ma == low + 50);   // a quarter of the 200 mA step
}

static void budget() {
  Bench b;
  b.y.apdo_ma = 3000;
  CHECK(piano_cp_ibus_budget(&b.y, &b.d, 9000) == 3000);
  b.y.apdo_ma = 6100;
  CHECK(piano_cp_ibus_budget(&b.y, &b.d, 9000) == PIANO_CPS_STAGE_IBUS_MA);   // the stage limit binds below both budgets
  b.d.mipps_verified = 0; b.d.source_budget_ma = 6000;   // not verified: 5000 whatever the field says
  b.y.apdo_ma = 6000;
  piano_cp_in d2 = b.d; d2.mipps_verified = 1;
  CHECK(piano_cp_ibus_budget(&b.y, &b.d, 9000) == piano_cp_ibus_budget(&b.y, &d2, 9000));   // both above the stage limit
  b.y.src_kind = PIANO_CPS_SRC_QC35;
  CHECK(piano_cp_ibus_budget(&b.y, &b.d, 9000) == 2100);   // 4200 / 2
  b.y.src_kind = PIANO_CPS_SRC_QC3B;
  CHECK(piano_cp_ibus_budget(&b.y, &b.d, 9000) == 2500);
  b.y.src_kind = PIANO_CPS_SRC_NONE;
  CHECK(piano_cp_ibus_budget(&b.y, &b.d, 9000) == 0);
  // the request's current: the standard budget without MiPPS, the APDO's when below it
  Bench v; v.y.apdo_ma = 6000; v.run(); CHECK(v.until(PIANO_CPS_ENABLING, 15000));
  CHECK(!v.ppsWords.empty() && (v.ppsWords[0] & 0xffffu) * 50u == 5000u);
  // chgalign B2: the verified budget needs the post-start re-read too; the start word always goes at 5000 mA without it
  Bench w; w.y.apdo_ma = 6000; w.d.mipps_verified = 1; w.d.source_budget_ma = 6000; w.run(); CHECK(w.until(PIANO_CPS_ENABLING, 15000));
  CHECK(!w.ppsWords.empty() && (w.ppsWords[0] & 0xffffu) * 50u == 5000u);
  Bench r; r.y.apdo_ma = 6000; r.d.mipps_verified = 1; r.d.source_budget_ma = 6000; r.d.post_start_verified = 1;
  r.run(); CHECK(r.until(PIANO_CPS_ENABLING, 15000));
  CHECK(!r.ppsWords.empty() && (r.ppsWords[0] & 0xffffu) * 50u == 6000u);
}

static void qc3() {
  Bench b;
  b.c.qc3 = 1;
  b.y.src_kind = PIANO_CPS_SRC_QC3B;
  b.y.contract_pps = 0; b.y.vbus_mv = 5000; b.y.apdo_ma = 0; b.y.apdo_min_mv = b.y.apdo_max_mv = 0;
  b.run();
  CHECK(b.until(PIANO_CPS_SET_START, 12000));
  CHECK(b.until(PIANO_CPS_ENABLING, 8000));
  // 8100 mV from 5000 in 200 mV pulses: 16
  CHECK(b.y.qc_pulses_taken == 16);
  CHECK(b.ppsWords.empty());
  CHECK(b.until(PIANO_CPS_CC, 5000));
  b.ticks(100);
  CHECK(b.s.ibat_target_ma <= PIANO_CPS_QC3B_IBAT_MA);
  b.y.attached = 0;
  b.ticks(3);
  CHECK(b.s.exit_reason == PIANO_CPS_EXIT_DETACH);
  bool hb = false;
  for (int i = 0; i < 12; i++) {if (b.p.handback) {hb = true; CHECK(b.p.handback_prop == PIANO_CHG_QC_VOLT);} b.tick(100);}
  CHECK(hb || b.s.state == PIANO_CPS_IDLE);
}

// Run decisions without Bench::exec so queued, rejected and confirmed pulses are independent.
static void qcDecision(Bench &b, uint64_t dt = 250) {
  b.now += dt;
  b.y.now_ms = b.now;
  piano_cp_decide(&b.c, &b.y, &b.d, &b.s, &b.p);
  CHECK(!b.p.pps_word && !b.p.mca_authority && !(b.p.out.req_valid & PIANO_CP_REQ_PPS));
}

static Bench qcSource(int kind, int mv) {
  Bench b;
  b.now += uint64_t{1} << 32;
  b.c.mca = b.c.fast = b.c.full_charge = b.c.qc3 = 1;
  b.d.ctrl2_valid = b.d.stat_valid = 1;
  b.y.src_kind = kind;
  b.y.apdo_ma = b.y.apdo_min_mv = b.y.apdo_max_mv = 0;
  b.y.contract_valid = b.y.contract_pps = 0;
  b.y.buck_icl_set_ma = b.y.buck_fcc_set_ma = 500;
  b.y.mca_entry = b.y.mca_ready = b.y.buck_readback = 1;
  b.y.vbus_mv = mv;
  b.y.qc_bus_ms = b.now;
  qcDecision(b);
  const auto before = b.s.curve;
  qcDecision(b, PIANO_CPS_MCA_WAKE_SETTLE_MS - 1);
  CHECK(b.s.state == PIANO_CPS_IDLE && !b.p.owns_volt);
  CHECK(bool(b.p.wake_only) == (mv >= 8000 && mv <= 9600));
  CHECK(!std::memcmp(&before, &b.s.curve, sizeof before));
  qcDecision(b, 1);
  return b;
}

static void qcSourceResponses() {
  for (int kind : {PIANO_CPS_SRC_QC3B, PIANO_CPS_SRC_QC35}) {
    const bool big = kind == PIANO_CPS_SRC_QC3B;
    const int step = big ? PIANO_CPS_QC3B_STEP_MV : PIANO_CPS_QC35_STEP_MV;
    for (int mv : {7999, 8000, 9600, 9601}) {
      Bench b = qcSource(kind, mv);
      CHECK((b.s.state == PIANO_CPS_BUCK_HOLD) == (mv >= 8000 && mv <= 9600));
      if (b.s.state == PIANO_CPS_BUCK_HOLD) {
        CHECK(!b.s.req_mv && !b.s.qc_pulses_want);
        b.y.qc_inherited = b.y.sleep_pending = 1;
        b.d.stop_proven = 0;
        qcDecision(b);
        CHECK(b.s.state == PIANO_CPS_STOPPING && b.p.out.action == PIANO_CP_ACT_STOP);
        qcDecision(b, PIANO_CP_GUARD_MS);
        CHECK(!b.p.handback && b.p.owns_volt && !b.p.sleep_ready);
      }
    }
    for (int dir : {-1, 0, 1}) {
      Bench b = qcSource(kind, dir < 0 ? 8100 + step : dir > 0 ? (big ? 8000 : 8080) : 8100);
      CHECK(b.s.state == PIANO_CPS_BUCK_HOLD && b.s.mca_authority && b.p.owns_volt);
      qcDecision(b);
      CHECK(b.s.state == PIANO_CPS_SET_START);
      qcDecision(b);
      if (dir) {
        CHECK(b.p.qc_pulse == (dir == 1 ? PIANO_CHG_QC_UP : PIANO_CHG_QC_DOWN));
        CHECK(b.s.qc_pulses_want == dir);
        b.y.volt_pending = 1;
        qcDecision(b);
        CHECK(!b.p.qc_pulse && b.s.state == PIANO_CPS_SET_START);
        b.y.volt_pending = 0;
        Bench rejected = b;
        qcDecision(rejected);
        CHECK(rejected.p.out.action == PIANO_CP_ACT_STOP && rejected.s.exit_reason == PIANO_CPS_EXIT_CONTRACT);
        b.y.qc_pulses_taken = dir;
        b.y.vbus_mv += step * dir;
        Bench missing = b;
        qcDecision(missing);
        CHECK(missing.p.out.action == PIANO_CP_ACT_STOP && !missing.p.qc_pulse);
        b.y.qc_ack_ms = b.y.qc_bus_ms = b.now;
        qcDecision(b);
        CHECK(!b.p.qc_pulse && b.s.state == PIANO_CPS_SET_START);
        ++b.y.qc_bus_ms;
        qcDecision(b);
      }
      CHECK(b.s.state == PIANO_CPS_ENABLING && !b.p.qc_pulse);
      for (int reason = 0; reason < 5; ++reason) {
        Bench blocked = b;
        if (reason == 0) blocked.y.mca_blocked = 1;
        if (reason == 1) blocked.y.volt_pending = 1;
        if (reason == 2) blocked.y.mca_ready = 0;
        if (reason == 3) blocked.y.src_kind = big ? PIANO_CPS_SRC_QC35 : PIANO_CPS_SRC_QC3B;
        if (reason == 4) blocked.y.vbus_mv += step;
        qcDecision(blocked);
        CHECK(blocked.p.out.action != PIANO_CP_ACT_START && !blocked.p.qc_pulse);
        CHECK(blocked.s.state == ((reason == 2 || reason == 3) ? PIANO_CPS_STOPPING : PIANO_CPS_ENABLING));
      }
      Bench retry = b;
      retry.y.mca_blocked = 1;
      qcDecision(retry);
      CHECK(retry.s.state == PIANO_CPS_ENABLING && !retry.p.qc_pulse && retry.p.out.action != PIANO_CP_ACT_START);
      retry.y.mca_blocked = 0;
      qcDecision(retry);
      CHECK(retry.p.out.action == PIANO_CP_ACT_START);
      qcDecision(b);
      CHECK(b.p.out.action == PIANO_CP_ACT_START);
      b.d.switching = 1;
      b.d.adc.valid = (1u << PIANO_CP_ADC_IBUS) | (1u << PIANO_CP_ADC_VBUS) | (1u << PIANO_CP_ADC_TDIE);
      b.d.adc.vbus_mv = b.y.vbus_mv;
      b.d.adc.tdie_dc = 600;
      qcDecision(b);
      CHECK(b.s.state == PIANO_CPS_OPENING);
      for (int i = 0; i < 3; ++i) {
        Bench wait = b;
        wait.y.mca_blocked = i == 0;
        wait.y.volt_pending = i == 1;
        wait.y.bus_valid = i != 2;
        qcDecision(wait, 500);
        CHECK(wait.s.state == PIANO_CPS_OPENING && !wait.p.qc_pulse);
        wait.y = b.y;
        qcDecision(wait);
        CHECK(wait.p.qc_pulse == PIANO_CHG_QC_UP);
      }
      if (!dir) {
        Bench pending = b;
        pending.d.adc.ibus_ma = 1200;
        qcDecision(pending, 500);
        CHECK(pending.s.state == PIANO_CPS_CC && !pending.s.request_ms);
        pending.y.volt_pending = 1;
        qcDecision(pending, 500);
        CHECK(pending.s.state == PIANO_CPS_CC && !pending.s.request_ms && !pending.p.qc_pulse);
        pending.y.volt_pending = 0;
        pending.d.adc.ibus_ma = 100;
        qcDecision(pending, 500);
        CHECK(pending.s.state == PIANO_CPS_CC && pending.p.qc_pulse == PIANO_CHG_QC_UP);
      }
      // 3900 mV cells give an 8800 mV bus ceiling, also subject to the QC class.
      const int top = 8800;
      for (int dv : {0, 1, step}) {
        Bench edge = b;
        edge.y.vbus_mv = top - step + dv;
        qcDecision(edge, 500);
        CHECK((edge.p.qc_pulse == PIANO_CHG_QC_UP) == (dv == 0));
        if (!dv) CHECK(edge.s.req_mv == (unsigned)top);
      }
      Bench onlyAdc = b;
      onlyAdc.y.qc_bus_ms = 0;
      qcDecision(onlyAdc, 500);
      CHECK(!onlyAdc.p.qc_pulse && onlyAdc.s.state == PIANO_CPS_OPENING);
      // Request one more up pulse to open. From -1 this returns to net zero.
      qcDecision(b, 500);
      CHECK(b.p.qc_pulse == PIANO_CHG_QC_UP && b.s.qc_pulses_want == dir + 1);
      b.d.adc.ibus_ma = 1200;
      b.d.adc.vbus_mv = (b.y.vbus_mv += step);
      ++b.y.qc_pulses_taken;
      b.y.qc_ack_ms = b.y.qc_bus_ms = b.now;
      qcDecision(b);
      CHECK(b.s.state == PIANO_CPS_OPENING && !b.p.qc_pulse);
      ++b.y.qc_bus_ms;
      qcDecision(b);
      CHECK(b.s.state == PIANO_CPS_CC);
      for (int state : {PIANO_CPS_CC, PIANO_CPS_CV}) for (int sign : {-1, 1}) {
        Bench r = b;
        r.s.state = state;
        r.d.adc.ibus_ma = sign > 0 ? 100 : 3300;
        for (int i = 0; i < 3; ++i) {
          Bench wait = r;
          wait.y.mca_blocked = i == 0;
          wait.y.volt_pending = i == 1;
          wait.y.bus_valid = i != 2;
          qcDecision(wait, 500);
          CHECK(wait.s.state == state && !wait.p.qc_pulse);
          wait.y = r.y;
          qcDecision(wait, 500);
          CHECK(wait.p.qc_pulse == (sign > 0 ? PIANO_CHG_QC_UP : PIANO_CHG_QC_DOWN));
        }
        for (int dv : {0, 1, step}) {
          Bench edge = r;
          const int limit = sign > 0 ? top : (int)PIANO_CPS_REQ_MIN_MV;
          edge.y.vbus_mv = limit - sign * (step - dv);
          qcDecision(edge, 500);
          CHECK(bool(edge.p.qc_pulse) == (dv == 0));
          if (!dv) CHECK(edge.s.req_mv == (unsigned)limit);
        }
        Bench adcOnly = r;
        adcOnly.y.qc_bus_ms = 0;
        qcDecision(adcOnly, 500);
        CHECK(!adcOnly.p.qc_pulse);
        Bench protect = r;
        protect.d.adc.vbus_mv = sign > 0 ? top : (int)PIANO_CPS_REQ_MIN_MV;
        qcDecision(protect, 500);
        CHECK(protect.p.qc_pulse != (sign > 0 ? PIANO_CHG_QC_UP : PIANO_CHG_QC_DOWN));
        qcDecision(r, 500);
        CHECK(r.p.qc_pulse == (sign > 0 ? PIANO_CHG_QC_UP : PIANO_CHG_QC_DOWN));
        Bench rejected = r;
        qcDecision(rejected);
        CHECK(rejected.p.out.action == PIANO_CP_ACT_STOP && !rejected.p.qc_pulse);
        r.y.qc_pulses_taken += sign;
        CHECK(r.s.qc_pulses_want == r.y.qc_pulses_taken);
        if (!r.y.qc_pulses_taken) {
          Bench stale = r;
          stale.y.qc_bus_ms = stale.now;
          qcDecision(stale);
          CHECK(!stale.p.qc_pulse && stale.s.exit_reason == PIANO_CPS_EXIT_CONTRACT);
        }
        r.d.adc.vbus_mv = (r.y.vbus_mv += sign * step);
        r.y.qc_ack_ms = r.y.qc_bus_ms = r.now;
        qcDecision(r, 500);
        CHECK(!r.p.qc_pulse && r.s.state == state);
        ++r.y.qc_bus_ms;
        qcDecision(r, 500);
        CHECK(r.p.qc_pulse == (sign > 0 ? PIANO_CHG_QC_UP : PIANO_CHG_QC_DOWN));
      }
      b.y.src_kind = PIANO_CPS_SRC_NONE;
      qcDecision(b);
      CHECK(!b.p.handback && b.p.out.action == PIANO_CP_ACT_STOP && b.s.exit_reason == PIANO_CPS_EXIT_CONTRACT);
      qcDecision(b, PIANO_CP_GUARD_MS);
      CHECK(b.p.owns_volt && !b.p.handback);
      b.d.switching = 0;
      b.d.stop_proven = 1;
      qcDecision(b);
      CHECK(!b.p.owns_volt && b.p.handback && b.p.handback_prop == PIANO_CHG_QC_VOLT);
    }
  }
}

static void ppsExpiry() {
  for (bool backed : {false, true}) {
    Bench b;
    b.now += uint64_t{1} << 32;
    b.c.mca = b.y.mca_ready = b.y.buck_readback = 1;
    b.c.fast = b.y.mca_entry = backed;
    b.d.ctrl2_valid = b.d.stat_valid = 1;
    CHECK(b.toCC());
    CHECK(b.s.mca_authority == backed && b.p.mca_authority == backed && b.s.pps_confirmed_ms != 0);
    // A fresh contract alone cannot extend the ACK lease. Keep one renewal pending.
    b.y.volt_pending = 1;
    b.y.contract_valid = b.y.contract_pps = 1;
    b.y.pps_ack_ms = b.s.pps_confirmed_ms;
    b.s.next_ms = b.now + PIANO_CPS_PPS_EXPIRE_MS;
    b.now = b.s.pps_confirmed_ms + PIANO_CPS_PPS_EXPIRE_MS - 1;
    b.run();
    CHECK(b.s.state == PIANO_CPS_CC && b.p.owns_volt && !b.p.pps_word);
    b.tick(1);
    CHECK(b.s.exit_reason == PIANO_CPS_EXIT_CONTRACT && b.p.out.action == PIANO_CP_ACT_STOP);
  }
}

static void allowlist() {
  PianoCpConfig c; piano_cp_config_default(&c);
  CHECK(piano_cp_write_allowed(&c, PIANO_CHG_PPS, (8100u / 20) << 16 | 5000u / 50, 4));
  CHECK(piano_cp_write_allowed(&c, PIANO_CHG_PPS, (11000u / 20) << 16 | 6000u / 50, 4));
  CHECK(!piano_cp_write_allowed(&c, PIANO_CHG_PPS, (11020u / 20) << 16 | 5000u / 50, 4));
  CHECK(!piano_cp_write_allowed(&c, PIANO_CHG_PPS, (4980u / 20) << 16 | 5000u / 50, 4));
  CHECK(!piano_cp_write_allowed(&c, PIANO_CHG_PPS, (9000u / 20) << 16 | 6050u / 50, 4));
  CHECK(!piano_cp_write_allowed(&c, PIANO_CHG_PPS, (9000u / 20) << 16 | 950u / 50, 4));
  CHECK(!piano_cp_write_allowed(&c, PIANO_CHG_PPS, (9000u / 20) << 16 | 5000u / 50, 2));
  CHECK(!piano_cp_write_allowed(&c, PIANO_CHG_QC_PULSE, PIANO_CHG_QC_UP, 1));   // QC only with cfg.qc3
  c.qc3 = 1;
  CHECK(piano_cp_write_allowed(&c, PIANO_CHG_QC_PULSE, PIANO_CHG_QC_UP, 1));
  CHECK(piano_cp_write_allowed(&c, PIANO_CHG_QC_PULSE, PIANO_CHG_QC_DOWN, 1));
  CHECK(!piano_cp_write_allowed(&c, PIANO_CHG_QC_PULSE, 0x30, 1));
  CHECK(!piano_cp_write_allowed(&c, PIANO_CHG_ICL, 3000, 4));
  CHECK(!piano_cp_write_allowed(&c, PIANO_CHG_PD_FIXED, 9000, 4));
}

static void sleepHandover() {
  Bench b;
  CHECK(b.toCC());
  b.pumpObeys = false;
  b.y.sleep_pending = 1; b.y.awake = 0;
  b.tick(100);
  CHECK(b.s.state == PIANO_CPS_STOPPING);
  CHECK(!b.p.sleep_ready);
  CHECK(b.p.out.action == PIANO_CP_ACT_STOP);
  b.d.switching = 0;   // CHG_EN reads clear
  b.tick(100);
  CHECK(!b.p.handback);   // the driver's guard (500 ms) re-reads CHG_EN first
  CHECK(!b.p.sleep_ready);
  bool hb = false;
  for (int i = 0; i < 10 && !hb; i++) {b.tick(100); hb = b.p.handback; if (hb) CHECK(!b.p.sleep_ready);}
  CHECK(hb);
  b.tick(100);
  CHECK(b.p.sleep_ready);
  // awake again: no session before the settle
  b.y.sleep_pending = 0; b.y.awake = 1; b.pumpObeys = true;
  b.ticks(50);
  CHECK(b.s.state == PIANO_CPS_IDLE);
  CHECK(b.until(PIANO_CPS_BUCK_HOLD, 8000));
}

static void requestsBounded() {
  // a long session with the pack voltage creeping up: every request within the APDO, 2 x VBAT + 1000 and 11 V
  Bench b;
  b.y.apdo_max_mv = 9500;
  CHECK(b.toCC());
  for (int i = 0; i < 3000 && b.s.state == PIANO_CPS_CC; i++) {
    if (i % 50 == 0 && b.y.vbat_max_mv < 4300) {b.y.vbat_max_mv += 10; b.y.vbat_min_mv += 10;}
    b.tick(100);
  }
  CHECK(b.raisesAboveCeiling == 0);
  for (uint32_t w : b.ppsWords) CHECK((w >> 16) * 20u <= 9500u);
}

// the buck side: piano_charge_cp_handback puts the strict session on its barrier, then vSafe5V, never a raise first
static void buckHandback() {
  PianoChargeConfig c;
  piano_charge_config_default(&c);
  c.strict_contract = 1; c.hv = 2; c.hv_order = 1; c.hv_caps = 1;
  PianoChargeState s;
  piano_charge_init(&s);
  s.started = 1; s.attached = 1; s.type = PIANO_CHG_T_PPS; s.icl_set = 500; s.fcc_set = 500;
  s.enable_set = 1; s.fv_set = 4400;
  const uint32_t word = (8600u / 20) << 16 | 5000u / 50;
  piano_charge_cp_handback(&s, PIANO_CHG_PPS, word, 50000);
  CHECK(s.volt_set_prop == PIANO_CHG_PPS && s.volt_set_value == word);
  CHECK(s.volt_want_prop == PIANO_CHG_PD_FIXED && s.volt_want_value == 5000);
  CHECK(s.contract_transition && s.transition_ma == 500);
  CHECK(s.contract_mode_change);
  CHECK(s.hv == PIANO_CHG_HV_OFF);
  CHECK(s.hv_retry_ms == 50000 + 15000);
  PianoChargeState q;
  piano_charge_init(&q);
  q.hv = PIANO_CHG_HV_BLOCKED;
  piano_charge_cp_handback(&q, PIANO_CHG_QC_VOLT, 8100, 1000);
  CHECK(q.volt_want_prop == PIANO_CHG_QC_VOLT && q.volt_want_value == 5000);
  CHECK(q.hv == PIANO_CHG_HV_BLOCKED && q.hv_qc);
  CHECK(!q.contract_mode_change);
}

// the glue: the system side from the buck's input and state
static void glue() {
  PianoChargeConfig c;
  piano_charge_config_default(&c);
  c.strict_contract = 1; c.hv = 2; c.limit = 1; c.stop_pct = 80; c.resume_pct = 75;
  PianoChargeInput in;
  std::memset(&in, 0, sizeof in);
  in.now_ms = 100000;
  in.valid = PIANO_CHG_IN_CONTRACT | PIANO_CHG_IN_PDOS | PIANO_CHG_IN_BUS | PIANO_CHG_IN_GAUGES | PIANO_CHG_IN_CONN1 |
             PIANO_CHG_IN_CONN2 | PIANO_CHG_IN_IBUS;
  in.generation = 3; in.contract_generation = 7; in.contract_link_generation = 3; in.contract_protocol = 1;
  in.contract_mv = 9000; in.contract_ma = 1600;
  in.pdos = 4;
  const uint32_t pdo[4][3] = {{5000, 5000, 3000}, {9000, 9000, 3000}, {3300, 11000, 6100}, {3300, 16000, 3000}};
  std::memcpy(in.pdo, pdo, sizeof pdo);
  in.bus_mv = 8900; in.ibus_ma = 1500;
  in.soc_max_pct = 60; in.soc_min_pct = 58; in.vbat_max_mv = 3950; in.t_warm_dc = 300; in.t_cool_dc = 280; in.gauge_ms = 100000;
  in.t_conn1_dc = 310; in.t_conn2_dc = 330;
  PianoChargeState s;
  piano_charge_init(&s);
  s.attached = 1; s.icl_set = 1600; s.fcc_set = 3000;
  PianoCpSys y;
  piano_charge_cp_sys(&c, &in, &s, &y);
  CHECK(y.contract_valid && !y.contract_pps && y.contract_mv == 9000);
  CHECK(y.src_kind == PIANO_CPS_SRC_PPS);
  CHECK(y.apdo_max_mv == 16000 || y.apdo_max_mv == 11000);   // the one reaching furthest (2 A or more)
  CHECK(y.apdo_ma >= 2000);
  CHECK(y.soc_entry_max == 77 && !y.health_hold);
  CHECK(y.conn_valid && y.t_conn_dc == 330);
  in.valid |= PIANO_CHG_IN_NTC | PIANO_CHG_IN_ENABLE;
  in.enable = 1;
  in.safety = PIANO_CHG_SAFE_LPD_DRY | PIANO_CHG_SAFE_DTPT;
  in.t_conn2_dc = 1250;
  in.t_ntc_dc = 900;
  piano_charge_cp_sys(&c, &in, &s, &y);
  CHECK(y.conn_valid && y.t_conn_dc == 1250 && y.t_warm_dc == 900 && !y.safety_stop);
  s.chgr_hot = 1;
  piano_charge_cp_sys(&c, &in, &s, &y);
  CHECK(y.safety_stop);
  s.chgr_hot = 0;
  s.conn_hot = 1;
  piano_charge_cp_sys(&c, &in, &s, &y);
  CHECK(y.safety_stop);
  s.conn_hot = 0;
  CHECK(!y.cells_valid);   // the worker's
  CHECK(y.buck_icl_set_ma == 1600);
  in.soc_max_pct = 80;
  piano_charge_cp_sys(&c, &in, &s, &y);
  CHECK(y.health_hold);
  s.hold = 1; in.soc_max_pct = 76;
  piano_charge_cp_sys(&c, &in, &s, &y);
  CHECK(y.health_hold);
  in.contract_notify_pending = 1;   // a notification in flight hides the contract
  piano_charge_cp_sys(&c, &in, &s, &y);
  CHECK(!y.contract_valid && y.src_kind == PIANO_CPS_SRC_NONE);
}

// charge/mipps2 ladder (UBUNTU-COMPARE.md): the pump never starts while the buck's ladder holds it (not at a confirmed 5 V after
// MiPPS or a confirmed 9 V), and a PPS step up goes out only after the previous word is taken with the bus following it.
static void ladder() {
  {Bench b; b.y.ladder_hold = 1; b.ticks(300);
   CHECK(b.s.state == PIANO_CPS_IDLE && b.ppsWords.empty());
   CHECK(!piano_cp_may_start(&b.c, &b.y, &b.d, &b.s));
   b.y.ladder_hold = 0; CHECK(piano_cp_may_start(&b.c, &b.y, &b.d, &b.s));
   CHECK(b.until(PIANO_CPS_CC, 40000));}
  {Bench b; CHECK(b.toCC());
   uint32_t top = 0;
   for (uint32_t w : b.ppsWords) top = std::max(top, (w >> 16) * 20);
   b.busLag = true; b.y.vbus_mv = (int32_t)b.s.req_mv - 1500;   // the last step's bus never arrives
   const size_t n = b.ppsWords.size();
   bool held = false;
   for (unsigned i = 0; i < 60; ++i) {b.tick(100); if (b.p.events & PIANO_CPS_EV_UNCONFIRMED) held = true;}
   for (size_t i = n; i < b.ppsWords.size(); ++i) CHECK((b.ppsWords[i] >> 16) * 20 <= top);   // never higher than before
   CHECK(held);
   CHECK(!piano_cp_may_start(&b.c, &b.y, &b.d, &b.s));}   // not idle: no second start
}

// Wave-5D: Cuktech 10 mini (-184 mV droop) still compensates cleanly while Xiaomi 45W C2C (-12 mV stiff)
// proceeds straight from 7740 mV without overshooting to 8100 mV, and SET_START/ENABLING soft-start at 2000 mA.
static void startDroopComp() {
  // 1. Cuktech 10 mini discharge replay: vbat=3990, ibat=-1015/-869 (-1884 mA), droop=-184 mV.
  //    Arrived 8096 mV (< 2*3990+260=8240) boosts toward real 2*3990+320=8300 (cap 7980+184+340=8500): 8500 -> 8316 mV.
  {Bench b;
   b.c.mca = 1; b.c.fast = 1;
   b.d.ctrl2_valid = 1; b.d.stat_valid = 1;
   b.y.mca_entry = b.y.mca_ready = b.y.buck_readback = 1;
   b.y.buck_icl_set_ma = 1600; b.y.buck_fcc_set_ma = 3000;
   b.y.vbat_max_mv = 3990; b.y.vbat_min_mv = 3980;
   b.y.ibat_a_ma = -1015; b.y.ibat_b_ma = -869;
   b.busDroopMv = 184;
   b.run();
   CHECK(b.until(PIANO_CPS_ENABLING, 15000));
   CHECK(b.ppsWords.size() >= 2);
   const uint32_t mv0 = (b.ppsWords[0] >> 16) * 20u;
   const uint32_t ma0 = (b.ppsWords[0] & 0xffffu) * 50u;
   const uint32_t mv1 = (b.ppsWords[1] >> 16) * 20u;
   const uint32_t ma1 = (b.ppsWords[1] & 0xffffu) * 50u;
   CHECK(mv0 == 8280u && ma0 == 2000u && mv1 == 8500u && ma1 == 2000u);
   CHECK(b.y.vbus_mv == 8316);
   // Even after +70 mV VBAT rebound (4060 mV) AND -154 mV cable droop @ 1.34 A, VBUS clears 2*4060=8120 mV.
   CHECK(b.y.vbus_mv - 154 > 2 * 4060);
   CHECK(b.until(PIANO_CPS_OPENING, 5000));
   CHECK(b.until(PIANO_CPS_CC, 10000));
   b.ticks(20);
   CHECK(b.s.req_ma == 5000u);
   CHECK(b.raisesAboveCeiling == 0);}
  // 1b. Stiff Xiaomi 45W C2C replay: vbat=3720, ibat=-924/-897 (-1821 mA), droop=-12 mV, apdo=4100 mA.
  //     First request 7740 mV (arrived 7728 mV, +288 mV >= 260 mV) enters ENABLING directly with 2000 mA soft-start,
  //     never overshooting to 8060-8100 mV, then lifts to full 4100 mA once in CC.
  {Bench b;
   b.c.mca = 1; b.c.fast = 1;
   b.d.ctrl2_valid = 1; b.d.stat_valid = 1;
   b.d.mipps_verified = 1; b.d.post_start_verified = 1; b.d.source_budget_ma = 6000;
   b.y.mca_entry = b.y.mca_ready = b.y.buck_readback = 1;
   b.y.buck_icl_set_ma = 1600; b.y.buck_fcc_set_ma = 3000;
   b.y.apdo_min_mv = 3600; b.y.apdo_max_mv = 11000; b.y.apdo_ma = 4100;
   b.y.vbat_max_mv = 3720; b.y.vbat_min_mv = 3706;
   b.y.ibat_a_ma = -924; b.y.ibat_b_ma = -897;
   b.busDroopMv = 12;
   b.run();
   CHECK(b.until(PIANO_CPS_ENABLING, 15000));
   CHECK(b.ppsWords.size() == 1);
   const uint32_t mv0 = (b.ppsWords[0] >> 16) * 20u;
   const uint32_t ma0 = (b.ppsWords[0] & 0xffffu) * 50u;
   CHECK(mv0 == 7740u && ma0 == 2000u && b.y.vbus_mv == 7728);
   CHECK(b.until(PIANO_CPS_CC, 10000));
   b.ticks(20);
   CHECK(b.s.req_ma == 4100u);
   CHECK(b.raisesAboveCeiling == 0);}
  // 2. When APDO ceiling prevents reaching safe headroom, exit START_FAIL without ever starting CHG_EN.
  {Bench b;
   b.c.mca = 1; b.c.fast = 1;
   b.d.ctrl2_valid = 1; b.d.stat_valid = 1;
   b.y.mca_entry = b.y.mca_ready = b.y.buck_readback = 1;
   b.y.buck_icl_set_ma = 1600; b.y.buck_fcc_set_ma = 3000;
   b.y.vbat_max_mv = 3990; b.y.vbat_min_mv = 3980;
   b.y.apdo_max_mv = 8300;
   b.busDroopMv = 300; // 8280 -> 7980, needs 8600 (> apdo_max_mv 8300)
   b.run();
   CHECK(b.until(PIANO_CPS_SET_START, 12000));
   b.ticks(40);
   CHECK(b.s.exit_reason == PIANO_CPS_EXIT_START_FAIL);
   CHECK(std::find(b.actions.begin(), b.actions.end(), PIANO_CP_ACT_START) == b.actions.end());}
  // 3. ENABLING re-checks headroom if VBAT rebounds before START is sent.
  {Bench b;
   b.run();
   CHECK(b.until(PIANO_CPS_ENABLING, 15000));
   b.y.vbat_max_mv = 3960; // 2*3960+240=8160 > 8040 arrived
   b.tick(100);
   CHECK(b.s.state == PIANO_CPS_SET_START);
   CHECK(b.actions.empty());}
  // 4. OPENING -> CC uses fast OPEN_STEP_MS (200 ms) when post-opening cable droop pulls margin below 320 mV.
  {Bench b;
   b.c.mca = 1; b.c.fast = 1;
   b.d.ctrl2_valid = 1; b.d.stat_valid = 1;
   b.y.mca_entry = b.y.mca_ready = b.y.buck_readback = 1;
   b.y.buck_icl_set_ma = 1600; b.y.buck_fcc_set_ma = 3000;
   b.busDroopMv = 100;
   b.pumpOffsetMv = 180;
   b.run();
   CHECK(b.until(PIANO_CPS_OPENING, 20000));
   b.busDroopMv = 260; // load droop pulls VBUS down during OPENING (< 2*3900 + 320)
   CHECK(b.until(PIANO_CPS_CC, 10000));
   CHECK(b.s.next_ms - b.now <= 200u);
   // 5. CC low-margin boost: if droop pushes VBUS < 2*VBAT + 260, raise req_mv immediately.
   const uint32_t beforeReq = b.s.req_mv;
   b.busDroopMv = 340;
   b.pumpObeys = false;
   b.d.adc.valid = (1u << PIANO_CP_ADC_IBUS) | (1u << PIANO_CP_ADC_VBUS) | (1u << PIANO_CP_ADC_TDIE) | (1u << PIANO_CP_ADC_VBAT);
   b.d.adc.ibus_ma = 1500; b.d.adc.vbus_mv = 2 * b.y.vbat_max_mv + 200; b.d.adc.vbat_mv = b.y.vbat_max_mv;
   b.y.vbus_mv = (int32_t)b.s.req_mv - 200; // still within pps_response(1200)
   b.ticks(3);
   CHECK(b.s.req_mv > beforeReq);}
}

// Phase 3: SC8541 single-pump 45-50 W ceiling within piano-live-fdt.dtb envelope.
static void phase3Cap50W() {
  CHECK(PIANO_CP_BUSOVP_MV == 12000u && PIANO_CP_BUSOVP_ALM_MV == 11500u);
  CHECK(PIANO_CPS_STAGE_IBUS_MA == 3800u && PIANO_CPS_MCA_STAGE_IBUS_MA == 4800u);
  // 1. Active cp-mca fast path (non-parity) on standard 5 A PPS keeps parallel buck idle (buck_step=0):
  //    raises ibat target to 9600 mA and pump ibus_target to full 4800 mA stage cap, BUSOCP = 6750 mA.
  {Bench b;
   b.c.mca = 1; b.c.fast = 1; b.c.parity = 0;
   b.d.ctrl2_valid = 1; b.d.stat_valid = 1;
   b.y.mca_entry = b.y.mca_ready = b.y.buck_readback = 1;
   b.y.buck_icl_set_ma = 1600; b.y.buck_fcc_set_ma = 3000;
   b.y.apdo_ma = 5000; b.d.source_budget_ma = 5000;
   b.y.vbat_max_mv = 3900; b.y.vbat_min_mv = 3890;
   b.run();
   CHECK(b.until(PIANO_CPS_CC, 40000));
   b.ticks(300);
   CHECK(b.s.state == PIANO_CPS_CC);
   CHECK(b.s.buck_step == 0);
   CHECK(b.s.ibat_target_ma == 9600u);
   CHECK(b.s.ibus_target_ma == PIANO_CPS_MCA_STAGE_IBUS_MA);
   CHECK(b.d.adc.ibus_ma >= 4800 - 200 - 140 && b.d.adc.ibus_ma <= 4800 + 100 + 140);
   CHECK(b.d.busocp_ma == 6750u && b.d.busocp_ma <= PIANO_CP_BUSOCP_MAX_MA);
   CHECK(b.raisesAboveCeiling == 0);}
  // 2. Active cp-mca fast path without parallel buck share reaches full 4800 mA stage cap and BUSOCP = 6750 mA.
  {Bench b;
   b.c.mca = 1; b.c.fast = 1; b.c.parity = 0;
   b.d.ctrl2_valid = 1; b.d.stat_valid = 1;
   b.y.mca_entry = b.y.mca_ready = b.y.buck_readback = 1;
   b.y.buck_icl_set_ma = 1600; b.y.buck_fcc_set_ma = 3000;
   b.y.apdo_ma = 5000; b.d.source_budget_ma = 5000;
   b.y.vbat_max_mv = 3900; b.y.vbat_min_mv = 3890;
   b.run();
   CHECK(b.until(PIANO_CPS_CC, 40000));
   b.s.parallel_managed = 0;
   b.ticks(300);
   CHECK(b.s.state == PIANO_CPS_CC);
   CHECK(b.s.ibus_target_ma == PIANO_CPS_MCA_STAGE_IBUS_MA);
   CHECK(b.d.adc.ibus_ma >= 4800 - 200 - 140 && b.d.adc.ibus_ma <= 4800 + 100 + 140);
   CHECK(b.d.busocp_ma == 6750u && b.d.busocp_ma <= PIANO_CP_BUSOCP_MAX_MA);
   CHECK(b.raisesAboveCeiling == 0);}
  // 3. Legacy non-mca path stays capped at 3800 mA / BUSOCP = 4750 mA.
  {Bench leg;
   CHECK(leg.toCC());
   leg.ticks(200);
   CHECK(leg.s.ibus_target_ma == PIANO_CPS_STAGE_IBUS_MA);
   CHECK(leg.d.busocp_ma == 4750u);}
}

// Apply one completion at a time in McaPump::nextMcaOp order. A PPS vote remains
// pending through both buck writes, then receives its own ACK and a later bus sample.
static unsigned finishVotes(Bench &b) {
  const auto &o = b.p.out;
  const bool icl = (o.req_valid & PIANO_CP_REQ_BUCK) && b.y.buck_icl_set_ma != o.buck_icl_ma;
  const bool fcc = (o.req_valid & PIANO_CP_REQ_BUCK) && b.y.buck_fcc_set_ma != o.buck_fcc_ma;
  const bool pps = o.req_valid & PIANO_CP_REQ_PPS;
  const auto prior = b.y.pps_ack_ms;
  uint64_t t = b.now;
  b.y.buck_pending = icl || fcc;
  if (icl) {
    ++t;
    b.y.buck_icl_set_ma = o.buck_icl_ma;
    b.y.buck_readback = b.y.buck_icl_set_ma <= 500;
    b.y.buck_pending = fcc;
    CHECK(b.y.volt_pending == pps && b.y.pps_ack_ms == prior);
  }
  if (fcc) {
    ++t;
    CHECK(b.y.buck_pending && b.y.buck_icl_set_ma == o.buck_icl_ma);
    b.y.buck_fcc_set_ma = o.buck_fcc_ma;
    b.y.buck_pending = 0;
  }
  if (pps) {
    CHECK(b.y.volt_pending && !b.y.buck_pending && b.y.pps_ack_ms == prior);
    b.y.volt_pending = 0;
    b.y.pps_taken_word = b.p.pps_word;
    b.y.pps_ack_ms = ++t;
    b.lastReqMv = b.y.contract_mv = o.pps_mv;
    b.y.contract_ma = o.pps_ma;
    b.y.vbus_mv = (int)b.lastReqMv - b.busDroopMv;
    b.y.pps_bus_ms = ++t;
  }
  return icl + fcc;
}

static Bench parallelCc(int live, int mv = 3900, bool verified67w = false) {
  Bench b;
  b.c.mca = b.c.fast = b.c.full_charge = 1;
  b.d.ctrl2_valid = b.d.stat_valid = 1;
  b.y.mca_entry = b.y.mca_ready = b.y.buck_readback = 1;
  if (verified67w) {
    b.y.apdo_ma = 6000;
    b.d.mipps_verified = b.d.post_start_verified = 1;
    b.d.source_budget_ma = 6000;
  }
  b.y.vbat_max_mv = mv; b.y.vbat_min_mv = mv - 10;
  CHECK(b.toCC() && b.s.parallel_managed);
  b.autoBuck = b.autoAck = false;
  unsigned votes = 0, pps = 0;
  for (int i = 0; i < 100; ++i) {
    const int drawn = live ? std::min<int>(live, b.y.buck_icl_set_ma) : b.y.buck_icl_set_ma;
    b.y.buck_ibus_valid = live > 0;
    b.y.buck_ibus_ma = live ? drawn : 0;
    b.pumpObeys = true;
    b.model();
    const int share = std::min<int>(2 * drawn, b.y.buck_fcc_set_ma);
    b.y.ibat_a_ma += share / 2; b.y.ibat_b_ma += share / 2;
    b.pumpObeys = false;
    b.tick(100);
    votes += finishVotes(b);
    if (b.p.out.req_valid & PIANO_CP_REQ_PPS) ++pps;
  }
  CHECK(pps && !b.writesWhilePending && !b.raisesAboveCeiling);
  CHECK(b.s.state == PIANO_CPS_CC && b.s.parallel_managed);
  if (verified67w && mv == 3900) {
    CHECK(votes == 8 && b.s.buck_step == 4);
    CHECK(b.y.buck_icl_set_ma == 2500 && b.y.buck_fcc_set_ma == 4000);
    // source=6000 -> budget=5800.
    // live=1500 caps applied_fcc at 2*1500=3000 -> (12000-3000)/2=4500 vs 5800-1500=4300 -> 4300 mA.
    // live=0 falls back to nominal ICL=2500 / FCC=4000 -> min(4000, 3300) = 3300 mA.
    // live=2000 -> (12000-4000)/2=4000 vs 5800-2000=3800 -> 3800 mA.
    const unsigned expected = live == 1500 ? 4300u : live == 2000 ? 3800u : 3300u;
    CHECK(b.s.ibat_target_ma == 12000u && b.s.ibus_target_ma == expected);
    return b;
  }
  if (mv != 3900) return b;
  CHECK(votes == 0 && b.s.buck_step == 0);
  CHECK(b.y.buck_icl_set_ma == 0 && b.y.buck_fcc_set_ma == 500);
  CHECK(b.s.ibat_target_ma == 9600u && b.s.ibus_target_ma == PIANO_CPS_MCA_STAGE_IBUS_MA);
  CHECK(b.d.busocp_ma == 6750u);
  return b;
}

// #248 Run 2. Drive the source, pump ADC and buck replies independently.
static Bench cvEntry() {
  Bench b = parallelCc(1500, 3900, true);
  b.y.buck_ibus_ma = 122;
  b.s.buck_step = 3;
  b.y.buck_icl_set_ma = 2000; b.y.buck_fcc_set_ma = 3000;
  b.s.ibat_target_ma = 9040; b.s.ibus_target_ma = 4398;
  b.y.vbat_max_mv = 4433; b.y.vbat_min_mv = 4423;
  b.y.ibat_a_ma = b.y.ibat_b_ma = 4100;
  b.d.adc.valid |= 1u << PIANO_CP_ADC_VOUT;
  b.d.adc.vout_mv = 4570; b.d.adc.ibus_ma = 4282;
  b.d.adc.vbus_mv = b.y.vbus_mv = 9528;
  b.busDroopMv = 312;
  b.s.req_mv = b.lastReqMv = 9840; b.s.req_ma = 5500; // below the 6 A cap
  b.y.pps_taken_word = b.s.req_word = (492u << 16) | 110u;
  b.s.pps_sent_ms = b.now - 100;
  b.s.pps_confirmed_ms = b.y.pps_ack_ms = b.now - 90;
  b.y.pps_bus_ms = b.now - 80;
  b.s.next_ms = b.now;
  return b;
}

static void cvMissingBuck() {
  Bench b = cvEntry();
  b.y.buck_ibus_valid = 0; b.y.buck_ibus_ma = 0;
  for (int pump : {4282, 3021, 3020}) {
    Bench t = b;
    t.d.adc.ibus_ma = pump; // (9040 - 3000) / 2 = 3020 mA with no live buck sample
    t.tick(1);
    if (pump > 3020) {
      CHECK(t.s.state == PIANO_CPS_STOPPING && t.p.exit_reason == PIANO_CPS_EXIT_SAFETY);
      CHECK(t.p.out.action == PIANO_CP_ACT_STOP && t.p.owns_volt && !t.p.handback);
    } else CHECK(t.s.state == PIANO_CPS_CC && t.s.buck_step == 3);
    CHECK(!(t.p.out.req_valid & PIANO_CP_REQ_PPS));
  }
  b.d.adc.ibus_ma = 3000;
  b.s.req_ma = 5150; // battery reserve fits, but 3000 + 2000 + 200 exceeds PPS
  b.y.pps_taken_word = b.s.req_word = (492u << 16) | 103u;
  b.tick(1);
  CHECK(b.p.out.action == PIANO_CP_ACT_STOP && b.p.exit_reason == PIANO_CPS_EXIT_SAFETY);
}

static void cvFinalAckOnly() {
  Bench b = cvEntry();
  b.s.buck_step = 1; b.y.buck_icl_set_ma = 500; b.y.buck_fcc_set_ma = 1000;
  b.y.buck_readback = 1;
  b.tick(1);
  CHECK(b.p.out.pps_mv == 9820 && !finishVotes(b));
  b.tick(250);
  CHECK(!b.s.buck_step && !b.p.out.buck_icl_ma && b.p.out.buck_fcc_ma == 500);
  CHECK(finishVotes(b) == 2 && b.y.buck_readback && b.y.pps_bus_ms < b.now);
  // McaPump sets the low-row flag on write success and suppresses buckUa at zero ICL.
  b.y.buck_ibus_valid = 0; b.y.buck_ibus_ma = 0;
  b.tick(250);
  CHECK(b.s.state == PIANO_CPS_CC && !(b.p.events & PIANO_CPS_EV_CV));
  b.y.pps_bus_ms = b.now; // later VBUS is still not a buck measurement
  b.tick(250);
  CHECK(b.s.state == PIANO_CPS_CC && b.s.cv_deadline_ms);
  b.tick(3250);
  CHECK(b.p.out.action == PIANO_CP_ACT_STOP && b.p.exit_reason == PIANO_CPS_EXIT_SAFETY);
}

static void stagedCv() {
  const Bench entry = cvEntry();
  Bench b = entry;
  const unsigned icl[] = {0, 500, 1500, 2000}, fcc[] = {500, 1000, 2000, 3000};
  for (int gear = 3; gear; --gear) {
    b.tick(500);
    CHECK(b.s.state == PIANO_CPS_CC && b.s.buck_step == gear);
    CHECK(b.p.out.buck_icl_ma == icl[gear] && b.p.out.buck_fcc_ma == fcc[gear]);
    CHECK((b.p.out.req_valid & PIANO_CP_REQ_PPS) && b.p.out.pps_mv == 9840u - 20u * (4 - gear));
    CHECK(b.p.out.pps_ma == 5500 && b.p.out.action == PIANO_CP_ACT_NONE);
    const auto word = b.p.pps_word;
    b.y.vbat_max_mv = 4429; // intent survives a dip below entry
    b.y.volt_pending = 0;
    b.y.pps_ack_ms = b.now + 1; b.y.pps_bus_ms = b.now + 2;
    b.tick(25); // previous word with new timestamps cannot authorize unloading
    CHECK(b.s.buck_step == gear && !(b.p.out.req_valid & PIANO_CP_REQ_PPS));
    b.y.pps_taken_word = word;
    b.y.pps_ack_ms = b.now + 1;
    b.tick(25); // no post-ACK bus sample
    CHECK(b.s.buck_step == gear);
    b.y.pps_bus_ms = b.now;
    b.d.adc.vbus_mv = b.y.vbus_mv -= 20;
    b.d.adc.ibus_ma -= 140;
    b.tick(50);
    CHECK(b.s.state == PIANO_CPS_CC && b.s.buck_step == gear - 1);
    CHECK(b.p.out.buck_icl_ma == icl[gear - 1] && b.p.out.buck_fcc_ma == fcc[gear - 1]);
    CHECK(!(b.p.out.req_valid & PIANO_CP_REQ_PPS) && !(b.p.events & PIANO_CPS_EV_CV));
    b.tick(500); // buck still at old row
    CHECK(b.s.state == PIANO_CPS_CC && !(b.p.out.req_valid & PIANO_CP_REQ_PPS));
    CHECK(finishVotes(b) == 2);
  }
  b.tick(50); // even the previous row's valid current cannot prove the new limits
  CHECK(b.s.state == PIANO_CPS_CC);
  b.y.buck_zero_verified = 1; // post-write ICL and current
  b.y.buck_readback = 0;
  b.tick(50);
  CHECK(b.s.state == PIANO_CPS_CC);
  b.y.buck_readback = 1; b.y.buck_ibus_valid = 0;
  b.tick(50);
  CHECK(b.s.state == PIANO_CPS_CC);
  b.y.buck_ibus_valid = 1;
  for (int ma : {-1, 5000, 122}) {
    Bench t = b;
    t.y.buck_ibus_ma = ma;
    t.tick(50);
    CHECK(t.s.state == (ma == 122 ? PIANO_CPS_CV : PIANO_CPS_CC));
  }
  b.y.buck_ibus_ma = 0;
  b.tick(50);
  CHECK(b.s.state == PIANO_CPS_CV && (b.p.events & PIANO_CPS_EV_CV) && b.s.req_mv == 9780);
  CHECK(!b.s.cv_deadline_ms && !b.s.buck_step && !b.p.out.buck_icl_ma && b.p.out.buck_fcc_ma == 500);

  for (int mode : {0, 1}) {
    Bench t = entry;
    if (mode) {t.c.parity = 1; t.y.vbat_max_mv = 4500;}
    else t.s.buck_step = 0;
    t.tick(1);
    CHECK(t.s.state == PIANO_CPS_CV && !t.s.cv_deadline_ms && !(t.p.out.req_valid & PIANO_CP_REQ_PPS));
  }

  Bench early = entry;
  early.s.next_ms = early.now + 500;
  early.tick(1);
  CHECK(early.s.cv_deadline_ms && early.s.buck_step == 3 && !(early.p.out.req_valid & PIANO_CP_REQ_PPS));
  early.y.vbat_max_mv = 4200; early.y.vbat_min_mv = 4190; // even one step down would exceed the new ceiling
  early.d.adc.ibus_ma = 3000;
  early.y.ibat_a_ma = early.y.ibat_b_ma = 2800;
  early.tick(500);
  CHECK(early.s.buck_step == 3 && early.s.exit_reason == PIANO_CPS_EXIT_SAFETY);

  Bench pending = entry;
  pending.tick(1);
  const auto start = pending.now;
  CHECK(pending.y.volt_pending && pending.s.buck_step == 3);
  for (int stall : {0, 1, 2, 3, 4, 5}) {
    Bench t = pending;
    if (stall) {
      CHECK(!finishVotes(t));
      if (stall == 1) t.y.pps_bus_ms = t.y.pps_ack_ms - 1;
      if (stall == 2) {t.y.buck_ibus_valid = 0; t.d.adc.ibus_ma = 3000;}
      if (stall == 4) t.staleAdc = true;
      if (stall == 5) t.y.pps_taken_word = entry.s.req_word;
      if (stall == 3) {
        t.tick(2600); // late progress must not restart the deadline
        CHECK(t.s.buck_step == 2);
        t.y.buck_pending = 1;
      }
    }
    t.tick(start + 3999 - t.now);
    CHECK(t.s.state == PIANO_CPS_CC && t.s.buck_step == (stall == 3 ? 2 : 3));
    CHECK(!(t.p.out.req_valid & PIANO_CP_REQ_PPS));
    t.tick(1);
    CHECK(t.s.state == PIANO_CPS_STOPPING && t.p.exit_reason == PIANO_CPS_EXIT_SAFETY);
    CHECK(t.p.out.action == PIANO_CP_ACT_STOP && t.p.owns_volt && !t.p.handback);
  }

  auto stop = [](Bench t, int reason) {
    t.tick(1);
    CHECK(t.s.state == PIANO_CPS_STOPPING && t.p.exit_reason == reason);
    CHECK(t.p.out.action == PIANO_CP_ACT_STOP && !(t.p.out.req_valid & PIANO_CP_REQ_PPS));
    CHECK(!t.p.handback && !t.p.sleep_ready && t.p.owns_volt);
    return t;
  };
  auto t = pending; t.y.t_warm_dc = 450; stop(t, PIANO_CPS_EXIT_TBAT);
  t = pending; t.y.t_warm_dc = 420; stop(t, PIANO_CPS_EXIT_SAFETY);
  t = pending; t.d.adc.tdie_dc = 1200; stop(t, PIANO_CPS_EXIT_SAFETY);
  t = pending; t.y.attached = 0; stop(t, PIANO_CPS_EXIT_DETACH);
  t = pending; t.y.sleep_pending = 1; stop(t, PIANO_CPS_EXIT_SLEEP);
  t = pending; t.y.vbat_max_mv = 4463; stop(t, PIANO_CPS_EXIT_TAPER);
  t = pending; t.y.ibat_a_ma = 7000; stop(t, PIANO_CPS_EXIT_CELL_OCP);
  t = pending; t.d.adc.valid &= ~(1u << PIANO_CP_ADC_IBUS); stop(t, PIANO_CPS_EXIT_GAUGE);
  t = pending; t.d.adc.valid &= ~(1u << PIANO_CP_ADC_VOUT); stop(t, PIANO_CPS_EXIT_SAFETY);
  t = pending; t.d.ctrl2_valid = 0; stop(t, PIANO_CPS_EXIT_SAFETY);
  t = pending; t.d.adc.ibus_ma = 4900; stop(t, PIANO_CPS_EXIT_SAFETY);
  t = pending; t.y.buck_ibus_valid = 0; t.d.adc.ibus_ma = 4550; stop(t, PIANO_CPS_EXIT_SAFETY);
  t = pending; t.y.buck_ibus_ma = 1600; stop(t, PIANO_CPS_EXIT_SAFETY);
  t = pending; t.d.post_start_verified = 0; stop(t, PIANO_CPS_EXIT_SAFETY);
  t = entry; t.y.apdo_min_mv = 9840; stop(t, PIANO_CPS_EXIT_SAFETY);
  t = entry; t.d.adc.vout_mv = 4630; stop(t, PIANO_CPS_EXIT_SAFETY);
  t = entry; t.y.mca_blocked = 1; stop(t, PIANO_CPS_EXIT_SAFETY);
  t = entry; t.y.buck_icl_set_ma = 500; stop(t, PIANO_CPS_EXIT_SAFETY);
  t = pending; CHECK(!finishVotes(t)); t.now += 2; t.d.busocp_ma = 6000; stop(t, PIANO_CPS_EXIT_SAFETY);
  t = pending; CHECK(!finishVotes(t)); t.now += 2;
  t.s.buck_step = 1; t.y.buck_icl_set_ma = 500; t.y.buck_fcc_set_ma = 1000; t.y.buck_readback = 1;
  t.d.busocp_ma = 6250; t.d.adc.ibus_ma = 4100; t.y.buck_ibus_ma = 410;
  stop(t, PIANO_CPS_EXIT_SAFETY); // 4100 + 410 + 1750 > programmed OCP
  t = pending; t.d.faults = PIANO_CP_FAULT_HW;
  t = stop(t, PIANO_CPS_EXIT_PUMP_FAULT);
  t.d.switching = 0; t.y.volt_pending = 0;
  CHECK(finishVotes(t) == 2);
  t.tick(PIANO_CP_GUARD_MS);
  CHECK(t.s.state == PIANO_CPS_STOPPING && !t.p.handback);
  t.d.stop_proven = 1; t.tick(1);
  CHECK(t.s.state == PIANO_CPS_LATCHED && t.p.handback);
}

static void singlePumpPriority() {
  // 1. High-SOC standard 5 A PPS (vbat=4380 mV, target=7230 mA): no phantom Buck FCC deduction,
  //    and BUSOCP keeps >= 1750 mA transient headroom (rounded up to 5500 mA, never slashed to 4500 mA).
  {Bench b = parallelCc(0, 4380);
   CHECK(b.s.buck_step == 0 && b.y.buck_icl_set_ma == 0 && b.y.buck_fcc_set_ma == 500);
   CHECK(b.s.ibat_target_ma == 7230u && b.s.ibus_target_ma == 3615u);
   CHECK(b.d.busocp_ma == 5500u);
   // Crossing 4300 mV while live IBUS is 4040 mA must keep BUSOCP >= 6000 mA until current settles.
   b.d.adc.ibus_ma = 4040;
   b.tick(500);
   CHECK(b.d.busocp_ma >= 6000u && b.d.busocp_ma <= PIANO_CP_BUSOCP_MAX_MA);}
  // 2. 3 A PPS adapter (apdo_ma=3000, budget=2800): stays single-pump at 2800 mA (never splits on headroom).
  {Bench b;
   b.c.mca = b.c.fast = b.c.full_charge = 1;
   b.d.ctrl2_valid = b.d.stat_valid = 1;
   b.y.mca_entry = b.y.mca_ready = b.y.buck_readback = 1;
   b.y.apdo_ma = 3000; b.d.source_budget_ma = 3000;
   b.y.vbat_max_mv = 3900; b.y.vbat_min_mv = 3890;
   CHECK(b.toCC() && b.s.parallel_managed);
   b.ticks(100);
   CHECK(b.s.state == PIANO_CPS_CC && b.s.buck_step == 0);
   CHECK(b.s.ibat_target_ma == 6000u && b.s.ibus_target_ma == 2800u);}
  // 3. Verified 67 W MiPPS engages parallel buck and respects live current.
  (void)parallelCc(0, 3900, true);
  (void)parallelCc(1500, 3900, true);
  // 4. Verified 67 W MiPPS crossing 4300 mV (12000 -> 9040 mA) while already in parallel mode
  //    steps buck down smoothly (4 -> 3) instead of slamming to 0 and chattering.
  {Bench b = parallelCc(2000, 3900, true);
   CHECK(b.s.buck_step == 4);
   b.y.vbat_max_mv = 4300; b.y.vbat_min_mv = 4290;
   // Simulate gradual VBAT rise where VBUS has tracked above 2*4300 mV (not a sudden <240 mV droop event).
   b.d.adc.vbus_mv = 9000;
   b.y.vbus_mv = 9000;
   b.tick(500);
   CHECK(b.s.state == PIANO_CPS_CC && b.s.ibat_target_ma == 9040u);
   CHECK(b.s.buck_step == 3 && b.p.out.buck_icl_ma == 2000u && b.p.out.buck_fcc_ma == 3000u);
   CHECK(finishVotes(b) == 2);
   b.tick(500);
   CHECK(b.s.state == PIANO_CPS_CC && b.s.buck_step == 3);
   CHECK(b.y.buck_icl_set_ma == 2000u && b.y.buck_fcc_set_ma == 3000u);
   CHECK(b.s.ibus_target_ma == 3020u);}
  // 5. Verified 67 W MiPPS under SC8541 thermal derate (tdie >= 120 C) driving target <= 9600 mA
  //    keeps parallel buck engaged instead of shutting it off and dumping load back onto the pump.
  {Bench b = parallelCc(2000, 3900, true);
   CHECK(b.s.buck_step == 4 && b.s.ibat_target_ma == 12000u);
   b.d.adc.tdie_dc = 1200;
   for (int i = 0; i < 12; ++i) {
     b.tick(500);
     (void)finishVotes(b);
   }
   CHECK(b.s.state == PIANO_CPS_CC && b.s.ibat_target_ma == 9600u);
   CHECK(b.s.buck_step == 3 && b.y.buck_icl_set_ma == 2000u && b.y.buck_fcc_set_ma == 3000u);
   CHECK(b.s.ibus_target_ma == 3300u);}
  // 6. Wave-5F: Cuktech 10 mini 6 A MiPPS replay (apdo_ma=6000, budget=5800, opening->cc ibus=812 mA):
  //    - parallel buck MUST stay at 0 while pump is still ramping (<3200 mA) or VBUS margin <300 mV;
  //    - req_ma ramps smoothly 2000 -> 4000 -> 6000 mA (never jumping 2000 -> 6000 in one shot);
  //    - once pump carries >=3200 mA with >=300 mV margin, parallel buck engages one step at a time;
  //    - if cable sag narrows margin <240 mV or starves ibus <1800 mA, buck_step retreats immediately.
  {Bench b;
   b.c.mca = b.c.fast = b.c.full_charge = 1;
   b.d.ctrl2_valid = b.d.stat_valid = 1;
   b.y.mca_entry = b.y.mca_ready = b.y.buck_readback = 1;
   b.y.apdo_ma = 6000;
   b.d.mipps_verified = b.d.post_start_verified = 1;
   b.d.source_budget_ma = 6000;
   b.y.vbat_max_mv = 3811; b.y.vbat_min_mv = 3764;
   b.y.ibat_a_ma = -856; b.y.ibat_b_ma = -617;
   CHECK(b.toCC() && b.s.parallel_managed);
   b.autoBuck = b.autoAck = false;
   b.pumpObeys = false;
   b.d.adc.valid = (1u << PIANO_CP_ADC_IBUS) | (1u << PIANO_CP_ADC_VBUS) | (1u << PIANO_CP_ADC_TDIE) | (1u << PIANO_CP_ADC_VBAT);
   b.d.adc.ibus_ma = 812;
   b.d.adc.vbus_mv = 2 * 3811 + 350;
   b.d.adc.vbat_mv = 3811;
   b.y.vbus_mv = b.d.adc.vbus_mv;
   CHECK(b.s.req_ma == 2000u && b.s.buck_step == 0);
   // First CC update ramps req_ma 2000 -> 4000, NOT 6000; buck_step remains 0 at ibus=812 mA.
   b.tick(500);
   CHECK(b.s.buck_step == 0);
   if (b.p.out.req_valid & PIANO_CP_REQ_PPS) CHECK(b.p.out.pps_ma == 4000u);
   (void)finishVotes(b);
   b.d.adc.vbus_mv = 2 * 3811 + 350;
   b.y.vbus_mv = b.d.adc.vbus_mv;
   // Second CC update ramps req_ma 4000 -> 6000; buck_step still remains 0 at ibus=812 mA.
   b.tick(500);
   CHECK(b.s.buck_step == 0 && b.s.req_ma == 6000u);
   (void)finishVotes(b);
   // Pump climbs to 3400 mA but VBUS margin is only +250 mV (< 300 mV): still must NOT engage buck.
   b.d.adc.ibus_ma = 3400;
   b.d.adc.vbus_mv = 2 * 3811 + 250;
   b.y.vbus_mv = b.d.adc.vbus_mv;
   b.tick(500);
   CHECK(b.s.buck_step == 0);
   (void)finishVotes(b);
   // Pump at 3400 mA AND margin +350 mV (>= 300 mV): buck steps 0 -> 1 cleanly (one step only).
   b.d.adc.vbus_mv = 2 * 3811 + 350;
   b.y.vbus_mv = b.d.adc.vbus_mv;
   b.tick(500);
   CHECK(b.s.buck_step == 1);
   (void)finishVotes(b);
   b.tick(500);
   CHECK(b.s.buck_step == 2);
   (void)finishVotes(b);
   // Cable sag narrows margin to +200 mV (< 240 mV): immediately retreats 2 -> 1.
   b.d.adc.vbus_mv = 2 * 3811 + 200;
   b.y.vbus_mv = b.d.adc.vbus_mv;
   b.tick(500);
   CHECK(b.s.buck_step == 1);
   (void)finishVotes(b);
   // Pump starved to 1500 mA (< 1800 mA): immediately retreats 1 -> 0.
   b.d.adc.ibus_ma = 1500;
   b.d.adc.vbus_mv = 2 * 3811 + 350;
   b.y.vbus_mv = b.d.adc.vbus_mv;
   b.tick(500);
   CHECK(b.s.buck_step == 0);}
  // 7. Wave-5G: Cuktech 10 mini 38.86 W high-current droop replay (~250 mOhm, 4.66 A combined):
  //    req_mv=9500 mV, vbus=8321..8366 mV for >15 s past PIANO_CPS_PPS_EXPIRE_MS (8000 ms).
  //    Must keep 0 EV_UNCONFIRMED, 0 ex=contract, and stay stably in CC.
  {Bench b;
   b.c.mca = b.c.fast = b.c.full_charge = 1;
   b.d.ctrl2_valid = b.d.stat_valid = 1;
   b.y.mca_entry = b.y.mca_ready = b.y.buck_readback = 1;
   b.y.apdo_ma = 6000;
   b.d.mipps_verified = b.d.post_start_verified = 1;
   b.d.source_budget_ma = 6000;
   b.y.vbat_max_mv = 4078; b.y.vbat_min_mv = 3973;
   b.y.ibat_a_ma = 3684; b.y.ibat_b_ma = 3636;
   CHECK(b.toCC() && b.s.parallel_managed);
   b.autoBuck = b.autoAck = false;
   b.pumpObeys = false;
   b.s.buck_step = 4;
   b.y.buck_icl_set_ma = 2500; b.y.buck_fcc_set_ma = 4000;
   b.y.buck_ibus_valid = 1; b.y.buck_ibus_ma = 2500;
   b.s.req_mv = 9500; b.s.req_ma = 6000;
   b.s.req_word = (9500u / 20u) << 16 | (6000u / 50u);
   b.s.pps_sent_ms = b.now;
   b.s.pps_confirmed_ms = b.now;
   b.y.pps_taken_word = b.s.req_word;
   b.y.pps_ack_ms = b.now + 1;
   b.y.pps_bus_ms = b.now + 2;
   b.d.adc.valid = (1u << PIANO_CP_ADC_IBUS) | (1u << PIANO_CP_ADC_VBUS) | (1u << PIANO_CP_ADC_TDIE) | (1u << PIANO_CP_ADC_VBAT);
   b.d.adc.ibus_ma = 2120;
   b.d.adc.vbus_mv = 8347;
   b.d.adc.vbat_mv = 4078;
   b.y.vbus_mv = 8347;
   unsigned unconfirmed = 0;
   for (int i = 0; i < 36; ++i) { // 18 s > 8000 ms PPS lease
     b.d.adc.vbus_mv = (i & 1) ? 8321 : 8366;
     b.y.vbus_mv = b.d.adc.vbus_mv;
     b.tick(500);
     if (b.p.events & PIANO_CPS_EV_UNCONFIRMED) ++unconfirmed;
     if (b.p.out.req_valid & PIANO_CP_REQ_PPS) {
       b.y.volt_pending = 0;
       b.y.pps_taken_word = b.p.pps_word;
       b.y.pps_ack_ms = b.now + 1;
       b.y.pps_bus_ms = b.now + 2;
       CHECK(b.s.req_mv <= (uint32_t)b.y.vbus_mv + 1600u);
     }
   }
   CHECK(unconfirmed == 0);
   CHECK(b.s.state == PIANO_CPS_CC && b.s.exit_reason == PIANO_CPS_EXIT_NONE);}
  // 8. Wave-5G negative: if adapter genuinely falls back to 5000 mV, must still fail-closed within 8000 ms.
  {Bench b;
   b.c.mca = b.c.fast = b.c.full_charge = 1;
   b.d.ctrl2_valid = b.d.stat_valid = 1;
   b.y.mca_entry = b.y.mca_ready = b.y.buck_readback = 1;
   b.y.apdo_ma = 6000;
   b.d.mipps_verified = b.d.post_start_verified = 1;
   b.d.source_budget_ma = 6000;
   b.y.vbat_max_mv = 4078; b.y.vbat_min_mv = 3973;
   CHECK(b.toCC() && b.s.parallel_managed);
   b.autoBuck = b.autoAck = false;
   b.pumpObeys = false;
   b.s.buck_step = 4;
   b.y.buck_icl_set_ma = 2500; b.y.buck_fcc_set_ma = 4000;
   b.s.req_mv = 9500; b.s.req_ma = 6000;
   b.s.req_word = (9500u / 20u) << 16 | (6000u / 50u);
   b.s.pps_sent_ms = b.now;
   b.s.pps_confirmed_ms = b.now;
   b.y.pps_taken_word = b.s.req_word;
   b.y.pps_ack_ms = b.now + 1;
   b.y.pps_bus_ms = b.now + 2;
   b.d.adc.valid = (1u << PIANO_CP_ADC_IBUS) | (1u << PIANO_CP_ADC_VBUS) | (1u << PIANO_CP_ADC_TDIE) | (1u << PIANO_CP_ADC_VBAT);
   b.d.adc.ibus_ma = 2120;
   b.d.adc.vbus_mv = 5000;
   b.d.adc.vbat_mv = 4078;
   b.y.vbus_mv = 5000;
   for (int i = 0; i < 20 && b.s.state == PIANO_CPS_CC; ++i) {
     b.tick(500);
     if (b.p.out.req_valid & PIANO_CP_REQ_PPS) {
       b.y.volt_pending = 0;
       b.y.pps_taken_word = b.p.pps_word;
       b.y.pps_ack_ms = b.now + 1;
       b.y.pps_bus_ms = b.now + 2;
     }
   }
   CHECK(b.s.state != PIANO_CPS_CC && b.s.exit_reason == PIANO_CPS_EXIT_CONTRACT);}
}

// Solve the 7 mA/mV pump slope in series with the shared cable.
static void cablePoll(Bench &b, int resistance, int buck, int vbat) {
  b.y.vbat_max_mv = vbat;
  b.y.vbat_min_mv = vbat - 10;
  const int ma = 7000 * ((int)b.s.req_mv - 2 * vbat - b.pumpOffsetMv - buck * resistance / 1000)
                 / (1000 + 7 * resistance);
  b.busDroopMv = (ma + buck) * resistance / 1000;
  b.d.adc.vbus_mv = b.y.vbus_mv = (int)b.s.req_mv - b.busDroopMv;
  b.d.adc.ibus_ma = ma;
  b.y.ibat_a_ma = b.y.ibat_b_ma = ma * 95 / 100 + buck;
  b.tick(500);
  finishVotes(b);
  CHECK(b.s.state == PIANO_CPS_CC && !b.raisesAboveCeiling);
}

static void cableRegulation() {
  Bench low = parallelCc(0);
  for (int i = 0; i < 100; ++i) cablePoll(low, 50, 0, 3900);
  CHECK(low.s.req_mv == 8980 && low.d.adc.ibus_ma == 4666 && low.s.ibus_target_ma == 4800);
  // Nominal ERRORHI with 2 mV VOUT relaxation and 8 mV source overshoot.
  CHECK(2 * 3898 + 1200 - ((int)low.s.req_mv + 8) == 8);

  // Once a loaded sample forces rollback, the smaller drop must not reopen boost.
  for (int resistance : {50, 53, 54, 55, 248}) {
    Bench b = parallelCc(1500, 3900, true);
    bool rolledBack = false;
    for (int i = 0; i < 100; ++i) {
      const auto prior = b.s.req_mv;
      cablePoll(b, resistance, 1500, 3900);
      if (rolledBack) CHECK(b.s.req_mv <= prior);
      if (b.s.req_mv < prior) rolledBack = true;
      if (i >= 30) CHECK(b.s.req_mv == prior);
    }
    if (resistance == 50) {
      CHECK(!rolledBack && b.s.req_mv == 8960 && b.d.adc.ibus_ma == 4174);
      CHECK(b.s.ibus_target_ma == 4300 && 2 * 3898 + 1200 - ((int)b.s.req_mv + 8) == 28);
    } else if (resistance == 248) {
      CHECK(b.s.req_mv == 8760 && b.d.adc.ibus_ma == 788);
    } else {
      CHECK(rolledBack && b.s.req_mv == 8800 && !b.s.cable_ibat_ma);
    }
  }
  Bench b = parallelCc(0);
  for (int i = 0; i < 100; ++i) cablePoll(b, 248, 0, 3900);
  CHECK(b.d.adc.ibus_ma == 1842);
  for (int i = 0; i < 80; ++i) {
    const int vbat = i % 2 == 0 ? 3900 : i % 4 == 1 ? 3910 : 3920;
    cablePoll(b, 248, 0, vbat);
    CHECK(b.d.adc.ibus_ma == (vbat == 3900 ? 1842 : vbat == 3910 ? 1790 : 1739));
    CHECK(b.s.ibus_target_ma == 1842 && b.s.busocp_ma == 3750);
    // PPS lease renewals must repeat the settled voltage.
    CHECK(b.s.req_mv == 8800 && (!(b.p.out.req_valid & PIANO_CP_REQ_PPS) || b.p.out.pps_mv == 8800));
    CHECK(2 * b.y.vbat_min_mv + 1200 - ((int)b.s.req_mv + 8) >= 172);
  }
}

// REQ-013: CUKTECH 10 Mini, 1139 mV / 4587 mA = 248 mOhm.
static void unloadRebound() {
  Bench b = parallelCc(0, 4277);
  b.autoAck = true;
  b.y.vbat_min_mv = 4275;
  b.d.adc.valid |= 1u << PIANO_CP_ADC_VOUT;
  b.d.adc.vout_mv = 4406;
  Bench ramp = b;
  ramp.s.req_mv = ramp.lastReqMv = ramp.y.contract_mv = 9000;
  ramp.y.pps_taken_word = ramp.s.req_word = (450u << 16) | 100u;
  b.s.req_mv = b.lastReqMv = b.y.contract_mv = 10360;
  b.y.pps_taken_word = b.s.req_word = (518u << 16) | 100u;
  b.d.adc.vbus_mv = b.y.vbus_mv = 9221;
  b.d.adc.ibus_ma = 4587;
  b.y.ibat_a_ma = b.y.ibat_b_ma = 4357;
  b.tick(500);
  CHECK(b.p.out.pps_mv == 9540 && b.s.req_mv == 9540);
  CHECK(b.s.ibus_target_ma == 4600 && b.s.ibat_target_ma == 9200);
  // Solve the bench's 7 mA/mV pump slope in series with the cable.
  auto loaded = [](Bench &b) {
    const int ma = 7000 * ((int)b.s.req_mv - 2 * 4277 - b.pumpOffsetMv) / (1000 + 7 * 248);
    b.busDroopMv = ma * 248 / 1000;
    b.d.adc.vbus_mv = b.y.vbus_mv = (int)b.s.req_mv - b.busDroopMv;
    b.d.adc.ibus_ma = ma;
    b.y.ibat_a_ma = b.y.ibat_b_ma = ma * 95 / 100;
    b.tick(500);
    CHECK(b.s.state == PIANO_CPS_CC && b.s.req_mv <= 9540 && b.p.out.pps_mv <= 9540);
  };
  for (int i = 0; i < 24; ++i) {
    loaded(ramp);
    const unsigned prior = b.s.ibus_target_ma;
    loaded(b);
    CHECK(b.s.req_mv == 9540);
    CHECK(b.s.ibus_target_ma <= prior && prior - b.s.ibus_target_ma <= 200);
    CHECK(b.s.ibat_target_ma == 2 * b.s.ibus_target_ma);
  }
  CHECK(b.s.ibus_target_ma == (unsigned)b.d.adc.ibus_ma);
  CHECK(ramp.s.req_mv == 9540 && ramp.s.ibus_target_ma == b.s.ibus_target_ma);
  Bench lower = b;
  lower.d.adc.vout_mv = 4200;
  lower.tick(500);
  CHECK(lower.p.out.pps_mv == 9400 && lower.s.req_ma <= b.s.req_ma);
  for (int ma : {900, 5, 0}) {
    b.d.adc.ibus_ma = b.y.ibat_a_ma = b.y.ibat_b_ma = ma;
    b.d.adc.vout_mv = 4275;
    b.d.adc.vbus_mv = b.y.vbus_mv = (int)b.s.req_mv + 8 - ma * 248 / 1000;
    b.tick(500);
    CHECK(b.s.state == PIANO_CPS_CC && b.s.req_mv <= 9540);
    CHECK(2 * b.d.adc.vout_mv + 1200 - b.d.adc.vbus_mv >= 202);
  }
}

static void regulationHeadroom() {
  Bench cc = parallelCc(0);
  cc.y.vbat_max_mv += 60; cc.y.vbat_min_mv += 60;  // leave room for five PPS steps
  (void)parallelCc(1500);
  (void)parallelCc(2000);
  auto sample = [](Bench &b, int busGap, int batteryGap, int margin) {
    b.d.adc.vbus_mv = b.y.vbus_mv = 2 * b.y.vbat_max_mv + margin;
    b.d.adc.ibus_ma = (int)b.s.ibus_target_ma - busGap;
    const int sum = (int)b.s.ibat_target_ma - batteryGap;
    b.y.ibat_a_ma = sum / 2; b.y.ibat_b_ma = sum - b.y.ibat_a_ma;
  };
  struct Point {int busGap, batteryGap, delta;};
  const Point low[] = {
    {-101, 1800, -20}, {-100, 1800, 0}, {-50, 1800, 0}, {0, 1800, 0}, {139, 1800, 0},
    {140, 1800, 20}, {200, 1800, 20}, {201, 1800, 20}, {279, 1800, 20}, {280, 1800, 40},
    {1500, -100, 0}, {1500, 0, 0}, {1500, 279, 0}, {1500, 280, 20}, {1500, 399, 20},
    {1500, 400, 20}, {1500, 559, 20}, {1500, 560, 40}, {1500, 2800, 160}, {0, 0, 0}
  };
  const Bench mid = parallelCc(0, 4350);   // ibus_target=3615 < 4800 stage cap: exercises +/-100 mA deadband
  for (const auto &p : low) {
    Bench b = mid;
    sample(b, p.busGap, p.batteryGap, 200);
    b.tick(500);
    const int delta = (int)b.s.req_mv - (int)mid.s.req_mv;
    if (delta != p.delta) std::fprintf(stderr, "bus gap %d mA, pack gap %d mA, got %+d mV, expected %+d mV\n",
                                       p.busGap, p.batteryGap, delta, p.delta);
    CHECK(b.s.state == PIANO_CPS_CC && delta == p.delta);
    if (p.delta > 0) CHECK(b.p.out.req_valid & PIANO_CP_REQ_PPS);
  }
  // At ibus_target == stage_ibus_cap (4800 mA), any ibus overshoot above stage_ibus_cap steps down immediately.
  {Bench b = cc;
   sample(b, -50, 1800, 200);
   b.tick(500);
   CHECK(b.s.state == PIANO_CPS_CC && b.s.req_mv == cc.s.req_mv - 20u);}
  for (int gap : {200, 201}) {
    Bench b = cc;
    sample(b, gap, 1800, 500); b.tick(500);
    CHECK(b.s.req_mv == cc.s.req_mv + (gap == 200 ? 0u : 20u));
  }
  for (int gap : {0, 279, 280, 560, 1400}) {
    Bench b = cc;
    sample(b, 1500, gap, 500); b.tick(500);
    CHECK(b.s.req_mv == cc.s.req_mv + 20u * (gap / 280));
  }
  {Bench b = cc;
   sample(b, 1500, 2800, 200); b.y.pps_bus_ms = b.y.pps_ack_ms - 1;
   b.tick(500);
   CHECK(b.s.req_mv == cc.s.req_mv && (b.p.events & PIANO_CPS_EV_UNCONFIRMED));}
  {Bench b = cc;
   sample(b, 1500, 2800, 200); b.y.volt_pending = 1; b.s.request_ms = b.now;
   b.tick(500);
   CHECK(b.s.req_mv == cc.s.req_mv && !(b.p.out.req_valid & PIANO_CP_REQ_PPS));}
  {Bench b = cc;
   sample(b, 1500, 2800, 1201); b.tick(500);
   CHECK(b.s.req_mv < cc.s.req_mv);}
  {Bench b = cc;
   sample(b, 0, 0, 200); b.tick(PIANO_CPS_PPS_REFRESH_MS + 100);
   CHECK((b.p.out.req_valid & PIANO_CP_REQ_PPS) && b.s.req_mv == cc.s.req_mv);}
  for (int t : {419, 420, 440, 441}) {
    Bench b = cc;
    b.y.t_warm_dc = t; b.tick(500);
    if (t == 441) CHECK(b.s.exit_reason == PIANO_CPS_EXIT_TBAT);
    else CHECK(b.s.ibat_target_ma == (t == 419 ? 9600u : t == 420 ? 6000u : 4500u));
  }
  for (int mv : {4440, 4463}) {
    Bench b = parallelCc(0, 4400);
    const unsigned prior = b.s.req_mv;
    b.y.vbat_max_mv = mv; b.y.vbat_min_mv = mv - 10;
    b.tick(500);
    CHECK(b.s.state == PIANO_CPS_CV && !b.p.out.buck_icl_ma);
    CHECK(finishVotes(b) == 0 && b.y.buck_readback && !b.y.volt_pending);
    CHECK(b.y.buck_icl_set_ma == 0 && b.y.buck_fcc_set_ma == 500);
    b.d.adc.ibus_ma = 1000; b.d.adc.vbus_mv = b.y.vbus_mv = 2 * mv + 400;
    b.y.ibat_a_ma = b.y.ibat_b_ma = 1000;
    Bench capped = b;
    capped.y.ibat_a_ma = capped.y.ibat_b_ma = 3600;
    capped.tick(500);
    CHECK(capped.s.state == PIANO_CPS_CV && capped.s.req_mv == prior);
    b.tick(500);
    CHECK(b.s.state == PIANO_CPS_CV && b.s.req_mv == prior + (mv == 4440 ? 20u : 0u));
  }
}

// Project-SunUEFI 9e6d342 / f79bf2d: thermal downshift 9 A -> 4.4 A while pump=2630 mA and buck=1990 mA
// must never slash BUSOCP below combined load + margin before PPS steps down or STOP is emitted.
static void downshiftBusocpGuard() {
  auto makeTrace = [](bool parity, bool ibatOver, bool buckValid) {
    Bench b;
    b.c.mca = 1; b.c.parity = parity ? 1 : 0; b.c.fast = parity ? 0 : 1; b.c.full_charge = 1;
    b.d.ctrl2_valid = b.d.stat_valid = 1;
    b.y.mca_entry = b.y.mca_ready = b.y.buck_readback = 1;
    b.y.apdo_ma = 6000;
    b.d.mipps_verified = b.d.post_start_verified = 1;
    b.d.source_budget_ma = 6000;
    b.y.skin_valid = 1; b.y.t_skin_dc = 370;   // 9 A zone
    b.y.vbat_max_mv = 4000; b.y.vbat_min_mv = 3990;
    CHECK(b.toCC());
    b.autoBuck = b.autoAck = false;
    b.pumpObeys = false;
    b.s.parallel_managed = 1;
    b.s.buck_step = 3;
    b.s.busocp_set = 1; b.s.busocp_ma = 5250; b.d.busocp_ma = 5250;
    b.s.ibus_target_ma = 4250;
    b.s.ibat_target_ma = 9000;
    b.s.req_mv = 10220; b.s.req_ma = 6000;
    b.s.req_word = (10220u / 20u) << 16 | (6000u / 50u);
    b.s.pps_sent_ms = b.now; b.s.pps_confirmed_ms = b.now;
    b.y.pps_taken_word = b.s.req_word;
    b.y.pps_ack_ms = b.now + 1; b.y.pps_bus_ms = b.now + 2;
    b.y.buck_icl_set_ma = 2000; b.y.buck_fcc_set_ma = 3000;
    b.y.buck_ibus_valid = buckValid ? 1 : 0;
    b.y.buck_ibus_ma = buckValid ? 1990 : 0;
    b.d.adc.valid = (1u << PIANO_CP_ADC_IBUS) | (1u << PIANO_CP_ADC_VBUS) | (1u << PIANO_CP_ADC_TDIE) | (1u << PIANO_CP_ADC_VBAT);
    b.d.adc.ibus_ma = 2630;
    b.d.adc.vbus_mv = 10000;
    // In parity mode BUS_HIGH uses VBUS_STAGE_MARGIN_MV (1200 mV); keep VBUS within 2*VBAT+1200 (and below CV).
    b.y.vbat_max_mv = parity ? 4450 : 4200; b.y.vbat_min_mv = b.y.vbat_max_mv - 10;
    b.d.adc.vbat_mv = b.y.vbat_max_mv;
    b.y.vbus_mv = 10000;
    const int tot = ibatOver ? 4780 : 4200;
    b.y.ibat_a_ma = tot / 2; b.y.ibat_b_ma = tot - tot / 2;
    // Skin rises to 39 C: wired_thermal drops 9 A -> 4.4 A (target ibus ~2250 mA, naive BUSOCP 3250/3500 mA).
    b.y.t_skin_dc = 390;
    return b;
  };
  // 1. Parity mode with ibat above new 4.4 A target: STOP cleanly (non-fault) before reducing buck ICL or BUSOCP.
  {
    Bench b = makeTrace(true, true, true);
    b.tick(700);
    CHECK(b.p.out.action == PIANO_CP_ACT_STOP);
    CHECK(b.s.state == PIANO_CPS_STOPPING);
    CHECK(b.s.exit_reason == PIANO_CPS_EXIT_SAFETY);
    CHECK(b.s.busocp_ma == 5250u);
    CHECK(b.s.buck_step == 3u);
    CHECK(b.s.faults_this_attach == 0u);
  }
  // 2. Parity mode with ibat within new 4.4 A target: keep old buck_step/BUSOCP and step PPS down to the new ceiling first.
  {
    Bench b = makeTrace(true, false, true);
    b.tick(700);
    CHECK(b.p.out.action == PIANO_CP_ACT_NONE);
    CHECK(b.s.state == PIANO_CPS_CC);
    CHECK(b.s.busocp_ma == 5250u);
    CHECK(b.s.buck_step == 3u);
    CHECK(b.p.out.buck_icl_ma == 2000u);
    CHECK((b.p.out.req_valid & PIANO_CP_REQ_PPS) != 0);
    CHECK(b.p.out.pps_mv == 9900u);
  }
  // 3. Conservative fallback when buck_ibus_valid is 0: uses buck_icl_set_ma (2000 mA).
  {
    Bench b = makeTrace(true, true, false);
    b.tick(700);
    CHECK(b.p.out.action == PIANO_CP_ACT_STOP);
    CHECK(b.s.busocp_ma == 5250u);
    CHECK(b.s.exit_reason == PIANO_CPS_EXIT_SAFETY);
  }
  // 4. Non-parity cp-mca fast mode with warm cell limiting target to 4.5 A: also guards BUSOCP.
  {
    Bench b = makeTrace(false, true, true);
    b.y.t_warm_dc = 440;   // caps target at 4500 mA
    b.tick(500);
    CHECK(b.p.out.action == PIANO_CP_ACT_STOP);
    CHECK(b.s.busocp_ma == 5250u);
    CHECK(b.s.exit_reason == PIANO_CPS_EXIT_SAFETY);
  }
  // 5. Invalid negative buck_ibus_ma during downshift: STOP cleanly without tightening BUSOCP.
  {
    Bench b = makeTrace(true, false, true);
    b.y.buck_ibus_ma = -100;
    b.tick(700);
    CHECK(b.p.out.action == PIANO_CP_ACT_STOP);
    CHECK(b.s.busocp_ma == 5250u);
    CHECK(b.s.exit_reason == PIANO_CPS_EXIT_SAFETY);
  }
  // 6. Do not tighten BUSOCP downward on the same poll that queues a PPS step-down; tighten on the next settled poll.
  {
    Bench b = makeTrace(true, false, true);
    b.s.buck_step = 1;
    b.y.buck_icl_set_ma = 500; b.y.buck_fcc_set_ma = 1000;
    b.y.buck_ibus_ma = 400;
    b.d.adc.ibus_ma = 2630;   // above lowered 2250 mA target -> queues PPS step-down
    b.tick(700);
    CHECK(b.s.state == PIANO_CPS_CC);
    CHECK((b.p.out.req_valid & PIANO_CP_REQ_PPS) != 0 && b.p.out.pps_mv < 10220u);
    CHECK(b.p.out.action != PIANO_CP_ACT_SET_BUSOCP);
    CHECK(b.s.busocp_ma == 5250u);
    // While volt_pending is still 1, BUSOCP must not tighten prematurely.
    b.d.adc.ibus_ma = 1800;
    b.tick(700);
    CHECK(b.s.state == PIANO_CPS_CC && b.s.busocp_ma == 5250u);
    // Once PPS is ACKed and settled (no step-down queued), BUSOCP tightens cleanly.
    b.y.volt_pending = 0;
    b.y.pps_taken_word = b.p.pps_word;
    b.y.pps_ack_ms = b.now + 1; b.y.pps_bus_ms = b.now + 2;
    b.tick(700);
    CHECK(b.s.state == PIANO_CPS_CC);
    CHECK(!(b.p.out.req_valid & PIANO_CP_REQ_PPS));
    CHECK(b.p.out.action == PIANO_CP_ACT_SET_BUSOCP);
    CHECK(b.s.busocp_ma < 5250u);
  }
}

int main() {
  cableRegulation();
  unloadRebound();
  wakePps();
  regulationHeadroom();
  downshiftBusocpGuard();
  cvMissingBuck();
  cvFinalAckOnly();
  stagedCv();
  singlePumpPriority();
  startDiagnostics();
  phase3Cap50W();
  startDroopComp();
  ladder();
  gates();
  happyPath();
  exits();
  startFailures();
  chgfastStartFail();
  authStep();
  latch();
  stuck();
  guardStuck();
  derateTdie();
  budget();
  qc3();
  qcSourceResponses();
  ppsExpiry();
  allowlist();
  sleepHandover();
  requestsBounded();
  buckHandback();
  glue();
  std::printf("cp_session_host: %u checks, %u failures\n", checks, failures);
  return failures ? 1 : 0;
}
