// SPDX-License-Identifier: BSD-2-Clause-Patent
// NativeUfs-owned read-only RPMB (Well-Known LU 0xC4) session state machine, dual-layer
// independent validator, JEDEC descriptor parser, revoke-synchronized delivery protocol,
// and DMA slot escrow.
//
// Reference specifications and provenance:
//   - JEDEC JESD220 (UFS 3.1/4.0): §10.7 (Query UPIU), §10.8.2 (W-LUN 0xC4), §12.4 (RPMB),
//     §14.1.4 (Device/Geometry/Unit descriptors).
//   - SPC-4 §6.31 / §6.32: SECURITY PROTOCOL OUT (0xB5) / SECURITY PROTOCOL IN (0xA2).
//   - Same-device reference: lenzhang/UniXNU-xiaomipad8pro v1.3.5 W-434
//     (docs/drivers/keyboard.md#L412-L463); protocol structure referenced only, no third-party
//     implementation imported and no normal LUN partition write policy relaxed.
//
// Freestanding C++20 (zero global mutable state, no exceptions/RTTI, no dynamic allocation).
#ifndef DRIVERS_SOC_UFS_UFS_RPMB_SESSION_H
#define DRIVERS_SOC_UFS_UFS_RPMB_SESSION_H

#ifndef UINT8_MAX
#include <stddef.h>
#include <stdint.h>
#endif

