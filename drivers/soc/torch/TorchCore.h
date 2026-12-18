// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro, 751a0a12a6169c1af1d1d9f3e2b7ae2a8bd004cb
// SPDX-License-Identifier: BSD-2-Clause-Patent
// Sm8750Torch's portable part: the SPMI write channel, the survey of the PM8550 flash module, the only writes the driver makes (an
// allowlist of that peripheral's registers, each written read-modify-write under its mask and read back), the torch on/off
// sequences, and the guard that turns it off (a requested time limit, the module's own fault and over-temperature bits, a lost
// or unreadable state). No I/O of its own: reads and writes go through a Bus the kext or the host test gives.
#ifndef SM8750_TORCH_CORE_H
#define SM8750_TORCH_CORE_H
#include <stdint.h>
#ifdef KERNEL
#include <libkern/libkern.h>
#else
#include <stdio.h>
#include <string.h>
#endif
#include "FlashHw.h"
#include "Sm8750Spmi.h"   // the SPMI lock and the transactions every kext shares

namespace sm8750torch {

// ------------------------------------------------------------------------------------------------- the SPMI write channel
// The write channel of one APID: its 0x20 bytes at chnls + 0x1000 * APID (the kext maps that one page and nothing else of the
// channel window). rd/wr take an offset into the channel.
struct ChnlIo {
  void *ctx;
  uint32_t (*rd)(void *ctx, uint32_t offset);
  void (*wr)(void *ctx, uint32_t offset, uint32_t value);
  void (*delayUs)(void *ctx, unsigned us);
};

enum class WriteResult : uint8_t { ok, error, timeout };

// One register write of one byte (spmi-pmic-arb v7: the data first, then the command; status bit 0 done, bits 1-3 failure): the
// transaction is Sm8750Spmi.h's, under the SPMI lock every kext shares.
inline WriteResult spmiWriteByte(const ChnlIo &io, uint8_t reg, uint8_t value, uint32_t *status = nullptr)
{
  return WriteResult(uint8_t(sm8750spmi::write([&](uint32_t off) { return io.rd(io.ctx, off); },
                                               [&](uint32_t off, uint32_t v) { io.wr(io.ctx, off, v); },
                                               [&](unsigned us) { io.delayUs(io.ctx, us); }, reg, &value, 1, status)));
}

// ------------------------------------------------------------------------------------------------------------- the bus
// read: bytes (1..8) from reg over the observer channel; write: one byte over the owner channel (null at level 1).
struct Bus {
  void *ctx = nullptr;
  bool (*read)(void *ctx, uint8_t reg, uint8_t *value, unsigned bytes) = nullptr;
  bool (*write)(void *ctx, uint8_t reg, uint8_t value) = nullptr;
};

// ------------------------------------------------------------------------------------------------------- level 1: survey
// The byte ranges level 1 reads (8 bytes a read): the peripheral's whole 256 bytes. The first T2 boots read only the ranges the
// sources name; the rest (0x20-0x37, 0x50-0x77, 0x80-0xe7) had never been read when the torch lit no light with every named
// register correct, so the survey now covers everything the peripheral decodes (a 256-byte region; reads only).
struct Range {
  uint8_t start, bytes;
};
constexpr Range kSurveyRanges[] = {
    {0x00, 32}, {0x20, 32}, {0x40, 32}, {0x60, 32}, {0x80, 32}, {0xa0, 32}, {0xc0, 32}, {0xe0, 32},
};

struct Survey {
  bool identity = false;     // TYPE/SUBTYPE/REVISION answered
  bool flash = false;        // TYPE = 0x18
  bool fourChannel = false;  // SUBTYPE = 0x07: the layout FlashHw.h describes
  bool complete = false;     // every range answered
  uint8_t revision = 0, type = 0, subtype = 0;
  uint8_t reg[256] = {};
  bool valid[256] = {};
  unsigned reads = 0, failures = 0;

