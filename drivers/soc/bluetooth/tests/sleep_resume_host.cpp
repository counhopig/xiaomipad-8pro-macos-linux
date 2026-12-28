// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for system sleep/wake Bluetooth behavior:
//   - Sm8750BtTtyState.h: blocking write waits across pending bring-up (boot < 0) instead of
//     failing with EAGAIN, select(FWRITE) reports not-ready while boot < 0, and parked sleep
//     (boot == 0) keeps select(FREAD) and blocking read waiting without EIO.
//   - BtBringup.h sleepMode / uartSuspend / uartResume: keeps BT_EN high, shared rails held,
//     TLMM default pins, buffered RX bytes, and PianoBtHciShim state across sleep while parking
//     QUP2 SE6 and recovering cleanly even from full CX collapse without HCI_Reset/fw reload.
#include "BtBringup.h"
#include "PianoBtHciShim.h"
#include "QcaSim.h"
#include "Sm8750BtTtyState.h"
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <string>
#include <vector>

using namespace sm8750bt;
using namespace sm8750bt::sim;

static int failures;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

struct SleepBoard {
  uint64_t us = 0;
  std::map<uint32_t, uint32_t> gcc;
  bool stuckBranch = false, rcgPending = false;
  std::map<uint32_t, uint32_t> tlmm;
  std::map<uint32_t, uint32_t> se;
  uint32_t fwRevision = 0x0206, qupVersion = 0x40000000, hwParam = 0x20300000;
  bool mActive = false, sActive = false;
  uint32_t txRemaining = 0, mIrq = 0, sIrq = 0;
  std::deque<uint32_t> txFifo;
  std::deque<uint8_t> rxFifo, chipTx;
  static constexpr size_t kRxBytes = 64;
  std::deque<uint8_t> onCancel;
  Sim chip;
  bool powered = false, railsOn = false;
  uint64_t poweredAt = 0;
  unsigned unclocked = 0, railsGets = 0, railsPuts = 0;
  uint8_t bten[0x50] = {};
  std::vector<std::pair<uint8_t, uint8_t>> pmicWrites;
  std::vector<std::string> writeOrder;

  SleepBoard()
  {
    stock(chip);
    bten[0x04] = kPgTypeGpio;
    bten[0x05] = 0x11;
    bten[0x40] = kPgModeOutput;
    bten[0x41] = kPgVin1;
    bten[0x42] = kPgPullNone;
    bten[0x45] = 0x01;
    bten[0x46] = kPgEnabled;
    gcc[kGccS6Rcg + kRcgCfg] = 1;
  }

