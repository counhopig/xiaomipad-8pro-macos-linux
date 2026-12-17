// SPDX-License-Identifier: GPL-2.0-or-later
// Reuse the full Xiaomi Board model in a separate executable. Its own suite runs unchanged.
#define main cameraPipelineEntry
#include "../piano/PianoCamera/tests/camera_host.cpp"
#undef main
#include "../Sm8750CameraIdentify.h"
#include <type_traits>

struct ProbeOps : TestOps {
  uint32_t words[SM8750_MM_WORDS]{}, owner = 0;
  unsigned errors = 0, transactions = 0, failSend = 0, loseLock = 0, deny = 0, loseGcc = 0;
  bool exclusive = true, locked = false, failOffRead = false, dropping = false;
  uint64_t ignoreOff = 0, ignoreRootRelease = 0;
  bool holdRoot = false, keepWait = false;
  uint64_t ignoreSetup = 0, missFirstOff = 0;
  Sm8750MmVotesOps hooks{this, address, level, send, pause, nullptr};
  Sm8750MmVotes mm{};
  explicit ProbeOps(Board &board) : TestOps(board)
  {
    mm.words = words;
    mm.lock = &owner;
    mm.tag = Sm8750MmTagCamera;
    mm.client = SM8750_MM_CAMERA;
    mm.bound_ms = 1;
    mm.ops = &hooks;
  }
  // Synthetic ARC addresses and levels. The vote aggregator and client slots are real.
  static uint32_t address(void *, unsigned r) { return 0x40000 + 0x100 * r; }
  static int level(void *, unsigned, uint32_t value, uint32_t *index) { *index = value; return 0; }
  static void pause(void *, uint32_t) {}
  static int send(void *ctx, const Sm8750MmCmd *cmd, unsigned count)
  {
    auto &o = *static_cast<ProbeOps *>(ctx);
    CHECK(o.owner == o.mm.tag || o.owner == Sm8750MmTagVideo);
    ++o.transactions;
    for (unsigned i = 0; i < count; ++i) {
      if (cmd[i].addr == address(ctx, SM8750_MM_MXC)) o.b.mxcVoted = cmd[i].data > 0;
      else CHECK(cmd[i].addr == address(ctx, SM8750_MM_MMCX) && cmd[i].data >= kCamMmcxFloor);
    }
    if (o.transactions == o.loseLock) o.owner = Sm8750MmTagVideo;
    return o.failSend == o.transactions ? -60 : 0;
  }
  bool ownsCamera() const { return exclusive; }
  unsigned loadFailures() const { return errors; }
  int mmRails(bool on) { return sm8750camera::cameraDomains(mm,on); }
  bool gccLock(bool take)
  {
    if (take) {
      CHECK(!locked);
      return locked = ++gccLocks != deny;
    }
    CHECK(locked);
    locked = false;
    return ++gccUnlocks != loseGcc;
  }
  void wr(uint64_t pa, uint32_t v, const char *what)
  {
    if (pa == kGcc+kGccCameraAhb || pa == kGcc+kGccCameraXo || pa == kGcc+kGccMclkAhb) CHECK(locked);
    if (pa == kCamCc+kGdscTitanTop && (v & kGdscCollapse)) {
      for (unsigned i = 0; i < kRailCsiphy1p2; ++i)
        if (b.vrmDisableFailure < 0 && b.vrmEnableTimeout < 0) CHECK(!b.railOn(i));
      CHECK(!b.running(kMclkCc+mclkBranch(1)) && !b.running(kMclkCc+mclkBranch(4)));
    }
    if (dropping && keepWait && pa == kCamCc+kGdscTitanTop && !(v & kGdscRetainFf)) return;
    if (dropping && pa == missFirstOff) { missFirstOff = 0; return; }
    if (!dropping && pa == ignoreSetup) return;
    if ((dropping || holdRoot) && pa == ignoreRootRelease && !(v & kRcgRootEn)) return;
    if (!dropping || pa != ignoreOff) TestOps::wr(pa,v,what);
  }
  int pmic(unsigned rail, RailState &r)
  {
    if (failOffRead && !b.railOn(rail)) return -5;
    return TestOps::pmic(rail,r);
  }
};

using Probe = sm8750camera::Sm8750CameraIdentify<ProbeOps>;
static_assert(!std::is_copy_constructible_v<Probe>);
template<class P> concept OpensBus = requires(P &p) { p.sensorWrite(0,1,1); };
static_assert(!OpensBus<Probe>);