  // The four-channel decode (meaningful with fourChannel).
  bool moduleEn() const { return reg[kRegModuleEn] & kModuleEnBit; }
  uint8_t chanEn() const { return reg[kRegChanEn] & 0x0f; }
  bool lit() const { return moduleEn() && (chanEn() & kSm8750ChannelMask); }
  ChannelView channel(unsigned ch) const
  {
    ChannelView v;
    v.itarget = reg[kRegItarget0 + ch] & kItargetMask;
    v.strobe = reg[kRegStrobe0 + ch] & kStrobeMask;
    v.timer = reg[kRegTimer0 + ch];
    v.torchSteps = reg[kRegIres] & (1u << ch);
    v.on = chanEn() & (1u << ch);
    return v;
  }
  Faults faults() const { return decodeFaults(reg[kRegStatus1], reg[kRegStatus2], reg[kRegStatus3], kSm8750ChannelMask); }
};

inline Survey survey(const Bus &bus, bool stopOnFailure = false)
{
  Survey s;
  uint8_t id[8] = {};
  ++s.reads;
  if (!bus.read(bus.ctx, 0x00, id, 8)) {
    ++s.failures;
    return s;
  }
  s.identity = true;
  s.revision = id[kRegRevision];
  s.type = id[kRegType];
  s.subtype = id[kRegSubtype];
  s.flash = s.type == kTypeFlash;
  s.fourChannel = s.flash && s.subtype == kSubtype4ch;
  if (!s.flash) return s;   // not the flash module: nothing more is read
  s.complete = true;
  for (const Range &r : kSurveyRanges) {
    for (unsigned at = r.start; at < unsigned(r.start) + r.bytes; at += 8) {
      uint8_t b[8] = {};
      ++s.reads;
      if (!bus.read(bus.ctx, uint8_t(at), b, 8)) {
        ++s.failures;
        s.complete = false;
        if (stopOnFailure) return s;
        continue;
      }
      for (unsigned i = 0; i < 8; ++i) {
        s.reg[at + i] = b[i];
        s.valid[at + i] = true;
      }
    }
  }
  return s;
}

// Why level 2 must not write, or nullptr. ownerEe: the owner of the flash APID (cnfg); the arbiter drops another EE's writes.
// channels: the channels this driver drives (kSm8750ChannelMask normally; only the wired pair is writable).
inline const char *writeRefusal(const Survey &s, int apid, uint32_t ownerEe, uint8_t channels = kSm8750ChannelMask)
{
  if (apid < 0) return "the flash module's PPID 0x1ee is not in the SPMI arbiter's APID map";
  if (ownerEe != 0) return "the flash APID belongs to another execution environment (owner EE is not 0): the arbiter refuses our writes";
  if (!s.identity) return "the module did not answer the identity read";
  if (!s.flash) return "TYPE is not 0x18: not a flash LED module";
  if (!s.fourChannel) return "SUBTYPE is not 0x07: not the four-channel layout this driver knows";
  if (!s.complete) return "part of the survey did not read: the state is not known";
  if (s.chanEn() & uint8_t(~channels) & 0x0f) return "a channel outside this driver's set is enabled: someone else drives this module";
  return nullptr;
}

// ----------------------------------------------------------------------------------------------- level 2: the writes
// Every register level 2 may write and the bits it may change in it. Nothing else is ever written (Controller::put refuses).
// Only channels 1 and 2 are wired. Leave the PMIC thermal thresholds alone.
struct Writable {
  uint8_t reg, mask;
};
constexpr Writable kWritable[] = {
    {kRegTimer0, 0xff}, {kRegTimer0 + 1, 0xff},
    {kRegItarget0, kItargetMask}, {kRegItarget0 + 1, kItargetMask},
    {kRegStrobe0, kStrobeMask}, {kRegStrobe0 + 1, kStrobeMask},
    {kRegModuleEn, kModuleEnBit}, {kRegIres, kSm8750ChannelMask}, {kRegChanEn, kSm8750ChannelMask},
    {kRegTorchClamp, kClampMask},
};
inline bool writable(uint8_t reg, uint8_t mask)
{
  if (!mask) return false;
  for (const Writable &w : kWritable)
    if (w.reg == reg) return (mask & ~w.mask) == 0;
  return false;
}

// The faults as one word list for a log line ("none" when there is none).
inline void formatFaults(const Faults &f, char *out, unsigned size)
{
  if (!f.any()) {
    snprintf(out, size, "none");
    return;
  }
  unsigned at = 0;
  const char *parts[] = {"SHORT", "OPEN", "TIMER-EXPIRED", "OVER-TEMPERATURE", "CURRENT-LIMIT", "LOW-SUPPLY"};
  const bool have[] = {f.shortCircuit, f.open, f.timeout, f.thermal, f.current, f.voltage};
  for (unsigned i = 0; i < 6; ++i) {
    if (!have[i] || at + 1 >= size) continue;
    if (at) out[at++] = ' ';
    at += unsigned(snprintf(out + at, size - at, "%s", parts[i]));
    if (at >= size) at = size - 1;
  }
  out[size - 1] = 0;
}

constexpr unsigned kDefaultLevel = 0;
constexpr unsigned kOnMa = kHardMaxMa;
// Bound each continuous interval to the PianoTorch default, including repeated ON requests.
constexpr unsigned kMaxSeconds = 300;
// Mandatory cooldown between timed flash pulses so callers cannot chain pulses into continuous duty.
constexpr unsigned kFlashCooldownMs = 1000;
constexpr unsigned kFlashPollMs = 20;
inline unsigned clampMa(unsigned ma, unsigned maxMa)
{
  if (maxMa > kHardMaxMa) maxMa = kHardMaxMa;
  if (maxMa < kTorchMinMa) maxMa = kTorchMinMa;
  return ma < kTorchMinMa ? kTorchMinMa : ma > maxMa ? maxMa : ma;
}
inline unsigned clampFlashMa(unsigned ma)
{
  return ma < kFlashMinMa ? kFlashMinMa : ma > kFlashHardMaxMa ? kFlashHardMaxMa : ma;
}
inline unsigned clampFlashMs(unsigned ms)
{
  const unsigned clamped = ms < kFlashMinMs ? kFlashMinMs : ms > kFlashMaxMs ? kFlashMaxMs : ms;
  return unsigned(flashTimerTicksForMs(clamped)) * kTimerStepMs;
}

// Clamp at the ABI width so oversized arguments cannot wrap to OFF or to the default timeout.
constexpr unsigned boundedRequest(uint64_t value, unsigned limit)
{
  return value > limit ? limit : unsigned(value);
}

struct StepResult {
  bool ok = true;
  unsigned writes = 0, readbacks = 0, refused = 0;
  uint8_t failedReg = 0, failedWant = 0, failedGot = 0;
  const char *why = nullptr;   // the first failure
};

class Controller {
 public:
  Controller() = default;
  explicit Controller(const Bus &bus) { setBus(bus); }
  void setBus(const Bus &bus) { bus_ = bus; }

