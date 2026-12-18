// SPDX-License-Identifier: GPL-2.0-or-later
// Synthetic service, real stream callbacks and Xiaomi's board model.
#define main cameraPipelineEntry
#include "../piano/PianoCamera/tests/camera_host.cpp"
#undef main
#include "../Sm8750CameraLive.h"
#include <memory>
#include <type_traits>

using sm8750camera::LivePeer;
using sm8750camera::LivePreview;
using sm8750camera::LiveLease;
static_assert(!std::is_copy_constructible_v<LivePeer> && !std::is_copy_constructible_v<LivePreview>);

static constexpr PianoCameraLiveStartArgs rearArgs{kPianoCameraLiveVersion,kPianoCameraRear};
static constexpr PianoCameraLiveStartArgs frontArgs{kPianoCameraLiveVersion,kPianoCameraFront};
static bool noWait() { return false; }
static void noOp() {}
static PianoCameraLiveReleaseArgs releaseArgs(const LiveLease &lease)
{
  return {kPianoCameraLiveVersion,lease.frame.slot,lease.frame.sequence};
}

struct Feed : TestOps {
  LivePreview &live;
  LivePeer &peer;
  bool copying = false;
  unsigned leases = 0;
  Feed(Board &b, LivePreview &l, LivePeer &p) : TestOps(b), live(l), peer(p) {}
  bool liveCancelled() { return live.cancelled(peer) || TestOps::liveCancelled(); }
  void livePaced(uint64_t missing)
  {
    TestOps::livePaced(missing);
    CHECK(live.paced(peer,missing));
  }
  void publish(const uint8_t *buf, const pix::Geometry *g, const StreamResult &r, uint64_t seq, uint64_t sof, uint64_t missing)
  {
    const size_t bytes = g ? g->frameBytes : r.frameBytes;
    LiveLease lease{};
    auto unlock = [&] {
      CHECK(!copying);
      copying = true;
      CHECK(!live.lease(peer,lease));
    };
    auto lock = [&] {
      CHECK(copying);
      copying = false;
      CHECK(!live.lease(peer,lease));
    };
    CHECK(live.publish(peer,buf,bytes,r,g,seq,sof,missing,unlock,lock));
    CHECK(!copying && live.lease(peer,lease));
    const auto &f = lease.frame;
    const bool rear = r.which == Sensor::rear;
    CHECK(f.version == 2 && f.sensor == (rear ? 1u : 2u) && f.slot < 3);
    CHECK(f.sequence == seq && f.sofTicks == sof && f.bytes == bytes);
    CHECK(f.exposure == r.exposure && f.gain == r.gain && f.gainUnit == (rear ? 32u : 256u));
    if (g) {
      CHECK(f.width == 1920 && f.height == 1080 && f.stride == 1920 && f.bytes == 3110400);
      CHECK(f.bayer == kPianoCameraNV12 && !f.black);
    } else {
      CHECK(f.width == (rear ? 4080u : 3264u) && f.height == (rear ? 3072u : 1836u));
      CHECK(f.stride == (rear ? 5104u : 4080u) && f.bytes == f.height * f.stride);
      CHECK(f.bayer == (rear ? kPianoCameraGRBG : kPianoCameraBGGR) && f.black == 64);
    }
    CHECK(lease.data && lease.data != buf && !std::memcmp(lease.data,buf,bytes));
    CHECK(live.release(peer,releaseArgs(lease)) && !live.release(peer,releaseArgs(lease)));
    ++leases;
  }
  void liveFrame(const uint8_t *buf, const StreamResult &r, uint64_t seq, uint64_t sof, uint64_t missing)
  {
    TestOps::liveFrame(buf,r,seq,sof,missing);
    publish(buf,nullptr,r,seq,sof,missing);
  }
  void livePix(const uint8_t *buf, const pix::Geometry &g, const StreamResult &r, uint64_t seq, uint64_t sof, uint64_t missing)
  {
    TestOps::livePix(buf,g,r,seq,sof,missing);
    publish(buf,&g,r,seq,sof,missing);
  }
};