  bool voted(uint32_t bit) const
  {
    auto it = gcc.find(kGccQup2Vote);
    return it != gcc.end() && (it->second & bit);
  }
  bool clocked() const
  {
    for (const Branch &b : kBranches)
      if (!voted(b.vote) || stuckBranch) return false;
    return true;
  }
  bool pinIsEngine(unsigned gpio) const
  {
    auto it = tlmm.find(gpio * kTlmmStride);
    return it != tlmm.end() && ((it->second >> 2) & 0xfu) == 1;
  }
  bool loopback() const
  {
    auto it = se.find(kUartLoopback);
    return it != se.end() && (it->second & kLoopRxTx);
  }
  uint32_t reg(uint32_t off) const
  {
    auto it = se.find(off);
    return it == se.end() ? 0 : it->second;
  }
  uint32_t g(uint32_t off) const
  {
    auto it = gcc.find(off);
    return it == gcc.end() ? 0 : it->second;
  }
  uint32_t sourceHz() const
  {
    const uint32_t r = kGccS6Rcg;
    if (g(r + kRcgDfsCmd) & 1) {
      const unsigned l = reg(kClkSel) & 7u;
      return rcgRate(g(r + kRcgDfsPerf + 4 * l), g(r + kRcgDfsM + 4 * l), g(r + kRcgDfsN + 4 * l));
    }
    return rcgRate(g(r + kRcgCfg), g(r + kRcgM), g(r + kRcgN));
  }
  uint32_t hostBaud() const
  {
    const SerClk k = decodeSerClk(reg(kSerMClkCfg));
    return k.enabled && k.divider ? sourceHz() / k.divider / 16 : 0;
  }
  bool chipReady() const { return powered && us >= poweredAt + 50000; }
  bool rfrReady() const
  {
    const uint32_t m = reg(kUartManualRfr);
    if (m & kRfrManual) return !(m & kRfrNotReady);
    return rxFifo.size() + 8 <= kRxBytes;
  }
  bool ctsOk() const
  {
    if (reg(kUartTxTransCfg) & kUartCtsMask) return true;
    if (loopback()) return rfrReady();
    return chipReady() && pinIsEngine(24);
  }
  void power()
  {
    const bool on = railsOn && (bten[0x46] & kPgEnabled) && (bten[0x40] & 3u) == kPgModeOutput && (bten[0x44] & kPgOutLevel);
    if (on && !powered) poweredAt = us;
    if (!on && powered) {
      Sim fresh;
      fresh.files = chip.files;
      fresh.expect[0] = chip.expect[0];
      fresh.expect[1] = chip.expect[1];
      std::memcpy(fresh.address, chip.nvmDefault, 6);
      std::memcpy(fresh.nvmDefault, chip.nvmDefault, 6);
      chip = fresh;
      chipTx.clear();
    }
    powered = on;
  }
  void wireOut(uint8_t b)
  {
    if (loopback()) {
      rxFifo.push_back(b);
      return;
    }
    if (!pinIsEngine(26) || !chipReady() || hostBaud() != chip.chipBaud) return;
    chip.flow = !(reg(kUartTxTransCfg) & kUartCtsMask);
    chip.rxByte(b);
  }
  void tick()
  {
    power();
    while (mActive && !txFifo.empty() && ctsOk()) {
      const uint32_t w = txFifo.front();
      txFifo.pop_front();
      const unsigned n = txRemaining < 4 ? txRemaining : 4;
      for (unsigned i = 0; i < n; ++i) wireOut(uint8_t(w >> (8 * i)));
      txRemaining -= n;
      if (!txRemaining) {
        mActive = false;
        mIrq |= kMCmdDone;
      }
    }
    if (!sActive || !pinIsEngine(27) || loopback()) return;
    for (;;) {
      if (chipTx.empty()) {
        if (chip.events.empty()) break;
        auto e = chip.events.front();
        chip.events.pop_front();
        if (e.first != hostBaud()) continue;
        chipTx.insert(chipTx.end(), e.second.begin(), e.second.end());
        chipTx.push_front(kH4Event);
      }
      if (!rfrReady()) break;
      rxFifo.push_back(chipTx.front());
      chipTx.pop_front();
    }
  }
  uint32_t read(unsigned win, uint32_t off)
  {
    tick();
    if (win == kWinGcc) {
      for (const Branch &b : kBranches)
        if (off == b.cbcr) return clocked() || (voted(b.vote) && !stuckBranch) ? (b.hwcg ? kCbcrClkOff | kCbcrHwCtl : 0u) : kCbcrClkOff;
      if (off == kGccS6Rcg) {
        const uint32_t v = g(off) | (rcgPending ? kRcgCmdUpdate : 0u);
        rcgPending = false;
        return v;
      }
      return g(off);
    }
    if (win == kWinTlmm) {
      auto it = tlmm.find(off);
      return it == tlmm.end() ? 0 : it->second;
    }
    if (!clocked()) {
      ++unclocked;
      return 0xffffffffu;
    }
    if (win == kWinQup) return off == kQupHwVersion ? qupVersion : 0;
    switch (off) {
    case kFwRevision: return fwRevision;
    case kHwParam0:
    case kHwParam1: return hwParam;
    case kGeniStatus: return (mActive ? kMCmdActive : 0u) | (sActive ? kSCmdActive : 0u);
    case kMIrqStatus: return mIrq;
    case kSIrqStatus: return sIrq | (rxFifo.empty() ? 0u : kSRxFifoLast);
    case kTxFifoStatus: return uint32_t(txFifo.size());
    case kRxFifoStatus: {
      const size_t n = rxFifo.size();
      return uint32_t((n + 3) / 4) | (n % 4 ? kRxLast | uint32_t(n % 4) << kRxLastValidShift : 0u);
    }
    case kRxFifo: {
      uint32_t w = 0;
      for (unsigned i = 0; i < 4 && !rxFifo.empty(); ++i) {
        w |= uint32_t(rxFifo.front()) << (8 * i);
        rxFifo.pop_front();
      }
      return w;
    }
    case kGeniIos: return (powered && pinIsEngine(27) ? kIosRx : 0u) | (ctsOk() ? 0u : kIosCts);
    case kMCmdCtrl:
    case kSCmdCtrl: return 0;
    default: return reg(off);
    }
  }
  void write(unsigned win, uint32_t off, uint32_t v, const char *what)
  {
    writeOrder.push_back(what);
    if (win == kWinGcc) {
      if (off == kGccS6Rcg) {
        if (v & kRcgCmdUpdate) rcgPending = true;
        gcc[off] = v & ~kRcgCmdUpdate;
      } else {
        gcc[off] = v;
      }
      tick();
      return;
    }
    if (win == kWinTlmm) {
      tlmm[off] = v;
      tick();
      return;
    }
    if (!clocked()) {
      ++unclocked;
      return;
    }
    if (win == kWinQup) return;
    switch (off) {
    case kMCmd0:
      if ((v >> kOpcodeShift) == kUartStartTx) {
        mActive = true;
        txRemaining = reg(kUartTxTransLen);
      }
      break;
    case kTxFifo:
      if (mActive) txFifo.push_back(v);
      break;
    case kSCmd0:
      if ((v >> kOpcodeShift) == kUartStartRead) sActive = true;
      break;
    case kMCmdCtrl:
      if (v & (kCmdCancel | kCmdAbort)) {
        mActive = false;
        txFifo.clear();
        mIrq |= (v & kCmdCancel) ? kIrqCmdCancel : kIrqCmdAbort;
      }
      break;
    case kSCmdCtrl:
      if (v & (kCmdCancel | kCmdAbort)) {
        rxFifo.insert(rxFifo.end(), onCancel.begin(), onCancel.end());
        onCancel.clear();
        sActive = false;
        sIrq |= (v & kCmdCancel) ? kIrqCmdCancel : kIrqCmdAbort;
      }
      break;
    case kMIrqClear: mIrq &= ~v; break;
    case kSIrqClear: sIrq &= ~v; break;
    default: se[off] = v; break;
    }
    tick();
  }
};