  // The survey's bytes as the last known values (a masked write whose read fails merges into these, so off() still writes).
  void seed(const Survey &s)
  {
    for (unsigned i = 0; i < 256; ++i)
      if (s.valid[i]) remember(uint8_t(i), s.reg[i]);
  }

  // A masked write: read (unless the mask is the whole byte), merge, write and compare the read-back.
  bool put(StepResult &r, uint8_t reg, uint8_t mask, uint8_t value)
  {
    return putMasked(r, reg, mask, value, false);
  }

 private:
  bool putMasked(StepResult &r, uint8_t reg, uint8_t mask, uint8_t value, bool emergencyOff)
  {
    if (!writable(reg, mask) || (value & ~mask) || !bus_.write || !authorized(reg, mask)) {
      ++r.refused;
      return fail(r, reg, value, 0, "a write outside the allowlist was refused");
    }
    uint8_t old = 0;
    if (mask != 0xff) {
      if (bus_.read(bus_.ctx, reg, &old, 1)) remember(reg, old);
      else if (emergencyOff && known_[reg]) old = cache_[reg];
      else return fail(r, reg, value, 0, "the read before a masked write failed");
    }
    const uint8_t next = uint8_t((old & ~mask) | value);
    if (!bus_.write(bus_.ctx, reg, next)) return fail(r, reg, value, 0, "the SPMI write failed (status error or timeout)");
    ++r.writes;
    remember(reg, next);
    uint8_t back = 0;
    if (!bus_.read(bus_.ctx, reg, &back, 1)) return fail(r, reg, value, 0, "the read-back failed");
    ++r.readbacks;
    remember(reg, back);
    if ((back & mask) != value) return fail(r, reg, value, uint8_t(back & mask), "the read-back differs from the value written");
    return true;
  }

