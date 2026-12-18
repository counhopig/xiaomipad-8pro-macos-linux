// SPDX-License-Identifier: GPL-2.0-or-later
// Piano live preview on the host. The caller supplies the admission result,
// service lock and bounded waits. Retain each peer until every worker,
// waiter and reader using it has returned. Never allocate a peer on a stack.
#pragma once
#include "piano/PianoCamera/CameraLiveArbiter.h"
#include "piano/PianoCamera/CameraStream.h"

namespace sm8750camera {
namespace ref = pianocamera;

class LivePeer {
  friend class LivePreview;
  const bool allowed_;
  bool closed_ = false;
  uint64_t token_ = 0;
  uint8_t slots_[kPianoCameraSlots][kPianoCameraSlotBytes]{};

 public:
  explicit LivePeer(bool allowed) : allowed_(allowed) {}
  LivePeer(const LivePeer &) = delete;
  LivePeer &operator=(const LivePeer &) = delete;
};

struct LiveLease {
  PianoCameraLiveFrame frame{};
  const uint8_t *data = nullptr;
};

class LivePreview {
  ref::LiveRing ring_{};
  PianoCameraLiveStatus status_{};
  LivePeer *owner_ = nullptr;
  uint64_t generation_ = 0, sequence_ = 0, ticks_ = 0;
  bool serving_ = false, pending_ = false, suspended_ = false, unsafe_ = false;
  bool stopping_ = false, copying_ = false, pixel_ = false;

  bool owns(const LivePeer &p) const { return owner_ == &p && p.token_ == generation_ && generation_; }
  bool rear() const { return status_.sensor == kPianoCameraRear; }
  ref::Sensor which() const { return rear() ? ref::Sensor::rear : ref::Sensor::front; }

  bool layout(const ref::StreamResult &r, const ref::pix::Geometry *g, size_t bytes, PianoCameraLiveFrame &f) const
  {
    if (r.which != which() || r.pix != pixel_ || bool(g) != pixel_ ||
        r.width != (rear() ? ref::kRearL3Width : ref::kFrontL3Width) ||
        r.height != (rear() ? ref::kRearL3Height : ref::kFrontL3Height)) return false;
    if (g) {
      const ref::StreamOptions mode{};
      ref::pix::Geometry expected{};
      if (!ref::pix::plan(r.width,r.height,mode.pixWidth,mode.pixHeight,expected) ||
          g->inW != r.width || g->inH != r.height || g->outW != expected.outW || g->outH != expected.outH ||
          g->stride != expected.stride || g->yBytes != expected.yBytes || g->cBytes != expected.cBytes ||
          g->frameBytes != expected.frameBytes || bytes != g->frameBytes) return false;
      f.width = g->outW;
      f.height = g->outH;
      f.stride = g->stride;
      f.bayer = kPianoCameraNV12;
    } else {
      ref::FrameLayout l{};
      if (!ref::frameLayout(r.width,r.height,l) || r.frameBytes != l.payload || bytes != l.payload) return false;
      f.width = r.width;
      f.height = r.height;
      f.stride = l.stride;
      f.bayer = rear() ? kPianoCameraGRBG : kPianoCameraBGGR;
      f.black = ref::kRawBlack;
    }
    f.version = kPianoCameraLiveVersion;
    f.sensor = status_.sensor;
    f.exposure = r.exposure;
    f.gain = r.gain;
    f.gainUnit = rear() ? ref::kRearExposure.gUnit : ref::kFrontExposure.gUnit;
    f.bytes = uint32_t(bytes);
    return true;
  }

 public:
  LivePreview() = default;
  LivePreview(const LivePreview &) = delete;
  LivePreview &operator=(const LivePreview &) = delete;
  bool unsafe() const { return unsafe_; }
  void service(bool serving, bool requestPending)
  {
    serving_ = serving;
    pending_ = requestPending;
    if (!serving) stopping_ = true;
  }
  void suspend(bool on)
  {
    suspended_ = on;
    if (on) stopping_ = true;
  }
  void close(LivePeer &p)
  {
    p.closed_ = true;
    if (owns(p)) stopping_ = true;
  }
  bool cancelled(const LivePeer &p) const { return !owns(p) || !ring_.active || p.closed_ || stopping_; }

