// SPDX-License-Identifier: BSD-2-Clause-Patent
// What the port, the client and the system ask of the external display, made so: power, link, stream and scanout come up in that
// order and go down in the reverse one, after the client let go of the display. One thread; no allocation.
#pragma once
#include <Sm8750DpClient.h>
#include <Sm8750UsbcPort.h>
#include "DpOutput.h"
#include "DpSource.h"

namespace sm8750dp {

constexpr DpLink kTestLink{kDpHbr3Khz, 2};

struct DpDemand {
  Sm8750PortDisplay port{};
  bool client = false;     // one to show the display to
  bool confirm = false;
  uint64_t token = 0;
  bool on = true;          // the client's display does not sleep
  Sm8750DpuTiming mode{};  // the one it chose

  void testPlug(bool high)
  {
    port.plugs += high && !port.hpd;
    port.hpd = high;
    port.lanes = kTestLink.lanes;
  }
};

// CVT reduced blanking, as the monitors that have these sizes send them.
constexpr DpExternalTiming kTest1440p60{{2720, 2560, 32, 80, 48, true}, {1481, 1440, 5, 33, 3, false}, 241500000, 3928919};
constexpr DpExternalTiming kTest2160p60{{4000, 3840, 32, 80, 48, true}, {2222, 2160, 5, 54, 3, false}, 533250000, 3931939};

// Host supplies DpSource's Hw and
//   hold()                                        the display subsystem's power; false: not yet, another pass comes for it
//   scanout(Sm8750DpuOutputOp, timing or null, compression)   the DPU's start, stop and release; false: it did not
//   power(on)                                     the controller's
//   plugged(display), unplugged()                 the client
//   sound(Sm8750DpSound, display), soundAsked()   the client of its sound
template <class Host>
class DpRuntime {
 public:
  explicit DpRuntime(Host &host) : host_(host), source_(host) {}
  DpRuntime(const DpRuntime &) = delete;
  DpRuntime &operator=(const DpRuntime &) = delete;

  const DpExternalTiming *test = nullptr;   // initial timing on the test link

  DpHotplugStatus status() const { return status_; }
  DpLink link() const { return test ? kTestLink : hotplug_.link(); }
  const DpSource<Host> &source() const { return source_; }
  const Sm8750DpDisplay &display() const { return shown_; }
  Sm8750DpSound sound() const { return sound_; }
  // A new client knows no display.
  void clientChanged() { announced_ = failed_ = false; }
  bool quarantined() const { return stoppedLate_; }
  void soundClientChanged() { sound_ = kSm8750DpSoundNone; }