static void streams()
{
  L3Rig rig;
  LivePreview live;
  live.service(true,false);
  for (bool pixel : {false,true}) for (auto which : {Sensor::rear,Sensor::front}) {
    const bool rear = which == Sensor::rear;
    auto peer = std::make_unique<LivePeer>(true);
    CHECK(live.start(*peer,rear ? rearArgs : frontArgs,pixel,noWait));
    Feed ops(rig.b,live,*peer);
    ops.reserveDma();
    ops.liveLimit = 2;
    StreamOptions o = pixOptions();
    o.pix = pixel;
    PowerOptions power;
    power.camss = power.votes = true;
    power.mclk24 = rear;
    Survey s = rig.survey();
    Session<Feed> session(ops,power);
    Stream<Feed> stream(ops,session,o);
    const auto result = stream.run(which,rig.loader,rig.pmic,rig.so,s);
    CHECK(result.ok && result.cleanOff && result.bufferFreed && result.wmStopped);
    CHECK(ops.leases == 2 && ops.liveFrames == 2 && ops.pixFrames == (pixel ? 2u : 0u));
    CHECK(rig.b.violations.empty() && !rig.b.smmuFaults && live.finish(*peer,result));
    PianoCameraLiveStatus status{};
    CHECK(live.stop(*peer,status,noWait));
    CHECK(status.state == kPianoCameraStopped && status.cleanOff && status.produced == 2 && !live.unsafe());
    live.close(*peer);
    std::printf("piano preview %s %s, %llu exact leases\n",rear ? "rear" : "front",pixel ? "NV12" : "RAW10",
                (unsigned long long)status.produced);
  }
}

struct PreviewSample {
  StreamResult r{};
  pix::Geometry g{};
  std::vector<uint8_t> payload;
  PreviewSample()
  {
    r.which = Sensor::front;
    r.width = 3264;
    r.height = 1836;
    r.pix = true;
    r.ok = r.cleanOff = true;
    CHECK(pix::plan(r.width,r.height,1920,1080,g));
    payload.resize(g.frameBytes,17);
  }
  bool send(LivePreview &s, LivePeer &p, uint64_t seq, uint64_t sof, uint64_t skipped = 0)
  {
    return s.publish(p,payload.data(),payload.size(),r,&g,seq,sof,skipped,noOp,noOp);
  }
};