static Hw hwFor(SleepBoard &b)
{
  Hw hw;
  hw.ctx = &b;
  hw.read = [](void *c, unsigned w, uint32_t off) { return static_cast<SleepBoard *>(c)->read(w, off); };
  hw.write = [](void *c, unsigned w, uint32_t off, uint32_t v, const char *what) { static_cast<SleepBoard *>(c)->write(w, off, v, what); };
  hw.udelay = [](void *c, unsigned us) {
    static_cast<SleepBoard *>(c)->us += us;
    static_cast<SleepBoard *>(c)->tick();
  };
  hw.msleep = [](void *c, unsigned ms) {
    static_cast<SleepBoard *>(c)->us += uint64_t(ms) * 1000;
    static_cast<SleepBoard *>(c)->tick();
  };
  hw.nowUs = [](void *c) { return static_cast<SleepBoard *>(c)->us; };
  hw.voteLock = [](void *, int) { return 0; };
  hw.pmuLock = [](void *, int) { return 0; };
  hw.railsGet = [](void *c) {
    SleepBoard *b = static_cast<SleepBoard *>(c);
    ++b->railsGets;
    b->railsOn = true;
    b->tick();
    return 0;
  };
  hw.railsPut = [](void *c, bool release) {
    SleepBoard *b = static_cast<SleepBoard *>(c);
    ++b->railsPuts;
    if (release) b->railsOn = false;
    b->tick();
    return 0u;
  };
  hw.btEnInfo = [](void *, BtEnInfo *out) {
    *out = {77, 0, kPgTypeGpio, 0x11};
    return 0;
  };
  hw.pmicRead = [](void *c, uint8_t reg, uint8_t *v, unsigned n) {
    SleepBoard *b = static_cast<SleepBoard *>(c);
    std::memcpy(v, b->bten + reg, n);
    return 0;
  };
  hw.pmicWrite = [](void *c, uint8_t reg, uint8_t v) {
    SleepBoard *b = static_cast<SleepBoard *>(c);
    b->pmicWrites.push_back({reg, v});
    b->bten[reg] = v;
    b->tick();
    return 0;
  };
  return hw;
}

static FwIo fwFor(SleepBoard &b)
{
  FwIo f;
  f.ctx = &b;
  f.size = [](void *c, const char *name, uint32_t *bytes) {
    auto &files = static_cast<SleepBoard *>(c)->chip.files;
    auto it = files.find(name);
    if (it == files.end()) return -4;
    *bytes = uint32_t(it->second.size());
    return 0;
  };
  f.read = [](void *c, const char *name, uint32_t off, uint8_t *to, uint32_t n) {
    auto &files = static_cast<SleepBoard *>(c)->chip.files;
    auto it = files.find(name);
    if (it == files.end() || size_t(off) + n > it->second.size()) return -5;
    std::memcpy(to, it->second.data() + off, n);
    return 0;
  };
  return f;
}

static const uint8_t kAddr[6] = {0x02, 0x00, 0x00, 0x5e, 0x10, 0x01};
static Bringup gB;
static uint8_t gNvm[kNvmMaxBytes];
static uint8_t gStream[4096];

static Options level4Options()
{
  Options o;
  o.level = 4;
  o.setup.address = kAddr;
  return o;
}

