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
    const auto prior = dpuTiming(modes_.modes[mode_]);
    const auto advertised = modes_;
    const auto previous = mode_;
    const auto operating = link_;
    const auto sink = sink_;
    // A DSC entry may become RGB at the receiver maximum. Start with
    // the budget that advertised the requested encoding.
    const DpLink limit = wanted.dsc ? advertised.dscBudget : DpLink{};
    io.teardown();
    link_ = {};
    modes_ = {};
    mode_ = 0;
    if constexpr (requires { io.canTrain(); })
      if (!io.canTrain()) return status_ = DpHotplugStatus::StreamFailed;
    status_ = activate(io, dpuTiming(wanted), false, limit);
    if constexpr (requires { io.canTrain(); }) {
      if (io.confirming() && (status_ != DpHotplugStatus::Active || dpuTiming(modes_.modes[mode_]) != dpuTiming(wanted))) {
        io.teardown();
        if (!io.canTrain()) return status_ = DpHotplugStatus::StreamFailed;
        sink_ = sink;
        io.restoring();
        status_ = activate(io, prior, false, operating);
        if (status_ == DpHotplugStatus::Active && dpuTiming(modes_.modes[mode_]) != prior)
          status_ = DpHotplugStatus::StreamFailed;
        if (status_ == DpHotplugStatus::Active) { modes_ = advertised; mode_ = previous; }
      }
    }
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

    status_ = activate(io, resume, true);
    if (status_ != DpHotplugStatus::Active) io.teardown();
    return status_;
  }

 private:
  DpHotplugStatus status_ = DpHotplugStatus::Disconnected;
  unsigned pinLanes_ = 0;
  DpLink link_{};
  DpExternalModes modes_{};
  DpReceiverCaps caps_{};
  DpDscSinkCaps sink_{};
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
    sink_ = {};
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

  template <typename Io>
  DpTrainResult train(Io &io, const DpReceiverCaps &caps, const DpExternalTiming &timing)
  {
    const uint32_t khz = timing.pixelHz / 1000;
    DpDscLine line{};
    if (timing.dsc) {
      const auto config = dpDscConfig(timing.horizontal.active, timing.vertical.active, khz, sink_);
      if constexpr (requires { io.compress(config); }) {
        if (!config.slices || !io.compress(config)) return {.status = DpTrainStatus::AuxError, .link = {}};
        line = {config.width, config.slices};
      } else return {.status = DpTrainStatus::InvalidCaps, .link = {}};
    }
    auto result = dp_train_detail::trainWithCaps(io, pinLanes_, caps, khz, line);
    if (timing.dsc && result.status == DpTrainStatus::Trained && !dpCarries(result.link, khz, line))
      result.status = DpTrainStatus::InvalidCaps;
    return result;
  }

  template <typename Io>
  DpHotplugStatus activate(Io &io, Sm8750DpuTiming request, bool probe, DpLink limit = {})
  {
    // At most RGB -> DSC on a smaller link -> RGB with compression disabled.
    for (;;) {
      DpReceiverCaps caps;
      DpAuxStatus aux;
      if (!dp_train_detail::readReceiverCaps(io, caps, aux)) return DpHotplugStatus::TrainFailed;
      if (caps.hasSinkCount()) {
        uint8_t count = 0;
        if (io.auxRead(kDpSinkCount, &count, 1) != DpAuxStatus::Ack) return DpHotplugStatus::TrainFailed;
        const DpHotplugStatus topology = branchStatus(dpSinkCount(count, caps.revision));
        if (topology != DpHotplugStatus::Active) return topology;
      }

      if (probe) {
        const auto read = readDisplay(io);
        if (read != DpHotplugStatus::Active) return read;
      }
      if (limit.lanes) {
        if (caps.maxRateKhz > limit.rateKhz) caps.maxRateKhz = limit.rateKhz;
        if (caps.maxLanes > limit.lanes) caps.maxLanes = limit.lanes;
      }
      const auto best = dp_train_detail::bestDpLink(pinLanes_, caps);
      auto modes = buildDpExternalModes(edid_, best, DpPixelFormat::Rgb8);
      if constexpr (requires { io.compress(Sm8750DpuDscConfig{}); }) {
        if (probe && caps.revision >= 0x14 && !edid_.tile.multiTile() &&
            edid_.modeCount && edid_.modeCount <= EdidInfo::kMaxModes)
          sink_ = readDsc(io);
      }
      probe = false;
      addCompressedModes(modes, edid_, best, sink_);
      if (!modes.count) return DpHotplugStatus::NoMode;
      size_t mode = pick(modes, best, request);
      const auto selected = modes.modes[mode];
      bool stable = false;
      if constexpr (requires { io.confirming(); })
        stable = io.confirming() && request.width && dpuTiming(selected) == request;
      if (stable) { modes_ = modes; mode_ = mode; }
      const auto training = train(io, caps, selected);
      limit = best;
      if (training.status == DpTrainStatus::Trained) {
        limit = training.link;
        if (limit.rateKhz != best.rateKhz || limit.lanes != best.lanes) {
          modes = buildDpExternalModes(edid_, limit, DpPixelFormat::Rgb8);
          addCompressedModes(modes, edid_, limit, sink_);
          if (!modes.count) return DpHotplugStatus::NoMode;
          mode = pick(modes, limit, dpuTiming(selected));
        }
        const auto &actual = modes.modes[mode];
        if (!selected.dsc && actual.dsc) {
          // FEC must be enabled with the link clocks off, before training.
          request = dpuTiming(actual);
          io.teardown();
          continue;
        }
        // A compressed link is configured for precisely the selected slices.
        if ((!selected.dsc || actual == selected) && io.startStream(limit, actual)) {
          link_ = limit;
          if (!stable || dpuTiming(actual) != request) {
            mode_ = mode;
            modes_ = modes;
          }
          caps_ = caps;
          return DpHotplugStatus::Active;
        }
        if (!selected.dsc) return DpHotplugStatus::StreamFailed;
      } else if (!selected.dsc) return DpHotplugStatus::TrainFailed;

      // Retire source and sink DSC/FEC even after a lost configuration ACK.
      io.teardown();
      sink_ = {};
      request = {};
    }
  }

  // A timing has just one encoding per budget. Keep it across a change
  // of encoding, otherwise prefer the base DTD or largest/fastest RGB.
  size_t pick(const DpExternalModes &modes, DpLink link, Sm8750DpuTiming request) const
  {
    if (request.width)
      for (size_t i = 0; i < modes.count; ++i)
        if (dpuTiming(modes.modes[i]) == request) return i;
    if (edid_.modes[0].rgb && dpStreamFits(edid_.modes[0].timing, link)) return 0;
    size_t best = 0;
    auto area = [](const DpExternalTiming &m) { return uint32_t(m.horizontal.active) * m.vertical.active; };
    for (size_t i = 1; i < modes.count && !modes.modes[i].dsc; ++i) {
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
        if (!edid_detail::edidHeaderOk(bytes) || !edid_detail::edidChecksumOk(bytes) ||
            !edid_detail::edidVersionOk(bytes) || bytes[126] >= kEdidMaxBlocks)
          return DpHotplugStatus::BadEdid;
        length = (size_t(bytes[126]) + 1) * kEdidBlockBytes;
      }
    }

    return parseEdid(bytes, length, edid_) == EdidStatus::Ok ? DpHotplugStatus::Active : DpHotplugStatus::BadEdid;
  }
};

} // namespace sm8750dp
