// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro, 751a0a12a6169c1af1d1d9f3e2b7ae2a8bd004cb
// SPDX-License-Identifier: BSD-2-Clause-Patent
// Hotplug model for one routed SST sink. Events are serialized.
#pragma once
#include "DpExternalModes.h"

namespace sm8750dp {

enum class DpHotplugStatus : uint8_t {
  Disconnected, Active, InvalidPinLanes, EdidAuxError, BadEdid, TrainFailed, NoMode, StreamFailed,
  NoSink, UnsupportedTopology,
};

constexpr uint32_t kDpDscSupport = 0x060, kDpFecCapability = 0x090;
constexpr uint32_t kDpSinkCount = 0x200;
constexpr size_t kDpHpdIrqBytes = 8; // DPCD 0x200–0x207
constexpr size_t kDpEdidAuxChunk = 16;
static_assert(kEdidBlockBytes % kDpEdidAuxChunk == 0);
constexpr unsigned kDpEdidAuxAttempts = 4, kDpEdidAuxRetryDelayUs = 400;

constexpr unsigned dpSinkCount(uint8_t byte, uint8_t revision)
{
  return (byte & 0x3f) | (revision >= 0x12 ? (byte & 0x80) >> 1 : 0);
}

struct DpHpdIrq {
  unsigned sinkCount = 0;
  uint8_t serviceVector = 0;
  bool contentProtectionReady = false, downstreamChanged = false, linkStatusUpdated = false, linkHealthy = false;
};

inline bool parseDpHpdIrq(const uint8_t *bytes, size_t length, uint8_t revision, unsigned lanes, DpHpdIrq &irq)
{
  irq = {};
  if (!bytes || length < kDpHpdIrqBytes || !validDpLaneCount(lanes)) return false;
  irq.sinkCount = dpSinkCount(bytes[0], revision);
  irq.serviceVector = bytes[1] & (revision >= 0x12 ? 0x7f : 0x4f);
  irq.contentProtectionReady = bytes[0] & 0x40;
  irq.downstreamChanged = bytes[4] & 0x40;
  irq.linkStatusUpdated = bytes[4] & 0x80;
  irq.linkHealthy = dp_train_detail::linkEqualized(bytes + 2, lanes);
  return true;
}

// Io supplies the trainDpLink callbacks plus readEdid(offset, bytes, size),
// startStream(link, timing) and teardown(). readEdid maps a linear EDID offset
// to a complete I2C-over-AUX read; Ack promises the full chunk. teardown clears
// adapter state after any attempted plug, including failed AUX probes and partially started streams.
class DpHotplug {
 public:
  DpHotplug() = default;
  DpHotplug(const DpHotplug &) = delete;
  DpHotplug &operator=(const DpHotplug &) = delete;

  DpHotplugStatus status() const { return status_; }
  DpLink link() const { return link_; }
  const EdidInfo &edid() const { return edid_; }
  const DpExternalModes &modes() const { return modes_; }
  // The service vector is diagnostic. This model handles topology and link status.
  size_t mode() const { return mode_; }

  // A serialized mode switch on the same active connection. HPD loss,
  // changed routing and unhealthy IRQs still use the full probe below.
  template <typename Io>
  DpHotplugStatus selectMode(Io &io, size_t index)
  {
    if (status_ != DpHotplugStatus::Active || index >= modes_.count || index == mode_) return status_;
    const auto wanted = modes_.modes[index];
    io.teardown();
    link_ = {};
    modes_ = {};
    mode_ = 0;
    status_ = activate(io, &wanted);
    if (status_ != DpHotplugStatus::Active) io.teardown();
    return status_;
  }

  const DpHpdIrq &lastIrq() const { return lastIrq_; }

  template <typename Io>
  DpHotplugStatus hpd(Io &io, bool high, bool irq, unsigned pinLanes, Sm8750DpuTiming resume = {})
  {
    if (!high) {
      disconnect(io);
      lastIrq_ = {};
      return status_;
    }
    if (pinLanes_ != pinLanes) lastIrq_ = {};
    if (status_ != DpHotplugStatus::Disconnected && pinLanes_ == pinLanes) {
      if (!irq) return status_;
      if (status_ == DpHotplugStatus::Active && readIrq(io)) {
        if (caps_.hasSinkCount() && lastIrq_.sinkCount != 1) {
          disconnect(io);
          pinLanes_ = pinLanes;
          return status_ = branchStatus(lastIrq_.sinkCount);
        }
        if (lastIrq_.linkHealthy && !(caps_.hasSinkCount() && lastIrq_.downstreamChanged)) return status_;
      }
    }

    disconnect(io);
    pinLanes_ = pinLanes;
    if (!validDpLaneCount(pinLanes)) return status_ = DpHotplugStatus::InvalidPinLanes;

    status_ = activate(io, nullptr, true, resume);
    if (status_ != DpHotplugStatus::Active) io.teardown();
    return status_;
  }

