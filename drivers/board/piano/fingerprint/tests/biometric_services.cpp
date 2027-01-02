// SPDX-License-Identifier: BSD-2-Clause-Patent
#define PIANO_BIOMETRIC_LOGIC_ONLY 1
#include "../PianoBiometricSensor.h"
#include "../PianoBiometricServices.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <memory>

namespace {

using namespace mesawire;
using namespace pianofp::biometric;
using namespace pianofp::sensor;

constexpr uint8_t kCanary = 0xa7u;
constexpr uint64_t kBaseNs = 1000000000ULL;

void fillCanary(uint8_t *buf, size_t len) {
    memset(buf, kCanary, len);
}

void assertTailClean(const uint8_t *buf, size_t offset, size_t total) {
    for (size_t i = offset; i < total; ++i) assert(buf[i] == kCanary);
}

void testSensorLogic() {
    bool enabled = true;
    assert(evaluateReportStatusUpdate(false, false, true, true, 1, true, true, true, false, 0, enabled) ==
           PropertyStatus::Offline);
    assert(evaluateReportStatusUpdate(true, true, true, true, 1, true, true, true, false, 0, enabled) ==
           PropertyStatus::Offline);
    assert(evaluateReportStatusUpdate(true, false, false, true, 1, true, true, true, false, 0, enabled) ==
           PropertyStatus::NotPermitted);
    assert(evaluateReportStatusUpdate(true, false, true, false, 0, false, true, true, false, 0, enabled) ==
           PropertyStatus::Unsupported);
    assert(evaluateReportStatusUpdate(true, false, true, true, 2, true, true, true, false, 0, enabled) ==
           PropertyStatus::Unsupported);
    assert(evaluateReportStatusUpdate(true, false, true, true, 1, false, true, true, false, 0, enabled) ==
           PropertyStatus::Unsupported);
    assert(evaluateReportStatusUpdate(true, false, true, true, 1, true, false, false, false, 0, enabled) ==
           PropertyStatus::BadArgument);
    assert(evaluateReportStatusUpdate(true, false, true, true, 1, true, false, false, true, 2, enabled) ==
           PropertyStatus::BadArgument);
    assert(evaluateReportStatusUpdate(true, false, true, true, 1, true, true, true, false, 0, enabled) ==
           PropertyStatus::Ok && enabled);
    assert(evaluateReportStatusUpdate(true, false, true, true, 1, true, true, false, false, 0, enabled) ==
           PropertyStatus::Ok && !enabled);
    assert(evaluateReportStatusUpdate(true, false, true, true, 1, true, false, false, true, 1, enabled) ==
           PropertyStatus::Ok && enabled);
    assert(evaluateReportStatusUpdate(true, false, true, true, 1, true, false, false, true, 0, enabled) ==
           PropertyStatus::Ok && !enabled);
    assert(memcmp(kSensorId, "V3\0\0", 4) == 0);
}

void testDisabledInert() {
    State state;
    state.initDefaults();
    state.provisioningState = 1;
    std::unique_ptr<Queue> queue(new Queue(Queue::OverflowPolicy::RejectNew, 1));
    DryRunLogger logger;

    uint8_t inBuf[16] = {};
    uint8_t outBuf[64] = {};
    fillCanary(outBuf, sizeof(outBuf));
    size_t inLen = 0;

    // CMCM and BM both stay completely inert when nativeEnabled is false.
    assert(encodeCmcmRequest(inBuf, sizeof(inBuf), kCmcmGetProvisioningState, 0, 0xbeef));
    auto res = dispatchRequest(false, false, inBuf, 8, 8, outBuf, sizeof(outBuf),
                               kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Offline && res.outLen == 0 && !res.emitNotify && !res.dryRunLogged);
    assertTailClean(outBuf, 0, sizeof(outBuf));

    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdEnrollMode, 1, 0, nullptr, 0, inLen));
    res = dispatchRequest(false, true, inBuf, inLen, inLen, outBuf, sizeof(outBuf),
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Offline && res.outLen == 0 && !res.emitNotify && !res.dryRunLogged);
    assert(logger.logged() == 0 && logger.suppressed() == 0);
    assertTailClean(outBuf, 0, sizeof(outBuf));

    DryRunEntry entry;
    assert(!logger.record(false, kCmdEnrollMode, 1, 0, 48, 0, entry));
    assert(!logger.hasSeen(kCmdEnrollMode));
}