static void delivery()
{
  PreviewSample a;
  LivePreview s;
  auto peer = std::make_unique<LivePeer>(true);
  LivePeer &p = *peer;
  auto outsider = std::make_unique<LivePeer>(false);
  CHECK(!s.start(p,frontArgs,true,noWait));
  s.service(true,false);
  CHECK(!s.start(*outsider,frontArgs,true,noWait));
  CHECK(!s.start(p,{1,2},true,noWait) && !s.start(p,{2,3},true,noWait));
  s.service(true,true);
  CHECK(!s.start(p,frontArgs,true,noWait));
  s.service(true,false);
  s.suspend(true);
  CHECK(!s.start(p,frontArgs,true,noWait));
  s.suspend(false);
  CHECK(s.start(p,frontArgs,true,noWait));
  CHECK(!s.start(p,rearArgs,false,noWait) && !s.start(*outsider,rearArgs,false,noWait));
  CHECK(!s.cancelled(p));
  PianoCameraLiveStatus status{};
  CHECK(!s.info(*outsider,status) && s.info(p,status) && status.state == kPianoCameraStarting);
  auto bad = [&](const uint8_t *base, size_t bytes, const StreamResult &r, const pix::Geometry *g) {
    auto forbidden = [] { CHECK(false); };
    CHECK(!s.publish(p,base,bytes,r,g,1,1,0,forbidden,forbidden));
  };
  const auto *src = a.payload.data();
  const size_t n = a.payload.size();
  bad(nullptr,n,a.r,&a.g);
  bad(src,n-1,a.r,&a.g);
  bad(src,n+1,a.r,&a.g);
  bad(src,SIZE_MAX,a.r,&a.g);
  bad(src,n,a.r,nullptr);
  for (int fault = 0; fault < 10; ++fault) {
    auto r = a.r;
    auto g = a.g;
    switch (fault) {
    case 0: r.which = Sensor::rear; break;
    case 1: r.pix = false; break;
    case 2: ++r.width; break;
    case 3: ++r.height; break;
    case 4: ++g.outW; break;
    case 5: ++g.outH; break;
    case 6: --g.stride; break;
    case 7: --g.yBytes; break;
    case 8: ++g.cBytes; break;
    case 9: ++g.frameBytes; break;
    }
    bad(src,n,r,&g);
  }
  CHECK(!a.send(s,p,0,1) && !a.send(s,p,1,0) && !a.send(s,p,1,1,1));
  CHECK(!a.send(s,*outsider,1,1));
  LiveLease leases[3]{};
  for (unsigned i = 0; i < 3; ++i) {
    a.payload.front() = uint8_t(i);
    CHECK(a.send(s,p,i+1,i+10));
    CHECK(!a.send(s,p,i+1,i+11) && !a.send(s,p,i+2,i+10));
  }
  CHECK(!s.lease(*outsider,leases[0]));
  for (unsigned i = 0; i < 3; ++i) {
    CHECK(s.lease(p,leases[i]));
    CHECK(leases[i].frame.sequence == i+1 && leases[i].data && leases[i].data[0] == i);
  }
  LiveLease fresh{};
  CHECK(!s.lease(p,fresh));
  CHECK(!a.send(s,p,4,13));
  auto key = releaseArgs(leases[1]);
  CHECK(!s.release(p,{1,key.slot,key.sequence}) && !s.release(p,{2,3,key.sequence}));
  CHECK(!s.release(p,{2,key.slot,key.sequence + 1}) && !s.release(*outsider,key));
  CHECK(s.release(p,key) && !s.release(p,key));
  CHECK(!a.send(s,p,4,14));
  CHECK(s.paced(p,1));
  a.payload.front() = 93;
  CHECK(a.send(s,p,9,23,2) && s.lease(p,fresh));
  CHECK(fresh.frame.drops == 4 && fresh.frame.slot == key.slot && fresh.data && fresh.data[0] == 93);
  CHECK(!s.release(p,key) && leases[0].data[0] == 0 && leases[2].data[0] == 2);
  CHECK(s.info(p,status) && status.produced == 4 && status.paced == 1 && status.dropped == 4);
  CHECK(!s.stop(p,status,noWait) && !s.lease(p,fresh));
  CHECK(s.release(p,releaseArgs(fresh)) && !s.release(p,releaseArgs(fresh)));
  CHECK(!a.send(s,p,10,24) && !s.paced(p,0));
  CHECK(s.finish(p,a.r) && !s.finish(p,a.r));
  CHECK(s.release(p,releaseArgs(leases[0])) && !s.release(p,releaseArgs(leases[0])));
  CHECK(s.stop(p,status,noWait) && status.state == kPianoCameraStopped);
  CHECK(!s.start(p,frontArgs,true,noWait));
  s.close(p);
  CHECK(!s.info(p,status) && !s.release(p,releaseArgs(leases[2])));
}

static void cancellation()
{
  PreviewSample a;
  for (int action = 0; action < 5; ++action) {
    auto old = std::make_unique<LivePeer>(true);
    auto next = std::make_unique<LivePeer>(true);
    LivePreview s;
    s.service(true,false);
    CHECK(s.start(*old,frontArgs,true,noWait));
    LiveLease lease{};
    CHECK(a.send(s,*old,1,10) && s.lease(*old,lease));
    const auto oldKey = releaseArgs(lease);
    PianoCameraLiveStatus status{};
    int calls = 0;
    auto unlocked = [&] {
      ++calls;
      CHECK(!s.finish(*old,a.r));
      CHECK(!a.send(s,*old,3,30));
      LiveLease invisible{};
      CHECK(!s.lease(*old,invisible));
      switch (action) {
      case 0: s.close(*old); break;
      case 1: s.suspend(true); s.suspend(false); break;
      case 2: CHECK(!s.stop(*old,status,noWait)); break;
      case 3: s.service(false,false); s.service(true,false); break;
      case 4: CHECK(!s.start(*next,rearArgs,false,noWait)); break;
      }
      CHECK(s.cancelled(*old));
    };
    CHECK(!s.publish(*old,a.payload.data(),a.payload.size(),a.r,&a.g,2,20,0,unlocked,noOp));
    CHECK(calls == 1 && !s.lease(*old,lease));
    CHECK(!s.start(*next,frontArgs,true,noWait));
    CHECK(s.finish(*old,a.r));
    if (action != 0) CHECK(s.info(*old,status) && status.produced == 1);
    CHECK(s.start(*next,frontArgs,true,noWait));
    CHECK(!s.info(*old,status) && !s.stop(*old,status,noWait) && !s.finish(*old,a.r));
    CHECK(!s.release(*old,oldKey) && !s.lease(*old,lease));
    a.payload.back() = 78;
    LiveLease other{};
    CHECK(a.send(s,*next,1,10) && s.lease(*next,other));
    CHECK(other.data && lease.data && other.data != lease.data);
    CHECK(lease.data[a.payload.size()-1] == 17 && other.data[a.payload.size()-1] == 78);
    CHECK(!s.release(*old,oldKey) && s.release(*next,releaseArgs(other)));
    a.payload.back() = 17;
    s.close(*old);
    CHECK(!s.cancelled(*next) && s.finish(*next,a.r));
  }
}