 private:
  DpHotplugStatus status_ = DpHotplugStatus::Disconnected;
  unsigned pinLanes_ = 0;
  DpLink link_{};
  DpExternalModes modes_{};
  DpReceiverCaps caps_{};
  EdidInfo edid_{};
  size_t mode_ = 0;
  DpHpdIrq lastIrq_{};

  static constexpr DpHotplugStatus branchStatus(unsigned sinks)
  {
    if (!sinks) return DpHotplugStatus::NoSink;
    return sinks == 1 ? DpHotplugStatus::Active : DpHotplugStatus::UnsupportedTopology;
  }

  template <typename Io>
  void disconnect(Io &io)
  {
    const bool wasActive = status_ == DpHotplugStatus::Active;
    link_ = {};
    modes_ = {};
    caps_ = {};
    edid_ = {};
    mode_ = 0;
    status_ = DpHotplugStatus::Disconnected;
    pinLanes_ = 0;
    if (wasActive) io.teardown();
  }

  template <typename Io>
  bool readIrq(Io &io)
  {
    lastIrq_ = {};
    uint8_t bytes[kDpHpdIrqBytes]{};
    return io.auxRead(kDpSinkCount, bytes, sizeof bytes) == DpAuxStatus::Ack &&
           parseDpHpdIrq(bytes, sizeof bytes, caps_.revision, link_.lanes, lastIrq_);
  }

  template <typename Io>
  DpDscSinkCaps readDsc(Io &io)
  {
    uint8_t fec = 0, dsc[16]{};
    if (io.auxRead(kDpFecCapability, &fec, 1) != DpAuxStatus::Ack || !(fec & 1)) return {};
    return io.auxRead(kDpDscSupport, dsc, sizeof dsc) == DpAuxStatus::Ack ? dpDscSinkCaps(dsc) : DpDscSinkCaps{};
  }

  // False: the sink did not take it, or the cable carries less.
  template <typename Io>
  bool startCompressed(Io &io, const DpReceiverCaps &caps, const DpDscSinkCaps &sink, const DpExternalTiming &timing, DpLink &link)
  {
    const uint32_t khz = timing.pixelHz / 1000;
    const auto config = dpDscConfig(timing.horizontal.active, timing.vertical.active, khz, sink);
    if (!config.slices || !io.compress(config)) return false;
    const DpDscLine line{config.width, config.slices};
    const DpTrainResult training = dp_train_detail::trainWithCaps(io, pinLanes_, caps, khz, line);
    link = training.link;
    return training.status == DpTrainStatus::Trained && dpCarries(link, khz, line) && io.startStream(link, timing);
  }