  void reconcile(const DpDemand &demand)
  {
    confirm_ = demand.confirm;
    attempted_ = false;
    if (demand.mode != request_ || token_ != demand.token) restoring_ = false;
    token_ = demand.token;
    const auto &port = demand.port;
    source_.beginPass();
    // A retry belongs to the old stream. Finish it before accepting any
    // new demand, even when unplug and replug coalesced into one pass.
    const bool changed = !port.hpd || port.plugs != plugs_ || port.orientation != orientation_ || port.lanes != lanes_;
    if (changed) {
      if (confirm_) host_.invalidate();
      live_ = {};
      restoring_ = false;
      // The client may recycle the scanout buffer as soon as it hears of unplug.
      // Silence audio on the live clock, then wait for the old stream to drain.
      soundIs(kSm8750DpSoundNone);
      withdrawing_ = true;
    }
    if ((closing_ || changed) && !down()) return;
    bool on = demand.on;
    Sm8750DpuTiming mode = restoring_ ? live_ : demand.mode;
    if (changed) {
      status_ = DpHotplugStatus::Disconnected;
      failed_ = false;
      valid_ = slices_ = 0;
      on = true;
      mode = {};
    }
    if (port.plugs != plugs_) source_.newSink();
    plugs_ = port.plugs;
    orientation_ = port.orientation;
    lanes_ = port.lanes;
    const bool irq = port.irqs != irqs_;
    irqs_ = port.irqs;
    if (irq || demand.mode != request_) {
      failed_ = false;
      valid_ = slices_ = 0;
    }
    request_ = demand.mode;
    if (!port.hpd) return;
    if (!on || !demand.client || !port.awake) {
      if (!down()) return;
      if (confirm_ && announced_ && host_.owns() && (!resting_ || token_ || dirty_)) {
        for (unsigned i = 0; i < shown_.count; ++i)
          if (shown_.modes[i].timing == mode) shown_.current = i;
        resting_ = true;
        dirty_ = !host_.commit(shown_, kSm8750DpResting);
        restoring_ = false;
      }
      valid_ = slices_ = 0;
      failed_ = false;
      return;
    }
    if (confirm_ && !host_.owns()) return;
    if (scanning_ && host_.scanout(kSm8750DpuOutputQuarantined, nullptr)) {
      // A live map failed after Start. Drain it like a mode replacement,
      // keeping the same client and requested timing across the restart.
      if (!down()) return;
    }
    if (test) {
      // Keep HBR3 for both timings. A lower link would drop 4K from the mode list.
      const auto *next = announced_ && mode.width ? testMode_ : test;
      if (mode == dpuTiming(kTest1440p60)) next = &kTest1440p60;
      if (mode == dpuTiming(kTest2160p60)) next = &kTest2160p60;
      // Reopen the PHY after draining. No physical AUX transfer will do it.
      if (next != testMode_ && !down()) return;
      testMode_ = next;
    }
    if (!up_) {
      if (failed_) return;
      if (!host_.hold()) {
        if (!confirm_) withdraw();
        return;
      }
      up_ = true;
      if (!(powered_ = host_.power(true)) || !source_.open(lanes_, orientation_ == 1)) {
        status_ = DpHotplugStatus::TrainFailed;
        return failed();
      }
      probing_ = !test;
      probes_ = 0;
    }
    if (probing_) {
      if (!probe()) {
        if (host_.wanted() && probes_++ < kCapsTries) {
          host_.retry(kCapsRetryMs);
          return;
        }
        status_ = DpHotplugStatus::TrainFailed;
        slices_ = kCapsTries;
        return failed();
      }
      probing_ = false;
    }
    const bool restarting = status_ != DpHotplugStatus::Active;
    if (test) {
      if (status_ != DpHotplugStatus::Active) status_ = testStream() ? DpHotplugStatus::Active : DpHotplugStatus::StreamFailed;
    } else {
      status_ = hotplug_.hpd(*this, true, irq, lanes_, mode);
      if (status_ == DpHotplugStatus::Active && mode.width && !(confirm_ && restarting)) {
        const auto &m = hotplug_.modes();
        for (size_t i = 0; i < m.count; ++i) {
          if (dpuTiming(m.modes[i]) != mode) continue;
          status_ = hotplug_.selectMode(*this, i);
          break;
        }
      }
    }
    if (confirm_ && restarting && announced_ && !test && status_ == DpHotplugStatus::Active &&
        mode.width && dpuTiming(hotplug_.modes().modes[hotplug_.mode()]) != mode && mode != live_) {
      status_ = DpHotplugStatus::StreamFailed;
    }
    if (!host_.wanted()) { valid_ = 0; down(); return; }
    if (confirm_ && announced_ && status_ != DpHotplugStatus::Active &&
        (source_.yielded() || stoppedLate_ || source_.pendingRail() || !host_.owns() ||
         (!restoring_ && live_.width && mode != live_ && restarting))) {
      if (source_.yielded() && ++slices_ > kCapsTries) return failed();
      if (!source_.yielded() && host_.owns() && (attempted_ || restarting)) restoring_ = true;
      if (stoppedLate_ || source_.pendingRail()) {
        closing_ = true;
        if (stoppedLate_) retryStop();
        else host_.retry(50);
      } else if (down()) host_.retry(1);
      return;
    }
    if (status_ == DpHotplugStatus::Active) {
      restoring_ = false;
      valid_ = slices_ = 0;
      announce();
      if (!shown_.audio) return;
      const bool asked = host_.soundAsked();
      asked ? source_.audioOn() : source_.audioOff();
      return soundIs(asked ? kSm8750DpSoundOn : kSm8750DpSoundReady);
    }
    failed();
  }