 public:
  // Torch on at itarget over the channels of mask (one bit a channel, the wired pair only), with Linux's torch settings:
  // software strobe, 5 mA steps, no safety timer, the clamp set for maxMa. Stops at the first failure; the caller runs off().
  StepResult on(uint8_t itarget, uint8_t clamp, uint8_t mask = kSm8750ChannelMask)
  {
    StepResult r;
    if (!allowChannels(r, mask)) return r;
    if (!channelsAvailable(r, mask)) return r;
    constexpr uint8_t maxItarget = clampForMa(kHardMaxMa);
    if (clamp > maxItarget) clamp = maxItarget;
    if (itarget > clamp) itarget = clamp;
    bool ok = put(r, kRegChanEn, mask, 0) && put(r, kRegModuleEn, kModuleEnBit, 0);
    for (unsigned ch = 0; ok && ch < kChannels4ch; ++ch)
      if (mask & (1u << ch)) ok = put(r, uint8_t(kRegStrobe0 + ch), kStrobeMask, kStrobeSoftwareLevelHigh);
    ok = ok && put(r, kRegTorchClamp, kClampMask, clamp);
    for (unsigned ch = 0; ok && ch < kChannels4ch; ++ch)
      if (mask & (1u << ch)) ok = put(r, uint8_t(kRegItarget0 + ch), kItargetMask, itarget);
    ok = ok && put(r, kRegIres, mask, mask);
    for (unsigned ch = 0; ok && ch < kChannels4ch; ++ch)
      if (mask & (1u << ch)) ok = put(r, uint8_t(kRegTimer0 + ch), 0xff, 0);
    ok = ok && put(r, kRegModuleEn, kModuleEnBit, kModuleEnBit) && put(r, kRegChanEn, mask, mask);
    return r;
  }

  // Hardware-timed photo flash pulse over the wired pair: 12.5 mA/ch steps (IRESOLUTION clear) and
  // PM8550's per-channel safety timer enabled (10..300 ms). Caller must still run off() afterwards.
  StepResult flashPulse(uint8_t itarget, uint8_t timerTicks, uint8_t mask = kSm8750ChannelMask)
  {
    StepResult r;
    if (!allowChannels(r, mask)) return r;
    if (!channelsAvailable(r, mask)) return r;
    constexpr uint8_t maxItarget = flashItargetForMa(kFlashHardMaxMa);
    if (!timerTicks || timerTicks > kFlashMaxTimerTicks) {
      ++r.refused;
      fail(r, kRegTimer0, timerTicks, 0, "the flash safety timer is outside the 10..300 ms limit");
      return r;
    }
    if (itarget > maxItarget) itarget = maxItarget;
    bool ok = put(r, kRegChanEn, mask, 0) && put(r, kRegModuleEn, kModuleEnBit, 0);
    for (unsigned ch = 0; ok && ch < kChannels4ch; ++ch)
      if (mask & (1u << ch)) ok = put(r, uint8_t(kRegStrobe0 + ch), kStrobeMask, kStrobeSoftwareLevelHigh);
    ok = ok && put(r, kRegIres, mask, 0);
    for (unsigned ch = 0; ok && ch < kChannels4ch; ++ch)
      if (mask & (1u << ch)) ok = put(r, uint8_t(kRegItarget0 + ch), kItargetMask, itarget);
    const uint8_t timerReg = uint8_t(kTimerEnable | (timerTicks & kTimerValueMask));
    for (unsigned ch = 0; ok && ch < kChannels4ch; ++ch)
      if (mask & (1u << ch)) ok = put(r, uint8_t(kRegTimer0 + ch), 0xff, timerReg);
    ok = ok && put(r, kRegModuleEn, kModuleEnBit, kModuleEnBit) && put(r, kRegChanEn, mask, mask);
    return r;
  }

  // Torch/flash off: channels, module, safety timers, current to the lowest step. Every step is tried even after a failure.
  StepResult off(uint8_t mask = kSm8750ChannelMask)
  {
    StepResult r;
    if (!allowChannels(r, mask)) return r;
    putMasked(r, kRegChanEn, mask, 0, true);
    putMasked(r, kRegModuleEn, kModuleEnBit, 0, true);
    for (unsigned ch = 0; ch < kChannels4ch; ++ch)
      if (mask & (1u << ch)) putMasked(r, uint8_t(kRegTimer0 + ch), 0xff, 0, true);
    for (unsigned ch = 0; ch < kChannels4ch; ++ch)
      if (mask & (1u << ch)) putMasked(r, uint8_t(kRegItarget0 + ch), kItargetMask, 0, true);
    return r;
  }

