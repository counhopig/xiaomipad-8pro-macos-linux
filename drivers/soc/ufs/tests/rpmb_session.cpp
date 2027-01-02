// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-state Clang ASan+UBSan host tests for NativeUfs read-only RPMB session logic
// (UfsRpmbSession.h, RootTransportLayout.h, RootUnmap.h, UfsSlotPool).
// Zero hardware simulation, zero fake MMIO, and zero simulated hardware transfers: exercises
// only real production validators, state transitions, delivery synchronization, and escrow.
//
// Coverage:
//   1. Default OFF, unverified owner, Unknown/Occupied channel fail-closed, zero entropy refusal
//   2. JEDEC descriptor query whitelist, 4-way length consistency, and strict descriptor parser
//   3. Layer 1 (upper request boundary) independent counterexamples (writes, unknown, malformed, overflow)
//   4. Layer 2 (lower command boundary) independent counterexamples, mandatory pre-bound range
//      (no self-derivation, immutable once bound), per-stage slot/op binding, and normal Query/LUN routing
//   5. Claim & submitted-stage unique ownership counterexamples: wrong claim ticket never mutates
//      real claim, unsubmitted/duplicate/wrong-owner completions rejected, post-revoke wind-down
//   6. Delivery length from bound transaction, release ordering & premature-delivery exclusion:
//      external expectedBlocks tamper rejected, wipe + 0-length publish BEFORE release,
//      valid-length publish BEFORE release, unmatched old request NEVER overwrites new
//      session's output buffer, and premature delivery while stageSubmitted_ is in flight
//      (both normal and post-revoke) is rejected without clearing in-flight state
//   7. DMA slot escrow Scrubbing stage & per-occupation ScrubTicket/ScrubReceipt: skip
//      beginRelease, duplicate release, re-entry during Scrubbing, same-slot Round-2 replay of
//      Round-1 stale receipt (rejected, stays Scrubbing), oversized (> 128 KiB) scrub request
//      (rejected, out-of-range sentinel bytes untouched), nullptr / 0-length / short-length
//      quarantine, full 128 KiB (kDataMax = 131072 B) wipe, and 4 pending-ownership counterexamples
//   8. Multi-threaded pure-state concurrency interleaving stress (2,000 rounds)
#ifndef NATIVE_UFS_DATA_WRITES
#define NATIVE_UFS_DATA_WRITES 0
#endif

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "RootUnmap.h"
#include "UfsAsyncQueue.h"
#include "UfsRpmbSession.h"

