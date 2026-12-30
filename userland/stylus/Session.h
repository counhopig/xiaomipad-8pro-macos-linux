// SPDX-License-Identifier: BSD-2-Clause-Patent
// Piano BLE pen input (issue #33). All operations run on one serial queue.
#pragma once
#include <cstdio>
#include "StylusHidModel.h"

namespace piano::bridge {
using pianotouch::stylus::PenModel;
using pianotouch::stylus::penSpec;
using pianotouch::stylus::penModel;
using pianotouch::stylus::kPressureReportBytes;
using pianotouch::stylus::kPressureReportId;
using pianotouch::stylus::kButtonsReportBytes;
using pianotouch::stylus::kButtonsReportId;
using pianotouch::stylus::decodePressureReport;
using pianotouch::stylus::decodeButtonsReport;

constexpr auto kVendor = penSpec(PenModel::P81C)->vid;
static_assert(kVendor == penSpec(PenModel::M80p)->vid);
constexpr size_t maxReport = 64;

// Only the measured P81C topology or an explicitly identified M80p.
// The two supported pens may not be seized simultaneously.
inline PenModel candidateModel(int vid, int pid, int bytes, int page, int usage)
{
  if (vid != kVendor || pid < 0 || pid > 65535 || page != 1 || usage != 2) return PenModel::unknown;
  const auto m = penModel(uint16_t(vid), uint16_t(pid));
  if (m == PenModel::P81C && bytes == 21) return m;
  if (m == PenModel::M80p && bytes >= int(kPressureReportBytes) && bytes <= int(maxReport)) return m;
  return PenModel::unknown;
}

enum class Kind { pressure, squeeze, neutral };
struct Event {
  uint64_t epoch, sequence, timeNs;
  Kind kind;
  uint16_t value;  // R5 normalized 0..16383, R2 bits 0..1. Neutral clears both channels.
};
using Sink = void (*)(Event);

// A pending CoreBluetooth retry must never delay a new IORegistry match.
// Limit retries to one per 32 seconds after repeated connection failures.
struct Reconnect {
  uint64_t generation = 0;
  unsigned nextSeconds = 1;
  bool waiting = false;

  unsigned schedule()
  {
    if (waiting) return 0;
    waiting = true;
    ++generation;
    const unsigned delay = nextSeconds;
    if (nextSeconds < 32) nextSeconds *= 2;
    return delay;
  }

  bool ready(uint64_t token)
  {
    if (!waiting || token != generation) return false;
    waiting = false;
    return true;
  }

  void reset() { waiting = false; nextSeconds = 1; }
};

struct Snapshot {
  unsigned pressure = 0, buttons = 0, connected = 0;

  int encode(char (&buf)[16]) const
  {
    return std::snprintf(buf, sizeof buf, "%u %u %u", pressure, buttons, connected);
  }
};

inline int encodeDisplay(char (&buf)[16], unsigned width, unsigned height)
{
  if (width < 2 || width > 32767 || height < 2 || height > 32767) return 0;
  return std::snprintf(buf, sizeof buf, "d=%u %u", width, height);
}

// A steady pen can stop emitting R5. Only a decoded R2 confirms switches.
class Relay {
  Snapshot state_{};
  uint64_t buttonsNs_ = 0;
  // Match the 1,000 ms stale-input limit of PenDirect.h Mailbox::read.
  // A heartbeat keeps pressure alive, never the age of a button report.
  static constexpr uint64_t buttonLifetimeNs = 1000000000;

public:
  // PenDirect.h Mailbox::read expires at 1000 ms. A 50 ms refresh allows 20 sends per window.
  static constexpr uint64_t heartbeatNs = 50000000;
  Snapshot snapshot(uint64_t nowNs)
  {
    if (state_.buttons && (nowNs < buttonsNs_ || nowNs - buttonsNs_ >= buttonLifetimeNs))
      state_.buttons = 0;
    return state_;
  }

  Snapshot accept(Event e)
  {
    if (e.kind == Kind::neutral) {
      buttonsNs_ = 0;
      return state_ = {};
    }
    if (!state_.connected) state_ = {8192, 0, 1};  // R2 before the first R5
    if (e.kind == Kind::pressure) {
      state_.pressure = e.value;
    } else {
      state_.buttons = e.value;
      buttonsNs_ = e.timeNs;
    }
    return snapshot(e.timeNs);
  }
};

class Session {
  Sink sink_;
  PenModel model_ = PenModel::unknown;
  uint64_t epoch_ = 0, seq_ = 0, last_ = 0;
  uint64_t unknownButtons_ = 0;
  bool active_ = false;
public:
  explicit Session(Sink sink) : sink_(sink) {}
  uint64_t begin(PenModel model = PenModel::P81C)
  {
    if (active_ || !penSpec(model)) return 0;
    model_ = model;
    active_ = true;
    seq_ = last_ = 0;
    return ++epoch_;
  }

  uint64_t unknownButtons() const { return unknownButtons_; }

  // True also covers a well-framed but unknown R2. Count it without publishing
  // a switch transition, changing the last valid timestamp or losing the seize.
  bool report(uint64_t epoch, uint64_t ns, uint32_t reportId, const uint8_t *bytes, size_t size)
  {
    if (!active_ || epoch != epoch_ || ns < last_ || !bytes || !size || reportId != bytes[0])
      return false;
    int32_t pressure = 0;
    uint8_t barrels = 0;
    if (reportId == kPressureReportId) {
      if (!decodePressureReport(model_, bytes, size, &pressure)) return false;
    } else if (reportId == kButtonsReportId && size == kButtonsReportBytes) {
      if (!decodeButtonsReport(model_, bytes, size, &barrels)) {
        ++unknownButtons_;
        return true;
      }
    } else {
      return false;
    }
    last_ = ns;
    const bool force = reportId == kPressureReportId;
    sink_({epoch, ++seq_, ns, force ? Kind::pressure : Kind::squeeze,
           uint16_t(force ? pressure : int32_t(barrels))});
    return true;
  }

  void end(uint64_t ns)
  {
    if (!active_) return;
    active_ = false;
    sink_({epoch_, ++seq_, ns < last_ ? last_ : ns, Kind::neutral, 0});
  }
};
}  // namespace piano::bridge