  // The live state while on: the three status bytes, the real-time fault byte, the enables, over the observer channel.
  struct Live {
    bool ok = false;
    bool statusOk = false, rtOk = false, moduleOk = false, channelsOk = false;
    uint8_t status1 = 0, status2 = 0, status3 = 0, rt = 0, moduleEn = 0, chanEn = 0;
    bool lit(uint8_t mask) const { return (moduleEn & kModuleEnBit) && (chanEn & 0x0f) == mask; }
  };
  Live live() const
  {
    Live l;
    uint8_t st[4] = {};   // 0x06..0x09: STATUS1, STATUS2, (0x08), STATUS3
    l.statusOk = bus_.read(bus_.ctx, kRegStatus1, st, 4);
    l.rtOk = bus_.read(bus_.ctx, kRegIntRtSts, &l.rt, 1);
    l.moduleOk = bus_.read(bus_.ctx, kRegModuleEn, &l.moduleEn, 1);
    l.channelsOk = bus_.read(bus_.ctx, kRegChanEn, &l.chanEn, 1);
    l.ok = l.statusOk && l.rtOk && l.moduleOk && l.channelsOk;
    l.status1 = st[0];
    l.status2 = st[1];
    l.status3 = st[3];
    return l;
  }

 private:
  bool authorized(uint8_t reg, uint8_t mask) const
  {
    if (reg == kRegChanEn || reg == kRegIres) return (mask & ~channels_) == 0;
    constexpr uint8_t bases[] = {kRegTimer0, kRegItarget0, kRegStrobe0};
    for (const uint8_t base : bases) {
      if (reg >= base && reg < base + kChannels4ch) return channels_ & (1u << (reg - base));
    }
    return true;
  }

  bool allowChannels(StepResult &r, uint8_t mask) const
  {
    if (mask == channels_) return true;
    ++r.refused;
    return fail(r, kRegChanEn, mask, 0, "the channel mask is outside the authorized set");
  }

  bool channelsAvailable(StepResult &r, uint8_t mask)
  {
    uint8_t enabled = 0;
    if (!bus_.read(bus_.ctx, kRegChanEn, &enabled, 1))
      return fail(r, kRegChanEn, 0, 0, "the channel enables could not be read before activation");
    const uint8_t unexpected = enabled & 0x0f & ~mask;
    if (unexpected)
      return fail(r, kRegChanEn, 0, unexpected, "a channel outside the requested set is already enabled");
    return true;
  }

  void remember(uint8_t reg, uint8_t value)
  {
    cache_[reg] = value;
    known_[reg] = true;
  }
  static bool fail(StepResult &r, uint8_t reg, uint8_t want, uint8_t got, const char *why)
  {
    if (r.ok) {
      r.ok = false;
      r.failedReg = reg;
      r.failedWant = want;
      r.failedGot = got;
      r.why = why;
    }
    return false;
  }
  Bus bus_;
  static constexpr uint8_t channels_ = kSm8750ChannelMask;
  uint8_t cache_[256] = {};
  bool known_[256] = {};
};

// ----------------------------------------------------------------------------------------------------------- the guard
enum class Reason : uint8_t {
  none, user, timeout, bootFoundOn, pmicThermal, pmicCurrent, pmicVoltage, shortCircuit, openCircuit, statusUnreadable, lostState, writeFailed,
  sleep, shutdown, flashDone, flashCooldown, flashActive
};
inline const char *reasonName(Reason r)
{
  switch (r) {
    case Reason::none: return "none";
    case Reason::user: return "asked";
    case Reason::timeout: return "the time limit";
    case Reason::bootFoundOn: return "found on when the driver started";
    case Reason::pmicThermal: return "the module's over-temperature bits";
    case Reason::pmicCurrent: return "the module's current-limit bits";
    case Reason::pmicVoltage: return "the module's low-supply bit";
    case Reason::shortCircuit: return "a channel's short-circuit bit";
    case Reason::openCircuit: return "an open circuit on a wired channel";
    case Reason::statusUnreadable: return "the status could not be read";
    case Reason::lostState: return "the module or channel enables differ from the requested state";
    case Reason::writeFailed: return "a write or its read-back failed";
    case Reason::sleep: return "system sleep";
    case Reason::shutdown: return "shutdown or restart";
    case Reason::flashDone: return "the flash pulse completed";
    case Reason::flashCooldown: return "the flash cooldown has not elapsed";
    case Reason::flashActive: return "a flash pulse is already active";
  }
  return "?";
}

inline Reason supplyFault(uint8_t status2)
{
  if (status2 & kSts2Thermal) return Reason::pmicThermal;
  if (status2 & kSts2Current) return Reason::pmicCurrent;
  if (status2 & kSts2Voltage) return Reason::pmicVoltage;
  return Reason::none;
}

inline Reason electricalFault(const Controller::Live &l, uint8_t mask)
{
  if (!l.statusOk) return Reason::statusUnreadable;
  const Faults f = decodeFaults(l.status1, l.status2, l.status3, mask);
  if (f.shortCircuit) return Reason::shortCircuit;
  if (f.open) return Reason::openCircuit;
  return supplyFault(l.status2);
}

inline Reason judge(const Controller::Live &l, unsigned &unreadable, uint8_t mask = kSm8750ChannelMask)
{
  if (l.statusOk) {
    const Reason fault = electricalFault(l, mask);
    if (fault != Reason::none) return fault;
  }
  // STATUS3 timer expiry is diagnostic. Either enable read can establish lost state.
  if ((l.moduleOk && !(l.moduleEn & kModuleEnBit)) || (l.channelsOk && (l.chanEn & 0x0f) != mask))
    return Reason::lostState;
  if (!l.ok) return ++unreadable >= 2 ? Reason::statusUnreadable : Reason::none;
  unreadable = 0;
  return Reason::none;
}

// ------------------------------------------------------------------------------------------------- the torch's state
// One owner (the kext's thread, under its lock) calls these. ma 0 = off.
class Torch {
 public:
  Torch() = default;
  explicit Torch(const Bus &bus) { configure(bus); }
  void configure(const Bus &bus) { ctl_.setBus(bus); }