void testCmcmAndEntitlements() {
    State state;
    state.initDefaults();
    std::unique_ptr<Queue> queue(new Queue(Queue::OverflowPolicy::RejectNew, 1));
    DryRunLogger logger;

    uint8_t inBuf[32] = {};
    uint8_t outBuf[160] = {};

    // CMCM 0x01, 0x1b, 0x36 succeed without com.apple.private.applemesa.allow,
    // ignoring dirty bytes +6/+7.
    assert(encodeCmcmRequest(inBuf, sizeof(inBuf), kCmcmResetSensor, 0x55, 0xdead));
    fillCanary(outBuf, sizeof(outBuf));
    auto res = dispatchRequest(true, false, inBuf, 8, 8, nullptr, 0,
                               kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Ok && res.outLen == 0 && !res.emitNotify && !res.dryRunLogged);

    state.provisioningState = 0x11223344u;
    assert(encodeCmcmRequest(inBuf, sizeof(inBuf), kCmcmGetProvisioningState, 0x99, 0xffff));
    for (size_t cap = 0; cap < 4; ++cap) {
        fillCanary(outBuf, sizeof(outBuf));
        res = dispatchRequest(true, false, inBuf, 8, 8, outBuf, cap,
                              kBaseNs, state, queue.get(), logger);
        assert(res.status == Status::NoSpace && res.outLen == 0);
        assertTailClean(outBuf, 0, sizeof(outBuf));
    }
    fillCanary(outBuf, sizeof(outBuf));
    res = dispatchRequest(true, false, inBuf, 8, 8, outBuf, 4,
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Ok && res.outLen == 4 && get32(outBuf) == 0x11223344u);
    assertTailClean(outBuf, 4, sizeof(outBuf));

    assert(encodeCmcmRequest(inBuf, sizeof(inBuf), kCmcmGetModuleSerialNumber, 0x12, 0xa55a));
    for (size_t cap = 0; cap < kModuleSerialLen; ++cap) {
        fillCanary(outBuf, sizeof(outBuf));
        res = dispatchRequest(true, false, inBuf, 8, 8, outBuf, cap,
                              kBaseNs, state, queue.get(), logger);
        assert(res.status == Status::NoSpace && res.outLen == 0);
        assertTailClean(outBuf, 0, sizeof(outBuf));
    }
    fillCanary(outBuf, sizeof(outBuf));
    res = dispatchRequest(true, false, inBuf, 8, 8, outBuf, sizeof(outBuf),
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Ok && res.outLen == kModuleSerialLen);
    assert(memcmp(outBuf, kModuleSerial, kModuleSerialLen) == 0);
    assertTailClean(outBuf, kModuleSerialLen, sizeof(outBuf));

    // Oversized CMCM request rejected with BadArgument.
    assert(encodeCmcmRequest(inBuf, sizeof(inBuf), kCmcmGetProvisioningState, 0, 0));
    res = dispatchRequest(true, false, inBuf, 9, 9, outBuf, sizeof(outBuf),
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::BadArgument && res.outLen == 0);

    // Every CMCM command outside {0x01, 0x1b, 0x36} is rejected with NotPermitted.
    for (unsigned cmd = 0; cmd <= 0xffu; ++cmd) {
        if (cmd == kCmcmResetSensor || cmd == kCmcmGetProvisioningState ||
            cmd == kCmcmGetModuleSerialNumber) {
            continue;
        }
        put32(inBuf, kCmcmMagic);
        inBuf[4] = uint8_t(cmd);
        inBuf[5] = 0;
        put16(inBuf + 6, 0xbeef);
        for (bool entitled : {false, true}) {
            res = dispatchRequest(true, entitled, inBuf, 8, 8, outBuf, sizeof(outBuf),
                                  kBaseNs, state, queue.get(), logger);
            assert(res.status == Status::NotPermitted && res.outLen == 0 && !res.dryRunLogged);
        }
    }

    // Every BM command (including ones matching the CMCM subset and unimplemented
    // opcodes) is rejected without applemesa.allow, with zero log pollution.
    const uint16_t gatedCmds[] = {
        kCmdGetCmdProtocolVersion, kCmdResetSensor, kCmdEnrollMode,
        kCmdRequestMaxIdentityCount, kCmdGetProvisioningState,
        kCmdGetSensorCalibrationStatus, kCmdGetModuleSerialNumber,
        kCmdGetSKSLockState, kCmdGetBiometrickitdInfo, kCmdRequestMessageData,
        kCmdGetEnabledForUnlock, kCmdGetSensorInfo, kCmdGetLastMatchEvent,
        kCmdGetBioDeviceList, kCmdIsSensorReady, kCmdGetProtectedConfig,
    };
    for (uint16_t cmd : gatedCmds) {
        uint8_t payload[8] = {};
        size_t inLen = 0;
        assert(encodeBmRequest(inBuf, sizeof(inBuf), cmd, 1, 0, payload, sizeof(payload), inLen));
        fillCanary(outBuf, sizeof(outBuf));
        res = dispatchRequest(true, false, inBuf, inLen, inLen, outBuf, sizeof(outBuf),
                              kBaseNs, state, queue.get(), logger);
        assert(res.status == Status::NotPermitted && res.outLen == 0 &&
               !res.emitNotify && !res.dryRunLogged);
        assertTailClean(outBuf, 0, sizeof(outBuf));
    }
    // Unentitled caller cannot even probe invalid BM opcodes.
    put16(inBuf, kBmMagic);
    put16(inBuf + 2, 0x00u);
    res = dispatchRequest(true, false, inBuf, 8, 8, outBuf, sizeof(outBuf),
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::NotPermitted);
    assert(logger.logged() == 0 && logger.suppressed() == 0);
}