struct Model : Rig {
  ProbeOps hw{b};
  Probe probe{hw};
  Survey state{};
  Model()
  {
    hw.stepHook = [&](int n) { if (n == kStepDown) hw.dropping = true; };
    tabletC1(b);
    b.r[tlmmCfg(7)] |= kTlmmEgpioEnable; // Hand GPIO7 back to the AP explicitly.
  }
  bool identify(Sensor w)
  {
    const bool ok = probe.identify(w,loader,pmic,state);
    const auto &res = probe.result();
    CHECK(!res.sensorWrites && !res.sensorWriteFailures && !res.refusedStores);
    CHECK(!b.smmuStores && !b.allocs && !b.framesWritten && !b.focusTraffic);
    CHECK(b.violations.empty() && !hw.locked);
    const unsigned n = b.loads + b.stores + b.railVotes + hw.transactions;
    CHECK(!probe.identify(w == Sensor::rear ? Sensor::front : Sensor::rear,loader,pmic,state));
    CHECK(b.loads + b.stores + b.railVotes + hw.transactions == n);
    return ok;
  }
};

static void normal(Sensor w)
{
  Model m;
  auto before = m.b.snapshot();
  const auto rearRegs = m.b.rearSlave.reg, frontRegs = m.b.frontSlave.reg;
  CHECK(m.identify(w));
  const auto &r = m.probe.result();
  CHECK(r.idOk && r.cleanOff && !r.offWarnings && r.tries == 1 && r.which == w);
  CHECK(m.hw.transactions == 2 && m.hw.gccLocks == m.hw.gccUnlocks);
  CHECK(m.hw.words[sm8750_mm_floor_index(SM8750_MM_MMCX)] == kCamMmcxFloor);
  CHECK(!m.b.mxcVoted && !m.hw.owner && !sm8750_mm_holders(&m.hw.mm,SM8750_MM_MXC));
  CHECK(m.b.rearSlave.reg == rearRegs && m.b.frontSlave.reg == frontRegs);
  auto after = m.b.snapshot();
  if (w == Sensor::rear) {
    CHECK(r.id==0x38e1 && r.mclkHz==24000000 && m.b.cciStarts && m.b.at[Board::tFrontReset]<0);
    checkRearTiming(m.b);
    // Standby configuration remains, as in testRearMclk24.
    CHECK(m.b.v(kMclkCc+kMclkPll)==6u && !m.b.v(kMclkCc+kMclkPll+4));
    for (unsigned off : {0u,0x10u,0x1cu,0x20u,0x24u}) after[kMclkCc+kMclkPll+off] = before[kMclkCc+kMclkPll+off];
  } else {
    CHECK(r.id==0x5632 && r.mclkHz==19200000 && !m.b.cciStarts && m.b.at[Board::tRearReset]<0);
    checkFrontTiming(m.b);
  }
  CHECK(same(before,after));
}

static void refused(Model &m, Sensor w)
{
  CHECK(!m.identify(w));
  CHECK(!m.probe.result().idOk && !m.probe.result().tries && !m.b.stores && !m.b.railVotes && !m.hw.transactions);
}