namespace ufs_rpmb {

// ---- JEDEC JESD220 / SPC-4 protocol constants (with spec provenance and units) ----

// JEDEC JESD220 §10.8.2 Table 10.6: Well-Known Logical Unit ID for RPMB.
inline constexpr uint8_t kRpmbLun = 0xC4u;
// JEDEC JESD220 §10.7.6 Table 10.39: Standard Read Request Query Function.
inline constexpr uint8_t kQueryFnStandardRead = 0x01u;
// JEDEC JESD220 §10.7.8 Table 10.44: Query Opcode READ DESCRIPTOR.
inline constexpr uint8_t kQueryOpReadDescriptor = 0x01u;
// JEDEC JESD220 §14.1.4.1 Table 14.3: Descriptor IDN values.
inline constexpr uint8_t kDescIdnDevice = 0x00u;
inline constexpr uint8_t kDescIdnUnit = 0x02u;
inline constexpr uint8_t kDescIdnGeometry = 0x07u;

// JEDEC JESD220 §10.7.7: Query Response UPIU fixed header is 32 bytes; RootTransportLayout.h
// allocates a 512-byte response UPIU buffer, leaving 480 bytes for descriptor payload.
inline constexpr uint16_t kQueryResponseHeaderBytes = 32u;
inline constexpr uint16_t kQueryResponseDataMax = 512u - kQueryResponseHeaderBytes;
// JEDEC JESD220 §14.1.4: descriptor bLength is 1 byte (max 255 bytes).
inline constexpr uint16_t kUfsDescriptorMaxBytes = 255u;
static_assert(kUfsDescriptorMaxBytes <= kQueryResponseDataMax,
              "descriptor max must fit in 512B response UPIU");

// JEDEC JESD220 §14.1.4.2 / §14.1.4.4 / §14.1.4.5: minimum base descriptor sizes (bytes).
inline constexpr uint16_t kDeviceDescMinBytes = 0x40u;
inline constexpr uint16_t kGeometryDescMinBytes = 0x48u;
inline constexpr uint16_t kUnitDescMinBytes = 0x23u;
// JEDEC JESD220 §14.1.4.5: bRPMBRegion0Size is in 128 KiB units = 256 x 512-byte sectors.
inline constexpr uint64_t kRegionUnitSectors512 = 256u;

// SPC-4 §6.31 / §6.32 & JEDEC JESD220 §12.4.1 Table 12.14 / 12.15.
inline constexpr uint8_t kScsiSecurityProtocolOut = 0xB5u;
inline constexpr uint8_t kScsiSecurityProtocolIn = 0xA2u;
inline constexpr uint8_t kSecurityProtocolUfs = 0xECu;
inline constexpr uint16_t kSecuritySpecificRpmb = 0x0001u;
inline constexpr unsigned kSecurityCdbBytes = 12u;

// JEDEC JESD220 §12.4.2 Table 12.16: 512-byte RPMB message frame layout (byte offsets).
inline constexpr uint32_t kFrameBytes = 512u;
inline constexpr size_t kFrameMacOffset = 196u;
inline constexpr size_t kFrameMacBytes = 32u;
inline constexpr size_t kFrameDataOffset = 228u;
inline constexpr size_t kFrameDataBytes = 256u;
inline constexpr size_t kFrameNonceOffset = 484u;
inline constexpr size_t kFrameNonceBytes = 16u;
inline constexpr size_t kFrameWriteCounterOffset = 500u;
inline constexpr size_t kFrameBlockAddrOffset = 504u;
inline constexpr size_t kFrameBlockCountOffset = 506u;
inline constexpr size_t kFrameResultOffset = 508u;
inline constexpr size_t kFrameReqTypeOffset = 510u;

// JEDEC JESD220 §12.4.2 Table 12.17: RPMB Request Message Types.
inline constexpr uint16_t kReqWriteKey = 0x0001u;
inline constexpr uint16_t kReqReadCounter = 0x0002u;
inline constexpr uint16_t kReqAuthWrite = 0x0003u;
inline constexpr uint16_t kReqAuthRead = 0x0004u;
inline constexpr uint16_t kReqReadResult = 0x0005u;

// Conservative per-transfer frame cap (16 frames = 8192 bytes <= RootTransportLayout.h
// kDataMax = 131072 bytes = 128 KiB; aligned with UFS bRPMB_ReadWriteSize and UniXNU v1.3.5 W-434).
inline constexpr uint16_t kMaxReadBlocks = 16u;
inline constexpr uint32_t kMaxTransferBytes = uint32_t(kMaxReadBlocks) * kFrameBytes;
// Bounded read transactions per single physical-attach lease (one offline auth needs <= 4 reads).
inline constexpr uint32_t kMaxLeaseReads = 64u;
// Matching UfsAsyncQueue.h kUfsMaxSlots (32 UFSHCI transfer request list slots).
inline constexpr unsigned kMaxTrackedSlots = 32u;

// Bounded hardware timeouts and Unit Attention clear cap for PR 3 transport (zero auto-retry).
// Single-command timeout (5 s, us): strictly below Linux SD_TIMEOUT (30 s, UfsAsyncQueue.h).
inline constexpr uint32_t kCommandTimeoutUs = 5000000u;
// Query READ DESCRIPTOR timeout (200 ms, us): matches RootCommands.h hostQueryOn / hostNop.
inline constexpr uint32_t kQueryTimeoutUs = 200000u;
// Unit Attention clear attempts: matches UfsReset.h kUnitAttentions (Linux drivers/scsi/sd.c).
inline constexpr unsigned kUnitAttentionClearMax = 3u;

// ---- Freestanding byte-order and zeroing primitives ----

inline void secureZero(void *ptr, size_t len)
{
  if (!ptr || !len) return;
  volatile uint8_t *p = static_cast<volatile uint8_t *>(ptr);
  for (size_t i = 0; i < len; ++i) p[i] = 0u;
}

inline uint16_t loadBe16(const uint8_t *p)
{
  return static_cast<uint16_t>((uint16_t(p[0]) << 8) | uint16_t(p[1]));
}

inline uint32_t loadBe32(const uint8_t *p)
{
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
         (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

inline uint64_t loadBe64(const uint8_t *p)
{
  return (uint64_t(loadBe32(p)) << 32) | uint64_t(loadBe32(p + 4));
}

inline void storeBe16(uint8_t *p, uint16_t v)
{
  p[0] = static_cast<uint8_t>((v >> 8) & 0xffu);
  p[1] = static_cast<uint8_t>(v & 0xffu);
}

inline void storeBe32(uint8_t *p, uint32_t v)
{
  p[0] = static_cast<uint8_t>((v >> 24) & 0xffu);
  p[1] = static_cast<uint8_t>((v >> 16) & 0xffu);
  p[2] = static_cast<uint8_t>((v >> 8) & 0xffu);
  p[3] = static_cast<uint8_t>(v & 0xffu);
}

inline bool rangeAllZero(const uint8_t *p, size_t len)
{
  uint8_t acc = 0u;
  for (size_t i = 0; i < len; ++i) acc |= p[i];
  return acc == 0u;
}

// ============================================================================
// 1. Read-Only Query READ DESCRIPTOR (opcode 0x01) Whitelist & Parser
// ============================================================================

inline uint16_t minDescriptorBytes(uint8_t idn, uint8_t index)
{
  if (idn == kDescIdnDevice && index == 0u) return kDeviceDescMinBytes;
  if (idn == kDescIdnGeometry && index == 0u) return kGeometryDescMinBytes;
  if (idn == kDescIdnUnit && index == kRpmbLun) return kUnitDescMinBytes;
  return 0u;
}

inline bool descriptorQueryAllowed(uint8_t opcode, uint8_t idn, uint8_t index, uint8_t selector,
                                   uint16_t reqBytes,
                                   uint16_t hwRspDataCap = kQueryResponseDataMax)
{
  if (opcode != kQueryOpReadDescriptor || selector != 0u) return false;
  if (hwRspDataCap == 0u || hwRspDataCap > kQueryResponseDataMax) return false;
  const uint16_t minBytes = minDescriptorBytes(idn, index);
  if (minBytes == 0u) return false;
  if (reqBytes < minBytes || reqBytes > kUfsDescriptorMaxBytes || reqBytes > hwRspDataCap)
    return false;
  return true;
}

// Four-way consistency check for Query READ DESCRIPTOR responses (JEDEC JESD220 §10.7.7):
//   1) UPIU header dataSegmentLength (bytes 10..11 BE)
//   2) Query OSF length field (bytes 18..19 BE)
//   3) Descriptor header bLength (data[0]) and min expected size
//   4) Hardware response UPIU data region capacity and requested maxBytes
inline bool validateDescriptorResponseLengths(uint16_t reqBytes, uint16_t dataSegLen,
                                              uint16_t osfLen, uint8_t bLength,
                                              uint16_t minDescBytes, uint16_t hwRspDataCap)
{
  if (hwRspDataCap == 0u || hwRspDataCap > kQueryResponseDataMax) return false;
  if (minDescBytes == 0u || reqBytes < minDescBytes || reqBytes > kUfsDescriptorMaxBytes ||
      reqBytes > hwRspDataCap)
    return false;
  if (dataSegLen < minDescBytes || dataSegLen > reqBytes ||
      dataSegLen > kUfsDescriptorMaxBytes || dataSegLen > hwRspDataCap)
    return false;
  if (osfLen != dataSegLen) return false;
  if (uint16_t(bLength) < minDescBytes || uint16_t(bLength) != dataSegLen) return false;
  return true;
}

enum class DescReject : uint8_t {
  none = 0,
  truncatedDescriptor,
  wrongDescriptorIdn,
  unsupportedSpecVersion,
  wrongUnitLun,
  luDisabled,
  invalidLogicalBlockSize,
  zeroReadWriteSize,
  invalidRegionEnableReservedBits,
  unsupportedAdvancedRpmb,
  region0SizeZeroInMultiRegion,
  region0ExceedsLuCapacity,
  zeroOrInconsistentCapacity,
};

struct DescriptorInfo {
  bool verified = false;
  uint16_t specVersion = 0u;
  uint8_t rpmbReadWriteSize = 0u;
  uint8_t logicalBlockSizeLog2 = 0u;
  uint16_t maxFramesPerTransfer = 0u;
  uint32_t region0Sectors512 = 0u;
  uint32_t totalSectors512 = 0u;
  uint64_t logicalBlocks = 0u;
};

inline DescReject parseDeviceDescriptor(const uint8_t *deviceDesc, size_t deviceLen,
                                        uint16_t *outSpecVersion)
{
  if (outSpecVersion) *outSpecVersion = 0u;
  if (!deviceDesc || deviceLen < kDeviceDescMinBytes || deviceLen > kUfsDescriptorMaxBytes)
    return DescReject::truncatedDescriptor;
  if (deviceDesc[0] < kDeviceDescMinBytes || deviceDesc[0] != deviceLen)
    return DescReject::truncatedDescriptor;
  if (deviceDesc[1] != kDescIdnDevice) return DescReject::wrongDescriptorIdn;
  const uint16_t specVersion = loadBe16(deviceDesc + 16);
  if (specVersion < 0x0200u) return DescReject::unsupportedSpecVersion;
  if (outSpecVersion) *outSpecVersion = specVersion;
  return DescReject::none;
}

inline DescReject parseGeometryDescriptor(const uint8_t *geoDesc, size_t geoLen,
                                          uint8_t *outRwSize)
{
  if (outRwSize) *outRwSize = 0u;
  if (!geoDesc || geoLen < kGeometryDescMinBytes || geoLen > kUfsDescriptorMaxBytes)
    return DescReject::truncatedDescriptor;
  if (geoDesc[0] < kGeometryDescMinBytes || geoDesc[0] != geoLen)
    return DescReject::truncatedDescriptor;
  if (geoDesc[1] != kDescIdnGeometry) return DescReject::wrongDescriptorIdn;
  const uint8_t rwSize = geoDesc[23];
  if (rwSize == 0u) return DescReject::zeroReadWriteSize;
  if (outRwSize) *outRwSize = rwSize;
  return DescReject::none;
}

inline DescReject parseRpmbUnitDescriptor(uint16_t specVersion, uint8_t rwSize,
                                          const uint8_t *unitDesc, size_t unitLen,
                                          DescriptorInfo *out)
{
  if (!out) return DescReject::truncatedDescriptor;
  *out = {};
  if (specVersion < 0x0200u) return DescReject::unsupportedSpecVersion;
  if (rwSize == 0u) return DescReject::zeroReadWriteSize;
  if (!unitDesc || unitLen < kUnitDescMinBytes || unitLen > kUfsDescriptorMaxBytes)
    return DescReject::truncatedDescriptor;
  if (unitDesc[0] < kUnitDescMinBytes || unitDesc[0] != unitLen)
    return DescReject::truncatedDescriptor;
  if (unitDesc[1] != kDescIdnUnit) return DescReject::wrongDescriptorIdn;
  if (unitDesc[2] != kRpmbLun) return DescReject::wrongUnitLun;
  if (unitDesc[3] != 0x01u) return DescReject::luDisabled;

  const uint8_t lblkLog2 = unitDesc[10];
  if (lblkLog2 != 0x08u && lblkLog2 != 0x09u) return DescReject::invalidLogicalBlockSize;

  const uint64_t qLogicalBlocks = loadBe64(unitDesc + 11);
  uint64_t totalSectors512 = 0u;
  if (lblkLog2 == 0x08u) {
    if (qLogicalBlocks < 2u || (qLogicalBlocks & 1u) != 0u)
      return DescReject::zeroOrInconsistentCapacity;
    totalSectors512 = qLogicalBlocks / 2u;
  } else {
    if (qLogicalBlocks == 0u) return DescReject::zeroOrInconsistentCapacity;
    totalSectors512 = qLogicalBlocks;
  }
  if (totalSectors512 == 0u || totalSectors512 > uint64_t(~uint32_t(0u)))
    return DescReject::zeroOrInconsistentCapacity;

  uint32_t sectors512 = 0u;
  const uint8_t regionEnable = unitDesc[9];
  const uint32_t region0Units = unitDesc[19];
  // JEDEC JESD220 §14.1.4.5 (UFS 3.1/4.0): Region 0 is enabled by default; bits 1..3 enable
  // Regions 1..3; bit 4 signals UFS 4.0 Advanced RPMB (unverified framing -> fail-closed);
  // bits 5..7 are reserved (non-zero -> fail-closed).
  if (specVersion < 0x0300u) {
    sectors512 = static_cast<uint32_t>(totalSectors512);
  } else {
    if ((regionEnable & 0xe0u) != 0u) return DescReject::invalidRegionEnableReservedBits;
    if ((regionEnable & 0x10u) != 0u) return DescReject::unsupportedAdvancedRpmb;
    const bool secondaryRegionsEnabled = (regionEnable & 0x0eu) != 0u;
    if (secondaryRegionsEnabled) {
      if (region0Units == 0u) return DescReject::region0SizeZeroInMultiRegion;
      const uint64_t region0Sectors = uint64_t(region0Units) * kRegionUnitSectors512;
      if (region0Sectors > totalSectors512) return DescReject::region0ExceedsLuCapacity;
      sectors512 = static_cast<uint32_t>(region0Sectors);
    } else if (region0Units != 0u) {
      const uint64_t region0Sectors = uint64_t(region0Units) * kRegionUnitSectors512;
      if (region0Sectors > totalSectors512) return DescReject::region0ExceedsLuCapacity;
      sectors512 = static_cast<uint32_t>(region0Sectors);
    } else {
      sectors512 = static_cast<uint32_t>(totalSectors512);
    }
  }

  out->verified = true;
  out->specVersion = specVersion;
  out->rpmbReadWriteSize = rwSize;
  out->logicalBlockSizeLog2 = lblkLog2;
  out->maxFramesPerTransfer = rwSize < kMaxReadBlocks ? uint16_t(rwSize) : kMaxReadBlocks;
  out->region0Sectors512 = sectors512;
  out->totalSectors512 = static_cast<uint32_t>(totalSectors512);
  out->logicalBlocks = qLogicalBlocks;
  return DescReject::none;
}

inline DescReject parseDescriptors(const uint8_t *deviceDesc, size_t deviceLen,
                                   const uint8_t *geoDesc, size_t geoLen,
                                   const uint8_t *unitDesc, size_t unitLen,
                                   DescriptorInfo *out)
{
  if (!out) return DescReject::truncatedDescriptor;
  *out = {};
  uint16_t specVersion = 0u;
  DescReject r = parseDeviceDescriptor(deviceDesc, deviceLen, &specVersion);
  if (r != DescReject::none) return r;
  uint8_t rwSize = 0u;
  r = parseGeometryDescriptor(geoDesc, geoLen, &rwSize);
  if (r != DescReject::none) return r;
  return parseRpmbUnitDescriptor(specVersion, rwSize, unitDesc, unitLen, out);
}

// ============================================================================
// 2. Two Independent Read-Only Validation Layers & Transfer Route Classifier
//    - Layer 1 (Upper Request Boundary): validateReadRequest()
//    - Layer 2 (Lower NativeUfs Command Boundary): validateLowerQueryDescriptor()
//      and validateLowerCommand(), invoked by RootCommands.h hostPrepareTransfer().
//    - Mandatory pre-bound range, slot, and expected stage op at Layer 2:
//      never self-derives a range or accepts an unbound slot/operation.
// ============================================================================

enum class TransferRoute : uint8_t {
  normalPath = 0,
  rpmbQueryDescriptor = 1,
  rpmbLunCommand = 2,
};

// Pure routing decision shared with RootCommands.h hostPrepareTransfer().
// Normal Query opcodes (0x03 READ ATTRIBUTE, 0x05 READ FLAG, 0x06 SET FLAG) and all
// normal LUN 0..5 / 0xD0 SCSI commands always return normalPath unchanged.
inline TransferRoute classifyTransferRoute(const uint8_t *ucd)
{
  if (!ucd) return TransferRoute::normalPath;
  if (ucd[0] == 0x16u && ucd[12] == kQueryOpReadDescriptor) {
    return TransferRoute::rpmbQueryDescriptor;
  }
  if (ucd[0] == 0x01u && ucd[2] == kRpmbLun) {
    return TransferRoute::rpmbLunCommand;
  }
  return TransferRoute::normalPath;
}

enum class LowerOp : uint8_t {
  none = 0,
  queryDescriptor = 1,
  unitAttentionClear = 2,
  securityProtocolOut = 3,
  securityProtocolIn = 4,
};

enum class Reject : uint8_t {
  none = 0,
  disabled,
  quarantined,
  noActiveSession,
  unboundRange,
  unboundStageOrSlot,
  wrongStageOp,
  descriptorNotVerified,
  wrongLun,
  nonBouncePrdsForbidden,
  wrongUpiuTypeOrFlags,
  forbiddenOpcode,
  invalidProtocolOrSpecific,
  invalidTransferLength,
  arithmeticOverflow,
  writeFrameForbidden,
  unknownFrameReqType,
  malformedFrame,
  outOfBounds,
};

inline void buildSecurityCdb(uint8_t cdb[kSecurityCdbBytes], uint8_t opcode, uint32_t xferBytes)
{
  for (unsigned i = 0; i < kSecurityCdbBytes; ++i) cdb[i] = 0u;
  cdb[0] = opcode;
  cdb[1] = kSecurityProtocolUfs;
  storeBe16(cdb + 2, kSecuritySpecificRpmb);
  storeBe32(cdb + 6, xferBytes);
}

struct ReadRequest {
  const uint8_t *reqFrame = nullptr;
  uint32_t reqFrameBytes = 0u;
  uint16_t expectedBlocks = 0u;
  uint8_t *outFrames = nullptr;
  uint32_t outCapBytes = 0u;
};

struct ValidatedReadRequest {
  uint16_t reqType = 0u;
  uint16_t startBlock = 0u;
  uint16_t blockCount = 0u;
  uint32_t expectedBytes = 0u;
};

inline bool validatedRangeFitsDescriptor(const ValidatedReadRequest &v,
                                         const DescriptorInfo &desc)
{
  if (!desc.verified || desc.region0Sectors512 == 0u || desc.maxFramesPerTransfer == 0u ||
      desc.maxFramesPerTransfer > kMaxReadBlocks) {
    return false;
  }
  if (v.reqType != kReqReadCounter && v.reqType != kReqAuthRead) return false;
  if (v.blockCount == 0u || v.blockCount > kMaxReadBlocks ||
      v.blockCount > desc.maxFramesPerTransfer) {
    return false;
  }
  const uint64_t expectedBytes64 = uint64_t(v.blockCount) * uint64_t(kFrameBytes);
  if (expectedBytes64 == 0u || expectedBytes64 > kMaxTransferBytes ||
      expectedBytes64 != uint64_t(v.expectedBytes)) {
    return false;
  }
  if (v.reqType == kReqReadCounter) {
    return v.startBlock == 0u && v.blockCount == 1u;
  }
  const uint64_t endSector = uint64_t(v.startBlock) + uint64_t(v.blockCount);
  return endSector >= uint64_t(v.startBlock) && endSector <= uint64_t(desc.region0Sectors512);
}

// Layer 1 (Upper Request Boundary): independently validates caller request arguments,
// 512-byte RPMB request frame semantics, zeroed write/result fields, frame count,
// output capacity, and overflow-safe sector bounds before any slot or UPIU is built.
inline Reject validateReadRequest(const ReadRequest &req, const DescriptorInfo &desc,
                                  ValidatedReadRequest *out = nullptr)
{
  if (out) *out = {};
  if (!desc.verified || desc.region0Sectors512 == 0u || desc.maxFramesPerTransfer == 0u ||
      desc.maxFramesPerTransfer > kMaxReadBlocks) {
    return Reject::descriptorNotVerified;
  }
  if (!req.reqFrame || !req.outFrames || req.reqFrameBytes != kFrameBytes) {
    return Reject::invalidTransferLength;
  }
  if (req.expectedBlocks == 0u || req.expectedBlocks > kMaxReadBlocks ||
      req.expectedBlocks > desc.maxFramesPerTransfer) {
    return Reject::outOfBounds;
  }

  const uint64_t expectedBytes64 = uint64_t(req.expectedBlocks) * uint64_t(kFrameBytes);
  if (expectedBytes64 == 0u || expectedBytes64 > kMaxTransferBytes ||
      expectedBytes64 > uint64_t(~uint32_t(0u))) {
    return Reject::arithmeticOverflow;
  }
  if (uint64_t(req.outCapBytes) < expectedBytes64) {
    return Reject::invalidTransferLength;
  }

  const uint8_t *f = req.reqFrame;
  const uint16_t reqType = loadBe16(f + kFrameReqTypeOffset);
  if (reqType == kReqWriteKey || reqType == kReqAuthWrite || reqType == kReqReadResult) {
    return Reject::writeFrameForbidden;
  }
  if (reqType != kReqReadCounter && reqType != kReqAuthRead) {
    return Reject::unknownFrameReqType;
  }

  // JEDEC JESD220 §12.4.2 Table 12.16: read request frames carry zero result, zero
  // write_counter, zero MAC, and zero write data payload (reject mixed/malformed frames).
  if (loadBe16(f + kFrameResultOffset) != 0u ||
      loadBe32(f + kFrameWriteCounterOffset) != 0u ||
      !rangeAllZero(f + kFrameMacOffset, kFrameMacBytes) ||
      !rangeAllZero(f + kFrameDataOffset, kFrameDataBytes)) {
    return Reject::malformedFrame;
  }

  const uint16_t addr = loadBe16(f + kFrameBlockAddrOffset);
  const uint16_t frameCnt = loadBe16(f + kFrameBlockCountOffset);
  if (reqType == kReqReadCounter) {
    if (req.expectedBlocks != 1u || addr != 0u || (frameCnt != 0u && frameCnt != 1u)) {
      return Reject::outOfBounds;
    }
  } else {
    if (frameCnt != 0u && frameCnt != req.expectedBlocks) {
      return Reject::outOfBounds;
    }
    const uint64_t endSector = uint64_t(addr) + uint64_t(req.expectedBlocks);
    if (endSector < uint64_t(addr) || endSector > uint64_t(desc.region0Sectors512)) {
      return Reject::outOfBounds;
    }
  }

  if (out) {
    out->reqType = reqType;
    out->startBlock = addr;
    out->blockCount = req.expectedBlocks;
    out->expectedBytes = static_cast<uint32_t>(expectedBytes64);
  }
  return Reject::none;
}

// Snapshot of NativeUfs RPMB gate state passed to Layer 2 (taken under short gSlotLock).
// Captures the exact bound slot, expected operation, and immutable bound range.
struct LowerGateState {
  bool enabled = false;
  bool quarantineLatched = false;
  bool stageBound = false;
  unsigned stageSlot = kMaxTrackedSlots;
  LowerOp stageOp = LowerOp::none;
  uint8_t stageQueryIdn = 0u;
  uint8_t stageQueryIndex = 0u;
  uint16_t stageQueryBytes = 0u;
  bool boundRangeValid = false;
  uint16_t expectedReqType = 0u;
  uint16_t startBlock = 0u;
  uint16_t expectedBlocks = 0u;
  DescriptorInfo descriptor = {};
};

// Layer 2a (Lower NativeUfs Command Boundary — Query READ DESCRIPTOR):
// Requires an active bound probe stage matching the exact slot, IDN, index, and length.
inline Reject validateLowerQueryDescriptor(const LowerGateState &gate, unsigned slotIndex,
                                           const uint8_t *ucd, uint32_t direction,
                                           uint32_t dataBytes, unsigned prds)
{
  if (!gate.enabled) return Reject::disabled;
  if (gate.quarantineLatched) return Reject::quarantined;
  if (!gate.stageBound || gate.stageSlot != slotIndex) return Reject::unboundStageOrSlot;
  if (gate.stageOp != LowerOp::queryDescriptor) return Reject::wrongStageOp;
  if (!ucd) return Reject::invalidTransferLength;
  if (prds != 0u) return Reject::nonBouncePrdsForbidden;
  if (direction != 0u || dataBytes != 0u) return Reject::invalidTransferLength;
  // Query Request UPIU: type 0x16, flags 0, standard read function 0x01, opcode 0x01.
  if (ucd[0] != 0x16u || ucd[1] != 0u || ucd[2] != 0u || ucd[5] != kQueryFnStandardRead) {
    return Reject::wrongUpiuTypeOrFlags;
  }
  const uint8_t opcode = ucd[12];
  const uint8_t idn = ucd[13];
  const uint8_t index = ucd[14];
  const uint8_t selector = ucd[15];
  const uint16_t reqLen = loadBe16(ucd + 18);
  if (idn != gate.stageQueryIdn || index != gate.stageQueryIndex ||
      reqLen != gate.stageQueryBytes) {
    return Reject::forbiddenOpcode;
  }
  if (!descriptorQueryAllowed(opcode, idn, index, selector, reqLen, kQueryResponseDataMax)) {
    return Reject::forbiddenOpcode;
  }
  return Reject::none;
}

// Layer 2b (Lower NativeUfs Command Boundary — Well-Known LU 0xC4 SCSI Commands):
// Independently inspects raw Command UPIU header, CDB, bounce DMA payload slotData,
// direction, transfer length, PRD count, AND requires BOTH:
//   1) an immutable pre-bound range (boundRangeValid == true; never self-derives ranges), and
//   2) an active stage binding matching the exact slotIndex and expected LowerOp.
inline Reject validateLowerCommand(const LowerGateState &gate, unsigned slotIndex,
                                   const uint8_t *ucd, const uint8_t *slotData,
                                   uint32_t direction, uint32_t dataBytes,
                                   unsigned prds, uint32_t bounceCapBytes)
{
  if (!gate.enabled) return Reject::disabled;
  if (gate.quarantineLatched) return Reject::quarantined;
  if (!gate.boundRangeValid) return Reject::unboundRange;
  if (!gate.stageBound || gate.stageSlot != slotIndex) return Reject::unboundStageOrSlot;
  if (!gate.descriptor.verified || gate.descriptor.region0Sectors512 == 0u ||
      gate.descriptor.maxFramesPerTransfer == 0u ||
      gate.descriptor.maxFramesPerTransfer > kMaxReadBlocks) {
    return Reject::descriptorNotVerified;
  }
  const ValidatedReadRequest bound {
    gate.expectedReqType,
    gate.startBlock,
    gate.expectedBlocks,
    uint32_t(gate.expectedBlocks) * kFrameBytes,
  };
  if (!validatedRangeFitsDescriptor(bound, gate.descriptor)) return Reject::outOfBounds;

  if (!ucd) return Reject::invalidTransferLength;
  if (prds != 0u) return Reject::nonBouncePrdsForbidden;
  if (ucd[0] != 0x01u) return Reject::wrongUpiuTypeOrFlags;
  if (ucd[2] != kRpmbLun) return Reject::wrongLun;
  if (dataBytes > bounceCapBytes || (dataBytes & 3u) != 0u) {
    return Reject::invalidTransferLength;
  }

  const uint8_t upiuFlags = ucd[1];
  const uint32_t upiuExpectedLen = loadBe32(ucd + 12);
  if (upiuExpectedLen != dataBytes) return Reject::invalidTransferLength;
  const uint8_t *cdb = ucd + 16;

  if (direction == 0u) {
    if (gate.stageOp != LowerOp::unitAttentionClear) return Reject::wrongStageOp;
    if (upiuFlags != 0x00u) return Reject::wrongUpiuTypeOrFlags;
    if (dataBytes != 0u) return Reject::invalidTransferLength;
    if (!rangeAllZero(cdb, 16u)) return Reject::forbiddenOpcode;
    return Reject::none;
  }

  if (direction == 1u) {
    if (gate.stageOp != LowerOp::securityProtocolOut) return Reject::wrongStageOp;
    if (upiuFlags != 0x20u) return Reject::wrongUpiuTypeOrFlags;
    if (!slotData || dataBytes != kFrameBytes) return Reject::invalidTransferLength;
    if (cdb[0] != kScsiSecurityProtocolOut) return Reject::forbiddenOpcode;
    if (cdb[1] != kSecurityProtocolUfs || loadBe16(cdb + 2) != kSecuritySpecificRpmb ||
        cdb[4] != 0u || cdb[5] != 0u || cdb[10] != 0u || cdb[11] != 0u ||
        !rangeAllZero(cdb + 12, 4u)) {
      return Reject::invalidProtocolOrSpecific;
    }
    if (loadBe32(cdb + 6) != kFrameBytes) return Reject::invalidTransferLength;

    const uint16_t reqType = loadBe16(slotData + kFrameReqTypeOffset);
    if (reqType == kReqWriteKey || reqType == kReqAuthWrite || reqType == kReqReadResult) {
      return Reject::writeFrameForbidden;
    }
    if (reqType != kReqReadCounter && reqType != kReqAuthRead) {
      return Reject::unknownFrameReqType;
    }
    if (loadBe16(slotData + kFrameResultOffset) != 0u ||
        loadBe32(slotData + kFrameWriteCounterOffset) != 0u ||
        !rangeAllZero(slotData + kFrameMacOffset, kFrameMacBytes) ||
        !rangeAllZero(slotData + kFrameDataOffset, kFrameDataBytes)) {
      return Reject::malformedFrame;
    }

    const uint16_t addr = loadBe16(slotData + kFrameBlockAddrOffset);
    const uint16_t cnt = loadBe16(slotData + kFrameBlockCountOffset);
    if (reqType != gate.expectedReqType || addr != gate.startBlock) return Reject::outOfBounds;
    if (reqType == kReqReadCounter) {
      if (addr != 0u || (cnt != 0u && cnt != 1u) || gate.expectedBlocks != 1u) {
        return Reject::outOfBounds;
      }
    } else {
      if (cnt != 0u && cnt != gate.expectedBlocks) return Reject::outOfBounds;
      const uint64_t endSector = uint64_t(addr) + uint64_t(gate.expectedBlocks);
      if (endSector < uint64_t(addr) ||
          endSector > uint64_t(gate.descriptor.region0Sectors512)) {
        return Reject::outOfBounds;
      }
    }
    return Reject::none;
  }

  if (direction == 2u) {
    if (gate.stageOp != LowerOp::securityProtocolIn) return Reject::wrongStageOp;
    if (upiuFlags != 0x40u) return Reject::wrongUpiuTypeOrFlags;
    if (cdb[0] != kScsiSecurityProtocolIn) return Reject::forbiddenOpcode;
    if (cdb[1] != kSecurityProtocolUfs || loadBe16(cdb + 2) != kSecuritySpecificRpmb ||
        cdb[4] != 0u || cdb[5] != 0u || cdb[10] != 0u || cdb[11] != 0u ||
        !rangeAllZero(cdb + 12, 4u)) {
      return Reject::invalidProtocolOrSpecific;
    }
    if (dataBytes == 0u || (dataBytes % kFrameBytes) != 0u || loadBe32(cdb + 6) != dataBytes) {
      return Reject::invalidTransferLength;
    }
    const uint32_t frames = dataBytes / kFrameBytes;
    if (frames != gate.expectedBlocks || frames > gate.descriptor.maxFramesPerTransfer ||
        frames > kMaxReadBlocks) {
      return Reject::outOfBounds;
    }
    if (gate.expectedReqType == kReqAuthRead) {
      const uint64_t endSector = uint64_t(gate.startBlock) + uint64_t(frames);
      if (endSector < uint64_t(gate.startBlock) ||
          endSector > uint64_t(gate.descriptor.region0Sectors512)) {
        return Reject::outOfBounds;
      }
    }
    return Reject::none;
  }

  return Reject::wrongUpiuTypeOrFlags;
}

// ============================================================================
// 3. DMA Slot Ownership, Exclusive Scrubbing Stage (kDataMax = 131072 B = 128 KiB),
//    and Permanent Quarantine
//    - Reuse occurs ONLY after:
//        1) hardware ownership returned (!dmaLive && !hwOwned), all software refs == 0,
//           and no mapping active -> slot atomically enters exclusive Scrubbing state
//           (blocking any new ref, mapping, submit, or rebind);
//        2) full-capacity wipe verified (non-null buffer, length >= fullBufCapBytes_);
//        3) completeRelease() transitions Scrubbing -> Free and frees slot ONCE.
//    - Uncertain / pending DMA, lingering refs/mappings, or unverifiable wipe (nullptr,
//      zero length, or short length) immediately quarantine the slot and permanently
//      latch-disable subsequent RPMB operations. No external release or reset-reclaim.
// ============================================================================

class SlotEscrow {
 public:
  enum class EntryState : uint8_t {
    Free = 0,
    Reserved = 1,
    Scrubbing = 2,
    Quarantined = 3,
  };

  struct Entry {
    EntryState state = EntryState::Free;
    bool hwOwned = false;
    bool mappingActive = false;
    uint32_t refCount = 0u;
    uint64_t occupationGen = 0u;
  };

  struct ScrubTicket {
    unsigned slot = kMaxTrackedSlots;
    uint64_t occupationGen = 0u;
    size_t expectedBytes = 0u;

    bool valid() const
    {
      return slot < kMaxTrackedSlots && occupationGen != 0u && expectedBytes > 0u;
    }
  };

  struct ScrubReceipt {
    unsigned slot = kMaxTrackedSlots;
    uint64_t occupationGen = 0u;
    size_t wipedBytes = 0u;
    bool verified = false;
  };

  void reset(unsigned cap = kMaxTrackedSlots, size_t fullBufCapBytes = 131072u)
  {
    capacity_ = cap > kMaxTrackedSlots ? kMaxTrackedSlots : cap;
    fullBufCapBytes_ = fullBufCapBytes;
    reserved_ = 0u;
    scrubbing_ = 0u;
    quarantined_ = 0u;
    quarantineLatched_ = false;
    if (nextGen_ == 0u) nextGen_ = 1u;
    for (unsigned i = 0; i < kMaxTrackedSlots; ++i) entries_[i] = {};
  }

  unsigned capacity() const { return capacity_; }
  size_t fullBufCapBytes() const { return fullBufCapBytes_; }
  unsigned reservedCount() const { return reserved_; }
  unsigned scrubbingCount() const { return scrubbing_; }
  unsigned quarantinedCount() const { return quarantined_; }
  unsigned usedCount() const { return reserved_ + scrubbing_ + quarantined_; }
  bool isQuarantineLatched() const { return quarantineLatched_; }
  bool hasCapacityForNewSubmit() const
  {
    return !quarantineLatched_ && fullBufCapBytes_ > 0u && usedCount() < capacity_;
  }
  bool isReserved(unsigned slot) const
  {
    return slot < kMaxTrackedSlots && entries_[slot].state == EntryState::Reserved;
  }
  bool isScrubbing(unsigned slot) const
  {
    return slot < kMaxTrackedSlots && entries_[slot].state == EntryState::Scrubbing;
  }
  bool isQuarantined(unsigned slot) const
  {
    return slot < kMaxTrackedSlots && entries_[slot].state == EntryState::Quarantined;
  }

  bool reserve(unsigned slot)
  {
    if (quarantineLatched_ || fullBufCapBytes_ == 0u ||
        slot >= capacity_ || slot >= kMaxTrackedSlots ||
        nextGen_ == ~uint64_t(0u)) {
      return false;
    }
    if (entries_[slot].state != EntryState::Free || usedCount() >= capacity_) return false;
    entries_[slot].state = EntryState::Reserved;
    entries_[slot].hwOwned = false;
    entries_[slot].mappingActive = false;
    entries_[slot].refCount = 1u;
    entries_[slot].occupationGen = nextGen_++;
    ++reserved_;
    return true;
  }

  bool markHwSubmit(unsigned slot)
  {
    if (!isReserved(slot) || entries_[slot].hwOwned) return false;
    entries_[slot].hwOwned = true;
    return true;
  }

  bool markHwReturned(unsigned slot)
  {
    if (!isReserved(slot)) return false;
    entries_[slot].hwOwned = false;
    return true;
  }

  bool retainRef(unsigned slot)
  {
    if (!isReserved(slot) || entries_[slot].refCount == ~uint32_t(0u)) return false;
    ++entries_[slot].refCount;
    return true;
  }

  bool releaseRef(unsigned slot)
  {
    if (!isReserved(slot) || entries_[slot].refCount == 0u) return false;
    --entries_[slot].refCount;
    return true;
  }

  bool bindMapping(unsigned slot)
  {
    if (!isReserved(slot)) return false;
    entries_[slot].mappingActive = true;
    return true;
  }

  bool unbindMapping(unsigned slot)
  {
    if (!isReserved(slot)) return false;
    entries_[slot].mappingActive = false;
    return true;
  }

  bool canZeroAndReuse(unsigned slot, bool dmaLive) const
  {
    if (!isReserved(slot) || dmaLive || fullBufCapBytes_ == 0u) return false;
    const Entry &e = entries_[slot];
    return !e.hwOwned && e.refCount == 0u && !e.mappingActive;
  }

  // Phase 1 of slot release (under gSlotLock):
  //   - If ownership is fully returned, atomically transitions Reserved -> Scrubbing so no
  //     ref, mapping, submit, or rebind can enter during the lock-free full-capacity wipe,
  //     and mints a per-occupation ScrubTicket bound to this exact slot & occupationGen.
  //   - Otherwise transitions Reserved -> Quarantined (buffer untouched, latch set).
  bool beginRelease(unsigned slot, bool dmaLive, ScrubTicket *outTicket = nullptr)
  {
    if (outTicket) *outTicket = {};
    if (!isReserved(slot)) return false;
    if (!canZeroAndReuse(slot, dmaLive)) {
      entries_[slot].state = EntryState::Quarantined;
      --reserved_;
      ++quarantined_;
      quarantineLatched_ = true;
      return false;
    }
    entries_[slot].state = EntryState::Scrubbing;
    --reserved_;
    ++scrubbing_;
    if (outTicket) {
      outTicket->slot = slot;
      outTicket->occupationGen = entries_[slot].occupationGen;
      outTicket->expectedBytes = fullBufCapBytes_;
    }
    return true;
  }

  // Verified exact-fixed-capacity scrub (executed outside gSlotLock while slot is exclusively
  // in Scrubbing). Rejects invalid ticket, nullptr, zero length, short length, AND oversized
  // length (bufBytes != fullBufCapBytes_), ensuring bytes outside this slot's fixed capacity
  // are never touched.
  ScrubReceipt scrubFullCapacity(const ScrubTicket &ticket, void *buffer, size_t bufBytes) const
  {
    ScrubReceipt r = {};
    if (!ticket.valid() || !buffer || fullBufCapBytes_ == 0u ||
        ticket.expectedBytes != fullBufCapBytes_ || bufBytes != fullBufCapBytes_) {
      return r;
    }
    secureZero(buffer, fullBufCapBytes_);
    r.slot = ticket.slot;
    r.occupationGen = ticket.occupationGen;
    r.wipedBytes = fullBufCapBytes_;
    r.verified = true;
    return r;
  }

  // Phase 2 of slot release (under gSlotLock, after scrubFullCapacity completed).
  //   - Non-Scrubbing state (skipping beginRelease or duplicate release): returns false.
  //   - Stale / mismatched-slot or prior-occupation receipt (verified receipt whose slot or
  //     occupationGen does not match the active Scrubbing occupation): rejected while keeping
  //     the slot in Scrubbing so the real current holder cannot be preempted or falsely freed.
  //   - Unverified scrub (failed scrubFullCapacity: nullptr / 0 / short / oversized) or
  //     wrong wipedBytes for this occupation: quarantines the slot and sets quarantineLatched_.
  template <class FreeFn>
  bool completeRelease(unsigned slot, const ScrubReceipt &receipt, FreeFn &&freeFn)
  {
    if (!isScrubbing(slot)) return false;
    if (receipt.verified &&
        (receipt.slot != slot || receipt.occupationGen == 0u ||
         receipt.occupationGen != entries_[slot].occupationGen)) {
      return false;
    }
    const bool validReceipt = receipt.verified && receipt.slot == slot &&
                              receipt.occupationGen == entries_[slot].occupationGen &&
                              fullBufCapBytes_ > 0u && receipt.wipedBytes == fullBufCapBytes_;
    if (!validReceipt) {
      entries_[slot].state = EntryState::Quarantined;
      --scrubbing_;
      ++quarantined_;
      quarantineLatched_ = true;
      return false;
    }
    entries_[slot] = {};
    --scrubbing_;
    freeFn(slot);
    return true;
  }

  template <class FreeFn>
  bool finish(unsigned slot, void *buffer, size_t bufBytes, bool dmaLive, FreeFn &&freeFn)
  {
    ScrubTicket ticket = {};
    if (!beginRelease(slot, dmaLive, &ticket)) return false;
    const ScrubReceipt receipt = scrubFullCapacity(ticket, buffer, bufBytes);
    return completeRelease(slot, receipt, freeFn);
  }

 private:
  unsigned capacity_ = kMaxTrackedSlots;
  size_t fullBufCapBytes_ = 131072u;
  unsigned reserved_ = 0u;
  unsigned scrubbing_ = 0u;
  unsigned quarantined_ = 0u;
  bool quarantineLatched_ = false;
  uint64_t nextGen_ = 1u;
  Entry entries_[kMaxTrackedSlots]{};
};

// Single controlled lock-free scrub-to-release orchestration helper:
//   1) Under lockFn: beginRelease() atomically transitions Reserved -> Scrubbing and mints
//      a per-occupation ScrubTicket (or quarantines on pending ownership).
//   2) Outside lockFn: scrubFullCapacity() wipes ONLY this slot's exact fixed capacity
//      (rejecting nullptr, 0, short, or oversized bufBytes without touching out-of-range bytes).
//   3) Under lockFn: completeRelease() verifies the matching occupation receipt and frees once
//      (or quarantines if full-capacity scrub could not be verified).
template <class LockFn, class UnlockFn, class FreeFn>
inline bool releaseSlotSynchronized(SlotEscrow &escrow, unsigned slot, void *buffer,
                                    size_t bufBytes, bool dmaLive, LockFn &&lockFn,
                                    UnlockFn &&unlockFn, FreeFn &&freeFn)
{
  SlotEscrow::ScrubTicket ticket = {};
  lockFn();
  const bool entered = escrow.beginRelease(slot, dmaLive, &ticket);
  unlockFn();
  if (!entered) return false;
  const SlotEscrow::ScrubReceipt receipt = escrow.scrubFullCapacity(ticket, buffer, bufBytes);
  lockFn();
  const bool released = escrow.completeRelease(slot, receipt, freeFn);
  unlockFn();
  return released;
}

// ============================================================================
// 4. Exclusive Read-Only RPMB Session & Revoke-Synchronized Delivery Machine
//    - Owned exclusively inside NativeUfs (synchronized under gSlotLock).
//    - Default OFF (enabled_ == false); zero hardware probing or background work.
//    - Fail-closed channel occupancy: Unknown channel is NEVER treated as Free.
//    - Mandatory pre-bound range (immutable once bound) + bound stage/slot.
//    - Two-phase delivery (beginDeliver -> copy -> finishDeliver / abortDeliver):
//      blocks any new claim/session until copy or failure-wipe finishes so old
//      data can NEVER be written into a new session after revoke or release.
// ============================================================================

enum class ChannelState : uint8_t {
  Unknown = 0,   // Fail-closed: unverified channel status must never be treated as free
  Free = 1,      // Verified unoccupied by PR 3 QTEE listener exclusivity check
  Occupied = 2,  // Occupied (e.g., PianoFingerprintQtee listener active); never preempt
};

enum class SessionError : uint8_t {
  ok = 0,
  disabled,
  unverifiedOwner,
  channelUnverified,
  channelOccupied,
  controllerUnavailable,
  quarantined,
  busy,
  alreadyActive,
  alreadyBound,
  alreadySubmitted,
  notSubmitted,
  invalidStageOrder,
  invalidRange,
  entropyUnavailable,
  staleLease,
  notOwner,
  quotaExhausted,
  descriptorNotVerified,
  epochExhausted,
};

enum class RevokeReason : uint8_t {
  none = 0,
  holderRelease,
  suspend,
  controllerReset,
  driverStop,
  dmaQuarantine,
  explicitRevoke,
};

enum class TxnState : uint8_t {
  Idle = 0,
  Active = 1,
  Delivering = 2,
  CommittedDelivery = 3,
  AbortingDelivery = 4,
};

// Runtime caller identity proof (zero raw host pointers, zero compile-time secrets).
struct OwnerProof {
  uint64_t ownerId = 0u;        // Opaque runtime owner ID (live registry binding)
  uint64_t attachGen = 0u;      // Monotonic physical keyboard attach generation
  uint64_t verifierToken = 0u;  // Runtime unforgeable credential verified by PR 3

  bool wellFormed() const
  {
    return ownerId != 0u && attachGen != 0u && verifierToken != 0u;
  }
};

// Capability token returned to the verified holder (zero raw host pointers).
struct LeaseToken {
  uint64_t leaseId = 0u;
  uint64_t token = 0u;
  uint64_t controllerEpoch = 0u;
  uint64_t ownerId = 0u;
  uint64_t attachGen = 0u;

  bool valid() const
  {
    return leaseId != 0u && token != 0u && controllerEpoch != 0u &&
           ownerId != 0u && attachGen != 0u;
  }
};

struct ClaimTicket {
  uint64_t claimSeq = 0u;
  uint64_t controllerEpoch = 0u;
  uint64_t ownerId = 0u;
  uint64_t attachGen = 0u;
  bool valid() const
  {
    return claimSeq != 0u && controllerEpoch != 0u && ownerId != 0u && attachGen != 0u;
  }
};

struct TxnTicket {
  uint64_t txnSeq = 0u;
  uint64_t leaseId = 0u;
  uint64_t token = 0u;
  uint64_t controllerEpoch = 0u;
  uint64_t ownerId = 0u;
  uint64_t attachGen = 0u;
  bool valid() const
  {
    return txnSeq != 0u && leaseId != 0u && token != 0u && controllerEpoch != 0u &&
           ownerId != 0u && attachGen != 0u;
  }
};

// Unique completion capability minted ONLY when a bound stage formally transitions to submitted.
struct StageSubmitToken {
  uint64_t submitSeq = 0u;
  uint64_t parentSeq = 0u;  // claimSeq for probe stage, txnSeq for txn stage
  unsigned slotIndex = kMaxTrackedSlots;
  LowerOp op = LowerOp::none;
  uint64_t ownerId = 0u;
  uint64_t attachGen = 0u;
  uint64_t controllerEpoch = 0u;

  bool valid() const
  {
    return submitSeq != 0u && parentSeq != 0u && slotIndex < kMaxTrackedSlots &&
           op != LowerOp::none && ownerId != 0u && attachGen != 0u && controllerEpoch != 0u;
  }
};

class SessionManager {
 public:
  void reset(bool enabled = false)
  {
    enabled_ = enabled;
    controllerDown_ = false;
    quarantineLatched_ = false;
    claimInProgress_ = false;
    txnState_ = TxnState::Idle;
    deliveryRevoked_ = false;
    active_ = false;
    lease_ = {};
    descriptor_ = {};
    readsUsed_ = 0u;
    activeClaim_ = {};
    activeTxn_ = {};
    clearBoundRangeLocked();
    clearStageLocked();
    clearStageSubmitLocked();
    spoCompleted_ = false;
    spiCompleted_ = false;
    lastRevokeReason_ = RevokeReason::none;
    if (controllerEpoch_ == 0u) controllerEpoch_ = 1u;
    if (nextLeaseId_ == 0u) nextLeaseId_ = 1u;
    if (nextSeq_ == 0u) nextSeq_ = 1u;
  }

  bool isEnabled() const { return enabled_; }
  bool isActive() const { return active_; }
  bool isQuarantineLatched() const { return quarantineLatched_; }
  bool isControllerDown() const { return controllerDown_; }
  bool isClaimInProgress() const { return claimInProgress_; }
  bool isTxnInFlight() const { return txnState_ != TxnState::Idle; }
  TxnState txnState() const { return txnState_; }
  bool hasBoundRange() const { return boundRangeValid_; }
  bool hasBoundStage() const { return stageBound_; }
  bool hasSubmittedStage() const { return stageSubmitted_; }
  uint16_t boundExpectedBlocks() const { return boundRangeValid_ ? boundExpectedBlocks_ : 0u; }
  uint64_t controllerEpoch() const { return controllerEpoch_; }
  uint32_t readsUsed() const { return readsUsed_; }
  RevokeReason lastRevokeReason() const { return lastRevokeReason_; }

  LowerGateState lowerGateSnapshot() const
  {
    LowerGateState g = {};
    g.enabled = enabled_ && !controllerDown_;
    g.quarantineLatched = quarantineLatched_;
    g.stageBound = stageBound_;
    g.stageSlot = stageSlot_;
    g.stageOp = stageOp_;
    g.stageQueryIdn = stageQueryIdn_;
    g.stageQueryIndex = stageQueryIndex_;
    g.stageQueryBytes = stageQueryBytes_;
    g.boundRangeValid = active_ && txnState_ == TxnState::Active &&
                        boundRangeValid_ && descriptor_.verified;
    g.expectedReqType = boundReqType_;
    g.startBlock = boundStartBlock_;
    g.expectedBlocks = boundExpectedBlocks_;
    g.descriptor = descriptor_;
    return g;
  }

  // Step 1 of exclusive lease claim (called under gSlotLock after external ownerVerified
  // and channelState checks completed outside the lock).
  // Rejects Unknown channel state (fail-closed) and Occupied channel (no preemption).
  // Also rejects while any prior delivery or failure-wipe is still completing.
  SessionError claimBegin(const OwnerProof &proof, bool ownerVerified, ChannelState channelState,
                          bool controllerReady, ClaimTicket *outTicket)
  {
    if (outTicket) *outTicket = {};
    if (!enabled_) return SessionError::disabled;
    if (!ownerVerified || !proof.wellFormed()) return SessionError::unverifiedOwner;
    if (channelState == ChannelState::Occupied) return SessionError::channelOccupied;
    if (channelState != ChannelState::Free) return SessionError::channelUnverified;
    if (quarantineLatched_) return SessionError::quarantined;
    if (controllerDown_ || !controllerReady) return SessionError::controllerUnavailable;
    if (claimInProgress_ || txnState_ != TxnState::Idle) return SessionError::busy;
    if (active_) return SessionError::alreadyActive;
    if (nextLeaseId_ == ~uint64_t(0u) || nextSeq_ == ~uint64_t(0u)) {
      return SessionError::epochExhausted;
    }

    const uint64_t seq = nextSeq_++;
    claimInProgress_ = true;
    activeClaim_.claimSeq = seq;
    activeClaim_.controllerEpoch = controllerEpoch_;
    activeClaim_.ownerId = proof.ownerId;
    activeClaim_.attachGen = proof.attachGen;
    clearStageLocked();
    clearStageSubmitLocked();
    if (outTicket) *outTicket = activeClaim_;
    return SessionError::ok;
  }

  // Bind a specific slot and whitelisted descriptor query during an active claimBegin.
  SessionError bindProbeStage(const ClaimTicket &ticket, unsigned slotIndex, uint8_t idn,
                              uint8_t index, uint16_t reqBytes, bool controllerReady)
  {
    if (!enabled_) return SessionError::disabled;
    if (quarantineLatched_) return SessionError::quarantined;
    if (controllerDown_ || !controllerReady) return SessionError::controllerUnavailable;
    if (!matchesClaimCurrentLocked(ticket)) return SessionError::staleLease;
    if (slotIndex >= kMaxTrackedSlots || stageBound_ || stageSubmitted_) return SessionError::busy;
    if (!descriptorQueryAllowed(kQueryOpReadDescriptor, idn, index, 0u, reqBytes,
                                kQueryResponseDataMax)) {
      return SessionError::invalidRange;
    }
    stageBound_ = true;
    stageSlot_ = slotIndex;
    stageOp_ = LowerOp::queryDescriptor;
    stageQueryIdn_ = idn;
    stageQueryIndex_ = index;
    stageQueryBytes_ = reqBytes;
    return SessionError::ok;
  }

  // Formal submit transition for a bound probe stage (under gSlotLock, right before doorbell).
  // Mints a unique StageSubmitToken required to complete/wind down the submitted probe stage.
  SessionError armProbeSubmit(const ClaimTicket &ticket, unsigned slotIndex, bool controllerReady,
                              StageSubmitToken *outSubmitToken = nullptr)
  {
    if (outSubmitToken) *outSubmitToken = {};
    if (!enabled_) return SessionError::disabled;
    if (quarantineLatched_) return SessionError::quarantined;
    if (controllerDown_ || !controllerReady) return SessionError::controllerUnavailable;
    if (!matchesClaimCurrentLocked(ticket)) return SessionError::staleLease;
    if (stageSubmitted_) return SessionError::alreadySubmitted;
    if (!stageBound_ || stageSlot_ != slotIndex || stageOp_ != LowerOp::queryDescriptor) {
      return SessionError::invalidStageOrder;
    }
    if (nextSeq_ == ~uint64_t(0u)) return SessionError::epochExhausted;

    stageSubmitted_ = true;
    stageSubmitToken_.submitSeq = nextSeq_++;
    stageSubmitToken_.parentSeq = activeClaim_.claimSeq;
    stageSubmitToken_.slotIndex = slotIndex;
    stageSubmitToken_.op = LowerOp::queryDescriptor;
    stageSubmitToken_.ownerId = activeClaim_.ownerId;
    stageSubmitToken_.attachGen = activeClaim_.attachGen;
    stageSubmitToken_.controllerEpoch = activeClaim_.controllerEpoch;
    if (outSubmitToken) *outSubmitToken = stageSubmitToken_;
    return SessionError::ok;
  }

  // Unique completion / wind-down for a formally submitted probe stage.
  // Rejects unsubmitted, duplicate, or wrong-owner completions without altering real state;
  // allows the original claim holder to wind down even after revoke/epoch advance.
  SessionError completeProbeStage(const ClaimTicket &ticket, const StageSubmitToken &submitToken)
  {
    if (!matchesClaimExactLocked(ticket)) return SessionError::notOwner;
    if (!stageSubmitted_) return SessionError::notSubmitted;
    if (!matchesSubmitTokenLocked(submitToken) || submitToken.op != LowerOp::queryDescriptor ||
        submitToken.parentSeq != activeClaim_.claimSeq) {
      return SessionError::notOwner;
    }
    clearStageLocked();
    clearStageSubmitLocked();
    return controllerEpoch_ == activeClaim_.controllerEpoch ? SessionError::ok
                                                            : SessionError::staleLease;
  }

  // Cancel a bound probe stage that was NOT formally submitted (allows post-revoke wind-down).
  SessionError cancelUnarmedProbeStage(const ClaimTicket &ticket, unsigned slotIndex)
  {
    if (!matchesClaimExactLocked(ticket)) return SessionError::notOwner;
    if (stageSubmitted_) return SessionError::alreadySubmitted;
    if (!stageBound_ || stageSlot_ != slotIndex || stageOp_ != LowerOp::queryDescriptor) {
      return SessionError::invalidStageOrder;
    }
    clearStageLocked();
    return SessionError::ok;
  }

  // Step 2 of exclusive lease claim (called under gSlotLock after descriptor probe).
  // Verifies full original claim identity against activeClaim_ BEFORE mutating any state:
  // wrong/forged tickets never alter the real in-progress claim, and lease ownership is
  // bound strictly from saved activeClaim_ (never re-read from incoming ticket).
  SessionError claimFinish(const ClaimTicket &ticket, const DescriptorInfo &desc,
                           uint64_t runtimeEntropy, bool controllerReady, LeaseToken *outLease)
  {
    if (outLease) *outLease = {};
    if (!matchesClaimExactLocked(ticket)) return SessionError::notOwner;
    if (stageSubmitted_) return SessionError::busy;

    const ClaimTicket savedClaim = activeClaim_;
    claimInProgress_ = false;
    activeClaim_ = {};
    clearStageLocked();
    clearStageSubmitLocked();

    if (!enabled_) return SessionError::disabled;
    if (quarantineLatched_) return SessionError::quarantined;
    if (controllerEpoch_ != savedClaim.controllerEpoch) return SessionError::staleLease;
    if (controllerDown_ || !controllerReady) return SessionError::controllerUnavailable;
    if (active_) return SessionError::alreadyActive;
    if (!desc.verified || desc.region0Sectors512 == 0u || desc.maxFramesPerTransfer == 0u ||
        desc.maxFramesPerTransfer > kMaxReadBlocks) {
      return SessionError::descriptorNotVerified;
    }
    if (runtimeEntropy == 0u) return SessionError::entropyUnavailable;
    if (nextLeaseId_ == ~uint64_t(0u)) return SessionError::epochExhausted;

    const uint64_t leaseId = nextLeaseId_++;
    descriptor_ = desc;
    lease_.leaseId = leaseId;
    lease_.token = runtimeEntropy;
    lease_.controllerEpoch = controllerEpoch_;
    lease_.ownerId = savedClaim.ownerId;
    lease_.attachGen = savedClaim.attachGen;
    readsUsed_ = 0u;
    active_ = true;
    if (outLease) *outLease = lease_;
    return SessionError::ok;
  }

  // Original claim holder abort / wind-down; wrong tickets never alter the real claim.
  SessionError claimAbort(const ClaimTicket &ticket)
  {
    if (!matchesClaimExactLocked(ticket)) return SessionError::notOwner;
    if (stageSubmitted_) return SessionError::busy;
    claimInProgress_ = false;
    activeClaim_ = {};
    clearStageLocked();
    clearStageSubmitLocked();
    return SessionError::ok;
  }

  // Request-start validation under gSlotLock.
  SessionError beginRead(const LeaseToken &lease, const OwnerProof &caller, bool ownerVerified,
                         bool controllerReady, TxnTicket *outTicket, DescriptorInfo *outDesc)
  {
    if (outTicket) *outTicket = {};
    if (outDesc) *outDesc = {};
    if (!enabled_) return SessionError::disabled;
    if (!ownerVerified || !caller.wellFormed()) return SessionError::unverifiedOwner;
    if (quarantineLatched_) return SessionError::quarantined;
    if (controllerDown_ || !controllerReady) return SessionError::controllerUnavailable;
    if (!lease.valid() || !active_) return SessionError::staleLease;
    if (lease_.ownerId != caller.ownerId || lease_.attachGen != caller.attachGen) {
      return SessionError::notOwner;
    }
    if (lease_.leaseId != lease.leaseId || lease_.token != lease.token ||
        lease_.controllerEpoch != lease.controllerEpoch ||
        lease_.controllerEpoch != controllerEpoch_ ||
        lease_.ownerId != lease.ownerId || lease_.attachGen != lease.attachGen) {
      return SessionError::staleLease;
    }
    if (!descriptor_.verified) return SessionError::descriptorNotVerified;
    if (readsUsed_ >= kMaxLeaseReads) return SessionError::quotaExhausted;
    if (claimInProgress_ || txnState_ != TxnState::Idle) return SessionError::busy;
    if (nextSeq_ == ~uint64_t(0u)) return SessionError::epochExhausted;

    const uint64_t seq = nextSeq_++;
    txnState_ = TxnState::Active;
    deliveryRevoked_ = false;
    activeTxn_.txnSeq = seq;
    activeTxn_.leaseId = lease_.leaseId;
    activeTxn_.token = lease_.token;
    activeTxn_.controllerEpoch = controllerEpoch_;
    activeTxn_.ownerId = lease_.ownerId;
    activeTxn_.attachGen = lease_.attachGen;
    clearBoundRangeLocked();
    clearStageLocked();
    clearStageSubmitLocked();
    spoCompleted_ = false;
    spiCompleted_ = false;
    if (outTicket) *outTicket = activeTxn_;
    if (outDesc) *outDesc = descriptor_;
    return SessionError::ok;
  }

  // Immutable per-transaction range binding under gSlotLock.
  // Verifies full ticket, epoch, active lease, and descriptor bounds; once bound,
  // cannot be replaced within the transaction.
  SessionError bindReadRange(const TxnTicket &ticket, const ValidatedReadRequest &validated,
                             bool controllerReady)
  {
    const SessionError err = checkActiveTxnLocked(ticket, controllerReady);
    if (err != SessionError::ok) return err;
    if (boundRangeValid_) return SessionError::alreadyBound;
    if (!validatedRangeFitsDescriptor(validated, descriptor_)) return SessionError::invalidRange;
    boundRangeValid_ = true;
    boundReqType_ = validated.reqType;
    boundStartBlock_ = validated.startBlock;
    boundExpectedBlocks_ = validated.blockCount;
    return SessionError::ok;
  }

  // Bind a specific slot and expected operation for a stage of this transaction.
  // Requires boundRangeValid_ == true and strict stage order:
  //   unitAttentionClear (optional, before SPO) -> securityProtocolOut (once) ->
  //   securityProtocolIn (once, only after SPO completed).
  SessionError bindTxnStage(const TxnTicket &ticket, unsigned slotIndex, LowerOp op,
                            bool controllerReady)
  {
    const SessionError err = checkActiveTxnLocked(ticket, controllerReady);
    if (err != SessionError::ok) return err;
    if (!boundRangeValid_) return SessionError::invalidRange;
    if (slotIndex >= kMaxTrackedSlots || stageBound_ || stageSubmitted_) return SessionError::busy;
    if (op == LowerOp::unitAttentionClear) {
      if (spoCompleted_ || spiCompleted_) return SessionError::invalidStageOrder;
    } else if (op == LowerOp::securityProtocolOut) {
      if (spoCompleted_ || spiCompleted_) return SessionError::invalidStageOrder;
    } else if (op == LowerOp::securityProtocolIn) {
      if (!spoCompleted_ || spiCompleted_) return SessionError::invalidStageOrder;
    } else {
      return SessionError::invalidStageOrder;
    }
    stageBound_ = true;
    stageSlot_ = slotIndex;
    stageOp_ = op;
    return SessionError::ok;
  }

  // Formal submit transition (under gSlotLock, after hostPrepareTransfer and right before
  // ringing doorbell): confirms session/epoch was not revoked and atomically transitions
  // the bound stage to submitted, minting a unique StageSubmitToken for completion ownership.
  SessionError armTxnSubmit(const TxnTicket &ticket, unsigned slotIndex, LowerOp op,
                            bool controllerReady, StageSubmitToken *outSubmitToken = nullptr)
  {
    if (outSubmitToken) *outSubmitToken = {};
    const SessionError err = checkActiveTxnLocked(ticket, controllerReady);
    if (err != SessionError::ok) return err;
    if (!boundRangeValid_) return SessionError::invalidRange;
    if (stageSubmitted_) return SessionError::alreadySubmitted;
    if (!stageBound_ || stageSlot_ != slotIndex || stageOp_ != op) {
      return SessionError::invalidStageOrder;
    }
    if (nextSeq_ == ~uint64_t(0u)) return SessionError::epochExhausted;

    stageSubmitted_ = true;
    stageSubmitToken_.submitSeq = nextSeq_++;
    stageSubmitToken_.parentSeq = activeTxn_.txnSeq;
    stageSubmitToken_.slotIndex = slotIndex;
    stageSubmitToken_.op = op;
    stageSubmitToken_.ownerId = activeTxn_.ownerId;
    stageSubmitToken_.attachGen = activeTxn_.attachGen;
    stageSubmitToken_.controllerEpoch = activeTxn_.controllerEpoch;
    if (outSubmitToken) *outSubmitToken = stageSubmitToken_;
    return SessionError::ok;
  }

  // Unique completion / wind-down for a formally submitted transaction stage.
  // Rejects unsubmitted, duplicate, or wrong-owner/wrong-token completions without altering
  // real state. If the session was revoked while this stage was in flight, still allows the
  // original holder to wind down (consuming stageSubmitted_ without advancing SPO/SPI
  // completion flags) and returns staleLease so the holder can cleanly abortRead().
  SessionError completeTxnStage(const TxnTicket &ticket, const StageSubmitToken &submitToken,
                                bool succeeded)
  {
    if (!ownsTxnExactLocked(ticket) || txnState_ != TxnState::Active) return SessionError::notOwner;
    if (!stageSubmitted_) return SessionError::notSubmitted;
    if (!matchesSubmitTokenLocked(submitToken) || submitToken.parentSeq != activeTxn_.txnSeq ||
        submitToken.op == LowerOp::queryDescriptor) {
      return SessionError::notOwner;
    }

    const LowerOp doneOp = stageSubmitToken_.op;
    clearStageLocked();
    clearStageSubmitLocked();

    const bool stillLive = enabled_ && !quarantineLatched_ && !controllerDown_ && active_ &&
                           descriptor_.verified &&
                           lease_.leaseId == activeTxn_.leaseId &&
                           lease_.token == activeTxn_.token &&
                           lease_.controllerEpoch == activeTxn_.controllerEpoch &&
                           controllerEpoch_ == activeTxn_.controllerEpoch &&
                           lease_.ownerId == activeTxn_.ownerId &&
                           lease_.attachGen == activeTxn_.attachGen;
    if (!stillLive) return SessionError::staleLease;

    if (succeeded) {
      if (doneOp == LowerOp::securityProtocolOut) spoCompleted_ = true;
      else if (doneOp == LowerOp::securityProtocolIn) spiCompleted_ = true;
    }
    return SessionError::ok;
  }

  // Cancel a bound transaction stage that was NOT formally submitted (allows post-revoke wind-down).
  SessionError cancelUnarmedTxnStage(const TxnTicket &ticket, unsigned slotIndex, LowerOp op)
  {
    if (!ownsTxnExactLocked(ticket) || txnState_ != TxnState::Active) return SessionError::notOwner;
    if (stageSubmitted_) return SessionError::alreadySubmitted;
    if (!stageBound_ || stageSlot_ != slotIndex || stageOp_ != op) {
      return SessionError::invalidStageOrder;
    }
    clearStageLocked();
    return SessionError::ok;
  }

  SessionError checkPhase(const TxnTicket &ticket, bool controllerReady) const
  {
    return checkActiveTxnLocked(ticket, controllerReady);
  }

  // Revoke-synchronized delivery protocol (never holds gSlotLock during copy or wipe):
  //   1) beginDeliver() verifies full ticket ownership first:
  //      - Unmatched/stale/wrong-owner caller -> *outOwnsDelivery = false, returns error
  //        WITHOUT altering txnState_ or touching caller buffer (never corrupts a new session).
  //      - Matched owner -> verifies requestedBlocks == boundExpectedBlocks_ and outCapBytes
  //        fits bound bytes, plus active session/epoch/SPI completion.
  //        * On failure: enters TxnState::AbortingDelivery (*outOwnsDelivery = true), keeping
  //          delivery ownership locked until caller wipes outFrames and publishes 0 valid blocks,
  //          then calls completeAbortDeliver().
  //        * On success: enters TxnState::Delivering (*outOwnsDelivery = true, *outBoundBlocks
  //          = boundExpectedBlocks_).
  //   2) Caller copies exact boundExpectedBlocks_ * 512B outside lock.
  //   3) commitDeliver() under lock:
  //      - On revoke/error: enters TxnState::AbortingDelivery; caller wipes outFrames and
  //        publishes 0 valid blocks BEFORE calling completeAbortDeliver().
  //      - On success: increments readsUsed_ and enters TxnState::CommittedDelivery (STILL
  //        blocking new sessions until caller publishes *outReceivedBlocks = boundBlocks and
  //        calls completeCommittedDeliver() to release delivery ownership).
  SessionError beginDeliver(const TxnTicket &ticket, uint16_t requestedBlocks, uint32_t outCapBytes,
                            bool controllerReady, uint16_t *outBoundBlocks, bool *outOwnsDelivery)
  {
    if (outBoundBlocks) *outBoundBlocks = 0u;
    if (outOwnsDelivery) *outOwnsDelivery = false;
    if (!ownsTxnExactLocked(ticket) || txnState_ != TxnState::Active) {
      return SessionError::staleLease;
    }
    // Exclude any in-flight submitted stage BEFORE claiming delivery ownership or entering
    // AbortingDelivery (both normal and post-revoke cases). Preserves the real holder's
    // unique completion/wind-down ownership (completeTxnStage -> abortRead), consistent
    // with abortRead() returning busy while stageSubmitted_ is true.
    if (stageSubmitted_) {
      return SessionError::busy;
    }

    // Matched transaction with no in-flight submitted stage owns delivery cleanup:
    // never reset txnState_ before wipe completes!
    if (outOwnsDelivery) *outOwnsDelivery = true;
    const SessionError activeErr = checkActiveTxnLocked(ticket, controllerReady);
    if (activeErr != SessionError::ok) {
      txnState_ = TxnState::AbortingDelivery;
      return activeErr;
    }
    if (!boundRangeValid_ || boundExpectedBlocks_ == 0u ||
        boundExpectedBlocks_ > kMaxReadBlocks || requestedBlocks != boundExpectedBlocks_ ||
        uint64_t(outCapBytes) < uint64_t(boundExpectedBlocks_) * uint64_t(kFrameBytes)) {
      txnState_ = TxnState::AbortingDelivery;
      return SessionError::invalidRange;
    }
    if (!spoCompleted_ || !spiCompleted_ || stageBound_) {
      txnState_ = TxnState::AbortingDelivery;
      return SessionError::invalidStageOrder;
    }
    txnState_ = TxnState::Delivering;
    deliveryRevoked_ = false;
    if (outBoundBlocks) *outBoundBlocks = boundExpectedBlocks_;
    return SessionError::ok;
  }

  SessionError commitDeliver(const TxnTicket &ticket, bool controllerReady)
  {
    if (!ownsTxnExactLocked(ticket) || txnState_ != TxnState::Delivering) {
      return SessionError::staleLease;
    }
    const bool stillValid = !deliveryRevoked_ && enabled_ && !quarantineLatched_ &&
                            !controllerDown_ && controllerReady && active_ &&
                            descriptor_.verified &&
                            lease_.leaseId == activeTxn_.leaseId &&
                            lease_.token == activeTxn_.token &&
                            lease_.controllerEpoch == activeTxn_.controllerEpoch &&
                            controllerEpoch_ == activeTxn_.controllerEpoch &&
                            lease_.ownerId == activeTxn_.ownerId &&
                            lease_.attachGen == activeTxn_.attachGen;
    if (!stillValid) {
      txnState_ = TxnState::AbortingDelivery;
      return SessionError::staleLease;
    }
    ++readsUsed_;
    txnState_ = TxnState::CommittedDelivery;
    return SessionError::ok;
  }

  SessionError completeCommittedDeliver(const TxnTicket &ticket)
  {
    if (!ownsTxnExactLocked(ticket) || txnState_ != TxnState::CommittedDelivery) {
      return SessionError::notOwner;
    }
    resetTxnLocked();
    return SessionError::ok;
  }

  SessionError completeAbortDeliver(const TxnTicket &ticket)
  {
    if (!ownsTxnExactLocked(ticket) ||
        (txnState_ != TxnState::Delivering && txnState_ != TxnState::AbortingDelivery)) {
      return SessionError::notOwner;
    }
    resetTxnLocked();
    return SessionError::ok;
  }

  SessionError abortRead(const TxnTicket &ticket)
  {
    if (!ownsTxnExactLocked(ticket) || txnState_ != TxnState::Active) {
      return SessionError::notOwner;
    }
    if (stageSubmitted_) return SessionError::busy;
    resetTxnLocked();
    return SessionError::ok;
  }

  // Holder-only release. External / non-holder / wrong-token / stale-epoch release fails
  // without modifying the active lease. If a delivery is currently copying, marks
  // deliveryRevoked_ so finishDeliver() deterministically aborts and wipes outFrames.
  SessionError release(const LeaseToken &lease, const OwnerProof &caller, bool ownerVerified)
  {
    if (!enabled_) return SessionError::disabled;
    if (!ownerVerified || !caller.wellFormed()) return SessionError::unverifiedOwner;
    if (!lease.valid() || !active_) return SessionError::staleLease;
    if (lease_.ownerId != caller.ownerId || lease_.attachGen != caller.attachGen) {
      return SessionError::notOwner;
    }
    if (lease_.leaseId != lease.leaseId || lease_.token != lease.token ||
        lease_.controllerEpoch != lease.controllerEpoch ||
        lease_.controllerEpoch != controllerEpoch_ ||
        lease_.ownerId != lease.ownerId || lease_.attachGen != lease.attachGen) {
      return SessionError::staleLease;
    }
    clearActiveLeaseLocked(RevokeReason::holderRelease);
    clearStageLocked();
    if (txnState_ == TxnState::Delivering) deliveryRevoked_ = true;
    return SessionError::ok;
  }

  // Immediate invalidation on suspend/hold, host reset, stop, or explicit revoke.
  // Advances controllerEpoch monotonically so revoked/expired leases can never resurrect.
  void revokeAll(RevokeReason reason)
  {
    bumpEpochLocked();
    clearActiveLeaseLocked(reason);
    descriptor_ = {};
    clearStageLocked();
    if (txnState_ == TxnState::Delivering) deliveryRevoked_ = true;
  }

  void onSuspend() { revokeAll(RevokeReason::suspend); }

  // Controller reset (hceStopped == true reflects confirmed HCE == 0 stop).
  // Always invalidates active lease and descriptors; NEVER clears quarantineLatched_.
  void onControllerReset(bool hceStopped)
  {
    (void)hceStopped;
    revokeAll(RevokeReason::controllerReset);
  }

  void onDriverStop()
  {
    controllerDown_ = true;
    revokeAll(RevokeReason::driverStop);
  }

  // Pending DMA / uncertain ownership: permanently latch-disable subsequent RPMB sessions.
  void onDmaQuarantine()
  {
    quarantineLatched_ = true;
    revokeAll(RevokeReason::dmaQuarantine);
  }

 private:
  bool matchesClaimExactLocked(const ClaimTicket &ticket) const
  {
    return claimInProgress_ && ticket.valid() &&
           activeClaim_.claimSeq == ticket.claimSeq &&
           activeClaim_.controllerEpoch == ticket.controllerEpoch &&
           activeClaim_.ownerId == ticket.ownerId &&
           activeClaim_.attachGen == ticket.attachGen;
  }

  bool matchesClaimCurrentLocked(const ClaimTicket &ticket) const
  {
    return matchesClaimExactLocked(ticket) && controllerEpoch_ == activeClaim_.controllerEpoch;
  }

  bool ownsTxnExactLocked(const TxnTicket &ticket) const
  {
    return txnState_ != TxnState::Idle && ticket.valid() &&
           activeTxn_.txnSeq == ticket.txnSeq &&
           activeTxn_.leaseId == ticket.leaseId &&
           activeTxn_.token == ticket.token &&
           activeTxn_.controllerEpoch == ticket.controllerEpoch &&
           activeTxn_.ownerId == ticket.ownerId &&
           activeTxn_.attachGen == ticket.attachGen;
  }

  bool matchesSubmitTokenLocked(const StageSubmitToken &tok) const
  {
    return stageSubmitted_ && tok.valid() &&
           stageSubmitToken_.submitSeq == tok.submitSeq &&
           stageSubmitToken_.parentSeq == tok.parentSeq &&
           stageSubmitToken_.slotIndex == tok.slotIndex &&
           stageSubmitToken_.op == tok.op &&
           stageSubmitToken_.ownerId == tok.ownerId &&
           stageSubmitToken_.attachGen == tok.attachGen &&
           stageSubmitToken_.controllerEpoch == tok.controllerEpoch;
  }

  SessionError checkActiveTxnLocked(const TxnTicket &ticket, bool controllerReady) const
  {
    if (!enabled_) return SessionError::disabled;
    if (quarantineLatched_) return SessionError::quarantined;
    if (controllerDown_ || !controllerReady) return SessionError::controllerUnavailable;
    if (!ownsTxnExactLocked(ticket) || txnState_ != TxnState::Active) {
      return SessionError::staleLease;
    }
    if (!active_ || lease_.leaseId != activeTxn_.leaseId || lease_.token != activeTxn_.token ||
        lease_.controllerEpoch != activeTxn_.controllerEpoch ||
        controllerEpoch_ != activeTxn_.controllerEpoch ||
        lease_.ownerId != activeTxn_.ownerId || lease_.attachGen != activeTxn_.attachGen ||
        !descriptor_.verified) {
      return SessionError::staleLease;
    }
    return SessionError::ok;
  }

  void clearBoundRangeLocked()
  {
    boundRangeValid_ = false;
    boundReqType_ = 0u;
    boundStartBlock_ = 0u;
    boundExpectedBlocks_ = 0u;
  }

  void clearStageLocked()
  {
    stageBound_ = false;
    stageSlot_ = kMaxTrackedSlots;
    stageOp_ = LowerOp::none;
    stageQueryIdn_ = 0u;
    stageQueryIndex_ = 0u;
    stageQueryBytes_ = 0u;
  }

  void clearStageSubmitLocked()
  {
    stageSubmitted_ = false;
    stageSubmitToken_ = {};
  }

  void resetTxnLocked()
  {
    txnState_ = TxnState::Idle;
    deliveryRevoked_ = false;
    activeTxn_ = {};
    clearBoundRangeLocked();
    clearStageLocked();
    clearStageSubmitLocked();
    spoCompleted_ = false;
    spiCompleted_ = false;
  }

  void bumpEpochLocked()
  {
    ++controllerEpoch_;
    if (controllerEpoch_ == 0u) controllerEpoch_ = 1u;
  }

  void clearActiveLeaseLocked(RevokeReason reason)
  {
    active_ = false;
    lease_ = {};
    readsUsed_ = 0u;
    lastRevokeReason_ = reason;
  }

  bool enabled_ = false;
  bool controllerDown_ = false;
  bool quarantineLatched_ = false;
  bool claimInProgress_ = false;
  TxnState txnState_ = TxnState::Idle;
  bool deliveryRevoked_ = false;
  bool active_ = false;
  uint64_t controllerEpoch_ = 1u;
  uint64_t nextLeaseId_ = 1u;
  uint64_t nextSeq_ = 1u;
  ClaimTicket activeClaim_ = {};
  TxnTicket activeTxn_ = {};
  bool stageBound_ = false;
  unsigned stageSlot_ = kMaxTrackedSlots;
  LowerOp stageOp_ = LowerOp::none;
  uint8_t stageQueryIdn_ = 0u;
  uint8_t stageQueryIndex_ = 0u;
  uint16_t stageQueryBytes_ = 0u;
  bool stageSubmitted_ = false;
  StageSubmitToken stageSubmitToken_ = {};
  bool boundRangeValid_ = false;
  uint16_t boundReqType_ = 0u;
  uint16_t boundStartBlock_ = 0u;
  uint16_t boundExpectedBlocks_ = 0u;
  bool spoCompleted_ = false;
  bool spiCompleted_ = false;
  uint32_t readsUsed_ = 0u;
  RevokeReason lastRevokeReason_ = RevokeReason::none;
  LeaseToken lease_ = {};
  DescriptorInfo descriptor_ = {};
};

// Production helper enforcing the exact revoke-synchronized delivery & failure-wipe contract
// without ever holding lockFn during copy or secureZero.
// Guarantees:
//   - Actual delivery length comes strictly from the bound transaction (requestedBlocks must
//     match boundExpectedBlocks_ and outCapBytes must fit bound bytes).
//   - When !ownsDelivery (unmatched/stale caller OR premature delivery while stageSubmitted_
//     is still in flight), outFrames is NEVER touched and active/in-flight state is NEVER reset;
//     only the caller-owned local output *outReceivedBlocks is zeroed so the caller observes 0.
//   - For a matched transaction with no in-flight submitted stage, failure wipe and zeroing
//     outReceivedBlocks complete BEFORE completeAbortDeliver() releases delivery ownership;
//     on success, storing boundBlocks into outReceivedBlocks completes BEFORE
//     completeCommittedDeliver() releases delivery ownership.
template <class LockFn, class UnlockFn, class ReadyFn, class CopyFn>
inline SessionError deliverSynchronized(SessionManager &session, const TxnTicket &ticket,
                                        uint8_t *outFrames, uint32_t outCapBytes,
                                        uint16_t requestedBlocks, uint16_t *outReceivedBlocks,
                                        LockFn &&lockFn, UnlockFn &&unlockFn,
                                        ReadyFn &&readyFn, CopyFn &&copyFn)
{
  if (outReceivedBlocks) *outReceivedBlocks = 0u;
  if (!outFrames || !outReceivedBlocks) return SessionError::invalidRange;

  uint16_t boundBlocks = 0u;
  bool ownsDelivery = false;
  lockFn();
  const SessionError beginErr = session.beginDeliver(ticket, requestedBlocks, outCapBytes,
                                                     readyFn(), &boundBlocks, &ownsDelivery);
  unlockFn();

  // Unmatched/stale caller or premature call while stageSubmitted_ is still in flight:
  // never touch outFrames or reset active/in-flight state; zero only the caller-owned
  // local output *outReceivedBlocks.
  if (!ownsDelivery) {
    *outReceivedBlocks = 0u;
    return beginErr;
  }

  if (beginErr != SessionError::ok) {
    secureZero(outFrames, outCapBytes);
    *outReceivedBlocks = 0u;
    lockFn();
    (void)session.completeAbortDeliver(ticket);
    unlockFn();
    return beginErr;
  }

  const uint32_t boundBytes = uint32_t(boundBlocks) * kFrameBytes;
  const bool copied = copyFn(outFrames, boundBytes);
  if (!copied) {
    secureZero(outFrames, outCapBytes);
    *outReceivedBlocks = 0u;
    lockFn();
    (void)session.completeAbortDeliver(ticket);
    unlockFn();
    return SessionError::controllerUnavailable;
  }

  lockFn();
  const SessionError commitErr = session.commitDeliver(ticket, readyFn());
  unlockFn();
  if (commitErr != SessionError::ok) {
    // Still in AbortingDelivery: wipe outFrames and publish 0 BEFORE releasing ownership.
    secureZero(outFrames, outCapBytes);
    *outReceivedBlocks = 0u;
    lockFn();
    (void)session.completeAbortDeliver(ticket);
    unlockFn();
    return commitErr;
  }

  // Still in CommittedDelivery: publish valid length BEFORE releasing delivery ownership.
  *outReceivedBlocks = boundBlocks;
  lockFn();
  (void)session.completeCommittedDeliver(ticket);
  unlockFn();
  return SessionError::ok;
}

}  // namespace ufs_rpmb

#endif  // DRIVERS_SOC_UFS_UFS_RPMB_SESSION_H