void testBmReadOnlyCommands() {
    State state;
    state.initDefaults();
    std::unique_ptr<Queue> queue(new Queue(Queue::OverflowPolicy::RejectNew, 1));
    DryRunLogger logger;

    uint8_t inBuf[32] = {};
    uint8_t outBuf[160] = {};
    uint8_t payload[16] = {};
    size_t inLen = 0;

    // 0x01 GetCmdProtocolVersion: clamp activeProtoVer to min(hostVer, 3), return 3.
    const struct { uint32_t host; uint32_t clamped; } verCases[] = {
        {0u, 0u}, {1u, 1u}, {2u, 2u}, {3u, 3u}, {4u, 3u}, {UINT32_MAX, 3u},
    };
    for (const auto &vc : verCases) {
        put32(payload, vc.host);
        assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetCmdProtocolVersion, 1, 0, payload, 4, inLen));
        // Short output must fail without mutating activeProtoVer.
        state.activeProtoVer = 99u;
        fillCanary(outBuf, sizeof(outBuf));
        auto bad = dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, 3,
                                   kBaseNs, state, queue.get(), logger);
        assert(bad.status == Status::NoSpace && state.activeProtoVer == 99u);
        assertTailClean(outBuf, 0, sizeof(outBuf));

        auto ok = dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, 4,
                                  kBaseNs, state, queue.get(), logger);
        assert(ok.status == Status::Ok && ok.outLen == 4 && get32(outBuf) == 3u);
        assert(state.activeProtoVer == vc.clamped);
        assertTailClean(outBuf, 4, sizeof(outBuf));
    }
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetCmdProtocolVersion, 1, 0, payload, 3, inLen));
    assert(dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, 4,
                           kBaseNs, state, queue.get(), logger).status == Status::BadArgument);

    // 0x0f RequestMaxIdentityCount -> 5.
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdRequestMaxIdentityCount, 1, 0, nullptr, 0, inLen));
    assert(dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, 3,
                           kBaseNs, state, queue.get(), logger).status == Status::NoSpace);
    fillCanary(outBuf, sizeof(outBuf));
    auto res = dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, 4,
                               kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Ok && res.outLen == 4 && get32(outBuf) == 5u);
    assertTailClean(outBuf, 4, sizeof(outBuf));

    // 0x10 GetProvisioningState.
    state.provisioningState = 0u;
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetProvisioningState, 1, 0, nullptr, 0, inLen));
    res = dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, 4,
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Ok && res.outLen == 4 && get32(outBuf) == 0u);
    state.provisioningState = 2u;
    res = dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, 4,
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Ok && res.outLen == 4 && get32(outBuf) == 2u);

    // 0x1d, 0x30, 0x53 single-byte booleans (0 and 1).
    for (bool flag : {false, true}) {
        state.calibrationStatus = flag;
        state.enabledForUnlock = flag;
        state.sensorReady = flag;
        for (uint16_t cmd : {kCmdGetSensorCalibrationStatus, kCmdGetEnabledForUnlock, kCmdIsSensorReady}) {
            assert(encodeBmRequest(inBuf, sizeof(inBuf), cmd, 1, 0, nullptr, 0, inLen));
            fillCanary(outBuf, sizeof(outBuf));
            assert(dispatchRequest(true, true, inBuf, inLen, inLen, nullptr, 0,
                                   kBaseNs, state, queue.get(), logger).status == Status::NoSpace);
            res = dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, 1,
                                  kBaseNs, state, queue.get(), logger);
            assert(res.status == Status::Ok && res.outLen == 1 && outBuf[0] == (flag ? 1u : 0u));
            assertTailClean(outBuf, 1, sizeof(outBuf));
        }
    }

    // 0x22 GetModuleSerialNumber (clamped <= 128 B).
    state.moduleSerialLen = kMaxModuleSerialSize + 10u;
    memset(state.moduleSerial, 'S', kMaxModuleSerialSize);
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetModuleSerialNumber, 1, 0, nullptr, 0, inLen));
    fillCanary(outBuf, sizeof(outBuf));
    assert(dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, kMaxModuleSerialSize - 1u,
                           kBaseNs, state, queue.get(), logger).status == Status::NoSpace);
    assertTailClean(outBuf, 0, sizeof(outBuf));
    res = dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, sizeof(outBuf),
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Ok && res.outLen == kMaxModuleSerialSize);
    assertTailClean(outBuf, kMaxModuleSerialSize, sizeof(outBuf));
    state.initDefaults();

    // 0x27 GetSKSLockState emits 0xe3ff800a (6 B inline inside 40 B envelope).
    state.lockStateMask = 0x0029u;
    put32(payload, 501u);
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetSKSLockState, 1, 0, payload, 4, inLen));
    res = dispatchRequest(true, true, inBuf, inLen, inLen, nullptr, 0,
                          kBaseNs + 77u, state, queue.get(), logger);
    assert(res.status == Status::Ok && res.outLen == 0 && res.emitNotify);
    assert(res.notifyLen == kMcMessageHeaderSize + sizeof(LockStateV1));
    McMessageHeader hdr = {};
    size_t inlineLen = 0;
    assert(parseMcMessageHeader(res.notifyBuf, res.notifyLen, hdr, inlineLen));
    assert(hdr.ticket == 0 && hdr.type == kMsgLockState && hdr.version == 1 &&
           hdr.timestamp == kBaseNs + 77u && hdr.ordinal == 0 && inlineLen == 6);
    assert(get32(res.notifyBuf + kMcMessageHeaderSize) == 501u);
    assert(get16(res.notifyBuf + kMcMessageHeaderSize + 4u) == 0x0029u);
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetSKSLockState, 1, 0, payload, 3, inLen));
    assert(dispatchRequest(true, true, inBuf, inLen, inLen, nullptr, 0,
                           kBaseNs, state, queue.get(), logger).status == Status::BadArgument);

    // 0x28 GetBiometrickitdInfo (23 B).
    for (size_t i = 0; i < kBiometrickitdInfoSize; ++i) state.biometrickitdInfo[i] = uint8_t(0x20 + i);
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetBiometrickitdInfo, 1, 0, nullptr, 0, inLen));
    fillCanary(outBuf, sizeof(outBuf));
    assert(dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, kBiometrickitdInfoSize - 1u,
                           kBaseNs, state, queue.get(), logger).status == Status::NoSpace);
    assertTailClean(outBuf, 0, sizeof(outBuf));
    res = dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, kBiometrickitdInfoSize,
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Ok && res.outLen == kBiometrickitdInfoSize);
    assert(memcmp(outBuf, state.biometrickitdInfo, kBiometrickitdInfoSize) == 0);
    assertTailClean(outBuf, kBiometrickitdInfoSize, sizeof(outBuf));

    // 0x35 GetSensorInfo (12 B: {1, 12, state}).
    state.sensorState = 0x00c0ffeeu;
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetSensorInfo, 1, 0, nullptr, 0, inLen));
    fillCanary(outBuf, sizeof(outBuf));
    assert(dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, 11,
                           kBaseNs, state, queue.get(), logger).status == Status::NoSpace);
    assertTailClean(outBuf, 0, sizeof(outBuf));
    res = dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, 12,
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Ok && res.outLen == 12);
    assert(get32(outBuf) == 1u && get32(outBuf + 4u) == 12u && get32(outBuf + 8u) == 0x00c0ffeeu);
    assertTailClean(outBuf, 12, sizeof(outBuf));

    // 0x4e GetLastMatchEvent (29 B: unmatched and matched).
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetLastMatchEvent, 1, 0, nullptr, 0, inLen));
    fillCanary(outBuf, sizeof(outBuf));
    assert(dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, 28,
                           kBaseNs, state, queue.get(), logger).status == Status::NoSpace);
    assertTailClean(outBuf, 0, sizeof(outBuf));
    res = dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, 29,
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Ok && res.outLen == 29 && get64(outBuf) == 0u && outBuf[8] == 0u);
    for (size_t i = 9; i < 29; ++i) assert(outBuf[i] == 0xffu);
    assertTailClean(outBuf, 29, sizeof(outBuf));

    state.lastMatchValid = true;
    state.lastMatchTimestamp = 0x123456789abcdef0ULL;
    for (size_t i = 0; i < kIdentityV1Size; ++i) state.lastMatchIdentity[i] = uint8_t(0x40 + i);
    fillCanary(outBuf, sizeof(outBuf));
    res = dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, 29,
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Ok && res.outLen == 29);
    assert(get64(outBuf) == 0x123456789abcdef0ULL && outBuf[8] == 1u);
    assert(memcmp(outBuf + 9, state.lastMatchIdentity, kIdentityV1Size) == 0);
    assertTailClean(outBuf, 29, sizeof(outBuf));

    // 0x52 GetBioDeviceList -> 0 B empty list in PR 1/2 read-only stand-in.
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetBioDeviceList, 1, 0, nullptr, 0, inLen));
    res = dispatchRequest(true, true, inBuf, inLen, inLen, nullptr, 0,
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Ok && res.outLen == 0);
}