  template <typename Io>
  DpHotplugStatus activate(Io &io, const DpExternalTiming *wanted = nullptr, bool allowDsc = true, Sm8750DpuTiming resume = {})
  {
    DpReceiverCaps caps;
    DpAuxStatus aux;
    if (!dp_train_detail::readReceiverCaps(io, caps, aux)) return DpHotplugStatus::TrainFailed;
    if (caps.hasSinkCount()) {
      uint8_t count = 0;
      if (io.auxRead(kDpSinkCount, &count, 1) != DpAuxStatus::Ack) return DpHotplugStatus::TrainFailed;
      const DpHotplugStatus topology = branchStatus(dpSinkCount(count, caps.revision));
      if (topology != DpHotplugStatus::Active) return topology;
    }

    if (!wanted) {
      const auto read = readDisplay(io);
      if (read != DpHotplugStatus::Active) return read;
    }
    const auto best = dp_train_detail::bestDpLink(pinLanes_, caps);
    auto modes = buildDpExternalModes(edid_, best, DpPixelFormat::Rgb8);
    if (!modes.count) return DpHotplugStatus::NoMode;
    // Keep the uncompressed default and IDs even if the preferred EDID
    // timing would be available only with compression.
    size_t mode = pick(modes, best, wanted);
    if (resume.width)
      for (size_t n = 0; n < modes.count; ++n)
        if (dpuTiming(modes.modes[n]) == resume) mode = n;
    if constexpr (requires { io.compress(Sm8750DpuDscConfig{}); }) {
      if (allowDsc && caps.revision >= 0x14) {
        for (size_t i = 0; i < edid_.modeCount; ++i) {
          if (!dpNeedsDsc(edid_.modes[i], best)) continue;
          const auto sink = readDsc(io);
          addCompressedModes(modes, edid_, best, sink);
          if ((wanted && wanted->dsc) || resume.width) {
            for (size_t n = 0; n < modes.count; ++n)
              if ((wanted && modes.modes[n] == *wanted) || dpuTiming(modes.modes[n]) == resume) mode = n;
          }
          if (modes.modes[mode].dsc && !startCompressed(io, caps, sink, modes.modes[mode], link_)) {
            io.teardown();
            link_ = {};
            const auto failed = modes.modes[mode];
            return activate(io, &failed, false);
          }
          break;
        }
      }
    }
    if (!modes.modes[mode].dsc) {
      const auto training = dp_train_detail::trainWithCaps(io, pinLanes_, caps, modes.modes[mode].pixelHz / 1000);
      if (training.status != DpTrainStatus::Trained) return DpHotplugStatus::TrainFailed;
      if (!dpCarries(training.link, modes.modes[mode].pixelHz / 1000)) {
        modes = buildDpExternalModes(edid_, training.link, DpPixelFormat::Rgb8);
        if (!modes.count) return DpHotplugStatus::NoMode;
        mode = pick(modes, training.link, wanted);
      }
      if (!io.startStream(training.link, modes.modes[mode])) return DpHotplugStatus::StreamFailed;
      link_ = training.link;
    }
    mode_ = mode;
    modes_ = modes;
    caps_ = caps;
    return DpHotplugStatus::Active;
  }
  // Keep piano's base DTD when admitted, otherwise largest area then fastest refresh.
  size_t pick(const DpExternalModes &modes, DpLink link, const DpExternalTiming *wanted) const
  {
    if (wanted)
      for (size_t i = 0; i < modes.count; ++i)
        if (modes.modes[i] == *wanted) return i;
    if (edid_.modes[0].rgb && dpStreamFits(edid_.modes[0].timing, link)) return 0;
    size_t best = 0;
    auto area = [](const DpExternalTiming &m) { return uint32_t(m.horizontal.active) * m.vertical.active; };
    for (size_t i = 1; i < modes.count; ++i) {
      const auto &a = modes.modes[i], &b = modes.modes[best];
      if (area(a) > area(b) || (area(a) == area(b) && a.refresh16_16 > b.refresh16_16)) best = i;
    }
    return best;
  }

  template <typename Io>
  DpHotplugStatus readDisplay(Io &io)
  {
    uint8_t bytes[kEdidMaxBytes]{};
    size_t length = kEdidBlockBytes;
    for (size_t offset = 0; offset < length; offset += kDpEdidAuxChunk) {
      for (unsigned attempt = 1;; ++attempt) {
        const DpAuxStatus reply = io.readEdid(offset, bytes + offset, kDpEdidAuxChunk);
        if (reply == DpAuxStatus::Ack) break;
        if (attempt == kDpEdidAuxAttempts || (reply != DpAuxStatus::Defer && reply != DpAuxStatus::Timeout))
          return DpHotplugStatus::EdidAuxError;
        io.delayUs(kDpEdidAuxRetryDelayUs);
      }
      if (offset + kDpEdidAuxChunk == kEdidBlockBytes) {
        if (!edid_detail::edidHeaderOk(bytes) || !edid_detail::edidChecksumOk(bytes) || bytes[126] >= kEdidMaxBlocks)
          return DpHotplugStatus::BadEdid;
        length = (size_t(bytes[126]) + 1) * kEdidBlockBytes;
      }
    }

    return parseEdid(bytes, length, edid_) == EdidStatus::Ok ? DpHotplugStatus::Active : DpHotplugStatus::BadEdid;
  }
};

} // namespace sm8750dp