  struct Outcome {
    bool lit = false;           // the torch is on after this
    unsigned ma = 0;
    Reason reason = Reason::none;   // why it is off (or why an on was refused)
    StepResult steps;           // the writes of this action
    bool cleanedUp = false;
    StepResult cleanup;         // explicit off after a failed activation
    bool sampled = false;
    Controller::Live live;      // the last sample taken before any cleanup
  };

  Outcome checkBootState(uint64_t nowMs, const Survey &s)
  {
    ctl_.seed(s);
    if (!s.moduleEn() && !s.chanEn()) return {};
    if (operational()) return turnOff(nowMs, Reason::bootFoundOn);
    // Startup may finish surveying while the power callback has control blocked.
    mask_ = kSm8750ChannelMask;
    lastReason_ = Reason::bootFoundOn;
    return {};
  }

  // On at ma (clamped) for seconds (0 selects the maximum), or off when ma is 0.
  Outcome request(uint64_t nowMs, unsigned ma, unsigned seconds, Reason offReason = Reason::user)
  {
    if (!ma) return turnOff(nowMs, offReason);
    Outcome o;
    Reason refused = Reason::none;
    if (powerBlock_ != Reason::none) refused = powerBlock_;
    else if (flash_) refused = Reason::flashActive;
    else if (needsOff()) {
      // A stream of ON requests must not starve the OFF retry.
      o = poll(nowMs);
      refused = Reason::writeFailed;
    }
    if (refused != Reason::none) {
      o.reason = refused;
      o.lit = lit_;
      o.ma = ma_;
      return o;
    }
    if (lit_ && nowMs >= deadlineMs_) return turnOff(nowMs, Reason::timeout);
    o.live = ctl_.live();
    o.sampled = true;
    Reason fault = electricalFault(o.live, kSm8750ChannelMask);
    if (fault == Reason::none && !o.live.ok) fault = Reason::statusUnreadable;
    const bool idle = !(o.live.moduleEn & kModuleEnBit) && !(o.live.chanEn & 0x0f);
    if (fault == Reason::none && !(lit_ ? o.live.lit(mask_) : idle)) fault = Reason::lostState;
    if (fault != Reason::none) {
      if (lit_) return turnOff(nowMs, fault);
      o.reason = lastReason_ = fault;
      return o;
    }
    const uint64_t until = nowMs + uint64_t(seconds && seconds < kMaxSeconds ? seconds : kMaxSeconds) * 1000;
    const uint8_t itarget = itargetForMa(clampMa(ma, kHardMaxMa));
    mask_ = kSm8750ChannelMask;
    o.steps = ctl_.on(itarget, clampForMa(kHardMaxMa));
    unsigned unreadable = 0;
    Reason bad = Reason::writeFailed;
    if (o.steps.ok) {
      o.live = ctl_.live();
      o.sampled = true;
      bad = judge(o.live, unreadable);
      if (bad == Reason::none && !o.live.ok) bad = Reason::statusUnreadable;
    }
    if (bad != Reason::none) {
      o.cleanup = turnOff(nowMs, bad).steps;
      o.cleanedUp = true;
      o.reason = bad;
      return o;
    }
    if (!lit_ || until < deadlineMs_) deadlineMs_ = until;
    lit_ = true;
    flash_ = false;
    ma_ = maForItarget(itarget);
    itarget_ = itarget;
    unreadable_ = 0;
    o.lit = true;
    o.ma = ma_;
    return o;
  }