static void testTtyBlockingWriteAndSelect()
{
  int err = -1;
  // Blocking write while bring-up is pending (boot = -1) must WAIT instead of failing with EAGAIN.
  CHECK(sm8750_bt_tty_write_step(true, false, -1, false, 16, 0, 4096, &err) == SM8750_BT_TTY_BLOCK && err == 0);
  CHECK(sm8750_bt_tty_write_step(true, false, -1, true, 16, 0, 4096, &err) == SM8750_BT_TTY_ERR && err == EAGAIN);
  // select(FWRITE) must NOT report writable while boot = -1, preventing bluetoothd from issuing a failing write.
  CHECK(!sm8750_bt_tty_select_ready(true, false, -1, true, 0, 0, 4096));
  CHECK(!sm8750_bt_tty_select_ready(true, false, -1, false, 0, 0, 4096));

  // Ready state (boot == 0): FWRITE ready when FIFO has space, blocks when full; FREAD waits quietly across sleep.
  CHECK(sm8750_bt_tty_write_step(true, false, 0, false, 16, 0, 4096, &err) == SM8750_BT_TTY_READY && err == 0);
  CHECK(sm8750_bt_tty_select_ready(true, false, 0, true, 0, 0, 4096));
  CHECK(!sm8750_bt_tty_select_ready(true, false, 0, true, 0, 4096, 4096));
  CHECK(sm8750_bt_tty_write_step(true, false, 0, false, 16, 4090, 4096, &err) == SM8750_BT_TTY_BLOCK);
  CHECK(sm8750_bt_tty_read_step(true, false, 0, false, 0, &err) == SM8750_BT_TTY_BLOCK && err == 0);
  CHECK(!sm8750_bt_tty_select_ready(true, false, 0, false, 0, 0, 4096));
  CHECK(sm8750_bt_tty_read_step(true, false, 0, false, 3, &err) == SM8750_BT_TTY_READY && err == 0);
  CHECK(sm8750_bt_tty_select_ready(true, false, 0, false, 3, 0, 4096));

  // Down / closed errors.
  CHECK(sm8750_bt_tty_io_status(true, false, ENETDOWN) == EIO);
  CHECK(sm8750_bt_tty_read_step(true, false, ENETDOWN, false, 0, &err) == SM8750_BT_TTY_ERR && err == EIO);
  CHECK(sm8750_bt_tty_write_step(true, false, ENETDOWN, false, 4, 0, 4096, &err) == SM8750_BT_TTY_ERR && err == EIO);
  CHECK(sm8750_bt_tty_select_ready(true, false, ENETDOWN, false, 0, 0, 4096));
  CHECK(sm8750_bt_tty_select_ready(true, false, ENETDOWN, true, 0, 0, 4096));
  CHECK(sm8750_bt_tty_io_status(false, false, 0) == ENXIO);
  CHECK(sm8750_bt_tty_io_status(true, true, 0) == ENXIO);

  // Backpressure-gated read kick: no spurious wakeups on normal reads, single kick on backpressure recovery.
  bool bp = false;
  CHECK(!sm8750_bt_tty_read_should_kick(true, &bp) && !bp);
  CHECK(!sm8750_bt_tty_read_should_kick(false, &bp) && !bp);
  bp = true;
  CHECK(!sm8750_bt_tty_read_should_kick(false, &bp) && bp);
  CHECK(sm8750_bt_tty_read_should_kick(true, &bp) && !bp);
  CHECK(!sm8750_bt_tty_read_should_kick(true, &bp) && !bp);
  CHECK(!sm8750_bt_tty_read_should_kick(true, nullptr));
}

static void testSleepModeSelection()
{
  CHECK(sleepMode(true, true, true, true, 3200000) == SleepMode::kParkUart);
  CHECK(sleepMode(false, true, true, true, 3200000) == SleepMode::kQuiesce);
  CHECK(sleepMode(true, false, true, true, 3200000) == SleepMode::kQuiesce);
  CHECK(sleepMode(true, true, false, true, 3200000) == SleepMode::kQuiesce);
  CHECK(sleepMode(true, true, true, false, 3200000) == SleepMode::kQuiesce);
  CHECK(sleepMode(true, true, true, true, 0) == SleepMode::kQuiesce);
}

static void testParkWithBlockedReader()
{
  SleepBoard b;
  const Hw hw = hwFor(b);
  const Options o = level4Options();
  gB = Bringup{};
  CHECK(bringUp(gB, hw, o, fwFor(b), gNvm, sizeof gNvm) == kBtOk);
  const unsigned resets = b.chip.resets;
  Port &p = gB.port;
  p.raw = gStream;
  p.rawHave = p.rawCap = sizeof gStream - kSleepRxTail;
  const size_t limit = p.rawCap;
  const uint8_t event[] = {0x04, 0x0e, 0x04, 0x01, 0x01, 0x10, 0x00};
  b.rxFifo = {event[0], event[1], event[2], event[3]};
  b.onCancel = {event[4], event[5], event[6]};
  CHECK(portPoll(p) == 0 && b.rxFifo.size() == 4);
  for (unsigned cycle = 0; cycle < 2; ++cycle) {
    CHECK(uartSuspend(gB, hw, sizeof gStream) == kBtOk);
    CHECK(b.rxFifo.empty() && p.rawHave == limit + sizeof event);
    b.rxFifo.clear();
    b.se.clear();
    CHECK(uartResume(gB, hw, o) == kBtOk);
    CHECK(b.sActive && !b.rfrReady() && p.rawCap == limit);
    CHECK(!std::memcmp(gStream + limit, event, sizeof event));
  }
  auto consume = [&](size_t n) {
    std::memmove(gStream, gStream + n, p.rawHave - n);
    portConsumeRaw(p, n);
  };
  b.chipTx.push_back(kH4Event);
  consume(sizeof event - 1);
  b.tick();
  CHECK(p.rawHave == limit + 1 && !b.rfrReady() && b.rxFifo.empty());
  consume(1);
  CHECK(p.rawHave == limit && b.rfrReady());
  consume(limit - sizeof event);
  CHECK(portPoll(p) == 1 && p.rawHave == sizeof event + 1);
  CHECK(!std::memcmp(gStream, event, sizeof event) && gStream[sizeof event] == kH4Event);

  p.rawHave = limit - sizeof event;
  b.rxFifo.assign(event, event + sizeof event);
  CHECK(uartSuspend(gB, hw, sizeof gStream) == kBtOk && p.rawHave == limit);
  CHECK(uartResume(gB, hw, o) == kBtOk && b.rfrReady());
  CHECK(!std::memcmp(gStream + limit - sizeof event, event, sizeof event));
  CHECK(b.powered && b.chip.resets == resets && !b.railsPuts && !b.unclocked);
}