static void preflight()
{
  for (unsigned n = 0; n < 17; ++n) {
    Model m;
    switch (n) {
    case 0: m.b.r[tlmmCfg(7)] &= ~kTlmmEgpioEnable; break;
    case 1: m.b.r[tlmmCfg(7)] = 0; m.b.r[tlmmIo(7)] = kTlmmOut; break;
    case 2: m.b.r[tlmmIo(175)] = kTlmmOut; break;
    case 3: m.b.r[tlmmCfg(4)] |= kTlmmOe; break;
    case 4: m.b.r[tlmmCfg(5)] |= 1u<<2; break;
    case 5: m.b.r[tlmmCfg(93)] = 2u<<2; break;
    case 6: m.b.r[kGcc+kGccQup2Vote] |= 1u<<5; break;
    case 7: m.b.r[kGcc+kGccQup2S1] = 0; break;
    case 8: m.hw.errors = 1; break;
    case 9: m.hw.exclusive = false; break;
    case 10: m.pmic.read = nullptr; break;
    case 11: m.b.ldo[0].apid = m.b.ldo[7].apid; break;
    case 12: m.loader.rd = nullptr; break;
    case 13: m.hw.mm.tag = Sm8750MmTagVideo; break;
    case 14: m.hw.mm.client = SM8750_MM_VIDEO; break;
    case 15: m.hw.mm.error = Sm8750MmSend; break;
    case 16: m.hw.mm.lost = 1; break;
    }
    refused(m,Sensor::front);
  }
  for (unsigned i = 0; i < kRailCount; ++i) {
    Model m;
    m.b.noCmdDb[i] = true;
    refused(m,Sensor::rear);
    if (kRails[i].voted) {
      Model external;
      external.b.ldo[i].en = kPmicEnabled;
      refused(external,Sensor::front);
      CHECK(external.b.railOn(i));
    }
  }
  for (auto error : {0,1,2}) {
    Model m;
    m.b.ldo[0].subtype = uint8_t(error);
    m.pmic.read = [](void *c, int apid, uint8_t reg, uint8_t *v, unsigned n) {
      int rc = bPmicRead(c,apid,reg,v,n);
      const auto &l = static_cast<Board *>(c)->ldo[0];
      if (apid == l.apid && reg == kPmicStatus1) {
        if (l.subtype == 0) return -5;
        if (l.subtype == 1) *v = kPmicReady;
      }
      if (apid == l.apid && reg == kPmicMode && l.subtype == 2) v[1] = kPmicEnabled;
      return rc;
    };
    refused(m,Sensor::rear);
  }
  for (unsigned delta : {0u,4u,8u,1u,0xfffffffcu}) {
    Model m;
    m.b.now = delta;
    m.pmic.cmdDb = [](void *c, const char *name, uint32_t *address) {
      int rc = bCmdDb(c,name,address);
      unsigned offset = unsigned(static_cast<Board *>(c)->now);
      if (!strcmp(name,kRails[0].cmdDb)) *address = offset==0xfffffffcu ? offset : 0x30700u+offset;
      return rc;
    };
    refused(m,Sensor::rear);
  }
  for (unsigned r = 0; r < SM8750_MM_RESOURCES; ++r) {
    Model m;
    m.hw.words[sm8750_mm_need_index(r,SM8750_MM_CAMERA)] = 1;
    refused(m,Sensor::rear);
    CHECK(sm8750_mm_need(&m.hw.mm,r,SM8750_MM_CAMERA)==1);
  }
}

static void acquired()
{
  for (unsigned n = 0; n < 21; ++n) {
    Model m;
    m.hw.stepHook = [&](int step) {
      if (step != kStepResurvey) return;
      switch (n) {
      case 0: m.b.r[tlmmIo(6)] = kTlmmOut; break;
      case 1: m.b.ldo[3].en = kPmicEnabled; break;
      case 2: m.b.ldo[2].apid += 10; break;
      case 3: m.b.ldo[0].page = ldoPage(1); break;
      case 4: m.b.r[kCamCc+kGdscTitanTop] |= kGdscPwrOn; break;
      case 5: m.b.r[kCamCc+kCcCci0] |= kCbcrEnable; break;
      case 6: m.b.r[kMclkCc+mclkBranch(3)] = kCbcrEnable; break;
      case 7: m.b.r[kMclkCc+kMclkPll] = kPllResetN; break;
      case 8: m.b.r[kMclkCc+kMclkPll+kPllOpmode] = 1; break;
      case 9: m.b.r[kMclkCc+kMclkPll+kPllRivianUserCtl] = 1; break;
      case 10: ++m.hw.errors; break;
      case 11: m.hw.exclusive = false; break;
      case 12: m.b.r[kCamCc+kCcCamTopAhb] |= kCbcrEnable; break;
      case 13: m.b.r[kCamCc+kCcDrvAhb] |= kCbcrEnable; break;
      case 14: m.b.r[kCamCc+kCcSlowAhbRcg] |= kRcgUpdate; break;
      case 15: m.b.r[kCamCc+kGdscTitanTop+kGdscCfg] = 0; break;
      case 16: m.b.r[kGcc+kGccCameraXo] = kCbcrClkOff; break;
      case 17: m.b.r[kGcc+kGccCameraXo] = kCbcrEnable|kCbcrClkOff; break;
      case 18: m.b.r[kGcc+kGccCameraXo] = 0; break;
      case 19: m.b.r[kGcc+kGccCameraAhb] = 0; break;
      case 20: m.b.r[kGcc+kGccMclkAhb] = 0; break;
      }
    };
    CHECK(!m.identify(Sensor::rear));
    CHECK(m.probe.result().failure == Failure::refused && !m.b.railVotes && !m.b.cciStarts);
    CHECK(m.b.stores == 6 && m.hw.transactions == 2 && !m.b.mxcVoted);
  }
}