  // Hardware-timed photo flash pulse (25..400 mA total, 10..300 ms). Enforces cooldown and never stays on continuously.
  Outcome flash(uint64_t nowMs, unsigned ma, unsigned ms)
  {
    Outcome o;
    Reason refused = Reason::none;
    if (powerBlock_ != Reason::none) refused = powerBlock_;
    else if (flash_) refused = Reason::flashActive;
    else if (needsOff()) {
      o = poll(nowMs);
      refused = Reason::writeFailed;
    } else if (cooldownUntilMs_ && nowMs < cooldownUntilMs_) {
      refused = Reason::flashCooldown;
    }
    if (refused != Reason::none) {
      o.reason = refused;
      o.lit = lit_;
      o.ma = ma_;
      return o;
    }
    if (lit_ && nowMs >= deadlineMs_) return turnOff(nowMs, Reason::timeout);
    o.live = ctl_.live();
    o.sampled = true;
    Reason fault = electricalFault(o.live, kSm8750ChannelMask);
    if (fault == Reason::none && !o.live.ok) fault = Reason::statusUnreadable;
    const bool idle = !(o.live.moduleEn & kModuleEnBit) && !(o.live.chanEn & 0x0f);
    if (fault == Reason::none && !(lit_ ? o.live.lit(mask_) : idle)) fault = Reason::lostState;
    if (fault != Reason::none) {
      if (lit_) return turnOff(nowMs, fault);
      o.reason = lastReason_ = fault;
      return o;
    }
    const unsigned actualMs = clampFlashMs(ms);
    const uint8_t ticks = flashTimerTicksForMs(actualMs);
    const uint8_t itarget = flashItargetForMa(clampFlashMa(ma));
    mask_ = kSm8750ChannelMask;
    o.steps = ctl_.flashPulse(itarget, ticks, mask_);
    if (!o.steps.ok) {
      o.cleanup = turnOff(nowMs, Reason::writeFailed).steps;
      o.cleanedUp = true;
      o.reason = Reason::writeFailed;
      return o;
    }
    o.live = ctl_.live();
    o.sampled = true;
    Reason bad = electricalFault(o.live, mask_);
    if (bad == Reason::none && !o.live.ok) bad = Reason::statusUnreadable;
    if (bad != Reason::none) {
      o.cleanup = turnOff(nowMs, bad).steps;
      o.cleanedUp = true;
      o.reason = bad;
      return o;
    }
    cooldownUntilMs_ = nowMs + actualMs + kFlashCooldownMs;
    // A very short pulse (e.g. 10 ms) may already have been extinguished by the PMIC hardware timer before readback.
    const Faults fl = decodeFaults(o.live.status1, o.live.status2, o.live.status3, mask_);
    if (!o.live.lit(mask_)) {
      const Reason doneWhy = fl.timeout ? Reason::flashDone : Reason::lostState;
      o.cleanup = turnOff(nowMs, doneWhy).steps;
      o.cleanedUp = true;
      o.reason = doneWhy;
      return o;
    }
    deadlineMs_ = nowMs + actualMs;
    lit_ = true;
    flash_ = true;
    ma_ = flashMaForItarget(itarget);
    itarget_ = itarget;
    flashMs_ = actualMs;
    unreadable_ = 0;
    o.lit = true;
    o.ma = ma_;
    return o;
  }