static void testUartSuspendResumePreservesControllerAndState()
{
  SleepBoard b;
  const Hw hw = hwFor(b);
  const Options o = level4Options();
  gB = Bringup{};
  CHECK(bringUp(gB, hw, o, fwFor(b), gNvm, sizeof gNvm) == kBtOk && gB.up);
  CHECK(b.powered && gB.port.baud == 3200000);

  // Attach runtime raw stream and populate shim controller state (as after bluetoothd init + LE connect).
  gB.port.raw = gStream;
  gB.port.rawCap = sizeof gStream - kSleepRxTail;
  gB.port.rawHave = 0;
  PianoBtHciShim shim;
  shim.resetController();
  const uint8_t leFeatCmd[] = {0x01, 0x03, 0x20, 0x00};
  (void)leFeatCmd;
  const uint8_t leFeatReply[] = {0x04, 0x0e, 0x0c, 0x01, 0x03, 0x20, 0x00, 0xff, 0x09, 0, 0, 0, 0x65, 0, 0};
  const uint8_t leConnEv[] = {0x04, 0x3e, 0x13, 0x01, 0x00, 0x01, 0x00, 0, 0, 1, 2, 3, 4, 5, 6, 0x18, 0, 0, 0, 0x2a, 0, 0};
  size_t fwd = shim.forwardRealRx(leFeatReply, sizeof leFeatReply, [](const uint8_t *, size_t n) { return n; });
  CHECK(fwd == sizeof leFeatReply && shim.hasLeFeatures);
  fwd = shim.forwardRealRx(leConnEv, sizeof leConnEv, [](const uint8_t *, size_t n) { return n; });
  CHECK(fwd == sizeof leConnEv && shim.isLeHandle(0x0001));
  const uint8_t setRand[6] = {1, 2, 3, 4, 5, 0xc0};
  uint8_t randCopy[6];
  std::memcpy(randCopy, setRand, 6);
  shim.sanitizeStandardCmd(0x2005u, randCopy, 6u);
  CHECK(shim.hasRandomAddress);

  // Buffer 3 RX bytes in SE6 FIFO before suspend.
  b.rxFifo.push_back(0x04);
  b.rxFifo.push_back(0x0e);
  b.rxFifo.push_back(0x04);
  const size_t pmicBefore = b.pmicWrites.size();
  const unsigned resetsBefore = b.chip.resets;
  const unsigned railsPutsBefore = b.railsPuts;
  b.writeOrder.clear();

  CHECK(uartSuspend(gB, hw, sizeof gStream) == kBtOk);
  // Idempotent second suspend must do nothing and touch no unclocked SE6.
  CHECK(uartSuspend(gB, hw, sizeof gStream) == kBtOk);
  CHECK(b.unclocked == 0);
  CHECK(!gB.uart.clocked && !gB.uart.engineUp && gB.uart.added == 0);
  CHECK(b.g(kGccQup2Vote) == 0);
  CHECK(b.powered && gB.power.high && gB.power.railsHeld);
  CHECK(b.pmicWrites.size() == pmicBefore);
  CHECK(b.railsPuts == railsPutsBefore);
  CHECK(gB.up && gB.port.baud == 3200000);
  CHECK(gB.port.rawHave == 3 && gStream[0] == 0x04 && gStream[1] == 0x0e && gStream[2] == 0x04);
  for (unsigned i = kPinCts; i <= kPinRx; ++i)
    CHECK(pinAsDt(kPins[i], decodePin(b.tlmm[kPins[i].gpio * kTlmmStride], 0)));
  // Verify RFR was held not-ready before RX cancel.
  size_t rfrIdx = SIZE_MAX, rxCancelIdx = SIZE_MAX;
  for (size_t i = 0; i < b.writeOrder.size(); ++i) {
    if (b.writeOrder[i] == "RFR held not ready" && rfrIdx == SIZE_MAX) rfrIdx = i;
    if (b.writeOrder[i] == "secondary sequencer: cancel" && rxCancelIdx == SIZE_MAX) rxCancelIdx = i;
  }
  CHECK(rfrIdx < rxCancelIdx && rxCancelIdx != SIZE_MAX);

  // Simulate full CX collapse during sleep: wipe SE6 registers, reset RCG to 19.2 MHz, and disturb one pin.
  b.se.clear();
  b.gcc[kGccS6Rcg + kRcgCfg] = 1;
  b.gcc[kGccS6Rcg + kRcgM] = 0;
  b.gcc[kGccS6Rcg + kRcgN] = 0;
  b.tlmm[kPins[kPinTx].gpio * kTlmmStride] = pinConfig(-1, 0, kUartDriveMa, false);
  b.writeOrder.clear();

  CHECK(uartResume(gB, hw, o) == kBtOk);
  CHECK(b.unclocked == 0);
  CHECK(gB.uart.clocked && gB.uart.engineUp);
  CHECK(b.hostBaud() == 3200000);
  CHECK(!b.loopback());
  CHECK(b.sActive);
  CHECK(b.reg(kUartManualRfr) == 0);
  CHECK(b.pmicWrites.size() == pmicBefore);
  CHECK(b.chip.resets == resetsBefore);
  CHECK(b.powered && gB.power.high && gB.power.railsHeld);
  CHECK(gB.port.rawHave == 3);
  CHECK(shim.hasLeFeatures && shim.hasRandomAddress && shim.isLeHandle(0x0001));
  for (unsigned i = kPinCts; i <= kPinRx; ++i)
    CHECK(pinAsDt(kPins[i], decodePin(b.tlmm[kPins[i].gpio * kTlmmStride], 0)));
  // RFR must be released AFTER START_READ.
  size_t startRxIdx = SIZE_MAX, rfrClearIdx = SIZE_MAX;
  for (size_t i = 0; i < b.writeOrder.size(); ++i) {
    if (b.writeOrder[i] == "secondary sequencer: START_READ") startRxIdx = i;
    if (b.writeOrder[i] == "RFR by the engine") rfrClearIdx = i;
  }
  CHECK(startRxIdx < rfrClearIdx && rfrClearIdx != SIZE_MAX);

  // Send an HCI Read Local Version command at 3.2 Mbps right after wake; controller must reply cleanly.
  uint8_t cmd[4];
  const size_t cmdLen = cmdPlain(cmd, sizeof cmd, kOpReadLocalVersion);
  CHECK(cmdLen == 4 && portSend(gB.port, cmd, cmdLen, 500) == kBtOk);
  CHECK(b.chip.junk == 0);
  (void)portPoll(gB.port);
  CHECK(gB.port.rawHave > 3);
  // 3 pre-sleep bytes + [0x04, 0x0e, 0x0c, 0x01, 0x01, 0x10, 0x00, ...]
  CHECK(gStream[3] == kH4Event && gStream[4] == kEvCommandComplete && gStream[6] == 0x01 && gStream[7] == 0x01 && gStream[8] == 0x10);

  // Branch failure during uartResume must withdraw votes cleanly and report kBtBranch.
  CHECK(uartSuspend(gB, hw, sizeof gStream) == kBtOk);
  b.stuckBranch = true;
  CHECK(uartResume(gB, hw, o) == kBtBranch);
  CHECK(!gB.uart.clocked && gB.uart.added == 0 && b.g(kGccQup2Vote) == 0);
  b.stuckBranch = false;

  // safeOff after uartSuspend must power off cleanly with zero unclocked SE6 accesses.
  safeOff(gB, hw, o);
  CHECK(b.unclocked == 0 && !b.powered && !gB.up && !b.railsOn);

  // DFS-enabled resume at 3.2 Mbps.
  SleepBoard dfsBoard;
  const uint32_t r = kGccS6Rcg;
  dfsBoard.gcc[r + kRcgDfsCmd] = 1;
  dfsBoard.gcc[r + kRcgDfsPerf + 0] = (6u << 8) | (2u << 12) | 1u;
  dfsBoard.gcc[r + kRcgDfsM + 0] = 384;
  dfsBoard.gcc[r + kRcgDfsN + 0] = ~(15625u - 384u) & 0xffffu;
  dfsBoard.gcc[r + kRcgDfsPerf + 3 * 4] = (6u << 8) | (2u << 12) | 1u;
  dfsBoard.gcc[r + kRcgDfsM + 3 * 4] = 64;
  dfsBoard.gcc[r + kRcgDfsN + 3 * 4] = ~(375u - 64u) & 0xffffu;
  Bringup db;
  const Hw dhw = hwFor(dfsBoard);
  CHECK(bringUp(db, dhw, o, fwFor(dfsBoard), gNvm, sizeof gNvm) == kBtOk);
  CHECK(uartSuspend(db, dhw, 0) == kBtOk);
  dfsBoard.se.clear();
  CHECK(uartResume(db, dhw, o) == kBtOk);
  CHECK(dfsBoard.hostBaud() == 3200000 && dfsBoard.unclocked == 0);
  CHECK(portSend(db.port, cmd, cmdLen, 500) == kBtOk && dfsBoard.chip.junk == 0);
}