  // What DpHotplug asks.
  DpAuxStatus auxRead(uint32_t address, uint8_t *bytes, size_t size) { return stoppedLate_ ? DpAuxStatus::IoError : source_.auxRead(address, bytes, size); }
  DpAuxStatus auxWrite(uint32_t address, const uint8_t *bytes, size_t size) { return source_.auxWrite(address, bytes, size); }
  DpAuxStatus readEdid(size_t offset, uint8_t *bytes, size_t size)
  {
    // Preserve only completed chunks across a budget yield on this plug.
    if (offset + size > sizeof partial_) return DpAuxStatus::IoError;
    if (offset + size > valid_) {
      const auto result = source_.readEdid(offset, partial_ + offset, size);
      if (result != DpAuxStatus::Ack) return result;
      valid_ = offset + size;
    }
    for (size_t i = 0; i < size; ++i) bytes[i] = partial_[offset + i];
    return DpAuxStatus::Ack;
  }
  bool setPhy(uint32_t rateKhz, unsigned lanes, bool enhanced, unsigned swing, unsigned preemphasis)
  {
    return source_.setPhy(rateKhz, lanes, enhanced, swing, preemphasis);
  }
  void setPattern(DpTrainingPattern pattern) { source_.setPattern(pattern); }
  void delayUs(unsigned us) { source_.delayUs(us); }
  bool wanted() { return host_.wanted(); }
  bool confirming() const { return confirm_; }
  void restoring() { restoring_ = true; }
  bool canTrain() { return !stoppedLate_ && host_.wanted() && (!confirm_ || (!source_.pendingRail() && host_.owns())); }
  bool compress(const Sm8750DpuDscConfig &dsc) { return source_.compress(dsc); }
  bool startStream(DpLink link, const DpExternalTiming &timing)
  {
    const Sm8750DpuTiming scanned = dpuTiming(timing);
    if (!canTrain() || !source_.videoOn(link, timing)) return false;
    // Start may fail after CTL was armed. Require an idle acknowledgement
    // for every attempted start, including one that returned an error.
    if (!canTrain()) return false;
    attempted_ = scanning_ = true;
    return black_ = host_.scanout(kSm8750DpuOutputStart, &scanned, source_.dsc());
  }
  // msm's order: the sound stopped while the link still takes it, the sink told, the DPU stopped at a frame's end, then the clocks it ran on.
  void teardown()
  {
    if (stoppedLate_) return;
    if (confirm_ && scanning_ && announced_ && !frozen_) {
      host_.quiesce();
      frozen_ = true;
    }
    if (sound_ > kSm8750DpSoundSilent) soundIs(kSm8750DpSoundSilent);
    source_.audioOff();
    source_.videoIdle();
    if (scanning_ && !host_.scanout(kSm8750DpuOutputStop, nullptr)) {
      stoppedLate_ = true;
      return;
    }
    scanning_ = false;
    source_.linkOff();
  }

 private:
  const DpExternalTiming *testMode_ = nullptr;
  static constexpr unsigned kCapsTries = 15, kCapsRetryMs = 150;   // dp_display.c DP_SINK_CAPS_RETRIES, _DELAY_MS
  static constexpr uint32_t kSetPower = 0x600;

  Host &host_;
  DpSource<Host> source_;
  DpHotplug hotplug_;
  DpHotplugStatus status_ = DpHotplugStatus::Disconnected;
  Sm8750DpDisplay shown_{};
  uint32_t plugs_ = 0, irqs_ = 0;
  uint8_t orientation_ = 0, lanes_ = 0;
  bool withdrawing_ = false;
  bool up_ = false, failed_ = false, scanning_ = false, announced_ = false;
  bool black_ = false;   // started, and the client does not know yet
  Sm8750DpSound sound_ = kSm8750DpSoundNone;   // as its client knows it

  bool probing_ = false, powered_ = false, closing_ = false, stoppedLate_ = false;
  unsigned probes_ = 0, slices_ = 0, stopRetries_ = 0;
  Sm8750DpuTiming request_{}, live_{};
  uint64_t token_ = 0;
  bool attempted_ = false, confirm_ = false, resting_ = false, restoring_ = false, frozen_ = false, dirty_ = false;
  uint8_t partial_[kEdidMaxBytes]{};
  size_t valid_ = 0;

  // One bounded burst per pass. Leave the 150 ms retry delay to the port
  // owner so the UCSI mailbox and host loan can run in the meantime.
  bool probe()
  {
    uint8_t revision = 0, power = 0;
    if (source_.auxRead(0, &revision, 1) != DpAuxStatus::Ack || !revision) return false;
    if (revision >= 0x11 && source_.auxRead(kSetPower, &power, 1) == DpAuxStatus::Ack) {
      power = uint8_t((power & ~7u) | 1);
      for (unsigned i = 0; i < 3; ++i) {
        const DpAuxStatus woke = source_.auxWrite(kSetPower, &power, 1);
        host_.sleepMs(1);
        if (woke == DpAuxStatus::Ack) break;
      }
    }
    return true;
  }