  // All calls hold the service lock. Each sleep releases and reacquires it, returning false at the caller's deadline.
  template<class Sleep>
  bool start(LivePeer &p, PianoCameraLiveStartArgs args, bool pixel, Sleep sleep)
  {
    if (!p.allowed_ || args.version != kPianoCameraLiveVersion ||
        (args.sensor != kPianoCameraRear && args.sensor != kPianoCameraFront) || generation_ == UINT64_MAX) return false;
    const uint64_t seen = generation_;
    auto gate = [&] {
      return ref::LiveGate{p.closed_,p.token_ != 0,pending_,serving_,suspended_,unsafe_,generation_ != seen};
    };
    if (ref::admitLive(gate(),ring_) == ref::LiveAdmit::handover) stopping_ = true;
    if (!ref::awaitLiveIdle(ring_,sleep,gate)) return false;
    owner_ = &p;
    p.token_ = ++generation_;
    ring_.resetSlots();
    ring_.active = true;
    stopping_ = false;
    pixel_ = pixel;
    sequence_ = ticks_ = 0;
    status_ = {};
    status_.version = kPianoCameraLiveVersion;
    status_.sensor = args.sensor;
    status_.state = kPianoCameraStarting;
    return true;
  }

  template<class Sleep>
  bool stop(LivePeer &p, PianoCameraLiveStatus &out, Sleep sleep)
  {
    if (!owns(p) || p.closed_) return false;
    stopping_ = true;
    ++ring_.stopWaiters;
    while (ring_.active && sleep()) {}
    const bool done = !ring_.active && !p.closed_;
    if (done) out = status_;
    ring_.leaveStop();
    return done;
  }

  bool info(const LivePeer &p, PianoCameraLiveStatus &out) const
  {
    if (!owns(p) || p.closed_) return false;
    out = status_;
    return true;
  }

  bool paced(const LivePeer &p, uint64_t missing)
  {
    if (cancelled(p) || copying_ || status_.paced == UINT64_MAX || missing > UINT64_MAX - status_.dropped) return false;
    ++status_.paced;
    status_.dropped += missing;
    return true;
  }

  // The sole worker keeps its private DMA target stable until this call returns.
  template<class Unlock, class Lock>
  bool publish(LivePeer &p, const uint8_t *src, size_t bytes, const ref::StreamResult &r, const ref::pix::Geometry *g,
               uint64_t seq, uint64_t sof, uint64_t missing, Unlock unlock, Lock lock)
  {
    PianoCameraLiveFrame f{};
    if (cancelled(p) || copying_ || !src || !bytes || bytes > kPianoCameraSlotBytes ||
        seq <= sequence_ || sof <= ticks_ || missing >= seq - sequence_ ||
        missing >= UINT64_MAX - status_.dropped || !layout(r,g,bytes,f)) return false;
    sequence_ = f.sequence = seq;
    ticks_ = f.sofTicks = sof;
    status_.dropped += missing;
    f.drops = status_.dropped;
    f.slot = ring_.reserve(f.bytes);
    if (f.slot == kPianoCameraSlots) {
      ++status_.dropped;
      return false;
    }
    copying_ = true;
    unlock();
    __builtin_memcpy(p.slots_[f.slot],src,bytes);
    lock();
    copying_ = false;
    if (cancelled(p)) {
      ring_.discardWrite(f.slot);
      return false;
    }
    ring_.publish(f);
    ++status_.produced;
    status_.state = kPianoCameraStreaming;
    return true;
  }

  bool lease(LivePeer &p, LiveLease &out)
  {
    if (cancelled(p)) return false;
    const auto *f = ring_.leaseOldest();
    if (!f) return false;
    out = {*f,p.slots_[f->slot]};
    return true;
  }
  bool release(LivePeer &p, PianoCameraLiveReleaseArgs a)
  {
    return owns(p) && !p.closed_ && a.version == kPianoCameraLiveVersion && ring_.release(a.slot,a.sequence);
  }

  // A closed connection still owes the worker's stop, SMMU teardown and power-down result.
  bool finish(const LivePeer &p, const ref::StreamResult &r)
  {
    if (!owns(p) || !ring_.active || copying_ || r.which != which()) return false;
    status_.cleanOff = r.cleanOff;
    status_.failedStep = uint32_t(r.failedStep);
    status_.guardFault = r.failure == ref::StreamFailure::guard;
    status_.smmuFault = r.fault.fsr & ref::iova::kFsrFaults;
    status_.aeSamples = r.aeCount;
    unsafe_ |= !status_.cleanOff || status_.guardFault || status_.smmuFault;
    status_.state = r.ok && !unsafe_ ? kPianoCameraStopped : kPianoCameraFailed;
    ring_.active = false;
    return true;
  }
};

}  // namespace sm8750camera