void testRequestMessageDataPullAndExpiry() {
    State state;
    state.initDefaults();
    std::unique_ptr<Queue> queue(new Queue(Queue::OverflowPolicy::RejectNew, 1));
    DryRunLogger logger;

    uint8_t matchPayload[sizeof(MatchEventV1)] = {};
    put64(matchPayload, 0xfeedfaceULL);
    matchPayload[8] = 1u;
    for (size_t i = 0; i < kIdentityV1Size; ++i) matchPayload[9 + i] = uint8_t(0x80 + i);

    McMessageHeader hdr = {};
    assert(queue->push(kMsgMatchEvent, 1, kBaseNs, 0, matchPayload, sizeof(matchPayload), hdr));
    assert(hdr.ticket == 1u && queue->count() == 1u);

    uint8_t inBuf[32] = {};
    uint8_t outBuf[64] = {};
    uint8_t payload[8] = {};
    size_t inLen = 0;

    // Ticket 0 rejected; missing ticket returns NotFound.
    put64(payload, 0u);
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdRequestMessageData, 1, 0, payload, 8, inLen));
    assert(dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, sizeof(outBuf),
                           kBaseNs, state, queue.get(), logger).status == Status::BadArgument);
    put64(payload, 99u);
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdRequestMessageData, 1, 0, payload, 8, inLen));
    assert(dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, sizeof(outBuf),
                           kBaseNs, state, queue.get(), logger).status == Status::NotFound);

    // Short and zero-capacity pulls report NoSpace and leave ticket intact.
    put64(payload, hdr.ticket);
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdRequestMessageData, 1, 0, payload, 8, inLen));
    assert(dispatchRequest(true, true, inBuf, inLen, inLen, nullptr, 0,
                           kBaseNs, state, queue.get(), logger).status == Status::NoSpace);
    fillCanary(outBuf, sizeof(outBuf));
    assert(dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, sizeof(matchPayload) - 1u,
                           kBaseNs, state, queue.get(), logger).status == Status::NoSpace);
    assertTailClean(outBuf, 0, sizeof(outBuf));
    assert(queue->count() == 1u);

    // Valid pull returns exact bytes and wipes/consumes slot.
    auto res = dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, sizeof(outBuf),
                               kBaseNs + 100u, state, queue.get(), logger);
    assert(res.status == Status::Ok && res.outLen == sizeof(matchPayload));
    assert(memcmp(outBuf, matchPayload, sizeof(matchPayload)) == 0);
    assertTailClean(outBuf, sizeof(matchPayload), sizeof(outBuf));
    assert(queue->count() == 0u);
    assert(dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, sizeof(outBuf),
                           kBaseNs + 100u, state, queue.get(), logger).status == Status::NotFound);

    // Expired ticket returns NotFound and is evicted.
    assert(queue->push(kMsgMatchEvent, 1, kBaseNs, 0, matchPayload, sizeof(matchPayload), hdr));
    put64(payload, hdr.ticket);
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdRequestMessageData, 1, 0, payload, 8, inLen));
    assert(dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, sizeof(outBuf),
                           kBaseNs + kTicketTtlNs, state, queue.get(), logger).status == Status::NotFound);
    assert(queue->count() == 0u && queue->expired() == 1u);
}