static void handover()
{
  PreviewSample a;
  for (int change = 0; change < 6; ++change) {
    auto first = std::make_unique<LivePeer>(true);
    auto second = std::make_unique<LivePeer>(true);
    auto third = std::make_unique<LivePeer>(true);
    LivePreview s;
    s.service(true,false);
    CHECK(s.start(*first,frontArgs,true,noWait));
    bool waited = false;
    auto sleep = [&] {
      CHECK(!waited && s.cancelled(*first));
      waited = true;
      auto res = a.r;
      if (change == 5) { res.ok = false; res.cleanOff = false; }
      CHECK(s.finish(*first,res));
      if (change == 1) s.close(*second);
      if (change == 2) s.suspend(true);
      if (change == 3) s.service(true,true);
      if (change == 4) CHECK(s.start(*third,rearArgs,false,noWait));
      return false; // worker finished at the deadline, recheck the gate
    };
    CHECK(s.start(*second,frontArgs,true,sleep) == (change == 0) && waited);
    CHECK(s.unsafe() == (change == 5));
    if (!change) CHECK(s.finish(*second,a.r));
    if (change == 4) {
      CHECK(!s.cancelled(*third) && !s.finish(*third,a.r));
      auto rear = a.r;
      rear.which = Sensor::rear;
      CHECK(s.finish(*third,rear));
    }
  }
  auto p = std::make_unique<LivePeer>(true);
  auto next = std::make_unique<LivePeer>(true);
  LivePreview s;
  s.service(true,false);
  CHECK(s.start(*p,frontArgs,true,noWait));
  PianoCameraLiveStatus outer{},inner{};
  auto finish = [&] {
    CHECK(s.finish(*p,a.r));
    CHECK(!s.start(*next,rearArgs,false,noWait));
    return true;
  };
  auto nested = [&] {
    CHECK(s.stop(*p,inner,finish));
    CHECK(!s.start(*next,rearArgs,false,noWait));
    return true;
  };
  CHECK(s.stop(*p,outer,nested) && outer.state == kPianoCameraStopped && inner.state == outer.state);
  CHECK(s.start(*next,frontArgs,true,noWait));
  CHECK(s.finish(*next,a.r));
}

static void faults()
{
  for (int fault = 0; fault < 5; ++fault) {
    LivePreview s;
    s.service(true,false);
    auto p = std::make_unique<LivePeer>(true);
    auto next = std::make_unique<LivePeer>(true);
    CHECK(s.start(*p,frontArgs,false,noWait));
    StreamResult r{};
    r.which = Sensor::front;
    r.cleanOff = fault != 0;
    r.failure = fault == 1 ? StreamFailure::guard : StreamFailure::refused;
    if (fault == 2) r.fault.fsr = 2;
    if (fault == 3) r.fault.fsr = 1; // outside the fault mask
    CHECK(s.finish(*p,r));
    PianoCameraLiveStatus status{};
    CHECK(s.info(*p,status) && status.state == kPianoCameraFailed);
    CHECK(status.guardFault == (fault == 1) && status.smmuFault == (fault == 2 ? 2u : 0u));
    CHECK(s.unsafe() == (fault < 3));
    s.suspend(true);
    s.suspend(false);
    CHECK(s.start(*next,rearArgs,false,noWait) == (fault >= 3));
    if (fault >= 3) {
      r.which = Sensor::rear;
      CHECK(s.finish(*next,r));
    }
  }
}