static void testRecoveryResetAcrossPark()
{
  enum class Fault { BeforeStart, AfterFifo, LostDone, TxTimeout };
  for (const Fault fault : {Fault::BeforeStart, Fault::AfterFifo, Fault::LostDone, Fault::TxTimeout}) {
    SleepBoard b;
    Hw hw = hwFor(b);
    const Options o = level4Options();
    gB = Bringup{};
    CHECK(bringUp(gB, hw, o, fwFor(b), gNvm, sizeof gNvm) == kBtOk && gB.up);
    Port &p = gB.port;
    p.raw = gStream;
    p.rawCap = sizeof gStream - kSleepRxTail;
    const unsigned resets = b.chip.resets;
    PianoBtHciShim shim;
    const uint8_t scan[] = {1, 0x29, 0xfe, 9, 1, 2, 1, 0, 1, 0, 0, 0, 0};
    std::vector<uint8_t> host(scan, scan + sizeof scan);
    host.insert(host.end(), {1, 3, 0x0c, 0});
    host.insert(host.end(), scan, scan + sizeof scan);
    host.insert(host.end(), {1, 1, 0x10, 0});
    size_t pos = 0;
    auto pull = [&] {
      return shim.pullFrame([&](uint8_t *dst, uint32_t n) {
        if (n > host.size() - pos) n = uint32_t(host.size() - pos);
        std::memcpy(dst, host.data() + pos, n);
        pos += n;
        return n;
      }, b.us);
    };
    CHECK(pull() == 1 && shim.txBuf[1] == 0x42);
    shim.consumeForwarded(b.us);
    b.us += shim.kReplyTimeoutUs;
    CHECK(shim.expireReply(b.us));
    CHECK(shim.drainRx([](const uint8_t *, size_t n) { return n; }) == 7);
    CHECK(pull() == 1 && shim.txBuf[1] == 3 && host.size() - pos == 17);
    const uint64_t sent = p.txBytes;
    if (fault == Fault::BeforeStart) {
      hw.cancelled = [](void *) { return true; };
    } else if (fault == Fault::LostDone) {
      // The controller saw all four bytes, but the worker missed M_CMD_DONE.
      hw.read = [](void *ctx, unsigned win, uint32_t off) {
        const auto v = static_cast<SleepBoard *>(ctx)->read(win, off);
        return win == kWinSe && off == kMIrqStatus ? v & ~kMCmdDone : v;
      };
      hw.cancelled = [](void *ctx) { return (static_cast<SleepBoard *>(ctx)->mIrq & kMCmdDone) != 0; };
    } else {
      b.tlmm[kPins[kPinCts].gpio * kTlmmStride] = 0;
      if (fault == Fault::AfterFifo)
        hw.cancelled = [](void *ctx) { return !static_cast<SleepBoard *>(ctx)->txFifo.empty(); };
    }
    const int rc = portSendFrame(p, shim);
    CHECK(!shim.replyWaitUs(b.us) && p.txBytes == sent && host.size() - pos == 17);
    CHECK(b.chip.resets == resets + unsigned(fault == Fault::LostDone));
    hw = hwFor(b);
    if (fault == Fault::BeforeStart) {
      CHECK(rc == kBtCancelled && shim.txReady && shim.txPending());
      CHECK(uartSuspend(gB, hw, sizeof gStream) == kBtOk);
      CHECK(uartResume(gB, hw, o) == kBtOk);
      CHECK(pull() == 1 && shim.txHave == 4 && shim.txBuf[1] == 3 && host.size() - pos == 17);
      CHECK(portSendFrame(p, shim) == kBtOk && p.txBytes == sent + 4);
      CHECK(shim.replyWaitUs(b.us) == shim.kReplyTimeoutUs && !pull());
      CHECK(b.chip.resets == resets + 1);
      (void)portPoll(p);
      const uint8_t cc[] = {4, 0x0e, 4, 1, 3, 0x0c, 0};
      CHECK(p.rawHave == sizeof cc && !std::memcmp(p.raw, cc, sizeof cc));
      CHECK(shim.forwardRealRx(p.raw, p.rawHave, [](const uint8_t *, size_t n) { return n; }) == sizeof cc);
      CHECK(!shim.replyWaitUs(b.us) && pull() == 1 && shim.txBuf[1] == 0x42 && host.size() - pos == 4);
      shim.consumeForwarded(b.us);
      const uint8_t ack[] = {4, 0x0e, 4, 1, 0x42, 0x20, 0};
      CHECK(shim.forwardRealRx(ack, sizeof ack, [](const uint8_t *, size_t n) { return n; }) == sizeof ack);
      CHECK(pull() == 1 && shim.txBuf[1] == 1 && host.size() == pos);
    } else {
      CHECK(rc == kBtTx && (fault != Fault::TxTimeout || p.txTimeouts));
      // The worker handles kBtTx by tearing down the radio. The next open
      // runs the full bring-up, never a second send on the same stream.
      safeOff(gB, hw, o);
      shim.resetController();
      CHECK(!gB.up && !b.powered && !shim.txPending() && !shim.staleOpcode);
      CHECK(bringUp(gB, hw, o, fwFor(b), gNvm, sizeof gNvm) == kBtOk && gB.up);
      CHECK(!b.unclocked && !b.chip.junk);
    }
  }
}