  void retryStop()
  {
    // One attempt per pass. After 6.35 s leave the pins intact until
    // another port event (including suspend, unplug or resume).
    if (stopRetries_ < 7) host_.retry(50u << stopRetries_++);
  }

  void failed()
  {
    soundIs(kSm8750DpSoundNone);
    withdrawing_ = true;
    const bool resume = host_.wanted() && source_.yielded() && slices_++ < kCapsTries;
    failed_ = host_.wanted() && !resume && !stoppedLate_;
    if (resume) host_.retry(1);
    else valid_ = 0;
    // Never retry a failed stop or rail transaction in the same pass.
    if (stoppedLate_ || source_.pendingRail()) {
      closing_ = true;
      if (stoppedLate_) retryStop();
      else host_.retry(50);
      return;
    }
    down();
  }

  bool down()
  {
    if (!up_) {
      if (withdrawing_) withdraw();
      return true;
    }
    const bool retry = closing_;
    closing_ = true;
    if (!test) hotplug_.hpd(*this, false, false, 0);
    else if (!retry) teardown();
    if (retry && stoppedLate_) {
      stoppedLate_ = false;
      teardown();
    }
    if (stoppedLate_) {
      retryStop();
      return false;
    }
    stopRetries_ = 0;
    if (source_.pendingRail() && (!retry || !source_.retryRail())) {
      host_.retry(50);
      return false;
    }
    source_.close();
    if (powered_ && !host_.power(false)) {
      host_.retry(50);
      return false;
    }
    powered_ = false;
    if (!host_.scanout(kSm8750DpuOutputRelease, nullptr)) {
      host_.retry(50);
      return false;
    }
    up_ = closing_ = false;
    if (withdrawing_) withdraw();
    if (status_ == DpHotplugStatus::Active) status_ = DpHotplugStatus::Disconnected;
    return true;
  }

  bool testStream()
  {
    constexpr uint32_t rates[] = {kDpRbrKhz, kDpHbrKhz, kDpHbr2Khz, kDpHbr3Khz};
    bool locks = true;   // the PLL, at every rate
    for (const uint32_t rate : rates)
      locks = locks && source_.setPhy(rate, kTestLink.lanes, true, 0, 0);
    if (locks && startStream(kTestLink, *testMode_)) return true;
    teardown();
    return false;
  }

  void soundIs(Sm8750DpSound sound)
  {
    if (sound != sound_) host_.sound(sound, shown_);
    sound_ = sound;
  }

  void withdraw()
  {
    soundIs(kSm8750DpSoundNone);
    withdrawing_ = false;
    if (announced_) host_.unplugged();
    live_ = {};
    frozen_ = resting_ = restoring_ = dirty_ = false;
    announced_ = false;
  }

  void announce()
  {
    Sm8750DpDisplay d{};
    auto add = [&d](const DpExternalTiming &t, uint32_t id) { d.modes[d.count++] = {dpuTiming(t), id, t.refresh16_16}; };
    if (test) {
      d = {.vendor = "TST", .name = "DisplayPort", .audio = true};
      add(kTest2160p60, DpExternalModes::kFirstTimingId);
      add(kTest1440p60, DpExternalModes::kFirstTimingId + 1);
      d.current = testMode_ == &kTest1440p60;
    } else {
      const EdidInfo &e = hotplug_.edid();
      const DpExternalModes &m = hotplug_.modes();
      static_assert(sizeof d.vendor == sizeof e.manufacturer && sizeof d.name == sizeof e.name && DpExternalModes::kMaxModes == d.kModes);
      for (size_t i = 0; i < sizeof d.vendor; ++i) d.vendor[i] = e.manufacturer[i];
      for (size_t i = 0; i < sizeof d.name; ++i) d.name[i] = e.name[i];
      d.product = e.productCode;
      d.serial = e.serial;
      d.week = e.week;
      d.year = e.year;
      d.audio = e.audio;
      d.widthMm = e.widthMm;
      d.heightMm = e.heightMm;
      if (!publishModes(m, hotplug_.mode(), d)) return;
    }
    shown_.current = d.current;
    const bool known = announced_ && d == shown_;
    if (known && !black_ && !dirty_ && !(confirm_ && token_)) return;
    if (!known) withdraw();
    black_ = false;
    shown_ = d;
    announced_ = true;
    if (confirm_) {
      resting_ = frozen_ = false;
      live_ = d.modes[d.current].timing;
      dirty_ = !host_.commit(shown_, kSm8750DpActive);
    } else host_.plugged(shown_);
  }
};

}  // namespace sm8750dp