void testDryRunLoggerAndMalformedFrames() {
    State state;
    state.initDefaults();
    std::unique_ptr<Queue> queue(new Queue(Queue::OverflowPolicy::RejectNew, 1));
    DryRunLogger logger;

    uint8_t inBuf[64] = {};
    uint8_t outBuf[64] = {};
    size_t inLen = 0;

    // Truncated frames, unknown magic, invalid opcodes return BadArgument without logging.
    for (size_t len = 0; len < kRequestHeaderSize; ++len) {
        assert(dispatchRequest(true, true, inBuf, len, len, outBuf, sizeof(outBuf),
                               kBaseNs, state, queue.get(), logger).status == Status::BadArgument);
    }
    put32(inBuf, 0x12345678u);
    assert(dispatchRequest(true, true, inBuf, 8, 8, outBuf, sizeof(outBuf),
                           kBaseNs, state, queue.get(), logger).status == Status::BadArgument);
    put16(inBuf, kBmMagic);
    put16(inBuf + 2, 0x00u);
    assert(dispatchRequest(true, true, inBuf, 8, 8, outBuf, sizeof(outBuf),
                           kBaseNs, state, queue.get(), logger).status == Status::BadArgument);
    put16(inBuf + 2, kCmdBiometricCommandCount);
    assert(dispatchRequest(true, true, inBuf, 8, 8, outBuf, sizeof(outBuf),
                           kBaseNs, state, queue.get(), logger).status == Status::BadArgument);
    put16(inBuf + 2, kCmdEnrollMode);
    assert(dispatchRequest(true, true, inBuf, 8, kMaxRequestFrameSize + 1u, outBuf, sizeof(outBuf),
                           kBaseNs, state, queue.get(), logger).status == Status::BadArgument);
    assert(logger.logged() == 0 && logger.suppressed() == 0);

    // Prefix-only read of a large unimplemented command preserves exact total payload size.
    uint8_t secretPayload[16] = {0xde, 0xad, 0xbe, 0xef, 0xca, 0xfe, 0xba, 0xbe};
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdEnrollMode, 2, 0x0033,
                           secretPayload, sizeof(secretPayload), inLen));
    auto res = dispatchRequest(true, true, inBuf, inLen, 8u + 3224u, outBuf, 128,
                               kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Unsupported && res.dryRunLogged);
    assert(res.dryRun.command == kCmdEnrollMode && res.dryRun.version == 2 &&
           res.dryRun.inValue == 0x0033 && res.dryRun.inLen == 3224u && res.dryRun.outCap == 128u);
    assert(logger.logged() == 1u && logger.suppressed() == 0u);

    // Second hit of the same opcode is NOT logged again.
    res = dispatchRequest(true, true, inBuf, inLen, 8u + 68u, outBuf, 0,
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Unsupported && !res.dryRunLogged);
    assert(logger.logged() == 1u && logger.suppressed() == 0u);

    // Fill logger to kMaxDryRunLogs (64) and verify bounded suppression thereafter.
    for (uint16_t cmd = 0x02u; cmd < kCmdBiometricCommandCount; ++cmd) {
        if (cmd == kCmdEnrollMode) continue;
        // Skip implemented opcodes.
        if (cmd == kCmdGetCmdProtocolVersion || cmd == kCmdRequestMaxIdentityCount ||
            cmd == kCmdGetProvisioningState || cmd == kCmdGetSensorCalibrationStatus ||
            cmd == kCmdGetModuleSerialNumber || cmd == kCmdGetSKSLockState ||
            cmd == kCmdGetBiometrickitdInfo || cmd == kCmdRequestMessageData ||
            cmd == kCmdGetEnabledForUnlock || cmd == kCmdGetSensorInfo ||
            cmd == kCmdGetLastMatchEvent || cmd == kCmdGetBioDeviceList ||
            cmd == kCmdIsSensorReady) {
            continue;
        }
        assert(encodeBmRequest(inBuf, sizeof(inBuf), cmd, 1, 0, nullptr, 0, inLen));
        res = dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, 0,
                              kBaseNs, state, queue.get(), logger);
        assert(res.status == Status::Unsupported);
    }
    assert(logger.logged() == kMaxDryRunLogs);
    assert(logger.suppressed() > 0u);
    assert(logger.hasSeen(kCmdGetLoggingDataCommand));
}

} // namespace

int main() {
    testSensorLogic();
    testDisabledInert();
    testCmcmAndEntitlements();
    testBmReadOnlyCommands();
    testRequestMessageDataPullAndExpiry();
    testDryRunLoggerAndMalformedFrames();
    puts("AppleBiometricServices & AppleBiometricSensor checks: PASS");
    return 0;
}