static void testResetWithStalledReader()
{
  const uint8_t host[] = {1, 0x29, 0xfe, 9, 1, 2, 1, 0, 1, 0, 0, 0, 0,  // translated scan, no reply
                          1, 3, 0x0c, 0, 1, 1, 0x10, 0};                // Reset then Read Local Version
  const uint8_t cc[] = {4, 0x0e, 4, 1, 3, 0x0c, 0};
  const uint8_t other[] = {2, 1, 0, 7, 0, 4, 0x0e, 4, 1, 3, 0x0c, 0,  // look-alike inside ACL
                           4, 0x0e, 4, 1, 1, 0x10, 0,                   // different opcode
                           4, 0x0f, 4, 0, 1, 3, 0x0c};                  // successful CS alone is insufficient
  for (size_t used : {0, 1022, 1024}) for (size_t prefix = 0; prefix <= sizeof cc; ++prefix) {
    SleepBoard b;
    const Hw hw = hwFor(b);
    const Options o = level4Options();
    gB = Bringup{};
    CHECK(bringUp(gB, hw, o, fwFor(b), gNvm, sizeof gNvm) == kBtOk && gB.up);
    Port &p = gB.port;
    p.raw = gStream;
    p.rawCap = sizeof gStream - kSleepRxTail;
    PianoBtHciShim shim;
    size_t pos = 0;
    auto pull = [&] {
      return shim.pullFrame([&](uint8_t *dst, uint32_t n) {
        if (n > sizeof host - pos) n = uint32_t(sizeof host - pos);
        std::memcpy(dst, host + pos, n);
        pos += n;
        return n;
      }, b.us);
    };
    CHECK(pull() == 1 && shim.txBuf[1] == 0x42 && portSendFrame(p, shim) == kBtOk);
    std::vector<uint8_t> expected(used), out;
    for (size_t i = 0; i < used; ++i) expected[i] = uint8_t(i * 17);
    CHECK(shim.enqueueRx(expected.data(), used));
    b.us += shim.kReplyTimeoutUs;
    CHECK(shim.expireReply(b.us));
    expected.insert(expected.end(), {4, 0x0e, 4, 1, 0x29, 0xfe, 3});
    // Let the deferred failure enter the ring, then stop reading completely.
    size_t budget = used ? expected.size() - shim.kRxBufBytes : 0;
    auto deliver = [&](const uint8_t *data, size_t n) {
      if (n > budget) n = budget;
      out.insert(out.end(), data, data + n);
      budget -= n;
      return n;
    };
    shim.drainRx(deliver);
    CHECK(!budget && shim.canDrainRx() && !shim.deferredReplyLen);
    CHECK(pull() == 1 && shim.txBuf[1] == 3 && portSendFrame(p, shim) == kBtOk);
    const uint64_t deadline = b.us + shim.kReplyTimeoutUs;
    CHECK(b.rxFifo == std::deque<uint8_t>(cc, cc + sizeof cc));
    b.rxFifo.resize(prefix);  // lose the suffix on the simulated UART
    if (prefix) b.rxFifo.insert(b.rxFifo.begin(), other, other + sizeof other);
    (void)portPoll(p);
    CHECK(p.rawHave == (prefix ? sizeof other + prefix : 0));
    H4Decoder decoder;
    for (size_t i = 0; i < p.rawHave; ++i) {
      CHECK(shim.replyWaitUs(deadline - 1) == 1);
      decoder.feed(gStream + i, 1, [&](uint8_t type, const uint8_t *packet, size_t n) {
        if (type == kH4Event) shim.observeControllerEvent(packet, n);
      });
    }
    CHECK(!shim.drainRx(deliver) && !pull() && !shim.expireReply(deadline - 1));
    if (prefix < sizeof cc) {
      CHECK(shim.expireReply(deadline) && shim.recoveryFailed());
      safeOff(gB, hw, o);
      CHECK(!gB.up && !b.powered);
      continue;
    }
    b.us = deadline + 1;
    CHECK(!shim.replyWaitUs(b.us) && !shim.expireReply(b.us) && !shim.recoveryFailed());
    CHECK(gB.up && b.powered && !pull() && sizeof host - pos == 4);
    expected.insert(expected.end(), other, other + sizeof other);
    expected.insert(expected.end(), cc, cc + sizeof cc);
    // Resume one byte at a time, including short writes of the held Reset CC.
    for (size_t i = 0; i <= expected.size(); ++i) {
      budget = 1;
      shim.drainHeldRx(deliver);
      if (shim.canDrainRx()) shim.drainRx(deliver);
      if (p.rawHave && !shim.canDrainRx()) {
        const size_t n = shim.forwardRealRx(gStream, p.rawHave, deliver);
        std::memmove(gStream, gStream + n, p.rawHave - n);
        portConsumeRaw(p, n);
      }
      if (out.size() < expected.size()) CHECK(!shim.hasTxWork(true));
    }
    CHECK(out == expected && !p.rawHave && !shim.hasDrainableRx() && !shim.recoveryFailed());
    CHECK(pull() == 1 && shim.txBuf[1] == 1 && pos == sizeof host);
  }
}

int main()
{
  testTtyBlockingWriteAndSelect();
  testSleepModeSelection();
  testParkWithBlockedReader();
  testRecoveryResetAcrossPark();
  testResetWithStalledReader();
  testUartSuspendResumePreservesControllerAndState();
  if (failures) {
    std::printf("sleep_resume_host: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("sleep_resume_host: all tests passed\n");
  return 0;
}