  // Check the time limit and the module's state.
  Outcome poll(uint64_t nowMs)
  {
    Outcome o;
    if (powerBlock_ != Reason::none || !mask_) return o;
    if (!lit_) return turnOff(nowMs, lastReason_);
    if (nowMs >= deadlineMs_) {
      if (flash_) {
        o.live = ctl_.live();
        o.sampled = true;
        const Reason fault = o.live.statusOk ? electricalFault(o.live, mask_) : Reason::none;
        o.reason = fault != Reason::none ? fault : Reason::flashDone;
      } else {
        o.reason = Reason::timeout;
      }
      o.steps = turnOff(nowMs, o.reason).steps;
      return o;
    }
    o.live = ctl_.live();
    o.sampled = true;
    if (flash_) {
      const Reason fault = o.live.statusOk ? electricalFault(o.live, mask_) : Reason::none;
      if (fault != Reason::none) {
        o.steps = turnOff(nowMs, fault).steps;
        o.reason = fault;
        return o;
      }
      const Faults fl = o.live.statusOk ? decodeFaults(o.live.status1, o.live.status2, o.live.status3, mask_) : Faults{};
      if (fl.timeout || (o.live.moduleOk && !(o.live.moduleEn & kModuleEnBit)) ||
          (o.live.channelsOk && (o.live.chanEn & 0x0f) != mask_)) {
        const Reason doneWhy = fl.timeout ? Reason::flashDone : Reason::lostState;
        o.steps = turnOff(nowMs, doneWhy).steps;
        o.reason = doneWhy;
        return o;
      }
      if (!o.live.ok && ++unreadable_ >= 2) {
        o.steps = turnOff(nowMs, Reason::statusUnreadable).steps;
        o.reason = Reason::statusUnreadable;
        return o;
      }
      if (o.live.ok) unreadable_ = 0;
      o.lit = true;
      o.ma = ma_;
      return o;
    }
    const Reason bad = judge(o.live, unreadable_, mask_);
    if (bad != Reason::none) {
      o.steps = turnOff(nowMs, bad).steps;
      o.reason = bad;
      return o;
    }
    o.lit = true;
    o.ma = ma_;
    return o;
  }

  Outcome turnOff(uint64_t, Reason why)
  {
    Outcome o;
    if (!mask_) mask_ = kSm8750ChannelMask;
    o.steps = ctl_.off(mask_);
    if (!o.steps.ok) {
      const StepResult first = o.steps;
      o.steps = ctl_.off(mask_);
      o.steps.writes += first.writes;
      o.steps.readbacks += first.readbacks;
    }
    if (o.steps.ok) mask_ = 0;
    lit_ = false;
    flash_ = false;
    ma_ = 0;
    flashMs_ = 0;
    lastReason_ = why == Reason::user && !o.steps.ok ? Reason::writeFailed : why;
    o.reason = lastReason_;
    return o;
  }

  // Called under the same lock as the request path.
  Outcome quiesce(uint64_t nowMs, Reason why)
  {
    if (powerBlock_ != Reason::shutdown) powerBlock_ = why;
    return mask_ ? turnOff(nowMs, powerBlock_) : Outcome();
  }
  void resume() { if (powerBlock_ == Reason::sleep) powerBlock_ = Reason::none; }
  bool operational() const { return powerBlock_ == Reason::none; }
  bool needsOff() const { return mask_ && !lit_; }
  bool lit() const { return lit_; }
  bool flashActive() const { return lit_ && flash_; }
  unsigned ma() const { return lit_ ? ma_ : 0; }
  uint8_t itarget() const { return itarget_; }
  Reason lastReason() const { return lastReason_; }
  uint64_t deadlineMs() const { return deadlineMs_; }
  uint64_t cooldownUntilMs() const { return cooldownUntilMs_; }
  Controller &controller() { return ctl_; }

  // One line for the sm8750-torch-state property and the log.
  void describe(uint64_t nowMs, char *out, unsigned size) const
  {
    if (lit_ && flash_) {
      const uint64_t left = deadlineMs_ > nowMs ? (deadlineMs_ - nowMs) : 0;
      snprintf(out, size, "flash %u mA (%u x %u.%u mA, itarget %u, hw-timer %u ms), off in %llu ms", ma_, kSm8750Channels,
               (ma_ * 10 / kSm8750Channels) / 10, (ma_ * 10 / kSm8750Channels) % 10, itarget_, flashMs_, (unsigned long long)left);
    } else if (lit_) {
      const uint64_t left = deadlineMs_ > nowMs ? (deadlineMs_ - nowMs + 999) / 1000 : 0;
      snprintf(out, size, "on %u mA (%u x %u mA, itarget %u), off in %llu s", ma_, kSm8750Channels, ma_ / kSm8750Channels, itarget_, (unsigned long long)left);
    } else if (needsOff()) {
      snprintf(out, size, "off unconfirmed (%s)", reasonName(lastReason_));
    } else if (lastReason_ == Reason::none) {
      snprintf(out, size, "off");
    } else {
      snprintf(out, size, "off (%s)", reasonName(lastReason_));
    }
  }

 private:
  Controller ctl_;
  bool lit_ = false, flash_ = false;
  unsigned ma_ = 0, flashMs_ = 0, unreadable_ = 0;
  uint8_t itarget_ = 0, mask_ = 0;
  uint64_t deadlineMs_ = 0, cooldownUntilMs_ = 0;
  Reason lastReason_ = Reason::none, powerBlock_ = Reason::none;
};

}  // namespace sm8750torch
#endif