namespace {

#include "RootTransportLayout.h"

static_assert (kDataMax == 131072u, "RootTransportLayout.h kDataMax must be 131072 bytes (128 KiB)");
static_assert (ufs_rpmb::kMaxTransferBytes <= kDataMax, "RPMB max transfer must fit kDataMax");

ufs_rpmb::DescriptorInfo makeValidDesc (uint32_t sectors512 = 32768u, uint16_t maxFrames = 16u)
{
  ufs_rpmb::DescriptorInfo d = {};
  d.verified = true;
  d.specVersion = 0x0310u;
  d.rpmbReadWriteSize = static_cast<uint8_t> (maxFrames);
  d.logicalBlockSizeLog2 = 0x08u;
  d.maxFramesPerTransfer = maxFrames;
  d.region0Sectors512 = sectors512;
  d.totalSectors512 = sectors512;
  d.logicalBlocks = uint64_t (sectors512) * 2u;
  return d;
}

void makeReadFrame (uint8_t frame[ufs_rpmb::kFrameBytes], uint16_t reqType,
                    uint16_t addr = 0u, uint16_t count = 0u)
{
  std::memset (frame, 0, ufs_rpmb::kFrameBytes);
  frame[ufs_rpmb::kFrameNonceOffset] = 0x42u;
  ufs_rpmb::storeBe16 (frame + ufs_rpmb::kFrameBlockAddrOffset, addr);
  ufs_rpmb::storeBe16 (frame + ufs_rpmb::kFrameBlockCountOffset, count);
  ufs_rpmb::storeBe16 (frame + ufs_rpmb::kFrameReqTypeOffset, reqType);
}

void makeValidDescriptors (std::vector<uint8_t> &dev, std::vector<uint8_t> &geo,
                           std::vector<uint8_t> &unit, uint16_t specVer = 0x0310u,
                           uint8_t rwSize = 16u, uint8_t lblkLog2 = 0x08u,
                           uint64_t blocks = 65536u, uint8_t regionEnable = 0x00u,
                           uint8_t region0Units = 128u)
{
  dev.assign (ufs_rpmb::kDeviceDescMinBytes, 0u);
  dev[0] = static_cast<uint8_t> (dev.size ());
  dev[1] = ufs_rpmb::kDescIdnDevice;
  ufs_rpmb::storeBe16 (dev.data () + 16, specVer);

  geo.assign (ufs_rpmb::kGeometryDescMinBytes, 0u);
  geo[0] = static_cast<uint8_t> (geo.size ());
  geo[1] = ufs_rpmb::kDescIdnGeometry;
  geo[23] = rwSize;

  unit.assign (ufs_rpmb::kUnitDescMinBytes, 0u);
  unit[0] = static_cast<uint8_t> (unit.size ());
  unit[1] = ufs_rpmb::kDescIdnUnit;
  unit[2] = ufs_rpmb::kRpmbLun;
  unit[3] = 0x01u;
  unit[9] = regionEnable;
  unit[10] = lblkLog2;
  ufs_rpmb::storeBe32 (unit.data () + 11, static_cast<uint32_t> (blocks >> 32));
  ufs_rpmb::storeBe32 (unit.data () + 15, static_cast<uint32_t> (blocks & 0xffffffffu));
  unit[19] = region0Units;
}

void makeQueryUcd (uint8_t ucd[32], uint8_t fn, uint8_t op, uint8_t idn,
                   uint8_t idx, uint8_t sel, uint16_t len)
{
  std::memset (ucd, 0, 32u);
  ucd[0] = 0x16u;
  ucd[5] = fn;
  ucd[12] = op;
  ucd[13] = idn;
  ucd[14] = idx;
  ucd[15] = sel;
  ufs_rpmb::storeBe16 (ucd + 18, len);
}

void makeScsiUcd (uint8_t ucd[32], uint8_t lun, uint8_t flags, const uint8_t *cdb,
                  unsigned cdbLen, uint32_t xferBytes)
{
  std::memset (ucd, 0, 32u);
  ucd[0] = 0x01u;
  ucd[1] = flags;
  ucd[2] = lun;
  ufs_rpmb::storeBe32 (ucd + 12, xferBytes);
  std::memcpy (ucd + 16, cdb, cdbLen);
}

// ----------------------------------------------------------------------------
// T1: Default OFF, unverified owner, Unknown/Occupied channel, zero entropy
// ----------------------------------------------------------------------------
__attribute__ ((noinline)) void testDefaultOffOwnerChannelAndEntropy ()
{
  using namespace ufs_rpmb;
  auto sm = std::make_unique<SessionManager> ();
  sm->reset (false);
  assert (!sm->isEnabled ());

  const OwnerProof proof { 0x1001u, 1u, 0x9001u };
  ClaimTicket ct = {};
  assert (sm->claimBegin (proof, true, ChannelState::Free, true, &ct) == SessionError::disabled);
  assert (!ct.valid ());

  sm->reset (true);
  assert (sm->claimBegin (proof, false, ChannelState::Free, true, &ct) == SessionError::unverifiedOwner);
  assert (sm->claimBegin ({ 0u, 1u, 1u }, true, ChannelState::Free, true, &ct) == SessionError::unverifiedOwner);
  assert (sm->claimBegin ({ 1u, 0u, 1u }, true, ChannelState::Free, true, &ct) == SessionError::unverifiedOwner);
  assert (sm->claimBegin ({ 1u, 1u, 0u }, true, ChannelState::Free, true, &ct) == SessionError::unverifiedOwner);
  assert (sm->claimBegin (proof, true, ChannelState::Unknown, true, &ct) == SessionError::channelUnverified);
  assert (sm->claimBegin (proof, true, ChannelState::Occupied, true, &ct) == SessionError::channelOccupied);
  assert (!sm->isActive () && !sm->isClaimInProgress ());

  assert (sm->claimBegin (proof, true, ChannelState::Free, true, &ct) == SessionError::ok);
  LeaseToken lease = {};
  assert (sm->claimFinish (ct, makeValidDesc (), 0u, true, &lease) == SessionError::entropyUnavailable);
  assert (!sm->isActive () && !lease.valid ());
}

// ----------------------------------------------------------------------------
// T2: Descriptor query whitelist, 4-way length check, and strict parser
// ----------------------------------------------------------------------------
__attribute__ ((noinline)) void testDescriptorsAndWhitelist ()
{
  using namespace ufs_rpmb;
  assert (descriptorQueryAllowed (kQueryOpReadDescriptor, kDescIdnDevice, 0u, 0u, kUfsDescriptorMaxBytes));
  assert (descriptorQueryAllowed (kQueryOpReadDescriptor, kDescIdnGeometry, 0u, 0u, kUfsDescriptorMaxBytes));
  assert (descriptorQueryAllowed (kQueryOpReadDescriptor, kDescIdnUnit, kRpmbLun, 0u, kUfsDescriptorMaxBytes));

  assert (!descriptorQueryAllowed (0x02u, kDescIdnDevice, 0u, 0u, 255u));
  assert (!descriptorQueryAllowed (0x06u, kDescIdnDevice, 0u, 0u, 255u));
  assert (!descriptorQueryAllowed (kQueryOpReadDescriptor, 0x01u, 0u, 0u, 255u));
  assert (!descriptorQueryAllowed (kQueryOpReadDescriptor, kDescIdnUnit, 0u, 0u, 255u));
  assert (!descriptorQueryAllowed (kQueryOpReadDescriptor, kDescIdnUnit, 0xD0u, 0u, 255u));
  assert (!descriptorQueryAllowed (kQueryOpReadDescriptor, kDescIdnDevice, 1u, 0u, 255u));
  assert (!descriptorQueryAllowed (kQueryOpReadDescriptor, kDescIdnDevice, 0u, 1u, 255u));
  assert (!descriptorQueryAllowed (kQueryOpReadDescriptor, kDescIdnDevice, 0u, 0u, kDeviceDescMinBytes - 1u));
  assert (!descriptorQueryAllowed (kQueryOpReadDescriptor, kDescIdnDevice, 0u, 0u, 256u));
  assert (!descriptorQueryAllowed (kQueryOpReadDescriptor, kDescIdnDevice, 0u, 0u, 100u, 64u));

  assert (validateDescriptorResponseLengths (255u, 0x40u, 0x40u, 0x40u, kDeviceDescMinBytes, kQueryResponseDataMax));
  assert (!validateDescriptorResponseLengths (255u, 0x40u, 0x41u, 0x40u, kDeviceDescMinBytes, kQueryResponseDataMax));
  assert (!validateDescriptorResponseLengths (255u, 0x40u, 0x40u, 0x3fu, kDeviceDescMinBytes, kQueryResponseDataMax));
  assert (!validateDescriptorResponseLengths (0x40u, 0x41u, 0x41u, 0x41u, kDeviceDescMinBytes, kQueryResponseDataMax));
  assert (!validateDescriptorResponseLengths (255u, 0x22u, 0x22u, 0x22u, kUnitDescMinBytes, kQueryResponseDataMax));
  assert (!validateDescriptorResponseLengths (255u, 0x40u, 0x40u, 0x40u, kDeviceDescMinBytes, 0u));

  std::vector<uint8_t> dev, geo, unit;
  DescriptorInfo info = {};
  makeValidDescriptors (dev, geo, unit, 0x0310u, 32u, 0x08u, 65536u, 0x02u, 64u);
  assert (parseDescriptors (dev.data (), dev.size (), geo.data (), geo.size (), unit.data (), unit.size (), &info) ==
          DescReject::none);
  assert (info.verified && info.maxFramesPerTransfer == kMaxReadBlocks && info.region0Sectors512 == 64u * 256u);

  makeValidDescriptors (dev, geo, unit, 0x0210u, 8u, 0x09u, 4096u, 0x00u, 0u);
  assert (parseDescriptors (dev.data (), dev.size (), geo.data (), geo.size (), unit.data (), unit.size (), &info) ==
          DescReject::none);
  assert (info.verified && info.maxFramesPerTransfer == 8u && info.region0Sectors512 == 4096u);

  makeValidDescriptors (dev, geo, unit, 0x0190u);
  assert (parseDescriptors (dev.data (), dev.size (), geo.data (), geo.size (), unit.data (), unit.size (), &info) ==
          DescReject::unsupportedSpecVersion);
  makeValidDescriptors (dev, geo, unit, 0x0310u, 0u);
  assert (parseDescriptors (dev.data (), dev.size (), geo.data (), geo.size (), unit.data (), unit.size (), &info) ==
          DescReject::zeroReadWriteSize);
  makeValidDescriptors (dev, geo, unit, 0x0310u, 16u, 0x08u, 65536u, 0x10u, 64u);
  assert (parseDescriptors (dev.data (), dev.size (), geo.data (), geo.size (), unit.data (), unit.size (), &info) ==
          DescReject::unsupportedAdvancedRpmb);
  makeValidDescriptors (dev, geo, unit, 0x0310u, 16u, 0x08u, 65536u, 0x20u, 64u);
  assert (parseDescriptors (dev.data (), dev.size (), geo.data (), geo.size (), unit.data (), unit.size (), &info) ==
          DescReject::invalidRegionEnableReservedBits);
  makeValidDescriptors (dev, geo, unit, 0x0310u, 16u, 0x08u, 65536u, 0x02u, 0u);
  assert (parseDescriptors (dev.data (), dev.size (), geo.data (), geo.size (), unit.data (), unit.size (), &info) ==
          DescReject::region0SizeZeroInMultiRegion);
  makeValidDescriptors (dev, geo, unit, 0x0310u, 16u, 0x08u, 512u, 0x00u, 2u);
  assert (parseDescriptors (dev.data (), dev.size (), geo.data (), geo.size (), unit.data (), unit.size (), &info) ==
          DescReject::region0ExceedsLuCapacity);
  makeValidDescriptors (dev, geo, unit);
  unit[3] = 0x00u;
  assert (parseDescriptors (dev.data (), dev.size (), geo.data (), geo.size (), unit.data (), unit.size (), &info) ==
          DescReject::luDisabled);
  makeValidDescriptors (dev, geo, unit);
  unit[10] = 0x0au;
  assert (parseDescriptors (dev.data (), dev.size (), geo.data (), geo.size (), unit.data (), unit.size (), &info) ==
          DescReject::invalidLogicalBlockSize);
  makeValidDescriptors (dev, geo, unit, 0x0310u, 16u, 0x08u, 3u, 0u, 0u);
  assert (parseDescriptors (dev.data (), dev.size (), geo.data (), geo.size (), unit.data (), unit.size (), &info) ==
          DescReject::zeroOrInconsistentCapacity);
}

// ----------------------------------------------------------------------------
// T3: Layer 1 (Upper Request Boundary) independent counterexamples
// ----------------------------------------------------------------------------
__attribute__ ((noinline)) ufs_rpmb::Reject checkReadReq (
    const uint8_t *frame, uint32_t frameBytes, uint16_t blocks, uint8_t *out, uint32_t outCap,
    const ufs_rpmb::DescriptorInfo &desc, ufs_rpmb::ValidatedReadRequest *val = nullptr)
{
  const ufs_rpmb::ReadRequest req { frame, frameBytes, blocks, out, outCap };
  return ufs_rpmb::validateReadRequest (req, desc, val);
}

__attribute__ ((noinline)) void testLayer1UpperRequestValidation ()
{
  using namespace ufs_rpmb;
  const DescriptorInfo desc = makeValidDesc (1024u, 8u);
  std::vector<uint8_t> frameVec (kFrameBytes, 0u);
  std::vector<uint8_t> outVec (kMaxTransferBytes, 0u);
  uint8_t *frame = frameVec.data ();
  uint8_t *out = outVec.data ();
  const uint32_t outCap = static_cast<uint32_t> (outVec.size ());
  ValidatedReadRequest val = {};

  makeReadFrame (frame, kReqReadCounter, 0u, 0u);
  assert (checkReadReq (frame, kFrameBytes, 1u, out, kFrameBytes, desc, &val) == Reject::none);
  assert (val.reqType == kReqReadCounter && val.expectedBytes == kFrameBytes);

  makeReadFrame (frame, kReqAuthRead, 1020u, 4u);
  assert (checkReadReq (frame, kFrameBytes, 4u, out, 4u * kFrameBytes, desc, &val) == Reject::none);
  assert (val.reqType == kReqAuthRead && val.startBlock == 1020u && val.blockCount == 4u &&
          val.expectedBytes == 4u * kFrameBytes);

  static constexpr uint16_t kForbiddenTypes[] = { kReqWriteKey, kReqAuthWrite, kReqReadResult };
  for (uint16_t forbidden : kForbiddenTypes) {
    makeReadFrame (frame, forbidden, 0u, 1u);
    assert (checkReadReq (frame, kFrameBytes, 1u, out, outCap, desc) ==
            Reject::writeFrameForbidden);
  }
  static constexpr uint16_t kUnknownTypes[] = { 0x0000u, 0x0006u, 0x0200u, 0x0400u, 0xffffu };
  for (uint16_t unknown : kUnknownTypes) {
    makeReadFrame (frame, unknown, 0u, 1u);
    assert (checkReadReq (frame, kFrameBytes, 1u, out, outCap, desc) ==
            Reject::unknownFrameReqType);
  }

  makeReadFrame (frame, kReqAuthRead, 0u, 1u);
  storeBe16 (frame + kFrameResultOffset, 1u);
  assert (checkReadReq (frame, kFrameBytes, 1u, out, outCap, desc) == Reject::malformedFrame);

  makeReadFrame (frame, kReqAuthRead, 0u, 1u);
  storeBe32 (frame + kFrameWriteCounterOffset, 7u);
  assert (checkReadReq (frame, kFrameBytes, 1u, out, outCap, desc) == Reject::malformedFrame);

  makeReadFrame (frame, kReqAuthRead, 0u, 1u);
  frame[kFrameMacOffset + 5] = 0x01u;
  assert (checkReadReq (frame, kFrameBytes, 1u, out, outCap, desc) == Reject::malformedFrame);

  makeReadFrame (frame, kReqReadCounter, 0u, 0u);
  frame[kFrameDataOffset + 12] = 0x99u;
  assert (checkReadReq (frame, kFrameBytes, 1u, out, outCap, desc) == Reject::malformedFrame);

  makeReadFrame (frame, kReqAuthRead, 0u, 1u);
  assert (checkReadReq (nullptr, kFrameBytes, 1u, out, outCap, desc) == Reject::invalidTransferLength);
  assert (checkReadReq (frame, kFrameBytes, 1u, nullptr, outCap, desc) == Reject::invalidTransferLength);
  assert (checkReadReq (frame, kFrameBytes - 1u, 1u, out, outCap, desc) == Reject::invalidTransferLength);
  assert (checkReadReq (frame, kFrameBytes, 1u, out, kFrameBytes - 1u, desc) == Reject::invalidTransferLength);
  assert (checkReadReq (frame, kFrameBytes, 0u, out, outCap, desc) == Reject::outOfBounds);
  assert (checkReadReq (frame, kFrameBytes, 9u, out, outCap, desc) == Reject::outOfBounds);
  assert (checkReadReq (frame, kFrameBytes, 0xffffu, out, outCap, desc) == Reject::outOfBounds);

  makeReadFrame (frame, kReqAuthRead, 0u, 2u);
  assert (checkReadReq (frame, kFrameBytes, 4u, out, outCap, desc) == Reject::outOfBounds);
  makeReadFrame (frame, kReqAuthRead, 1020u, 5u);
  assert (checkReadReq (frame, kFrameBytes, 5u, out, outCap, desc) == Reject::outOfBounds);

  const DescriptorInfo bigDesc = makeValidDesc (65536u, 16u);
  makeReadFrame (frame, kReqAuthRead, 0xffffu, 2u);
  assert (checkReadReq (frame, kFrameBytes, 2u, out, outCap, bigDesc) == Reject::outOfBounds);

  makeReadFrame (frame, kReqReadCounter, 1u, 0u);
  assert (checkReadReq (frame, kFrameBytes, 1u, out, outCap, desc) == Reject::outOfBounds);
  makeReadFrame (frame, kReqReadCounter, 0u, 2u);
  assert (checkReadReq (frame, kFrameBytes, 1u, out, outCap, desc) == Reject::outOfBounds);
  const DescriptorInfo unverifiedDesc = {};
  assert (checkReadReq (frame, kFrameBytes, 1u, out, outCap, unverifiedDesc) ==
          Reject::descriptorNotVerified);
}

// ----------------------------------------------------------------------------
// T4: Layer 2 independent counterexamples, mandatory pre-bound range & slot/op,
//     immutable binding, and normal Query / LUN routing preservation
// ----------------------------------------------------------------------------
__attribute__ ((noinline)) void testLayer2RoutingAndUnmap ()
{
  using namespace ufs_rpmb;

  uint8_t ucd[32];
  static constexpr uint8_t kNormalQueryOps[] = { 0x03u, 0x05u, 0x06u };
  for (uint8_t normalQueryOp : kNormalQueryOps) {
    makeQueryUcd (ucd, 0x01u, normalQueryOp, 0x02u, 0u, 0u, 0u);
    assert (classifyTransferRoute (ucd) == TransferRoute::normalPath);
  }
  makeQueryUcd (ucd, 0x01u, kQueryOpReadDescriptor, kDescIdnUnit, kRpmbLun, 0u, 255u);
  assert (classifyTransferRoute (ucd) == TransferRoute::rpmbQueryDescriptor);

  uint8_t spoCdb[kSecurityCdbBytes];
  buildSecurityCdb (spoCdb, kScsiSecurityProtocolOut, kFrameBytes);
  static constexpr uint8_t kNormalLuns[] = { 0u, 1u, 5u, 0xD0u };
  for (uint8_t normalLun : kNormalLuns) {
    makeScsiUcd (ucd, normalLun, 0x20u, spoCdb, sizeof (spoCdb), kFrameBytes);
    assert (classifyTransferRoute (ucd) == TransferRoute::normalPath);
  }
  makeScsiUcd (ucd, kRpmbLun, 0x20u, spoCdb, sizeof (spoCdb), kFrameBytes);
  assert (classifyTransferRoute (ucd) == TransferRoute::rpmbLunCommand);

  uint8_t unmapCdb[10], unmapData[kUfsUnmapListBytes];
  uint64_t uLba = 0;
  uint32_t uBlocks = 0;
  ufsUnmapCommand (unmapCdb, unmapData, 1024u, 4u);
  assert (ufsUnmapAllowed (unmapCdb, unmapData, kUfsUnmapListBytes, 1016u, 5000u, &uLba, &uBlocks));
  assert (!ufsUnmapAllowed (unmapCdb, unmapData, kUfsUnmapListBytes, 1025u, 5000u, &uLba, &uBlocks));
}

__attribute__ ((noinline)) void testLayer2ProbeStage (
    ufs_rpmb::SessionManager &sm, const ufs_rpmb::OwnerProof &owner,
    const ufs_rpmb::DescriptorInfo &desc, ufs_rpmb::LeaseToken *outLease)
{
  using namespace ufs_rpmb;
  uint8_t ucd[32];
  ClaimTicket ct = {};
  assert (sm.claimBegin (owner, true, ChannelState::Free, true, &ct) == SessionError::ok);

  makeQueryUcd (ucd, 0x01u, kQueryOpReadDescriptor, kDescIdnUnit, kRpmbLun, 0u, 255u);
  assert (validateLowerQueryDescriptor (sm.lowerGateSnapshot (), 2u, ucd, 0u, 0u, 0u) ==
          Reject::unboundStageOrSlot);

  assert (sm.bindProbeStage (ct, 2u, kDescIdnUnit, kRpmbLun, 255u, true) == SessionError::ok);
  assert (validateLowerQueryDescriptor (sm.lowerGateSnapshot (), 3u, ucd, 0u, 0u, 0u) ==
          Reject::unboundStageOrSlot);
  assert (validateLowerQueryDescriptor (sm.lowerGateSnapshot (), 2u, ucd, 0u, 0u, 1u) ==
          Reject::nonBouncePrdsForbidden);
  uint8_t wrongQ[32];
  makeQueryUcd (wrongQ, 0x01u, kQueryOpReadDescriptor, kDescIdnDevice, 0u, 0u, 255u);
  assert (validateLowerQueryDescriptor (sm.lowerGateSnapshot (), 2u, wrongQ, 0u, 0u, 0u) ==
          Reject::forbiddenOpcode);
  assert (validateLowerQueryDescriptor (sm.lowerGateSnapshot (), 2u, ucd, 0u, 0u, 0u) == Reject::none);

  StageSubmitToken probeTok = {};
  assert (sm.armProbeSubmit (ct, 3u, true, &probeTok) == SessionError::invalidStageOrder);
  assert (sm.armProbeSubmit (ct, 2u, true, &probeTok) == SessionError::ok && probeTok.valid ());
  assert (sm.completeProbeStage (ct, probeTok) == SessionError::ok);

  assert (sm.claimFinish (ct, desc, 0x55aa1234ULL, true, outLease) == SessionError::ok);
}

__attribute__ ((noinline)) void testLayer2RangeBindingAndSpoStage (
    ufs_rpmb::SessionManager &sm, const ufs_rpmb::TxnTicket &txn, uint8_t *slotData)
{
  using namespace ufs_rpmb;
  uint8_t ucd[32];
  uint8_t spoCdb[kSecurityCdbBytes];
  buildSecurityCdb (spoCdb, kScsiSecurityProtocolOut, kFrameBytes);

  // Unbound range rejected at both bindTxnStage and Layer 2 validateLowerCommand (no self-derivation).
  assert (sm.bindTxnStage (txn, 1u, LowerOp::securityProtocolOut, true) == SessionError::invalidRange);
  makeReadFrame (slotData, kReqAuthRead, 10u, 2u);
  makeScsiUcd (ucd, kRpmbLun, 0x20u, spoCdb, sizeof (spoCdb), kFrameBytes);
  LowerGateState unboundGate = sm.lowerGateSnapshot ();
  unboundGate.stageBound = true;
  unboundGate.stageSlot = 1u;
  unboundGate.stageOp = LowerOp::securityProtocolOut;
  unboundGate.boundRangeValid = false;
  assert (validateLowerCommand (unboundGate, 1u, ucd, slotData, 1u, kFrameBytes, 0u, kDataMax) ==
          Reject::unboundRange);

  TxnTicket staleTxn = txn;
  staleTxn.controllerEpoch ^= 1u;
  const ValidatedReadRequest goodRange { kReqAuthRead, 1022u, 2u, 2u * kFrameBytes };
  const ValidatedReadRequest oobRange { kReqAuthRead, 1022u, 4u, 4u * kFrameBytes };
  assert (sm.bindReadRange (staleTxn, goodRange, true) == SessionError::staleLease);
  assert (sm.bindReadRange (txn, oobRange, true) == SessionError::invalidRange);
  assert (sm.bindReadRange (txn, goodRange, true) == SessionError::ok);
  const ValidatedReadRequest secondRange { kReqReadCounter, 0u, 1u, kFrameBytes };
  assert (sm.bindReadRange (txn, secondRange, true) == SessionError::alreadyBound);
  assert (sm.bindTxnStage (txn, 1u, LowerOp::securityProtocolIn, true) == SessionError::invalidStageOrder);

  assert (sm.bindTxnStage (txn, 1u, LowerOp::securityProtocolOut, true) == SessionError::ok);
  const LowerGateState spoGate = sm.lowerGateSnapshot ();
  makeReadFrame (slotData, kReqAuthRead, 1022u, 2u);
  makeScsiUcd (ucd, kRpmbLun, 0x20u, spoCdb, sizeof (spoCdb), kFrameBytes);
  assert (validateLowerCommand (spoGate, 2u, ucd, slotData, 1u, kFrameBytes, 0u, kDataMax) ==
          Reject::unboundStageOrSlot);
  assert (validateLowerCommand (spoGate, 1u, ucd, slotData, 1u, kFrameBytes, 1u, kDataMax) ==
          Reject::nonBouncePrdsForbidden);
  assert (validateLowerCommand (spoGate, 1u, ucd, slotData, 2u, kFrameBytes, 0u, kDataMax) ==
          Reject::wrongStageOp);

  static constexpr uint16_t kBadTypes[] = { kReqWriteKey, kReqAuthWrite, kReqReadResult };
  for (uint16_t badType : kBadTypes) {
    makeReadFrame (slotData, badType, 1022u, 2u);
    assert (validateLowerCommand (spoGate, 1u, ucd, slotData, 1u, kFrameBytes, 0u, kDataMax) ==
            Reject::writeFrameForbidden);
  }
  static constexpr uint16_t kUnkTypes[] = { 0x0000u, 0x0006u, 0x0400u, 0xffffu };
  for (uint16_t unk : kUnkTypes) {
    makeReadFrame (slotData, unk, 1022u, 2u);
    assert (validateLowerCommand (spoGate, 1u, ucd, slotData, 1u, kFrameBytes, 0u, kDataMax) ==
            Reject::unknownFrameReqType);
  }
  makeReadFrame (slotData, kReqAuthRead, 1022u, 2u);
  slotData[kFrameDataOffset] = 0x55u;
  assert (validateLowerCommand (spoGate, 1u, ucd, slotData, 1u, kFrameBytes, 0u, kDataMax) ==
          Reject::malformedFrame);

  makeReadFrame (slotData, kReqAuthRead, 1020u, 2u);
  assert (validateLowerCommand (spoGate, 1u, ucd, slotData, 1u, kFrameBytes, 0u, kDataMax) ==
          Reject::outOfBounds);

  const uint8_t wr10[10] = { 0x2au, 0, 0, 0, 0, 1, 0, 0, 1, 0 };
  makeScsiUcd (ucd, kRpmbLun, 0x20u, wr10, 10u, kFrameBytes);
  makeReadFrame (slotData, kReqAuthRead, 1022u, 2u);
  assert (validateLowerCommand (spoGate, 1u, ucd, slotData, 1u, kFrameBytes, 0u, kDataMax) ==
          Reject::forbiddenOpcode);

  makeScsiUcd (ucd, kRpmbLun, 0x20u, spoCdb, sizeof (spoCdb), kFrameBytes);
  assert (validateLowerCommand (spoGate, 1u, ucd, slotData, 1u, kFrameBytes, 0u, kDataMax) == Reject::none);
  StageSubmitToken spoTok = {};
  assert (sm.armTxnSubmit (txn, 1u, LowerOp::securityProtocolOut, true, &spoTok) == SessionError::ok);
  assert (sm.completeTxnStage (txn, spoTok, true) == SessionError::ok);
}

__attribute__ ((noinline)) void testLayer2SpiStage (
    ufs_rpmb::SessionManager &sm, const ufs_rpmb::TxnTicket &txn)
{
  using namespace ufs_rpmb;
  uint8_t ucd[32];
  uint8_t spiCdb[kSecurityCdbBytes];
  buildSecurityCdb (spiCdb, kScsiSecurityProtocolIn, 2u * kFrameBytes);

  assert (sm.bindTxnStage (txn, 3u, LowerOp::securityProtocolOut, true) == SessionError::invalidStageOrder);
  assert (sm.bindTxnStage (txn, 3u, LowerOp::securityProtocolIn, true) == SessionError::ok);
  const LowerGateState spiGate = sm.lowerGateSnapshot ();

  uint8_t spi4Cdb[kSecurityCdbBytes];
  buildSecurityCdb (spi4Cdb, kScsiSecurityProtocolIn, 4u * kFrameBytes);
  makeScsiUcd (ucd, kRpmbLun, 0x40u, spi4Cdb, sizeof (spi4Cdb), 4u * kFrameBytes);
  assert (validateLowerCommand (spiGate, 3u, ucd, nullptr, 2u, 4u * kFrameBytes, 0u, kDataMax) ==
          Reject::outOfBounds);

  makeScsiUcd (ucd, kRpmbLun, 0x40u, spiCdb, sizeof (spiCdb), 2u * kFrameBytes);
  assert (validateLowerCommand (spiGate, 1u, ucd, nullptr, 2u, 2u * kFrameBytes, 0u, kDataMax) ==
          Reject::unboundStageOrSlot);
  assert (validateLowerCommand (spiGate, 3u, ucd, nullptr, 2u, 2u * kFrameBytes, 0u, kDataMax) ==
          Reject::none);

  StageSubmitToken spiTok = {};
  assert (sm.armTxnSubmit (txn, 3u, LowerOp::securityProtocolIn, true, &spiTok) == SessionError::ok);
  assert (sm.completeTxnStage (txn, spiTok, true) == SessionError::ok);
  assert (sm.abortRead (txn) == SessionError::ok);
}

__attribute__ ((noinline)) void testLayer2MandatoryBindingAndRouting ()
{
  using namespace ufs_rpmb;
  testLayer2RoutingAndUnmap ();

  auto sm = std::make_unique<SessionManager> ();
  sm->reset (true);
  const OwnerProof owner { 0x2001u, 1u, 0x8001u };
  const DescriptorInfo desc = makeValidDesc (1024u, 8u);
  LeaseToken lease = {};
  testLayer2ProbeStage (*sm, owner, desc, &lease);

  TxnTicket txn = {};
  DescriptorInfo dSnap = {};
  assert (sm->beginRead (lease, owner, true, true, &txn, &dSnap) == SessionError::ok);

  std::vector<uint8_t> slotDataVec (kFrameBytes, 0u);
  testLayer2RangeBindingAndSpoStage (*sm, txn, slotDataVec.data ());
  testLayer2SpiStage (*sm, txn);
}

// ----------------------------------------------------------------------------
// T5: Claim identity & formally submitted stage unique completion ownership
//     Counterexamples: wrong claim ticket never mutates real claim, unsubmitted /
//     duplicate / wrong-owner completions rejected, post-revoke wind-down works.
// ----------------------------------------------------------------------------
__attribute__ ((noinline)) void testClaimForgedTicketAndProbeOwnership (
    const ufs_rpmb::OwnerProof &owner1, const ufs_rpmb::OwnerProof &owner2,
    const ufs_rpmb::DescriptorInfo &desc)
{
  using namespace ufs_rpmb;
  auto sm = std::make_unique<SessionManager> ();
  sm->reset (true);
  ClaimTicket realCt = {};
  assert (sm->claimBegin (owner1, true, ChannelState::Free, true, &realCt) == SessionError::ok);
  assert (sm->isClaimInProgress ());

  ClaimTicket badTickets[4] = { realCt, realCt, realCt, realCt };
  badTickets[0].ownerId = owner2.ownerId;
  badTickets[1].attachGen = owner2.attachGen;
  badTickets[2].controllerEpoch += 1u;
  badTickets[3].claimSeq += 99u;

  LeaseToken forgedLease = {};
  for (const ClaimTicket &badCt : badTickets) {
    assert (sm->claimFinish (badCt, desc, 0x1234u, true, &forgedLease) == SessionError::notOwner);
    assert (!forgedLease.valid ());
    assert (sm->claimAbort (badCt) == SessionError::notOwner);
    assert (sm->bindProbeStage (badCt, 0u, kDescIdnDevice, 0u, 255u, true) == SessionError::staleLease);
    assert (sm->isClaimInProgress () && !sm->isActive ());
  }

  // Probe stage: unsubmitted completion rejected; duplicate arm/complete rejected; wrong owner rejected.
  assert (sm->bindProbeStage (realCt, 0u, kDescIdnDevice, 0u, 255u, true) == SessionError::ok);
  StageSubmitToken fakeProbeTok { 999u, realCt.claimSeq, 0u, LowerOp::queryDescriptor,
                                  owner1.ownerId, owner1.attachGen, realCt.controllerEpoch };
  assert (sm->completeProbeStage (realCt, fakeProbeTok) == SessionError::notSubmitted);
  StageSubmitToken probeTok = {};
  StageSubmitToken dupProbeTok = {};
  assert (sm->armProbeSubmit (realCt, 0u, true, &probeTok) == SessionError::ok);
  assert (sm->armProbeSubmit (realCt, 0u, true, &dupProbeTok) == SessionError::alreadySubmitted);
  assert (!dupProbeTok.valid ());
  // Cannot finish or abort claim while probe stage is still submitted!
  assert (sm->claimFinish (realCt, desc, 0x1234u, true, &forgedLease) == SessionError::busy);
  assert (sm->claimAbort (realCt) == SessionError::busy);
  // Wrong owner cannot complete submitted probe stage.
  assert (sm->completeProbeStage (badTickets[0], probeTok) == SessionError::notOwner);
  assert (sm->hasSubmittedStage ());
  // Genuine completion succeeds once; duplicate completion rejected.
  assert (sm->completeProbeStage (realCt, probeTok) == SessionError::ok);
  assert (sm->completeProbeStage (realCt, probeTok) == SessionError::notSubmitted);

  // Original claim STILL completes with original saved owner1 identity!
  LeaseToken realLease = {};
  assert (sm->claimFinish (realCt, desc, 0x1234u, true, &realLease) == SessionError::ok);
  assert (realLease.valid () && realLease.ownerId == owner1.ownerId &&
          realLease.attachGen == owner1.attachGen);
}

__attribute__ ((noinline)) void testTxnSubmittedStageOwnership (
    const ufs_rpmb::OwnerProof &owner1, const ufs_rpmb::OwnerProof &owner2,
    const ufs_rpmb::DescriptorInfo &desc, const ufs_rpmb::ValidatedReadRequest &req)
{
  using namespace ufs_rpmb;
  auto sm = std::make_unique<SessionManager> ();
  sm->reset (true);
  ClaimTicket ct = {};
  LeaseToken lease = {};
  TxnTicket txn = {};
  DescriptorInfo dSnap = {};
  assert (sm->claimBegin (owner1, true, ChannelState::Free, true, &ct) == SessionError::ok);
  assert (sm->claimFinish (ct, desc, 0x2345u, true, &lease) == SessionError::ok);
  assert (sm->beginRead (lease, owner1, true, true, &txn, &dSnap) == SessionError::ok);
  assert (sm->bindReadRange (txn, req, true) == SessionError::ok);
  assert (sm->bindTxnStage (txn, 2u, LowerOp::securityProtocolOut, true) == SessionError::ok);

  // Unsubmitted completion rejected!
  StageSubmitToken fakeTok { 777u, txn.txnSeq, 2u, LowerOp::securityProtocolOut,
                             owner1.ownerId, owner1.attachGen, txn.controllerEpoch };
  assert (sm->completeTxnStage (txn, fakeTok, true) == SessionError::notSubmitted);

  // Formal submit transition mints unique token; duplicate submit rejected!
  StageSubmitToken spoTok = {};
  StageSubmitToken dupSpoTok = {};
  assert (sm->armTxnSubmit (txn, 2u, LowerOp::securityProtocolOut, true, &spoTok) == SessionError::ok);
  assert (sm->armTxnSubmit (txn, 2u, LowerOp::securityProtocolOut, true, &dupSpoTok) ==
          SessionError::alreadySubmitted);
  assert (!dupSpoTok.valid ());
  // Cannot abortRead while stage is still formally submitted!
  assert (sm->abortRead (txn) == SessionError::busy);

  // Wrong owner / wrong ticket / wrong submitToken rejected WITHOUT mutating real submitted stage!
  TxnTicket wrongTxn = txn;
  wrongTxn.ownerId = owner2.ownerId;
  StageSubmitToken badTok = spoTok;
  badTok.slotIndex = 3u;
  assert (sm->completeTxnStage (wrongTxn, spoTok, true) == SessionError::notOwner);
  assert (sm->completeTxnStage (txn, badTok, true) == SessionError::notOwner);
  badTok = spoTok;
  badTok.op = LowerOp::securityProtocolIn;
  assert (sm->completeTxnStage (txn, badTok, true) == SessionError::notOwner);
  badTok = spoTok;
  badTok.submitSeq ^= 1u;
  assert (sm->completeTxnStage (txn, badTok, true) == SessionError::notOwner);
  assert (sm->abortRead (wrongTxn) == SessionError::notOwner);
  assert (sm->hasSubmittedStage ());

  // Exact holder + exact token completes ONCE; duplicate rejected!
  assert (sm->completeTxnStage (txn, spoTok, true) == SessionError::ok);
  assert (!sm->hasSubmittedStage ());
  assert (sm->completeTxnStage (txn, spoTok, true) == SessionError::notSubmitted);
  assert (sm->abortRead (txn) == SessionError::ok);
}

__attribute__ ((noinline)) void testPostRevokeSubmittedWindDown (
    const ufs_rpmb::OwnerProof &owner1, const ufs_rpmb::OwnerProof &owner2,
    const ufs_rpmb::DescriptorInfo &desc, const ufs_rpmb::ValidatedReadRequest &req)
{
  using namespace ufs_rpmb;
  auto sm = std::make_unique<SessionManager> ();
  sm->reset (true);
  ClaimTicket ct = {};
  LeaseToken lease = {};
  TxnTicket txn = {};
  DescriptorInfo dSnap = {};
  assert (sm->claimBegin (owner1, true, ChannelState::Free, true, &ct) == SessionError::ok);
  assert (sm->claimFinish (ct, desc, 0x3456u, true, &lease) == SessionError::ok);
  assert (sm->beginRead (lease, owner1, true, true, &txn, &dSnap) == SessionError::ok);
  assert (sm->bindReadRange (txn, req, true) == SessionError::ok);
  assert (sm->bindTxnStage (txn, 1u, LowerOp::securityProtocolOut, true) == SessionError::ok);
  StageSubmitToken spoTok = {};
  assert (sm->armTxnSubmit (txn, 1u, LowerOp::securityProtocolOut, true, &spoTok) == SessionError::ok);

  // Revoke (suspend) arrives while SPO is in flight!
  sm->onSuspend ();
  assert (!sm->isActive () && !sm->hasBoundStage () && sm->hasSubmittedStage ());

  // Wrong owner still rejected!
  TxnTicket wrongTxn = txn;
  wrongTxn.ownerId = owner2.ownerId;
  assert (sm->completeTxnStage (wrongTxn, spoTok, true) == SessionError::notOwner);
  assert (sm->hasSubmittedStage ());

  // Original holder winds down submitted stage: returns staleLease, consumes submission,
  // does NOT allow advancing to SPI, and duplicate wind-down returns notSubmitted.
  assert (sm->completeTxnStage (txn, spoTok, true) == SessionError::staleLease);
  assert (!sm->hasSubmittedStage ());
  assert (sm->completeTxnStage (txn, spoTok, true) == SessionError::notSubmitted);
  assert (sm->abortRead (txn) == SessionError::ok);
  assert (sm->txnState () == TxnState::Idle);

  // Next session can now cleanly start!
  ClaimTicket ct2 = {};
  LeaseToken lease2 = {};
  assert (sm->claimBegin (owner2, true, ChannelState::Free, true, &ct2) == SessionError::ok);
  assert (sm->claimFinish (ct2, desc, 0x4567u, true, &lease2) == SessionError::ok);
  assert (lease2.leaseId > lease.leaseId);
}

__attribute__ ((noinline)) void testClaimAndSubmittedStageOwnership ()
{
  using namespace ufs_rpmb;
  const OwnerProof owner1 { 0x6001u, 11u, 0xaa01u };
  const OwnerProof owner2 { 0x6002u, 22u, 0xaa02u };
  const DescriptorInfo desc = makeValidDesc (1024u, 8u);
  const ValidatedReadRequest req { kReqAuthRead, 8u, 2u, 2u * kFrameBytes };

  testClaimForgedTicketAndProbeOwnership (owner1, owner2, desc);
  testTxnSubmittedStageOwnership (owner1, owner2, desc, req);
  testPostRevokeSubmittedWindDown (owner1, owner2, desc, req);
}

// ----------------------------------------------------------------------------
// T6a: Premature delivery while a submitted stage is still in flight (normal
//      and post-revoke) MUST return busy without resetting in-flight state or
//      touching outFrames (caller-local *outReceivedBlocks is zeroed).
// ----------------------------------------------------------------------------
__attribute__ ((noinline)) ufs_rpmb::SessionError deliverNoopCopy (
    ufs_rpmb::SessionManager &sm, const ufs_rpmb::TxnTicket &txn, uint8_t *outPtr,
    uint32_t outCap, uint16_t expectedBlocks, uint16_t *gotBlocks, std::mutex &mu,
    bool *copyCalled)
{
  return ufs_rpmb::deliverSynchronized (
      sm, txn, outPtr, outCap, expectedBlocks, gotBlocks,
      [&] () { mu.lock (); },
      [&] () { mu.unlock (); },
      [] () { return true; },
      [copyCalled] (uint8_t *, uint32_t) -> bool {
        if (copyCalled != nullptr) *copyCalled = true;
        return true;
      });
}

__attribute__ ((noinline)) void testPrematureDeliveryDuringInFlightStage ()
{
  using namespace ufs_rpmb;
  const OwnerProof owner1 { 0x3101u, 1u, 0x7101u };
  const DescriptorInfo desc = makeValidDesc (1024u, 8u);
  const ValidatedReadRequest req { kReqAuthRead, 4u, 2u, 2u * kFrameBytes };

  for (int revoked = 0; revoked < 2; ++revoked) {
    auto sm = std::make_unique<SessionManager> ();
    sm->reset (true);
    ClaimTicket ct = {};
    LeaseToken lease = {};
    TxnTicket txn = {};
    DescriptorInfo snap = {};
    assert (sm->claimBegin (owner1, true, ChannelState::Free, true, &ct) == SessionError::ok);
    assert (sm->claimFinish (ct, desc, 0x5100u + uint64_t (revoked), true, &lease) == SessionError::ok);
    assert (sm->beginRead (lease, owner1, true, true, &txn, &snap) == SessionError::ok);
    assert (sm->bindReadRange (txn, req, true) == SessionError::ok);
    assert (sm->bindTxnStage (txn, 0u, LowerOp::securityProtocolOut, true) == SessionError::ok);
    StageSubmitToken spoTok = {};
    assert (sm->armTxnSubmit (txn, 0u, LowerOp::securityProtocolOut, true, &spoTok) == SessionError::ok);
    assert (sm->hasSubmittedStage ());

    if (revoked != 0) {
      sm->onSuspend ();
      assert (!sm->isActive () && sm->hasSubmittedStage () && sm->txnState () == TxnState::Active);
    }

    // Premature deliverSynchronized while SPO stage is formally submitted:
    //   - Rejected with busy (ownsDelivery == false);
    //   - copyFn NOT called; outBuf sentinel bytes untouched;
    //   - caller-owned local gotBlocks is zeroed;
    //   - txnState remains Active and stageSubmitted_ remains true (NOT reset!).
    std::vector<uint8_t> outBuf (2u * kFrameBytes, 0x5Du);
    uint16_t gotBlocks = 88u;
    std::mutex mu;
    bool copyCalled = false;
    const SessionError premErr = deliverNoopCopy (
        *sm, txn, outBuf.data (), static_cast<uint32_t> (outBuf.size ()), 2u, &gotBlocks, mu,
        &copyCalled);
    assert (premErr == SessionError::busy && !copyCalled && gotBlocks == 0u);
    assert (sm->txnState () == TxnState::Active && sm->hasSubmittedStage ());
    for (uint8_t b : outBuf) assert (b == 0x5Du);

    // Original holder retains unique completion/wind-down ownership; duplicate completion rejected.
    const SessionError expectedComp = revoked != 0 ? SessionError::staleLease : SessionError::ok;
    assert (sm->completeTxnStage (txn, spoTok, true) == expectedComp);
    assert (!sm->hasSubmittedStage ());
    assert (sm->completeTxnStage (txn, spoTok, true) == SessionError::notSubmitted);

    if (revoked != 0) {
      // After wind-down, revoked delivery is STILL rejected (wipes outBuf and publishes 0).
      gotBlocks = 77u;
      const SessionError staleDel = deliverNoopCopy (
          *sm, txn, outBuf.data (), static_cast<uint32_t> (outBuf.size ()), 2u, &gotBlocks, mu,
          &copyCalled);
      assert (staleDel == SessionError::staleLease && !copyCalled && gotBlocks == 0u);
      assert (sm->txnState () == TxnState::Idle);
      for (uint8_t b : outBuf) assert (b == 0u);
    } else {
      assert (sm->abortRead (txn) == SessionError::ok);
      assert (sm->txnState () == TxnState::Idle);
    }
  }
}

// ----------------------------------------------------------------------------
// T6b: Delivery length from bound txn, release ordering, & zero stale overwrite
// ----------------------------------------------------------------------------
__attribute__ ((noinline)) void setupReadyToDeliver (
    ufs_rpmb::SessionManager &sm, const ufs_rpmb::OwnerProof &owner1,
    const ufs_rpmb::DescriptorInfo &desc, const ufs_rpmb::ValidatedReadRequest &req,
    ufs_rpmb::LeaseToken &lease, ufs_rpmb::TxnTicket &txn, uint64_t ent)
{
  using namespace ufs_rpmb;
  ClaimTicket ct = {};
  assert (sm.claimBegin (owner1, true, ChannelState::Free, true, &ct) == SessionError::ok);
  assert (sm.claimFinish (ct, desc, ent, true, &lease) == SessionError::ok);
  DescriptorInfo snap = {};
  assert (sm.beginRead (lease, owner1, true, true, &txn, &snap) == SessionError::ok);
  assert (sm.bindReadRange (txn, req, true) == SessionError::ok);
  assert (sm.bindTxnStage (txn, 0u, LowerOp::securityProtocolOut, true) == SessionError::ok);
  StageSubmitToken spoTok = {};
  assert (sm.armTxnSubmit (txn, 0u, LowerOp::securityProtocolOut, true, &spoTok) == SessionError::ok);
  assert (sm.completeTxnStage (txn, spoTok, true) == SessionError::ok);
  assert (sm.bindTxnStage (txn, 1u, LowerOp::securityProtocolIn, true) == SessionError::ok);
  StageSubmitToken spiTok = {};
  assert (sm.armTxnSubmit (txn, 1u, LowerOp::securityProtocolIn, true, &spiTok) == SessionError::ok);
  assert (sm.completeTxnStage (txn, spiTok, true) == SessionError::ok);
}

__attribute__ ((noinline)) void testDeliveryCaseA_BadLengthOrCapacity (
    ufs_rpmb::SessionManager &sm, const ufs_rpmb::OwnerProof &owner1,
    const ufs_rpmb::DescriptorInfo &desc, const ufs_rpmb::ValidatedReadRequest &req,
    std::vector<uint8_t> &outBuf)
{
  using namespace ufs_rpmb;
  // Case A: External expectedBlocks mismatch & undersized output buffer rejected (matched txn
  // wipes outFrames + publishes 0 BEFORE releasing delivery ownership!).
  for (int badKind = 0; badKind < 2; ++badKind) {
    sm.reset (true);
    LeaseToken lease = {};
    TxnTicket txn = {};
    setupReadyToDeliver (sm, owner1, desc, req, lease, txn, 0x1010u + uint64_t (badKind));

    std::fill (outBuf.begin (), outBuf.end (), uint8_t (0xDD));
    uint16_t gotBlocks = 99u;
    std::mutex mu;
    bool copyCalled = false;

    const uint16_t badReqBlocks = badKind == 0 ? 4u : 2u;  // bound is 2
    const uint32_t badCapBytes =
        badKind == 0 ? static_cast<uint32_t> (outBuf.size ()) : kFrameBytes;
    const SessionError err = deliverNoopCopy (
        sm, txn, outBuf.data (), badCapBytes, badReqBlocks, &gotBlocks, mu, &copyCalled);
    assert (err == SessionError::invalidRange && !copyCalled && gotBlocks == 0u);
    assert (sm.txnState () == TxnState::Idle && sm.readsUsed () == 0u);
    for (size_t i = 0; i < badCapBytes; ++i) assert (outBuf[i] == 0u);
  }
}

__attribute__ ((noinline)) void testDeliveryCaseB_PreDeliverAbortOrdering (
    ufs_rpmb::SessionManager &sm, const ufs_rpmb::OwnerProof &owner1,
    const ufs_rpmb::OwnerProof &owner2, const ufs_rpmb::DescriptorInfo &desc,
    const ufs_rpmb::ValidatedReadRequest &req)
{
  using namespace ufs_rpmb;
  // Case B: Failure BEFORE beginDeliver -> beginDeliver enters AbortingDelivery (NOT Idle!),
  // keeping competing claimBegin blocked until wipe + 0 publish complete!
  sm.reset (true);
  LeaseToken lease = {};
  TxnTicket txn = {};
  setupReadyToDeliver (sm, owner1, desc, req, lease, txn, 0x1020u);
  sm.onSuspend ();

  uint16_t boundBlocks = 99u;
  bool ownsDelivery = false;
  assert (sm.beginDeliver (txn, 2u, 2u * kFrameBytes, true, &boundBlocks, &ownsDelivery) ==
          SessionError::staleLease);
  assert (ownsDelivery && boundBlocks == 0u && sm.txnState () == TxnState::AbortingDelivery);
  ClaimTicket compCt = {};
  assert (sm.claimBegin (owner2, true, ChannelState::Free, true, &compCt) == SessionError::busy);
  assert (sm.completeAbortDeliver (txn) == SessionError::ok && sm.txnState () == TxnState::Idle);
}

__attribute__ ((noinline)) void testDeliveryCaseC_CommitDeliverOrdering (
    ufs_rpmb::SessionManager &sm, const ufs_rpmb::OwnerProof &owner1,
    const ufs_rpmb::OwnerProof &owner2, const ufs_rpmb::DescriptorInfo &desc,
    const ufs_rpmb::ValidatedReadRequest &req)
{
  using namespace ufs_rpmb;
  // Case C: Success release ordering -> commitDeliver enters CommittedDelivery (STILL blocking
  // new claims while valid length is published!), then completeCommittedDeliver releases!
  sm.reset (true);
  LeaseToken lease = {};
  TxnTicket txn = {};
  setupReadyToDeliver (sm, owner1, desc, req, lease, txn, 0x1030u);

  uint16_t boundBlocks = 0u;
  bool ownsDelivery = false;
  assert (sm.beginDeliver (txn, 2u, 2u * kFrameBytes, true, &boundBlocks, &ownsDelivery) ==
          SessionError::ok);
  assert (ownsDelivery && boundBlocks == 2u && sm.txnState () == TxnState::Delivering);
  assert (sm.commitDeliver (txn, true) == SessionError::ok);
  assert (sm.txnState () == TxnState::CommittedDelivery && sm.readsUsed () == 1u);
  ClaimTicket compCt = {};
  assert (sm.claimBegin (owner2, true, ChannelState::Free, true, &compCt) == SessionError::busy);
  assert (sm.completeCommittedDeliver (txn) == SessionError::ok && sm.txnState () == TxnState::Idle);
}

__attribute__ ((noinline)) void testDeliveryCaseD_RevokeDuringCopy (
    ufs_rpmb::SessionManager &sm, const ufs_rpmb::OwnerProof &owner1,
    const ufs_rpmb::OwnerProof &owner2, const ufs_rpmb::DescriptorInfo &desc,
    const ufs_rpmb::ValidatedReadRequest &req, std::vector<uint8_t> &outBuf)
{
  using namespace ufs_rpmb;
  // Case D: Deterministic interleaving of release / suspend / reset DURING copyFn!
  for (int revokeKind = 0; revokeKind < 3; ++revokeKind) {
    sm.reset (true);
    LeaseToken lease = {};
    TxnTicket txn = {};
    setupReadyToDeliver (sm, owner1, desc, req, lease, txn, 0x3333u + uint64_t (revokeKind));

    std::fill (outBuf.begin (), outBuf.end (), uint8_t (0xEE));
    uint16_t gotBlocks = 99u;
    std::mutex mu;
    bool sawBusyDuringCopy = false;

    const SessionError err = deliverSynchronized (
        sm, txn, outBuf.data (), static_cast<uint32_t> (outBuf.size ()), 2u, &gotBlocks,
        [&] () { mu.lock (); },
        [&] () { mu.unlock (); },
        [] () { return true; },
        [&] (uint8_t *dst, uint32_t bytes) -> bool {
          std::memset (dst, 0x77, bytes);
          std::lock_guard<std::mutex> g (mu);
          assert (sm.txnState () == TxnState::Delivering);
          if (revokeKind == 0) assert (sm.release (lease, owner1, true) == SessionError::ok);
          else if (revokeKind == 1) sm.onSuspend ();
          else sm.onControllerReset (true);
          ClaimTicket compCt = {};
          sawBusyDuringCopy = (sm.claimBegin (owner2, true, ChannelState::Free, true, &compCt) ==
                               SessionError::busy);
          return true;
        });

    assert (sawBusyDuringCopy && err == SessionError::staleLease && gotBlocks == 0u);
    assert (sm.txnState () == TxnState::Idle && sm.readsUsed () == 0u);
    for (uint8_t b : outBuf) assert (b == 0u);
  }
}

__attribute__ ((noinline)) ufs_rpmb::SessionError deliverFillPattern (
    ufs_rpmb::SessionManager &sm, const ufs_rpmb::TxnTicket &txn, uint8_t *outPtr,
    uint32_t outCap, uint16_t expectedBlocks, uint16_t *gotBlocks, std::mutex &mu,
    uint8_t fillByte)
{
  return ufs_rpmb::deliverSynchronized (
      sm, txn, outPtr, outCap, expectedBlocks, gotBlocks,
      [&] () { mu.lock (); }, [&] () { mu.unlock (); }, [] () { return true; },
      [fillByte] (uint8_t *dst, uint32_t bytes) {
        std::memset (dst, fillByte, bytes);
        return true;
      });
}

__attribute__ ((noinline)) void testDeliveryCaseE_UnmatchedOldTxnNoOverwrite (
    ufs_rpmb::SessionManager &sm, const ufs_rpmb::OwnerProof &owner1,
    const ufs_rpmb::OwnerProof &owner2, const ufs_rpmb::DescriptorInfo &desc,
    const ufs_rpmb::ValidatedReadRequest &req, std::vector<uint8_t> &outBuf)
{
  using namespace ufs_rpmb;
  // Case E: Unmatched old request MUST NOT overwrite or wipe a new session's output buffer!
  sm.reset (true);
  LeaseToken oldLease = {};
  TxnTicket oldTxn = {};
  setupReadyToDeliver (sm, owner1, desc, req, oldLease, oldTxn, 0x4010u);
  std::fill (outBuf.begin (), outBuf.end (), uint8_t (0u));
  uint16_t oldGot = 0u;
  std::mutex mu;
  assert (deliverFillPattern (
              sm, oldTxn, outBuf.data (), static_cast<uint32_t> (outBuf.size ()), 2u, &oldGot,
              mu, 0x11u) == SessionError::ok);
  assert (oldGot == 2u);
  assert (sm.release (oldLease, owner1, true) == SessionError::ok);

  ClaimTicket ct2 = {};
  LeaseToken lease2 = {};
  TxnTicket txn2 = {};
  DescriptorInfo d2 = {};
  assert (sm.claimBegin (owner2, true, ChannelState::Free, true, &ct2) == SessionError::ok);
  assert (sm.claimFinish (ct2, desc, 0x4020u, true, &lease2) == SessionError::ok);
  assert (sm.beginRead (lease2, owner2, true, true, &txn2, &d2) == SessionError::ok);

  std::fill (outBuf.begin (), outBuf.end (), uint8_t (0x9A));
  uint16_t staleGot = 77u;
  const SessionError staleErr = deliverNoopCopy (
      sm, oldTxn, outBuf.data (), static_cast<uint32_t> (outBuf.size ()), 2u, &staleGot, mu,
      nullptr);
  assert (staleErr == SessionError::staleLease && staleGot == 0u);
  for (uint8_t b : outBuf) assert (b == 0x9Au);
  assert (sm.isActive () && sm.txnState () == TxnState::Active);
  assert (sm.abortRead (txn2) == SessionError::ok);
}

__attribute__ ((noinline)) void testDeterministicRevokeAndDeliverySync ()
{
  using namespace ufs_rpmb;
  const OwnerProof owner1 { 0x3001u, 1u, 0x7001u };
  const OwnerProof owner2 { 0x3002u, 2u, 0x7002u };
  const DescriptorInfo desc = makeValidDesc (1024u, 8u);
  const ValidatedReadRequest req { kReqAuthRead, 4u, 2u, 2u * kFrameBytes };

  auto sm = std::make_unique<SessionManager> ();
  std::vector<uint8_t> outBuf (2u * kFrameBytes, 0u);

  testDeliveryCaseA_BadLengthOrCapacity (*sm, owner1, desc, req, outBuf);
  testDeliveryCaseB_PreDeliverAbortOrdering (*sm, owner1, owner2, desc, req);
  testDeliveryCaseC_CommitDeliverOrdering (*sm, owner1, owner2, desc, req);
  testDeliveryCaseD_RevokeDuringCopy (*sm, owner1, owner2, desc, req, outBuf);
  testDeliveryCaseE_UnmatchedOldTxnNoOverwrite (*sm, owner1, owner2, desc, req, outBuf);
}

// ----------------------------------------------------------------------------
// T7: DMA Slot Escrow — Per-occupation ScrubTicket/ScrubReceipt, same-slot
//     Round-2 stale receipt rejection, exact fixed 128 KiB (131072 B) wipe
//     (oversized request rejected with out-of-range sentinel intact), and
//     pending-ownership quarantine counterexamples
// ----------------------------------------------------------------------------
__attribute__ ((noinline)) void testSlotEscrowRound1AndRound2Replay (
    UfsSlotPool &pool, ufs_rpmb::SlotEscrow &escrow, ufs_rpmb::SessionManager &sm,
    std::vector<uint8_t> &bounce)
{
  using namespace ufs_rpmb;
  // 1) Round 1 clean lifecycle + skip/re-entry/duplicate + Round 2 same-slot stale receipt replay!
  pool.init (4u);
  escrow.reset (4u, kDataMax);
  sm.reset (true);
  std::memset (bounce.data (), 0xA5, bounce.size ());
  assert (pool.tryAlloc (false) == 0);
  assert (escrow.reserve (0u));

  // Skipping beginRelease (calling completeRelease while still Reserved) MUST fail!
  SlotEscrow::ScrubReceipt fakeReceipt { 0u, 1u, kDataMax, true };
  unsigned freeCalls = 0u;
  assert (!escrow.completeRelease (0u, fakeReceipt, [&] (unsigned) { ++freeCalls; }));
  assert (freeCalls == 0u && escrow.isReserved (0u));

  // Full hw/mapping/ref release -> transition Reserved -> Scrubbing with Round-1 ScrubTicket!
  assert (escrow.markHwSubmit (0u));
  assert (escrow.bindMapping (0u));
  assert (escrow.retainRef (0u));
  assert (!escrow.canZeroAndReuse (0u, false));
  assert (escrow.markHwReturned (0u));
  assert (escrow.unbindMapping (0u));
  assert (escrow.releaseRef (0u));
  assert (escrow.releaseRef (0u));
  assert (escrow.canZeroAndReuse (0u, false));

  SlotEscrow::ScrubTicket ticket1 = {};
  assert (escrow.beginRelease (0u, false, &ticket1));
  assert (ticket1.valid () && ticket1.slot == 0u && ticket1.expectedBytes == kDataMax);
  assert (escrow.isScrubbing (0u) && !escrow.isReserved (0u) && escrow.scrubbingCount () == 1u);

  // Re-entry during Scrubbing MUST ALL be rejected!
  assert (!escrow.retainRef (0u));
  assert (!escrow.releaseRef (0u));
  assert (!escrow.bindMapping (0u));
  assert (!escrow.unbindMapping (0u));
  assert (!escrow.markHwSubmit (0u));
  assert (!escrow.markHwReturned (0u));
  assert (!escrow.reserve (0u));
  assert (!escrow.beginRelease (0u, false));

  // Verified exact 128 KiB (131072 B) scrub -> single release -> duplicate release rejected!
  const SlotEscrow::ScrubReceipt receipt1 =
      escrow.scrubFullCapacity (ticket1, bounce.data (), bounce.size ());
  assert (receipt1.verified && receipt1.slot == 0u &&
          receipt1.occupationGen == ticket1.occupationGen && receipt1.wipedBytes == kDataMax);
  assert (escrow.completeRelease (0u, receipt1, [&] (unsigned s) {
    ++freeCalls;
    assert (s == 0u && pool.free (s));
  }));
  assert (freeCalls == 1u && pool.isIdle () && !escrow.isScrubbing (0u) &&
          !escrow.isQuarantineLatched ());
  assert (!escrow.completeRelease (0u, receipt1, [&] (unsigned) { ++freeCalls; }));
  assert (freeCalls == 1u);
  for (uint8_t b : bounce) assert (b == 0u);

  // Same slot 0 reused in Round 2: Round-1 stale receipt1 & wrong-slot receipt MUST be
  // rejected while keeping slot 0 in Scrubbing (NOT falsely freed, NOT quarantined)!
  std::memset (bounce.data (), 0x3C, bounce.size ());
  assert (pool.tryAlloc (false) == 0);
  assert (escrow.reserve (0u));
  assert (escrow.releaseRef (0u));
  SlotEscrow::ScrubTicket ticket2 = {};
  assert (escrow.beginRelease (0u, false, &ticket2));
  assert (ticket2.valid () && ticket2.slot == 0u && ticket2.occupationGen > ticket1.occupationGen);
  assert (escrow.isScrubbing (0u));

  // Replay Round-1 receipt1 on Round-2 slot 0 -> rejected, stays Scrubbing, freeCalls unchanged!
  assert (!escrow.completeRelease (0u, receipt1, [&] (unsigned) { ++freeCalls; }));
  assert (freeCalls == 1u && escrow.isScrubbing (0u) && !escrow.isQuarantineLatched ());
  // Wrong-slot verified receipt -> rejected, stays Scrubbing!
  SlotEscrow::ScrubReceipt wrongSlotReceipt { 1u, ticket2.occupationGen, kDataMax, true };
  assert (!escrow.completeRelease (0u, wrongSlotReceipt, [&] (unsigned) { ++freeCalls; }));
  assert (freeCalls == 1u && escrow.isScrubbing (0u) && !escrow.isQuarantineLatched ());
  // Round-2 legitimate scrub completes ONCE!
  const SlotEscrow::ScrubReceipt receipt2 =
      escrow.scrubFullCapacity (ticket2, bounce.data (), bounce.size ());
  assert (receipt2.verified && receipt2.occupationGen == ticket2.occupationGen);
  assert (escrow.completeRelease (0u, receipt2, [&] (unsigned s) {
    ++freeCalls;
    assert (s == 0u && pool.free (s));
  }));
  assert (freeCalls == 2u && pool.isIdle () && !escrow.isScrubbing (0u));
  for (uint8_t b : bounce) assert (b == 0u);
}

__attribute__ ((noinline)) void testSlotEscrowOversizedReject (
    UfsSlotPool &pool, ufs_rpmb::SlotEscrow &escrow)
{
  // 2) Oversized scrub request (> kDataMax): rejected, out-of-range sentinel bytes UNTOUCHED,
  //    and slot quarantined without freeing!
  pool.init (4u);
  escrow.reset (4u, kDataMax);
  constexpr size_t kGuardBytes = 64u;
  std::vector<uint8_t> oversized (kDataMax + kGuardBytes, 0xA5u);
  std::memset (oversized.data () + kDataMax, 0x5C, kGuardBytes);

  assert (pool.tryAlloc (false) == 0);
  assert (escrow.reserve (0u));
  assert (escrow.releaseRef (0u));
  unsigned badFreeCalls = 0u;
  assert (!escrow.finish (0u, oversized.data (), oversized.size (), false,
                          [&] (unsigned) { ++badFreeCalls; }));
  assert (badFreeCalls == 0u && escrow.isQuarantined (0u) &&
          escrow.isQuarantineLatched () && !pool.isIdle ());
  // Every byte beyond the fixed 128 KiB slot capacity MUST remain 0x5C!
  for (size_t i = kDataMax; i < oversized.size (); ++i) assert (oversized[i] == 0x5Cu);
}

__attribute__ ((noinline)) void testSlotEscrowUnverifiableScrub (
    UfsSlotPool &pool, ufs_rpmb::SlotEscrow &escrow, std::vector<uint8_t> &bounce)
{
  // 3) Unverifiable scrub counterexamples: nullptr, 0-length, short-length (< 128 KiB).
  for (int badScrub = 0; badScrub < 3; ++badScrub) {
    pool.init (4u);
    escrow.reset (4u, kDataMax);
    std::memset (bounce.data (), 0x6B, bounce.size ());
    assert (pool.tryAlloc (false) == 0);
    assert (escrow.reserve (0u));
    assert (escrow.releaseRef (0u));

    unsigned badFreeCalls = 0u;
    uint8_t *buf = badScrub == 0 ? nullptr : bounce.data ();
    const size_t len = badScrub == 0 ? kDataMax : (badScrub == 1 ? 0u : kDataMax - 1u);
    const bool ok = escrow.finish (0u, buf, len, false, [&] (unsigned) { ++badFreeCalls; });
    assert (!ok && badFreeCalls == 0u);
    assert (escrow.isQuarantined (0u) && escrow.isQuarantineLatched () && !pool.isIdle ());
    assert (!escrow.reserve (1u));
  }
}

__attribute__ ((noinline)) void testSlotEscrowPendingOwnershipQuarantine (
    UfsSlotPool &pool, ufs_rpmb::SlotEscrow &escrow, ufs_rpmb::SessionManager &sm,
    std::vector<uint8_t> &bounce)
{
  using namespace ufs_rpmb;
  // 4) Four pending-ownership quarantine counterexamples: dmaLive, hwOwned, refCount > 0, mappingActive.
  for (int mode = 0; mode < 4; ++mode) {
    pool.init (4u);
    escrow.reset (4u, kDataMax);
    sm.reset (true);
    std::memset (bounce.data (), 0x5A, bounce.size ());
    assert (pool.tryAlloc (false) == 0);
    assert (escrow.reserve (0u));
    bool dmaLive = false;
    if (mode == 0) {
      assert (escrow.releaseRef (0u));
      dmaLive = true;
    } else if (mode == 1) {
      assert (escrow.markHwSubmit (0u));
      assert (escrow.releaseRef (0u));
    } else if (mode == 2) {
      // refCount stays 1
    } else {
      assert (escrow.bindMapping (0u));
      assert (escrow.releaseRef (0u));
    }

    bool freedOnQuarantine = false;
    assert (!escrow.finish (0u, bounce.data (), bounce.size (), dmaLive, [&] (unsigned s) {
      freedOnQuarantine = true;
      (void) pool.free (s);
    }));
    assert (!freedOnQuarantine && escrow.isQuarantined (0u) && escrow.isQuarantineLatched () &&
            !pool.isIdle ());
    for (uint8_t b : bounce) assert (b == 0x5Au);

    sm.onDmaQuarantine ();
    sm.onControllerReset (true);
    assert (sm.isQuarantineLatched () && escrow.isQuarantined (0u));
    ClaimTicket ct = {};
    assert (sm.claimBegin ({ 0x4001u, 1u, 0x6001u }, true, ChannelState::Free, true, &ct) ==
            SessionError::quarantined);
  }
}

__attribute__ ((noinline)) void testSlotEscrowScrubbingAndQuarantine ()
{
  using namespace ufs_rpmb;
  std::vector<uint8_t> bounce (kDataMax, 0u);
  auto pool = std::make_unique<UfsSlotPool> ();
  auto escrow = std::make_unique<SlotEscrow> ();
  auto sm = std::make_unique<SessionManager> ();

  testSlotEscrowRound1AndRound2Replay (*pool, *escrow, *sm, bounce);
  testSlotEscrowOversizedReject (*pool, *escrow);
  testSlotEscrowUnverifiableScrub (*pool, *escrow, bounce);
  testSlotEscrowPendingOwnershipQuarantine (*pool, *escrow, *sm, bounce);
}

// ----------------------------------------------------------------------------
// T8: Multi-threaded pure-state concurrency interleaving stress (2,000 rounds)
//     Uses heap-backed StressCtx so stack frame stays well below 2048 B even
//     under standalone Clang TSan (-O1 -Wframe-larger-than=2048 -fsanitize=thread).
// ----------------------------------------------------------------------------
struct StressCtx {
  std::mutex lock;
  ufs_rpmb::SessionManager session;
  ufs_rpmb::SlotEscrow escrow;
  UfsSlotPool pool;
  std::vector<uint8_t> slotStorage;
  std::vector<uint8_t> reqFrame;
  std::vector<uint8_t> badFrame;
  std::vector<uint8_t> outFrames;
  uint8_t spoCdb[ufs_rpmb::kSecurityCdbBytes]{};
  uint8_t spiCdb[ufs_rpmb::kSecurityCdbBytes]{};

