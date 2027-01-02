// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <MesaWire.h>
#include "../PianoMesaQueue.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <new>

namespace {

using namespace mesawire;
using Queue = pianofp::PianoMesaQueue<32, 4096>;
using SmallQueue = pianofp::PianoMesaQueue<4, 64>;

static_assert(sizeof(BmHeader) == 8);
static_assert(sizeof(CmcmHeader) == 8);
static_assert(sizeof(McMessageHeader) == 0x28);
static_assert(sizeof(LockStateV1) == 6);
static_assert(sizeof(MatchEventV1) == 0x1d);
static_assert(sizeof(SensorInfoV1) == 0x0c);
static_assert(sizeof(CatacombHashV1) == 0x21);
static_assert(sizeof(CatacombStateV1) == 8);
static_assert(offsetof(CatacombStateV1, state) == 0x00);
static_assert(offsetof(CatacombStateV1, userId) == 0x04);
static_assert(kCatacombGroupStateEntrySize == 0x1cu);
static_assert(sizeof(CatacombGroupStateV1) == 28);
static_assert(sizeof(BioDeviceQueryV1) == 20);
static_assert(offsetof(BioDeviceQueryV1, type) == 0x00);
static_assert(offsetof(BioDeviceQueryV1, uuid) == 0x04);
static_assert(kBioDeviceInfoTransportSize == 16u);
static_assert(kBioDeviceInfoSerialSize == 64u);
static_assert(sizeof(BioDeviceInfoV1) == 83);
static_assert(offsetof(BioDeviceInfoV1, valid) == 0x00);
static_assert(offsetof(BioDeviceInfoV1, productId) == 0x01);
static_assert(offsetof(BioDeviceInfoV1, transport) == 0x03);
static_assert(offsetof(BioDeviceInfoV1, serialNumber) == 0x13);
static_assert(sizeof(ProtectedConfigV1) == 16);
static_assert(offsetof(ProtectedConfigV1, unlockEnabled) == 0x00);
static_assert(offsetof(ProtectedConfigV1, identificationEnabled) == 0x04);
static_assert(offsetof(ProtectedConfigV1, loginEnabled) == 0x08);
static_assert(offsetof(ProtectedConfigV1, applePayEnabled) == 0x0c);
static_assert(sizeof(ProtectedConfigPairV1) == 32);
static_assert(offsetof(ProtectedConfigPairV1, setConfig) == 0x00);
static_assert(offsetof(ProtectedConfigPairV1, effectiveConfig) == 0x10);
static_assert(sizeof(BioGroupV1) == 20);
static_assert(offsetof(BioGroupV1, groupType) == 0x00);
static_assert(offsetof(BioGroupV1, groupUuid) == 0x04);
static_assert(sizeof(IdentityV1) == 20);
static_assert(offsetof(IdentityV1, userId) == 0x00);
static_assert(offsetof(IdentityV1, uuid) == 0x04);
static_assert(sizeof(CatacombComponentV2) == 24);
static_assert(offsetof(CatacombComponentV2, userId) == 0x00);
static_assert(offsetof(CatacombComponentV2, group) == 0x04);
static_assert(sizeof(FreeIdentityCountReqV2) == 24);
static_assert(offsetof(FreeIdentityCountReqV2, userId) == 0x00);
static_assert(offsetof(FreeIdentityCountReqV2, group) == 0x04);
static_assert(offsetof(FreeIdentityCountReqV2, group) + offsetof(BioGroupV1, groupType) == 0x04);
static_assert(offsetof(FreeIdentityCountReqV2, group) + offsetof(BioGroupV1, groupUuid) == 0x08);
static_assert(sizeof(EnrollReqV1) == 0x30);
static_assert(sizeof(EnrollReqV2) == 0x44);
static_assert(offsetof(EnrollReqV2, group) == 0x30);
static_assert(sizeof(MatchCredSetBodyV1) == 0x3c);
static_assert(sizeof(MatchReqV1) == 0x44);
static_assert(sizeof(SetProtectedConfigReqV1) == 0x3c);
static_assert(sizeof(EnrollResultV1) == 0x14);
static_assert(sizeof(EnrollResultV2) == 0x28);
static_assert(offsetof(EnrollResultV2, group) == 0x14);
static_assert(sizeof(CatacombEntryV1) == 0x20);
static_assert(sizeof(CatacombBlobHeaderV1) == 0x50);
static_assert(offsetof(CatacombBlobHeaderV1, mac) == 0x30);
static_assert(sizeof(BioDeviceRecordV1) == 44);
static_assert(offsetof(BioDeviceRecordV1, type) == 0x00);
static_assert(offsetof(BioDeviceRecordV1, uuid) == 0x04);
static_assert(offsetof(BioDeviceRecordV1, groupType) == 0x14);
static_assert(offsetof(BioDeviceRecordV1, groupUuid) == 0x18);
static_assert(offsetof(BioDeviceRecordV1, flags) == 0x28);
static_assert(kBioDeviceTypeBuiltin == 1u);
static_assert(kBioDeviceGroupTypeBuiltin == 1u);
static_assert(kBioDeviceFlagRemovable == 0x01u);
static_assert(kBioDeviceFlagConnected == 0x02u);
static_assert(kBioDeviceFlagAuthorized == 0x04u);
static_assert(kBioDeviceFlagsBuiltin == 6u);
static_assert((kBioDeviceFlagsBuiltin & kBioDeviceFlagRemovable) == 0u);
static_assert((kBioDeviceFlagsBuiltin & kBioDeviceFlagConnected) != 0u);
static_assert((kBioDeviceFlagsBuiltin & kBioDeviceFlagAuthorized) != 0u);
static_assert(kNoCatacombAllUsers == 0xffffffffu);
static_assert(kLoggingCmdEnableBit == 0x0001u);
static_assert(kLoggingStateNonSepMask == 0x0002u);
static_assert(sizeof(SystemProtectedConfigV1) == 0x1c);
static_assert(sizeof(SystemProtectedConfigV2) == 0x24);
static_assert(offsetof(SystemProtectedConfigV2, opaqueV2Ext) == 0x1c);
static_assert(sizeof(SetSystemProtectedConfigV1) == 0x44);
static_assert(offsetof(SetSystemProtectedConfigV1, opaqueTail) == 0x1c);
static_assert(sizeof(SetSystemProtectedConfigV2) == 0x4c);
static_assert(offsetof(SetSystemProtectedConfigV2, opaqueTail) == 0x24);
static_assert(sizeof(AcmBiometryMatchedData) == 0x131);
static_assert(offsetof(AcmBiometryMatchedData, flags) == 0x00);
static_assert(offsetof(AcmBiometryMatchedData, identity) == 0x04);
static_assert(offsetof(AcmBiometryMatchedData, catacombUuid) == 0x14);
static_assert(offsetof(AcmBiometryMatchedData, dbHash) == 0x24);
static_assert(offsetof(AcmBiometryMatchedData, reserved) == 0x44);
static_assert(offsetof(AcmBiometryMatchedData, keybagUuid) == 0x48);
static_assert(offsetof(AcmBiometryMatchedData, trailing) == 0x58);
static_assert(kCmcmAllowedMask == 0x0040000008000002ULL);
static_assert(kMcInlineMaxPayload == 23u);
static_assert(kCmdGetCmdProtocolVersion == 0x01);
static_assert(kCmdBiometricCommandCount == 0x62);
static_assert(kMsgBioStatus == 0xe3ff8001u);
static_assert(kMsgReserved10 == 0xe3ff8010u);

bool containsBytes(const void *haystack, size_t haystackLen, const uint8_t *needle, size_t needleLen) {
    if (needleLen == 0 || haystackLen < needleLen) return false;
    const auto *h = static_cast<const uint8_t *>(haystack);
    for (size_t i = 0; i <= haystackLen - needleLen; ++i) {
        if (memcmp(h + i, needle, needleLen) == 0) return true;
    }
    return false;
}

void testRequestFraming() {
    // Verify unaligned LE helpers under UBSan.
    uint8_t unaligned[16] = {};
    put16(unaligned + 1, 0xbeefu);
    assert(get16(unaligned + 1) == 0xbeefu);
    put32(unaligned + 3, 0x12345678u);
    assert(get32(unaligned + 3) == 0x12345678u);
    put64(unaligned + 5, 0x0102030405060708ULL);
    assert(get64(unaligned + 5) == 0x0102030405060708ULL);

    ParsedRequest req;
    assert(!parseRequestHeader(nullptr, 8, req));
    uint8_t buf[64] = {};
    for (size_t len = 0; len < kRequestHeaderSize; ++len) {
        assert(!parseRequestHeader(buf, len, req));
    }

    // Valid BM headers with and without payload.
    uint8_t payload[5] = {0x11, 0x22, 0x33, 0x44, 0x55};
    size_t encoded = 0;
    assert(encodeBmRequest(buf, sizeof(buf), kCmdGetSensorInfo, 1, 0, nullptr, 0, encoded));
    assert(encoded == 8);
    assert(parseRequestHeader(buf, encoded, req));
    assert(req.kind == FrameKind::Bm && req.command == kCmdGetSensorInfo &&
           req.version == 1 && req.inValue == 0 && req.payloadOffset == 8 && req.payloadLength == 0);

    assert(encodeBmRequest(buf, sizeof(buf), kCmdEnrollMode, 2, 0x0042, payload, sizeof(payload), encoded));
    assert(encoded == 13);
    assert(parseRequestHeader(buf, encoded, req));
    assert(req.kind == FrameKind::Bm && req.command == kCmdEnrollMode &&
           req.version == 2 && req.inValue == 0x0042 && req.payloadLength == sizeof(payload));

    // Reject oversized BM frame, invalid opcodes, bad magic, short encode buffer,
    // and maxFrameSize below the 8-byte header (no unsigned underflow).
    assert(!parseRequestHeader(buf, encoded, req, 12));
    for (size_t cap : {size_t(0), size_t(1), size_t(7)}) {
        assert(!encodeBmRequest(buf, sizeof(buf), kCmdResetSensor, 1, 0, nullptr, 0, encoded, cap));
        assert(!encodeBmRequest(buf, sizeof(buf), kCmdMatchMode, 1, 0, payload, sizeof(payload), encoded, cap));
        assert(encoded == 0);
    }
    assert(encodeBmRequest(buf, sizeof(buf), kCmdResetSensor, 1, 0, nullptr, 0, encoded, 8));
    assert(encoded == 8);
    assert(!encodeBmRequest(buf, sizeof(buf), kCmdMatchMode, 1, 0, payload, 1, encoded, 8));
    assert(encodeBmRequest(buf, sizeof(buf), kCmdMatchMode, 1, 0, payload, sizeof(payload), encoded, SIZE_MAX));
    assert(encoded == 13);
    assert(!encodeBmRequest(buf, 7, kCmdResetSensor, 1, 0, nullptr, 0, encoded));
    assert(!encodeBmRequest(buf, sizeof(buf), 0x00, 1, 0, nullptr, 0, encoded));
    assert(!encodeBmRequest(buf, sizeof(buf), kCmdBiometricCommandCount, 1, 0, nullptr, 0, encoded));
    assert(!encodeBmRequest(buf, sizeof(buf), kCmdMatchMode, 1, 0, nullptr, 4, encoded));
    assert(!encodeBmRequest(buf, 10, kCmdMatchMode, 1, 0, payload, sizeof(payload), encoded));
    // Default kMaxRequestFrameSize boundary on parseRequestHeader.
    assert(encodeBmRequest(buf, sizeof(buf), kCmdResetSensor, 1, 0, nullptr, 0, encoded));
    assert(parseRequestHeader(buf, kMaxRequestFrameSize, req));
    assert(!parseRequestHeader(buf, kMaxRequestFrameSize + 1u, req));
    put16(buf + 2, 0x00);
    assert(!parseRequestHeader(buf, 8, req));
    put16(buf + 2, kCmdBiometricCommandCount);
    assert(!parseRequestHeader(buf, 8, req));
    put16(buf, 0x424d); // Wrong endianness.
    put16(buf + 2, kCmdResetSensor);
    assert(!parseRequestHeader(buf, 8, req));

    // Valid CMCM opcodes with uninitialized / dirty bytes at +6/+7.
    const struct {
        uint8_t legacy;
        uint16_t mapped;
        uint16_t dirty;
    } allowed[] = {
        {0x01, kCmdResetSensor, 0xdead},
        {0x1b, kCmdGetProvisioningState, 0xffff},
        {0x36, kCmdGetModuleSerialNumber, 0xa55a},
    };
    for (const auto &entry : allowed) {
        assert(encodeCmcmRequest(buf, sizeof(buf), entry.legacy, 0, entry.dirty));
        assert(parseRequestHeader(buf, kRequestHeaderSize, req));
        assert(req.kind == FrameKind::Cmcm && req.command == entry.mapped &&
               req.version == 1 && req.inValue == 0 && req.payloadLength == 0);
        // Oversized CMCM request must be rejected.
        assert(!parseRequestHeader(buf, kRequestHeaderSize + 1, req));
    }

    // Every legacyCmd outside {0x01, 0x1b, 0x36} must be rejected.
    for (unsigned cmd = 0; cmd <= 0xffu; ++cmd) {
        const bool ok = cmd == 0x01 || cmd == 0x1b || cmd == 0x36;
        assert(isAllowedCmcmCmd(uint8_t(cmd)) == ok);
        put32(buf, kCmcmMagic);
        buf[4] = uint8_t(cmd);
        buf[5] = 0;
        put16(buf + 6, 0xbeef);
        assert(parseRequestHeader(buf, kRequestHeaderSize, req) == ok);
        assert(encodeCmcmRequest(buf, sizeof(buf), uint8_t(cmd), 0, 0) == ok);
    }
}

void testInlineVsTicketedEnvelope() {
    static_assert(isInlineMessage(0));
    static_assert(isInlineMessage(6));
    static_assert(isInlineMessage(23));
    static_assert(!isInlineMessage(24));
    static_assert(!isInlineMessage(29));
    static_assert(requiresTicket(24));
    static_assert(requiresTicket(29));

    uint8_t payload[32] = {};
    for (size_t i = 0; i < sizeof(payload); ++i) payload[i] = uint8_t(0x30 + i);
    uint8_t frame[80] = {};
    size_t outLen = 0;
    McMessageHeader hdr = {};
    size_t inlineLen = 0;

    // 0-byte inline notice.
    assert(encodeMcMessage(frame, sizeof(frame), 0, kMsgServiceReady, 1, 100, 0, nullptr, 0, outLen));
    assert(outLen == 0x28);
    assert(parseMcMessageHeader(frame, outLen, hdr, inlineLen));
    assert(hdr.ticket == 0 && hdr.type == kMsgServiceReady && hdr.dataLength == 0 && inlineLen == 0);

    // 23-byte inline boundary (0x28 + 23 == 0x3f).
    assert(encodeMcMessage(frame, sizeof(frame), 0, kMsgLockState, 1, 200, 7, payload, 23, outLen));
    assert(outLen == 0x3f);
    assert(parseMcMessageHeader(frame, outLen, hdr, inlineLen));
    assert(hdr.ticket == 0 && hdr.dataLength == 23 && inlineLen == 23);
    assert(memcmp(frame + kMcMessageHeaderSize, payload, 23) == 0);
    // Reject ticketed header for <= 23 B, truncated inline payload, and trailing bytes.
    assert(!encodeMcMessage(frame, sizeof(frame), 99, kMsgLockState, 1, 200, 7, payload, 23, outLen));
    assert(!parseMcMessageHeader(frame, outLen - 1, hdr, inlineLen));
    assert(!parseMcMessageHeader(frame, outLen + 1, hdr, inlineLen));

    // 24-byte and 29-byte ticketed envelopes (0x28 + 24 == 0x40 > 0x3f).
    for (size_t len : {size_t(24), size_t(29)}) {
        assert(!encodeMcMessage(frame, sizeof(frame), 0, kMsgMatchEvent, 1, 300, 0, payload, len, outLen));
        assert(encodeMcMessage(frame, sizeof(frame), 42, kMsgMatchEvent, 1, 300, 0, nullptr, len, outLen));
        assert(outLen == kMcMessageHeaderSize);
        assert(parseMcMessageHeader(frame, outLen, hdr, inlineLen));
        assert(hdr.ticket == 42 && hdr.type == kMsgMatchEvent && hdr.dataLength == len && inlineLen == 0);
        assert(!parseMcMessageHeader(frame, outLen + 1, hdr, inlineLen));
    }

    // Invalid message IDs, short outCap, inline missing payload, and parse bounds.
    assert(!encodeMcMessage(frame, 0x27, 0, kMsgServiceReady, 1, 0, 0, nullptr, 0, outLen));
    assert(!encodeMcMessage(frame, 0x3e, 0, kMsgLockState, 1, 0, 0, payload, 23, outLen));
    assert(!encodeMcMessage(frame, sizeof(frame), 0, 0xe3ff8000u, 1, 0, 0, nullptr, 0, outLen));
    assert(!encodeMcMessage(frame, sizeof(frame), 0, 0xe3ff8011u, 1, 0, 0, nullptr, 0, outLen));
    assert(!encodeMcMessage(frame, sizeof(frame), 0, kMsgLockState, 1, 0, 0, nullptr, 6, outLen));
    assert(!parseMcMessageHeader(nullptr, kMcMessageHeaderSize, hdr, inlineLen));
    assert(!parseMcMessageHeader(frame, kMcMessageHeaderSize - 1u, hdr, inlineLen));
    put64(frame, 1);
    put32(frame + 0x08, kMsgLockState);
    put64(frame + 0x20, 23);
    assert(!parseMcMessageHeader(frame, kMcMessageHeaderSize, hdr, inlineLen));
    put64(frame, 0);
    put64(frame + 0x20, 24);
    assert(!parseMcMessageHeader(frame, kMcMessageHeaderSize, hdr, inlineLen));
    put64(frame + 0x20, 0x100000000ULL);
    assert(!parseMcMessageHeader(frame, kMcMessageHeaderSize, hdr, inlineLen));
    put64(frame + 0x20, UINT64_MAX);
    assert(!parseMcMessageHeader(frame, kMcMessageHeaderSize, hdr, inlineLen));
}

void testMatchResultAndSysProtTranslation() {
    for (uint32_t count : {0u, 1u, 5u}) {
        const size_t v2Len = kMatchResultV2BaseSize + size_t(count) * kMatchResultEntrySize;
        const size_t v1Len = kMatchResultV1BaseSize + size_t(count) * kMatchResultEntrySize;
        std::unique_ptr<uint8_t[]> v2(new uint8_t[v2Len]);
        std::unique_ptr<uint8_t[]> v1(new uint8_t[v1Len]);
        std::unique_ptr<uint8_t[]> inplace(new uint8_t[v2Len]);
        for (size_t i = 0; i < v2Len; ++i) v2[i] = uint8_t((i * 17u + 3u) & 0xffu);
        // Mark the 0x18-byte gap distinctly.
        memset(v2.get() + kMatchResultPrefixSize, 0xee, kMatchResultGapSize);
        put32(v2.get() + kMatchResultCountOffsetV2, count);
        for (uint32_t i = 0; i < count; ++i) {
            put32(v2.get() + kMatchResultV2BaseSize + i * 4u, 0x1000u + i);
        }

        size_t outLen = 0;
        assert(translateMatchResultV2ToV1(v2.get(), v2Len, v1.get(), v1Len, outLen));
        assert(outLen == v1Len);
        assert(memcmp(v1.get(), v2.get(), kMatchResultPrefixSize) == 0);
        assert(memcmp(v1.get() + kMatchResultPrefixSize, v2.get() + kMatchResultTailOffsetV2,
                      kMatchResultBodySize + size_t(count) * 4u) == 0);
        assert(get32(v1.get() + kMatchResultCountOffsetV1) == count);
        for (uint32_t i = 0; i < count; ++i) {
            assert(get32(v1.get() + kMatchResultV1BaseSize + i * 4u) == 0x1000u + i);
        }

        // In-place translation rejects v1Cap < v2Len without modifying buffer or writing past v1Cap.
        std::unique_ptr<uint8_t[]> unchanged(new uint8_t[v2Len]);
        memcpy(inplace.get(), v2.get(), v2Len);
        memcpy(unchanged.get(), v2.get(), v2Len);
        assert(!translateMatchResultV2ToV1(inplace.get(), v2Len, inplace.get(), v1Len, outLen));
        assert(outLen == 0 && memcmp(inplace.get(), unchanged.get(), v2Len) == 0);
        assert(!translateMatchResultV2ToV1(inplace.get(), v2Len, inplace.get(), v2Len - 1u, outLen));
        assert(outLen == 0 && memcmp(inplace.get(), unchanged.get(), v2Len) == 0);

        // In-place translation with full v2Len capacity succeeds and wipes the trailing 0x18 bytes.
        assert(translateMatchResultV2ToV1(inplace.get(), v2Len, inplace.get(), v2Len, outLen));
        assert(outLen == v1Len);
        assert(memcmp(inplace.get(), v1.get(), v1Len) == 0);
        for (size_t i = v1Len; i < v2Len; ++i) assert(inplace[i] == 0);

        // Short destination buffer fails cleanly.
        assert(!translateMatchResultV2ToV1(v2.get(), v2Len, v1.get(), v1Len - 1, outLen));
    }

    // Bounds & malformed count rejections.
    uint8_t big[kMatchResultV2BaseSize + 16] = {};
    uint8_t dst[kMatchResultV2BaseSize + 16] = {};
    size_t outLen = 0;
    assert(!translateMatchResultV2ToV1(nullptr, kMatchResultV2BaseSize, dst, sizeof(dst), outLen));
    assert(!translateMatchResultV2ToV1(big, kMatchResultV2BaseSize - 1, dst, sizeof(dst), outLen));
    put32(big + kMatchResultCountOffsetV2, 1);
    assert(!translateMatchResultV2ToV1(big, kMatchResultV2BaseSize, dst, sizeof(dst), outLen));
    assert(!translateMatchResultV2ToV1(big, kMatchResultV2BaseSize + 3, dst, sizeof(dst), outLen));
    assert(!translateMatchResultV2ToV1(big, kMatchResultV2BaseSize + 8, dst, sizeof(dst), outLen));
    put32(big + kMatchResultCountOffsetV2, 0xffffffffu);
    assert(!translateMatchResultV2ToV1(big, sizeof(big), dst, sizeof(dst), outLen));
    put32(big + kMatchResultCountOffsetV2, 0);
    assert(!translateMatchResultV2ToV1(big, kMatchResultV2BaseSize, big + 1, kMatchResultV1BaseSize, outLen));
    assert(!translateMatchResultV2ToV1(big + 1, kMatchResultV2BaseSize, big, kMatchResultV1BaseSize, outLen));

    // SetSystemProtectedConfigV1 (68 B) -> V2 (76 B) expands 8 x 0xff at +0x1c.
    uint8_t cfgV1[sizeof(SetSystemProtectedConfigV1)] = {};
    uint8_t cfgV2[sizeof(SetSystemProtectedConfigV2)] = {};
    uint8_t cfgInplace[sizeof(SetSystemProtectedConfigV2)] = {};
    for (size_t i = 0; i < sizeof(cfgV1); ++i) cfgV1[i] = uint8_t(i + 1);
    assert(expandSetSystemProtectedConfigV1ToV2(cfgV1, sizeof(cfgV1), cfgV2, sizeof(cfgV2), outLen));
    assert(outLen == 0x4c);
    assert(memcmp(cfgV2, cfgV1, 0x1c) == 0);
    for (size_t i = 0x1c; i < 0x24; ++i) assert(cfgV2[i] == 0xff);
    assert(memcmp(cfgV2 + 0x24, cfgV1 + 0x1c, kSetSysProtCfgTailSize) == 0);
    memcpy(cfgInplace, cfgV1, sizeof(cfgV1));
    assert(expandSetSystemProtectedConfigV1ToV2(cfgInplace, sizeof(cfgV1), cfgInplace, sizeof(cfgInplace), outLen));
    assert(memcmp(cfgInplace, cfgV2, sizeof(cfgV2)) == 0);
    assert(!expandSetSystemProtectedConfigV1ToV2(cfgV1, sizeof(cfgV1) - 1, cfgV2, sizeof(cfgV2), outLen));
    assert(!expandSetSystemProtectedConfigV1ToV2(cfgV1, sizeof(cfgV1), cfgV2, sizeof(cfgV2) - 1, outLen));
    assert(!expandSetSystemProtectedConfigV1ToV2(cfgInplace, sizeof(cfgV1), cfgInplace + 1, sizeof(cfgV2) - 1, outLen));
}

void makeSecret(uint8_t *out, size_t len, uint8_t tag) {
    assert(len >= 24);
    for (size_t i = 0; i < len; ++i) out[i] = uint8_t(0x90 ^ tag ^ (i * 13u + 7u));
}

void testMesaQueue() {
    auto q = std::make_unique<Queue>(Queue::OverflowPolicy::RejectNew);
    McMessageHeader hdr = {};
    uint8_t secretA[29] = {};
    uint8_t secretB[24] = {};
    uint8_t secretC[32] = {};
    uint8_t out[4096] = {};
    makeSecret(secretA, sizeof(secretA), 0x11);
    makeSecret(secretB, sizeof(secretB), 0x22);
    makeSecret(secretC, sizeof(secretC), 0x33);

    // Reject inline-sized (0 B, 23 B), null payload, invalid message code, oversized.
    assert(!q->push(kMsgMatchEvent, 1, 10, 0, secretA, 0, hdr));
    assert(!q->push(kMsgMatchEvent, 1, 10, 0, secretA, 23, hdr));
    assert(!q->push(kMsgMatchEvent, 1, 10, 0, nullptr, 29, hdr));
    assert(!q->push(0xe3ff8000u, 1, 10, 0, secretA, 29, hdr));
    assert(!q->push(kMsgMatchEvent, 1, 10, 0, out, 4097, hdr));
    assert(q->empty());

    // Enqueue 24 B, 29 B, and 32 B; verify monotonic nonzero tickets.
    McMessageHeader hA = {}, hB = {}, hC = {};
    assert(q->push(kMsgMatchEvent, 1, 100, 1, secretA, sizeof(secretA), hA));
    assert(q->push(kMsgMatchEvent, 1, 200, 2, secretB, sizeof(secretB), hB));
    assert(q->push(kMsgMatchResult, 2, 300, 3, secretC, sizeof(secretC), hC));
    assert(hA.ticket == 1 && hB.ticket == 2 && hC.ticket == 3 && q->count() == 3);
    assert(containsBytes(q.get(), sizeof(*q), secretA, sizeof(secretA)));
    assert(containsBytes(q.get(), sizeof(*q), secretB, sizeof(secretB)));
    assert(containsBytes(q.get(), sizeof(*q), secretC, sizeof(secretC)));

    // Pull with short buffer keeps slot intact; pull middle (B) wipes B while keeping FIFO A -> C.
    size_t outLen = 0;
    assert(!q->pull(hB.ticket, out, sizeof(secretB) - 1, outLen));
    assert(outLen == sizeof(secretB) && q->count() == 3);
    assert(q->pull(hB.ticket, out, sizeof(out), outLen));
    assert(outLen == sizeof(secretB) && memcmp(out, secretB, sizeof(secretB)) == 0);
    assert(!containsBytes(q.get(), sizeof(*q), secretB, sizeof(secretB)));
    // Duplicate and missing ticket pulls fail.
    assert(!q->pull(hB.ticket, out, sizeof(out), outLen));
    assert(!q->pull(0, out, sizeof(out), outLen));
    assert(!q->pull(999, out, sizeof(out), outLen));

    // Dequeue returns A then C in FIFO order and wipes each.
    uint64_t tid = 0;
    assert(q->pop(out, sizeof(out), outLen, &tid));
    assert(tid == hA.ticket && outLen == sizeof(secretA) && memcmp(out, secretA, sizeof(secretA)) == 0);
    assert(!containsBytes(q.get(), sizeof(*q), secretA, sizeof(secretA)));
    assert(q->pop(out, sizeof(out), outLen, &tid));
    assert(tid == hC.ticket && outLen == sizeof(secretC) && memcmp(out, secretC, sizeof(secretC)) == 0);
    assert(!containsBytes(q.get(), sizeof(*q), secretC, sizeof(secretC)));
    assert(q->empty() && !q->pop(out, sizeof(out), outLen, &tid));

    // Full-queue backpressure (RejectNew) at cap = 32.
    q->cancel();
    uint8_t item[24] = {};
    for (size_t i = 0; i < 32; ++i) {
        makeSecret(item, sizeof(item), uint8_t(i + 1));
        assert(q->push(kMsgMatchEvent, 1, 1000 + i, i, item, sizeof(item), hdr));
    }
    assert(q->full() && !q->push(kMsgMatchEvent, 1, 2000, 99, item, sizeof(item), hdr));
    assert(q->dropped() == 1 && q->count() == 32);

    // Cancel wipes every remaining payload and keeps ticket IDs monotonic.
    uint8_t lastItem[24] = {};
    makeSecret(lastItem, sizeof(lastItem), 32);
    assert(containsBytes(q.get(), sizeof(*q), lastItem, sizeof(lastItem)));
    const uint64_t preCancelTicket = hdr.ticket;
    q->cancel();
    assert(q->empty() && !containsBytes(q.get(), sizeof(*q), lastItem, sizeof(lastItem)));
    assert(!q->pull(preCancelTicket, out, sizeof(out), outLen));
    assert(q->push(kMsgMatchEvent, 1, 3000, 0, secretA, sizeof(secretA), hdr));
    assert(hdr.ticket > preCancelTicket);

    // Expiry wipes stale entries and preserves newer entries; pull auto-expires with ttlNs > 0.
    q->cancel();
    assert(q->push(kMsgMatchEvent, 1, 100, 0, secretA, sizeof(secretA), hA));
    assert(q->push(kMsgMatchEvent, 1, 500, 0, secretB, sizeof(secretB), hB));
    assert(q->expire(50, 1000) == 0 && q->count() == 2); // No underflow when nowNs < timestampNs.
    assert(q->expire(400, 300) == 1 && q->count() == 1 && q->expired() == 1);
    assert(!containsBytes(q.get(), sizeof(*q), secretA, sizeof(secretA)));
    assert(!q->pull(hA.ticket, out, sizeof(out), outLen));
    assert(containsBytes(q.get(), sizeof(*q), secretB, sizeof(secretB)));
    assert(!q->pull(hB.ticket, out, sizeof(out), outLen, 800, 300));
    assert(q->empty() && q->expired() == 2);
    assert(!containsBytes(q.get(), sizeof(*q), secretB, sizeof(secretB)));

    // DropOldest overflow policy wipes oldest slot on eviction.
    auto ring = std::make_unique<Queue>(Queue::OverflowPolicy::DropOldest);
    uint8_t first[24] = {};
    makeSecret(first, sizeof(first), 0x77);
    assert(ring->push(kMsgMatchEvent, 1, 1, 0, first, sizeof(first), hA));
    for (size_t i = 1; i < 32; ++i) {
        makeSecret(item, sizeof(item), uint8_t(0x80 + i));
        assert(ring->push(kMsgMatchEvent, 1, 1 + i, 0, item, sizeof(item), hdr));
    }
    assert(ring->full() && containsBytes(ring.get(), sizeof(*ring), first, sizeof(first)));
    assert(ring->push(kMsgMatchEvent, 1, 99, 0, secretC, sizeof(secretC), hC));
    assert(ring->count() == 32 && ring->dropped() == 1);
    assert(!containsBytes(ring.get(), sizeof(*ring), first, sizeof(first)));
    assert(!ring->pull(hA.ticket, out, sizeof(out), outLen));
    assert(ring->pop(out, sizeof(out), outLen, &tid) && tid == hA.ticket + 1u);
    assert(ring->pull(hC.ticket, out, sizeof(out), outLen) && memcmp(out, secretC, sizeof(secretC)) == 0);

    // Monotonic ticket ID wrap skips 0 (inline sentinel) and keeps IDs nonzero.
    SmallQueue wrap(SmallQueue::OverflowPolicy::RejectNew, UINT64_MAX);
    assert(wrap.push(kMsgMatchEvent, 1, 1, 0, secretA, 24, hA));
    assert(wrap.push(kMsgMatchEvent, 1, 2, 0, secretB, 24, hB));
    assert(wrap.push(kMsgMatchEvent, 1, 3, 0, secretC, 24, hC));
    assert(hA.ticket == UINT64_MAX && hB.ticket == 1 && hC.ticket == 2);
    assert(wrap.pop(out, sizeof(out), outLen, &tid) && tid == UINT64_MAX);
    assert(wrap.pull(1, out, sizeof(out), outLen) && outLen == 24);
    assert(wrap.pull(2, out, sizeof(out), outLen) && outLen == 24);
    assert(wrap.empty());

    // Wrapped-ring expire() across index Capacity-1 -> 0 wipes stale slot and keeps newer order.
    SmallQueue ringWrap(SmallQueue::OverflowPolicy::RejectNew);
    assert(ringWrap.push(kMsgMatchEvent, 1, 10, 0, secretA, 24, hA));
    assert(ringWrap.push(kMsgMatchEvent, 1, 20, 0, secretB, 24, hB));
    assert(ringWrap.push(kMsgMatchEvent, 1, 30, 0, secretC, 24, hC));
    assert(ringWrap.pop(out, sizeof(out), outLen, &tid) && tid == hA.ticket);
    assert(ringWrap.pop(out, sizeof(out), outLen, &tid) && tid == hB.ticket);
    assert(ringWrap.push(kMsgMatchEvent, 1, 40, 0, secretA, 24, hA));
    assert(ringWrap.push(kMsgMatchEvent, 1, 50, 0, secretB, 24, hB));
    assert(ringWrap.push(kMsgMatchEvent, 1, 60, 0, secretC, 24, hC));
    assert(ringWrap.full() && ringWrap.expire(50, 10) == 2 && ringWrap.count() == 2);
    assert(!containsBytes(&ringWrap, sizeof(ringWrap), secretA, 24));
    assert(ringWrap.pop(out, sizeof(out), outLen, &tid) && tid == hB.ticket);
    assert(ringWrap.pop(out, sizeof(out), outLen, &tid) && tid == hC.ticket);
    assert(ringWrap.empty());

    // Passing initialTicket = 0 must normalize to 1.
    SmallQueue zeroSeed(SmallQueue::OverflowPolicy::RejectNew, 0);
    assert(zeroSeed.push(kMsgMatchEvent, 1, 1, 0, secretA, 24, hA) && hA.ticket == 1);

    // Destructor must wipe payload bytes.
    alignas(SmallQueue) uint8_t storage[sizeof(SmallQueue)] = {};
    auto *placed = new (storage) SmallQueue(SmallQueue::OverflowPolicy::RejectNew);
    assert(placed->push(kMsgMatchEvent, 1, 1, 0, secretA, 24, hA));
    assert(containsBytes(storage, sizeof(storage), secretA, 24));
    placed->~SmallQueue();
    assert(!containsBytes(storage, sizeof(storage), secretA, 24));
}

} // namespace

int main() {
    testRequestFraming();
    testInlineVsTicketedEnvelope();
    testMatchResultAndSysProtTranslation();
    testMesaQueue();
    puts("MesaWire framing, translation, and PianoMesaQueue checks: PASS");
}