static void pins()
{
  for (unsigned gpio : {115u,116u,90u,93u,6u,7u,175u,176u,4u,5u}) {
    Model m;
    const bool front = gpio==93 || gpio==7 || gpio==176 || gpio==4 || gpio==5;
    if (gpio==90 || gpio==93) m.b.r[tlmmCfg(gpio)] = 0;
    const bool bus = gpio==4 || gpio==5;
    if (bus) m.b.r[tlmmIo(gpio)] = kTlmmOut;
    m.hw.ignoreSetup = bus ? tlmmIo(gpio) : tlmmCfg(gpio);
    CHECK(!m.identify(front ? Sensor::front : Sensor::rear));
    CHECK(!m.probe.result().tries && !m.b.railVotes);
  }
  for (unsigned gpio : {6u,7u,175u,176u}) {
    Model m;
    m.hw.missFirstOff = tlmmIo(gpio);
    CHECK(!m.identify(gpio==6 || gpio==175 ? Sensor::rear : Sensor::front));
    CHECK(m.probe.result().idOk && !m.probe.result().cleanOff && !m.hw.missFirstOff);
  }
}

static void failuresAndCleanup()
{
  {
    Model m;
    m.hw.keepWait = true;
    CHECK(!m.identify(Sensor::rear));
    CHECK(m.probe.result().idOk && !m.probe.result().cleanOff && !m.b.titan());
    CHECK(m.b.v(kCamCc+kGdscTitanTop) & kGdscRetainFf);
  }
  // The front already starts at XO. No change of source is scheduled for release.
  {
    Model m;
    m.hw.ignoreRootRelease = kMclkCc+mclkRcg(4);
    m.hw.holdRoot = true;
    CHECK(!m.identify(Sensor::front));
    CHECK(m.probe.result().failure == Failure::rcg && !m.probe.result().tries);
    CHECK(m.b.v(m.hw.ignoreRootRelease) & kRcgRootEn);
    CHECK(!m.probe.result().cleanOff);
  }
  for (unsigned off : {kRcgCfg,kRcgM,kRcgN,kRcgD}) {
    for (bool restoring : {false,true}) {
      Model m;
      const auto rcg = kMclkCc+mclkRcg(1);
      (restoring ? m.hw.ignoreOff : m.hw.ignoreSetup) = rcg+off;
      CHECK(!m.identify(Sensor::rear));
      if (restoring) CHECK(m.probe.result().idOk && !m.probe.result().cleanOff && m.b.v(rcg+off));
      else {
        CHECK(!m.probe.result().tries && m.b.at[Board::tRearReset]<0);
        for (unsigned word : {kRcgCfg,kRcgM,kRcgN,kRcgD}) CHECK(m.b.v(rcg+word)==0);
      }
    }
  }
  for (unsigned off : {0x1cu,0x20u,0x24u,kPllRivianL,kPllMode,kPllRivianUserCtl}) {
    Model m;
    m.hw.ignoreSetup = kMclkCc+kMclkPll+off;
    CHECK(!m.identify(Sensor::rear));
    CHECK(!m.probe.result().tries && m.b.at[Board::tRearReset]<0);
  }
  for (int reg : {kPmicStatus1,kPmicVset,kPmicMode}) {
    Model m;
    m.hw.stepHook = [&](int stage) { if (stage == kStepRailFirst) m.b.pmicFail = reg; };
    CHECK(!m.identify(Sensor::rear));
    const auto &r = m.probe.result();
    CHECK(r.failure == Failure::rail && !r.tries && !r.cleanOff && !m.b.railOn(kRailRearVddd));
    RailState rail;
    CHECK(m.hw.pmic(kRailRearVddd,rail) != 0 && !rail.read);
  }
  for (unsigned n = 0; n < 15; ++n) {
    Model m;
    switch (n) {
    case 0: m.hw.deny = 1; break;
    case 1: m.hw.deny = 4; break;
    case 2: m.hw.loseGcc = 2; break;
    case 3: m.hw.failSend = 1; break;
    case 4: m.hw.failSend = 2; break;
    case 5: m.hw.loseLock = 1; break;
    case 6: m.hw.loseLock = 2; break;
    case 7: m.b.vrmEnableTimeout = kRailRearVddd; break;
    case 8: m.b.vrmDisableFailure = kRailRearVddio; break;
    case 9: m.hw.failOffRead = true; break;
    case 10: m.hw.ignoreOff = kMclkCc+kMclkPll+kPllOpmode; break;
    case 11: m.hw.ignoreOff = tlmmCfg(6); break;
    case 12: m.b.r[kCamCc+kCcDrvAhb] |= kCbcrHwCtl; m.hw.ignoreOff = kCamCc+kCcDrvAhb; break;
    case 13: m.hw.ignoreRootRelease = kMclkCc+mclkRcg(1); break;
    case 14: m.hw.ignoreOff = kCci0+kCciIrqMask; break;
    }
    CHECK(!m.identify(Sensor::rear));
    if (n) CHECK(!m.probe.result().cleanOff);
    if (n==12) CHECK(m.b.v(m.hw.ignoreOff) & kCbcrEnable);
    if (n==13) CHECK(m.b.v(m.hw.ignoreRootRelease) & kRcgRootEn);
    if (n==14) CHECK(m.b.v(m.hw.ignoreOff));
    if (!n) CHECK(m.hw.gccLocks == 1 && !m.hw.gccUnlocks && !m.b.stores);
    if (n == 3 || n == 5) CHECK(!m.b.stores && m.hw.transactions == 1);
    if (n == 7 || n == 8) CHECK(m.b.railOn(n==7 ? kRailRearVddd : kRailRearVddio));
  }
  for (Sensor w : {Sensor::rear,Sensor::front}) {
    for (int step : {kStepGcc,kStepResurvey,kStepRefusals,kStepBus,kStepPins,kStepRailFirst,kStepAvdd,kStepRails,kStepMclk,kStepReset,kStepId}) {
      if (w == Sensor::front && (step == kStepRailFirst || step == kStepAvdd)) continue;
      Model m;
      auto writes = [&] { return m.b.stores + m.b.railVotes + m.hw.transactions; };
      unsigned interrupted = 0;
      m.hw.stepHook = [&](int stage) {
        if (stage == step) { ++m.hw.errors; interrupted = writes(); }
        if (stage == kStepDown) CHECK(m.hw.errors && writes() == interrupted);
      };
      CHECK(!m.identify(w));
      CHECK(!m.probe.result().tries && !m.probe.result().cleanOff);
      CHECK(m.probe.result().failure == Failure::refused);
      if (step <= kStepReset) CHECK(m.b.at[Board::tRearReset]<0 && m.b.at[Board::tFrontReset]<0);
      CHECK(!m.b.mxcVoted && !m.b.titan() && !m.b.mclkRunning(1) && !m.b.mclkRunning(4));
      for (unsigned i = 0; i < kRailCsiphy1p2; ++i) CHECK(!m.b.railOn(i));
    }
  }
  for (unsigned i = 0; i < 5; ++i) {
    Model m;
    if (i == 0) m.b.pllNoLock = true;
    if (i == 1) m.b.titanStuck = true;
    if (i == 2) m.b.sdaStuck = true;
    if (i == 3) m.hw.owner = Sm8750MmTagVideo;
    if (i == 4) m.b.wrongMv = kRailRearVddd;
    CHECK(!m.identify(i == 2 ? Sensor::front : Sensor::rear));
    CHECK(!m.probe.result().idOk && m.probe.result().cleanOff && !m.b.mxcVoted);
    if (i == 3) CHECK(!m.b.stores && !m.hw.transactions && m.hw.owner == Sm8750MmTagVideo);
  }
  Model video;
  auto other = video.hw.mm;
  other.client = SM8750_MM_VIDEO;
  other.tag = Sm8750MmTagVideo;
  other.floor[SM8750_MM_MMCX] = kCamMmcxFloor;
  CHECK(!sm8750_mm_votes_rails(&other,2*kCamMxcNeed,kCamMxcNeed));
  CHECK(video.identify(Sensor::rear));
  CHECK(sm8750_mm_need(&other,SM8750_MM_MXC,SM8750_MM_VIDEO)==2*kCamMxcNeed && video.b.mxcVoted);
  CHECK(!sm8750_mm_need(&other,SM8750_MM_MXC,SM8750_MM_CAMERA));
  CHECK(!sm8750_mm_votes_rails(&other,0,0) && !video.b.mxcVoted);
}

int main()
{
  preflight();
  acquired();
  pins();
  failuresAndCleanup();
  for (Sensor w : {Sensor::rear,Sensor::front}) {
    normal(w);
    for (bool absent : {false,true}) {
      Model m;
      m.b.rearAbsent = m.b.frontAbsent = absent;
      m.b.rearId = 0x30d5;
      m.b.frontSlave.reg[0x300a] = 0x30;
      CHECK(!m.identify(w));
      const auto &r = m.probe.result();
      CHECK(!r.idOk && r.cleanOff && r.tries == (w == Sensor::rear ? 1u : 5u));
      CHECK(r.failure == (absent ? Failure::idRead : Failure::idMismatch));
    }
  }
  std::printf("Piano sensor identity and cleanup: %d failures\n",failures);
  return failures ? 1 : 0;
}