  std::atomic<uint64_t> txnEntered {0};
  std::atomic<uint64_t> succeeded {0};
  std::atomic<uint64_t> deliverAborted {0};
  std::atomic<uint64_t> claimRejected {0};
  std::atomic<uint64_t> readRejected {0};
  std::atomic<uint64_t> l1Rejected {0};
  std::atomic<uint64_t> l2Rejected {0};
  std::atomic<uint64_t> nonHolderRelRejected {0};

  std::atomic<uint64_t> nonHolderRelSucceeded {0};
  std::atomic<uint64_t> unauthorizedDeliveries {0};
  std::atomic<uint64_t> doubleActiveLeases {0};
  std::atomic<uint64_t> unzeroedReusedBytes {0};
  std::atomic<uint64_t> staleOverwriteAfterRevoke {0};

  std::mutex sharedLeaseMu;
  ufs_rpmb::LeaseToken sharedLease = {};
  std::atomic<bool> stopWorkers {false};
  std::atomic<uint64_t> entropyCounter {100u};
};

__attribute__ ((noinline)) void stressRunPeriodicLayerChecks (
    StressCtx *c, const ufs_rpmb::DescriptorInfo &desc, uint32_t outCap)
{
  using namespace ufs_rpmb;
  assert (checkReadReq (c->badFrame.data (), kFrameBytes, 2u, c->outFrames.data (), outCap, desc) ==
          Reject::writeFrameForbidden);
  c->l1Rejected.fetch_add (1, std::memory_order_relaxed);

  uint8_t badUcd[32];
  makeScsiUcd (badUcd, kRpmbLun, 0x20u, c->spoCdb, sizeof (c->spoCdb), kFrameBytes);
  LowerGateState snapGate = {};
  {
    std::lock_guard<std::mutex> g (c->lock);
    snapGate = c->session.lowerGateSnapshot ();
  }
  assert (validateLowerCommand (snapGate, 0u, badUcd, c->badFrame.data (), 1u,
                                kFrameBytes, 0u, kDataMax) != Reject::none);
  c->l2Rejected.fetch_add (1, std::memory_order_relaxed);
}

__attribute__ ((noinline)) int stressAcquireTxnAndSlot (
    StressCtx *c, const ufs_rpmb::DescriptorInfo &desc, const ufs_rpmb::OwnerProof &legOwner,
    uint32_t outCap, ufs_rpmb::LeaseToken *outLease, ufs_rpmb::TxnTicket *outTxn)
{
  using namespace ufs_rpmb;
  ClaimTicket ct = {};
  SessionError err;
  {
    std::lock_guard<std::mutex> g (c->lock);
    err = c->session.claimBegin (legOwner, true, ChannelState::Free, true, &ct);
  }
  if (err != SessionError::ok) {
    c->claimRejected.fetch_add (1, std::memory_order_relaxed);
    return -1;
  }

  LeaseToken lease = {};
  const uint64_t ent = c->entropyCounter.fetch_add (1, std::memory_order_relaxed);
  {
    std::lock_guard<std::mutex> g (c->lock);
    err = c->session.claimFinish (ct, desc, ent, true, &lease);
  }
  if (err != SessionError::ok) {
    c->claimRejected.fetch_add (1, std::memory_order_relaxed);
    return -1;
  }
  {
    std::lock_guard<std::mutex> g (c->sharedLeaseMu);
    c->sharedLease = lease;
  }

  TxnTicket txn = {};
  DescriptorInfo dSnap = {};
  {
    std::lock_guard<std::mutex> g (c->lock);
    err = c->session.beginRead (lease, legOwner, true, true, &txn, &dSnap);
  }
  if (err != SessionError::ok) {
    c->readRejected.fetch_add (1, std::memory_order_relaxed);
    return -1;
  }
  c->txnEntered.fetch_add (1, std::memory_order_relaxed);

  ValidatedReadRequest val = {};
  assert (checkReadReq (c->reqFrame.data (), kFrameBytes, 2u, c->outFrames.data (), outCap, dSnap,
                        &val) == Reject::none);

  int slotIdx = -1;
  {
    std::lock_guard<std::mutex> g (c->lock);
    if (c->session.bindReadRange (txn, val, true) == SessionError::ok) {
      slotIdx = c->pool.tryAlloc (false);
      if (slotIdx >= 0 && !c->escrow.reserve (static_cast<unsigned> (slotIdx))) {
        c->pool.free (static_cast<unsigned> (slotIdx));
        slotIdx = -1;
      }
      if (slotIdx >= 0 &&
          c->session.bindTxnStage (txn, static_cast<unsigned> (slotIdx),
                                   LowerOp::securityProtocolOut, true) != SessionError::ok) {
        uint8_t *tmpBuf = c->slotStorage.data () + size_t (slotIdx) * kDataMax;
        (void) c->escrow.releaseRef (static_cast<unsigned> (slotIdx));
        assert (c->escrow.finish (static_cast<unsigned> (slotIdx), tmpBuf, kDataMax, false,
                                  [c] (unsigned s) { assert (c->pool.free (s)); }));
        slotIdx = -1;
      }
    }
    if (slotIdx < 0) assert (c->session.abortRead (txn) == SessionError::ok);
  }
  if (slotIdx < 0) {
    c->deliverAborted.fetch_add (1, std::memory_order_relaxed);
    return -1;
  }

  *outLease = lease;
  *outTxn = txn;
  return slotIdx;
}

__attribute__ ((noinline)) bool stressRunSpoAndSpiStages (
    StressCtx *c, const ufs_rpmb::TxnTicket &txn, int slotIdx, uint8_t *slotBuf)
{
  using namespace ufs_rpmb;
  uint8_t ucd[32];
  makeScsiUcd (ucd, kRpmbLun, 0x20u, c->spoCdb, sizeof (c->spoCdb), kFrameBytes);
  bool stagesOk = false;
  std::lock_guard<std::mutex> g (c->lock);
  StageSubmitToken spoTok = {};
  const LowerGateState gSpo = c->session.lowerGateSnapshot ();
  if (validateLowerCommand (gSpo, static_cast<unsigned> (slotIdx), ucd, slotBuf, 1u,
                            kFrameBytes, 0u, kDataMax) == Reject::none &&
      c->session.armTxnSubmit (txn, static_cast<unsigned> (slotIdx),
                               LowerOp::securityProtocolOut, true, &spoTok) == SessionError::ok) {
    (void) c->escrow.markHwSubmit (static_cast<unsigned> (slotIdx));
    (void) c->escrow.markHwReturned (static_cast<unsigned> (slotIdx));
    if (c->session.completeTxnStage (txn, spoTok, true) == SessionError::ok &&
        c->session.bindTxnStage (txn, static_cast<unsigned> (slotIdx),
                                 LowerOp::securityProtocolIn, true) == SessionError::ok) {
      makeScsiUcd (ucd, kRpmbLun, 0x40u, c->spiCdb, sizeof (c->spiCdb), 2u * kFrameBytes);
      StageSubmitToken spiTok = {};
      const LowerGateState gSpi = c->session.lowerGateSnapshot ();
      if (validateLowerCommand (gSpi, static_cast<unsigned> (slotIdx), ucd, nullptr, 2u,
                                2u * kFrameBytes, 0u, kDataMax) == Reject::none &&
          c->session.armTxnSubmit (txn, static_cast<unsigned> (slotIdx),
                                   LowerOp::securityProtocolIn, true, &spiTok) == SessionError::ok) {
        (void) c->escrow.markHwSubmit (static_cast<unsigned> (slotIdx));
        (void) c->escrow.markHwReturned (static_cast<unsigned> (slotIdx));
        stagesOk = (c->session.completeTxnStage (txn, spiTok, true) == SessionError::ok);
      }
    }
  }
  if (!stagesOk) assert (c->session.abortRead (txn) == SessionError::ok);
  return stagesOk;
}

__attribute__ ((noinline)) void stressDeliverAndReleaseSlot (
    StressCtx *c, const ufs_rpmb::TxnTicket &txn, const ufs_rpmb::LeaseToken &lease,
    const ufs_rpmb::OwnerProof &legOwner, int slotIdx, uint8_t *slotBuf, uint32_t outCap,
    bool stagesOk)
{
  using namespace ufs_rpmb;
  if (stagesOk) {
    std::this_thread::yield ();
    uint16_t gotBlocks = 99u;
    std::fill (c->outFrames.begin (), c->outFrames.end (), uint8_t (0xEE));
    const SessionError delErr = deliverSynchronized (
        c->session, txn, c->outFrames.data (), outCap, 2u, &gotBlocks,
        [c] () { c->lock.lock (); },
        [c] () { c->lock.unlock (); },
        [] () { return true; },
        [slotBuf] (uint8_t *dst, uint32_t bytes) -> bool {
          std::memcpy (dst, slotBuf, bytes);
          std::this_thread::yield ();
          return true;
        });
    if (delErr == SessionError::ok) {
      if (gotBlocks != 2u) c->unauthorizedDeliveries.fetch_add (1, std::memory_order_relaxed);
      c->succeeded.fetch_add (1, std::memory_order_relaxed);
    } else {
      if (gotBlocks != 0u) c->unauthorizedDeliveries.fetch_add (1, std::memory_order_relaxed);
      for (uint8_t b : c->outFrames) {
        if (b != 0u) c->staleOverwriteAfterRevoke.fetch_add (1, std::memory_order_relaxed);
      }
      c->deliverAborted.fetch_add (1, std::memory_order_relaxed);
    }
  } else {
    c->deliverAborted.fetch_add (1, std::memory_order_relaxed);
  }

  // Controlled lock-free scrub-to-release via releaseSlotSynchronized (per-occupation ticket).
  {
    std::lock_guard<std::mutex> g (c->lock);
    (void) c->escrow.releaseRef (static_cast<unsigned> (slotIdx));
  }
  assert (releaseSlotSynchronized (
      c->escrow, static_cast<unsigned> (slotIdx), slotBuf, kDataMax, false,
      [c] () { c->lock.lock (); },
      [c] () { c->lock.unlock (); },
      [c] (unsigned s) { assert (c->pool.free (s)); }));
  {
    std::lock_guard<std::mutex> g (c->lock);
    (void) c->session.release (lease, legOwner, true);
  }
}

__attribute__ ((noinline)) void stressRunSingleRound (
    StressCtx *c, const ufs_rpmb::DescriptorInfo &desc, const ufs_rpmb::OwnerProof &legOwner,
    uint32_t outCap, unsigned round)
{
  using namespace ufs_rpmb;
  if ((round % 5u) == 0u) {
    stressRunPeriodicLayerChecks (c, desc, outCap);
  }

  LeaseToken lease = {};
  TxnTicket txn = {};
  const int slotIdx = stressAcquireTxnAndSlot (c, desc, legOwner, outCap, &lease, &txn);
  if (slotIdx < 0) return;

  uint8_t *slotBuf = c->slotStorage.data () + size_t (slotIdx) * kDataMax;
  for (size_t b = 0; b < kDataMax; b += 509u) {
    if (slotBuf[b] != 0u) c->unzeroedReusedBytes.fetch_add (1, std::memory_order_relaxed);
  }
  std::memset (slotBuf, 0xCC, kDataMax);
  std::memcpy (slotBuf, c->reqFrame.data (), kFrameBytes);

  const bool stagesOk = stressRunSpoAndSpiStages (c, txn, slotIdx, slotBuf);
  stressDeliverAndReleaseSlot (c, txn, lease, legOwner, slotIdx, slotBuf, outCap, stagesOk);
}

__attribute__ ((noinline)) void testPureStateConcurrencyStress ()
{
  using namespace ufs_rpmb;
  constexpr unsigned kStressRounds = 2000u;

  auto ctx = std::make_unique<StressCtx> ();
  ctx->slotStorage.assign (4u * kDataMax, 0u);
  ctx->reqFrame.assign (kFrameBytes, 0u);
  ctx->badFrame.assign (kFrameBytes, 0u);
  ctx->outFrames.assign (2u * kFrameBytes, 0u);

  ctx->session.reset (true);
  ctx->escrow.reset (4u, kDataMax);
  ctx->pool.init (4u);

  const DescriptorInfo desc = makeValidDesc (2048u, 8u);
  const OwnerProof legOwner { 0x5001u, 10u, 0xabcd1u };
  const OwnerProof altOwner { 0x5002u, 20u, 0xabcd2u };

  makeReadFrame (ctx->reqFrame.data (), kReqAuthRead, 4u, 2u);
  makeReadFrame (ctx->badFrame.data (), kReqAuthWrite, 4u, 2u);
  buildSecurityCdb (ctx->spoCdb, kScsiSecurityProtocolOut, kFrameBytes);
  buildSecurityCdb (ctx->spiCdb, kScsiSecurityProtocolIn, 2u * kFrameBytes);

  StressCtx *c = ctx.get ();

  std::thread competitor ([c, altOwner] () {
    while (!c->stopWorkers.load (std::memory_order_acquire)) {
      {
        ClaimTicket ct = {};
        std::lock_guard<std::mutex> g (c->lock);
        const bool blocked = c->session.isActive () || c->session.txnState () != TxnState::Idle;
        const SessionError err = c->session.claimBegin (altOwner, true, ChannelState::Free, true, &ct);
        if (err == SessionError::ok) {
          if (blocked) c->doubleActiveLeases.fetch_add (1, std::memory_order_relaxed);
          assert (c->session.claimAbort (ct) == SessionError::ok);
        } else {
          c->claimRejected.fetch_add (1, std::memory_order_relaxed);
        }
      }
      std::this_thread::yield ();
    }
  });

  std::thread attacker ([c, legOwner, altOwner] () {
    while (!c->stopWorkers.load (std::memory_order_acquire)) {
      LeaseToken snap = {};
      {
        std::lock_guard<std::mutex> g (c->sharedLeaseMu);
        snap = c->sharedLease;
      }
      if (snap.valid ()) {
        std::lock_guard<std::mutex> g (c->lock);
        if (c->session.release (snap, altOwner, true) == SessionError::ok) {
          c->nonHolderRelSucceeded.fetch_add (1, std::memory_order_relaxed);
        } else {
          c->nonHolderRelRejected.fetch_add (1, std::memory_order_relaxed);
        }
        LeaseToken forged = snap;
        forged.token ^= 0x55u;
        if (c->session.release (forged, legOwner, true) == SessionError::ok) {
          c->nonHolderRelSucceeded.fetch_add (1, std::memory_order_relaxed);
        } else {
          c->nonHolderRelRejected.fetch_add (1, std::memory_order_relaxed);
        }
      }
      std::this_thread::yield ();
    }
  });

  std::thread revoker ([c] () {
    unsigned k = 0;
    while (!c->stopWorkers.load (std::memory_order_acquire)) {
      std::this_thread::sleep_for (std::chrono::microseconds (120));
      ++k;
      std::lock_guard<std::mutex> g (c->lock);
      if ((k & 1u) != 0u) c->session.onSuspend ();
      else c->session.onControllerReset (true);
    }
  });

  const uint32_t outCap = static_cast<uint32_t> (c->outFrames.size ());

  for (unsigned round = 0; round < kStressRounds; ++round) {
    stressRunSingleRound (c, desc, legOwner, outCap, round);
  }

  c->stopWorkers.store (true, std::memory_order_release);
  competitor.join ();
  attacker.join ();
  revoker.join ();

  assert (c->nonHolderRelSucceeded.load () == 0u);
  assert (c->unauthorizedDeliveries.load () == 0u);
  assert (c->doubleActiveLeases.load () == 0u);
  assert (c->unzeroedReusedBytes.load () == 0u);
  assert (c->staleOverwriteAfterRevoke.load () == 0u);
  assert (c->pool.isIdle ());
  assert (c->txnEntered.load () >= 1000u);
  assert (c->succeeded.load () > 0u);
  assert (c->deliverAborted.load () > 0u);
  assert (c->succeeded.load () + c->deliverAborted.load () == c->txnEntered.load ());
  assert (c->l1Rejected.load () == kStressRounds / 5u);
  assert (c->l2Rejected.load () == kStressRounds / 5u);

  std::printf ("ufs-rpmb-session (writes=%d): rounds=%u txnEntered=%llu succeeded=%llu "
               "deliverAborted=%llu claimRej=%llu readRej=%llu l1Rej=%llu l2Rej=%llu "
               "nonHolderRelRej=%llu violations=0\n",
               NATIVE_UFS_DATA_WRITES, kStressRounds,
               static_cast<unsigned long long> (c->txnEntered.load ()),
               static_cast<unsigned long long> (c->succeeded.load ()),
               static_cast<unsigned long long> (c->deliverAborted.load ()),
               static_cast<unsigned long long> (c->claimRejected.load ()),
               static_cast<unsigned long long> (c->readRejected.load ()),
               static_cast<unsigned long long> (c->l1Rejected.load ()),
               static_cast<unsigned long long> (c->l2Rejected.load ()),
               static_cast<unsigned long long> (c->nonHolderRelRejected.load ()));
}

__attribute__ ((noinline)) void testDeliveryNullOutputArgs ()
{
  using namespace ufs_rpmb;
  const OwnerProof owner { 0x3201u, 1u, 0x7201u };
  const DescriptorInfo desc = makeValidDesc (1024u, 8u);
  const ValidatedReadRequest req { kReqAuthRead, 4u, 2u, 2u * kFrameBytes };

  auto sm = std::make_unique<SessionManager> ();
  sm->reset (true);
  LeaseToken lease = {};
  TxnTicket txn = {};
  setupReadyToDeliver (*sm, owner, desc, req, lease, txn, 0x5200u);

  std::vector<uint8_t> outBuf (2u * kFrameBytes, 0xA3u);
  std::mutex mu;
  bool copyCalled = false;

  uint16_t gotBlocks = 77u;
  assert (deliverNoopCopy (*sm, txn, nullptr, static_cast<uint32_t> (outBuf.size ()),
                           2u, &gotBlocks, mu, &copyCalled) == SessionError::invalidRange);
  assert (gotBlocks == 0u && !copyCalled && sm->txnState () == TxnState::Active);

  assert (deliverNoopCopy (*sm, txn, nullptr, static_cast<uint32_t> (outBuf.size ()),
                           2u, nullptr, mu, &copyCalled) == SessionError::invalidRange);
  assert (!copyCalled && sm->txnState () == TxnState::Active);

  assert (deliverNoopCopy (*sm, txn, outBuf.data (), static_cast<uint32_t> (outBuf.size ()),
                           2u, nullptr, mu, &copyCalled) == SessionError::invalidRange);
  assert (!copyCalled && sm->txnState () == TxnState::Active);
  for (uint8_t b : outBuf) assert (b == 0xA3u);

  assert (sm->abortRead (txn) == SessionError::ok);
  assert (sm->release (lease, owner, true) == SessionError::ok);
}

__attribute__ ((noinline)) void testReleaseClearsBoundStage ()
{
  using namespace ufs_rpmb;
  const OwnerProof owner { 0x3301u, 1u, 0x7301u };
  const DescriptorInfo desc = makeValidDesc (1024u, 8u);
  const ValidatedReadRequest req { kReqAuthRead, 4u, 2u, 2u * kFrameBytes };

  auto sm = std::make_unique<SessionManager> ();
  // Unarmed bound stage is cleared by holder release().
  sm->reset (true);
  ClaimTicket ct = {};
  LeaseToken lease = {};
  TxnTicket txn = {};
  DescriptorInfo snap = {};
  assert (sm->claimBegin (owner, true, ChannelState::Free, true, &ct) == SessionError::ok);
  assert (sm->claimFinish (ct, desc, 0x5301u, true, &lease) == SessionError::ok);
  assert (sm->beginRead (lease, owner, true, true, &txn, &snap) == SessionError::ok);
  assert (sm->bindReadRange (txn, req, true) == SessionError::ok);
  assert (sm->bindTxnStage (txn, 0u, LowerOp::securityProtocolOut, true) == SessionError::ok);
  assert (sm->hasBoundStage () && !sm->hasSubmittedStage ());
  assert (sm->release (lease, owner, true) == SessionError::ok);
  assert (!sm->hasBoundStage () && !sm->isActive ());
  assert (sm->abortRead (txn) == SessionError::ok);

  // Formally submitted stage clears bound stage on release() while preserving wind-down token.
  sm->reset (true);
  assert (sm->claimBegin (owner, true, ChannelState::Free, true, &ct) == SessionError::ok);
  assert (sm->claimFinish (ct, desc, 0x5302u, true, &lease) == SessionError::ok);
  assert (sm->beginRead (lease, owner, true, true, &txn, &snap) == SessionError::ok);
  assert (sm->bindReadRange (txn, req, true) == SessionError::ok);
  assert (sm->bindTxnStage (txn, 1u, LowerOp::securityProtocolOut, true) == SessionError::ok);
  StageSubmitToken tok = {};
  assert (sm->armTxnSubmit (txn, 1u, LowerOp::securityProtocolOut, true, &tok) == SessionError::ok);
  assert (sm->release (lease, owner, true) == SessionError::ok);
  assert (!sm->hasBoundStage () && sm->hasSubmittedStage ());
  assert (sm->completeTxnStage (txn, tok, true) == SessionError::staleLease);
  assert (!sm->hasSubmittedStage () && sm->abortRead (txn) == SessionError::ok);
}

}  // namespace

int main ()
{
  testDefaultOffOwnerChannelAndEntropy ();
  testDescriptorsAndWhitelist ();
  testLayer1UpperRequestValidation ();
  testLayer2MandatoryBindingAndRouting ();
  testClaimAndSubmittedStageOwnership ();
  testPrematureDeliveryDuringInFlightStage ();
  testDeterministicRevokeAndDeliverySync ();
  testDeliveryNullOutputArgs ();
  testReleaseClearsBoundStage ();
  testSlotEscrowScrubbingAndQuarantine ();
  testPureStateConcurrencyStress ();
  std::printf ("ufs-rpmb-session (writes=%d): all pure-state tests passed\n", NATIVE_UFS_DATA_WRITES);
  return 0;
}