// Inject on the real simulated stream, not on the final status structure. A write
// across the guard or a translating-bank fault must fence DMA and refuse the next peer.
static void quarantined()
{
  for (bool smmu : {false,true}) {
    L3Rig rig;
    LivePreview live;
    live.service(true,false);
    auto peer = std::make_unique<LivePeer>(true);
    CHECK(live.start(*peer,frontArgs,false,noWait));
    Feed ops(rig.b,live,*peer);
    ops.reserveDma();
    ops.liveLimit = 2;
    bool injected = false;
    if (!smmu) rig.b.extraLines = 1;
    else ops.invalidateHook = [&](const void *, uint64_t) {
      if (injected) return;
      const unsigned pages = 1u << (((rig.b.v(kSmmu + iova::kIdr1) >> 28) & 7u) + 1);
      for (unsigned i = 0; i < 128; ++i) {
        if (rig.b.v(kSmmu + iova::smrOffset(i)) != (0x80000000u | kCamStream)) continue;
        const unsigned bank = rig.b.v(kSmmu + iova::s2crOffset(i)) & 0xffu;
        rig.b.r[kSmmu + (pages + bank) * 4096 + iova::kCbFsr] = 2;
        injected = true;
      }
    };
    auto opt = pixOptions();
    opt.pix = false;
    PowerOptions power;
    power.camss = power.votes = true;
    Survey survey = rig.survey();
    Session<Feed> session(ops,power);
    Stream<Feed> stream(ops,session,opt);
    const auto r = stream.run(Sensor::front,rig.loader,rig.pmic,rig.so,survey);
    CHECK(injected == smmu && r.failure == (smmu ? StreamFailure::smmu : StreamFailure::guard));
    CHECK(!ops.leases && !r.cleanOff && !r.bufferFreed && ops.dmaReserve.busy() && rig.b.violations.empty());
    CHECK(live.finish(*peer,r) && live.unsafe());
    PianoCameraLiveStatus status{};
    CHECK(live.info(*peer,status) && status.state == kPianoCameraFailed && !status.produced);
    CHECK(status.guardFault == !smmu && status.smmuFault == (smmu ? 2u : 0u));
    auto second = std::make_unique<LivePeer>(true);
    CHECK(!live.start(*second,rearArgs,false,noWait));
  }
}

static void rawShape()
{
  LivePreview s;
  s.service(true,false);
  auto p = std::make_unique<LivePeer>(true);
  CHECK(s.start(*p,rearArgs,false,noWait));
  StreamResult r{};
  r.which = Sensor::rear;
  r.width = 4080;
  r.height = 3072;
  r.frameBytes = 5104 * 3072;
  std::vector<uint8_t> sample(r.frameBytes,51);
  auto fail = [] { CHECK(false); };
  CHECK(!s.publish(*p,sample.data(),sample.size()-1,r,nullptr,1,2,0,fail,fail));
  r.frameBytes -= 4;
  CHECK(!s.publish(*p,sample.data(),sample.size(),r,nullptr,1,2,0,fail,fail));
  r.frameBytes += 4;
  CHECK(s.publish(*p,sample.data(),sample.size(),r,nullptr,1,2,0,noOp,noOp));
  LiveLease lease{};
  CHECK(s.lease(*p,lease) && lease.data && lease.data != sample.data());
  std::fill(sample.begin(),sample.end(),99);
  CHECK(lease.data && lease.data[0] == 51 && lease.data[sample.size()-1] == 51);
  CHECK(s.release(*p,releaseArgs(lease)));
  auto lock = [&] { s.suspend(true); };   // cancellation between copy completion and publication
  CHECK(!s.publish(*p,sample.data(),sample.size(),r,nullptr,2,3,0,noOp,lock));
  PianoCameraLiveStatus status{};
  CHECK(s.info(*p,status) && status.produced == 1 && !s.lease(*p,lease));
  r.cleanOff = true;
  CHECK(s.finish(*p,r));
}

int main()
{
  rawShape();
  delivery();
  cancellation();
  handover();
  faults();
  if (failures) return 1;
  std::puts("preview admission, leases, cancellation, handover and fault checks PASS");
  streams();
  quarantined();
  if (!failures) std::puts("preview stream guard and SMMU quarantine PASS");
  return failures != 0;
}
