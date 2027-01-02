// SPDX-License-Identifier: BSD-2-Clause-Patent
#define PIANO_BIOMETRIC_LOGIC_ONLY 1
#include "../PianoBiometricSensor.h"
#include "../PianoBiometricServices.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <utility>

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
        kCmdGetCatacombId, kCmdGetCatacombHash, kCmdGetFreeIdentityCount,
        kCmdGetCatacombGroupState, kCmdGetBioDeviceInfo,
        kCmdCancel, kCmdGetCatacombState, kCmdNoCatacomb,
        kCmdDisplayStatusChanged, kCmdSystemSleepStateChanged,
        kCmdGetLastWakeFromHibernation, kCmdSetLoggingDataCommand,
        kCmdIsXARTAvailable,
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

    // 0x52 GetBioDeviceList -> 44-byte built-in non-removable internal sensor record.
    uint8_t devOut[0x108] = {};
    constexpr size_t kBioRecSize = sizeof(BioDeviceRecordV1);
    static_assert(kBioRecSize == 44u);
    uint8_t expectedRec[kBioRecSize] = {};
    put32(expectedRec + offsetof(BioDeviceRecordV1, type), 1u);
    put32(expectedRec + offsetof(BioDeviceRecordV1, groupType), 1u);
    put32(expectedRec + offsetof(BioDeviceRecordV1, flags), 6u);

    // Reject missing com.apple.private.applemesa.allow entitlement and disabled native flag.
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetBioDeviceList, 1, 0, nullptr, 0, inLen));
    fillCanary(devOut, sizeof(devOut));
    res = dispatchRequest(false, true, inBuf, inLen, inLen, devOut, sizeof(devOut),
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Offline && res.outLen == 0 && !res.dryRunLogged);
    assertTailClean(devOut, 0, sizeof(devOut));

    res = dispatchRequest(true, false, inBuf, inLen, inLen, devOut, sizeof(devOut),
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::NotPermitted && res.outLen == 0 && !res.dryRunLogged);
    assertTailClean(devOut, 0, sizeof(devOut));

    // Reject version != 1 (0, 2) without writing output.
    for (uint16_t badVer : {uint16_t(0u), uint16_t(2u)}) {
        assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetBioDeviceList, badVer, 0, nullptr, 0, inLen));
        fillCanary(devOut, sizeof(devOut));
        res = dispatchRequest(true, true, inBuf, inLen, inLen, devOut, sizeof(devOut),
                              kBaseNs, state, queue.get(), logger);
        assert(res.status == Status::BadArgument && res.outLen == 0 && !res.dryRunLogged);
        assertTailClean(devOut, 0, sizeof(devOut));
    }

    // Reject non-empty input payload (including prefix-truncated oversized totalInLen).
    payload[0] = 0u;
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetBioDeviceList, 1, 0, payload, 1, inLen));
    fillCanary(devOut, sizeof(devOut));
    res = dispatchRequest(true, true, inBuf, inLen, inLen, devOut, sizeof(devOut),
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::BadArgument && res.outLen == 0 && !res.dryRunLogged);
    assertTailClean(devOut, 0, sizeof(devOut));

    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetBioDeviceList, 1, 0, nullptr, 0, inLen));
    fillCanary(devOut, sizeof(devOut));
    res = dispatchRequest(true, true, inBuf, inLen, inLen + 4u, devOut, sizeof(devOut),
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::BadArgument && res.outLen == 0 && !res.dryRunLogged);
    assertTailClean(devOut, 0, sizeof(devOut));

    // Reject outCap < 44 (0, 43) and null output buffer without OOB writes.
    assert(dispatchRequest(true, true, inBuf, inLen, inLen, nullptr, 0,
                          kBaseNs, state, queue.get(), logger).status == Status::NoSpace);
    assert(dispatchRequest(true, true, inBuf, inLen, inLen, nullptr, kBioRecSize,
                          kBaseNs, state, queue.get(), logger).status == Status::BadArgument);
    for (size_t shortCap : {size_t(0u), size_t(43u)}) {
        fillCanary(devOut, sizeof(devOut));
        res = dispatchRequest(true, true, inBuf, inLen, inLen, devOut, shortCap,
                              kBaseNs, state, queue.get(), logger);
        assert(res.status == Status::NoSpace && res.outLen == 0 && !res.dryRunLogged);
        assertTailClean(devOut, 0, sizeof(devOut));
    }

    // Valid calls with exact outCap == 44 and BiometricSupport's outCap == 264 (0x108).
    for (size_t validCap : {kBioRecSize, sizeof(devOut)}) {
        fillCanary(devOut, sizeof(devOut));
        res = dispatchRequest(true, true, inBuf, inLen, inLen, devOut, validCap,
                              kBaseNs, state, queue.get(), logger);
        assert(res.status == Status::Ok && res.outLen == kBioRecSize && !res.dryRunLogged);
        assert(memcmp(devOut, expectedRec, kBioRecSize) == 0);
        assert(get32(devOut + 0x00) == 1u);
        assert(get32(devOut + 0x14) == 1u);
        assert(get32(devOut + 0x28) == 6u);
        assertTailClean(devOut, kBioRecSize, sizeof(devOut));
    }
}

void testHandshakeOpcodes() {
    State state;
    state.initDefaults();
    std::unique_ptr<Queue> queue(new Queue(Queue::OverflowPolicy::RejectNew, 1));
    DryRunLogger logger;

    uint8_t inBuf[32] = {};
    uint8_t outBuf[128] = {};
    uint8_t payload[8] = {};
    size_t inLen = 0;

    // Queue a notification ticket to confirm 0x0c Cancel does not drop pending messages.
    uint8_t matchPayload[sizeof(MatchEventV1)] = {};
    McMessageHeader hdr = {};
    assert(queue->push(kMsgMatchEvent, 1, kBaseNs, 0, matchPayload, sizeof(matchPayload), hdr));

    // All 8 opcodes stay inert when nativeEnabled == false.
    const struct { uint16_t cmd; uint16_t inVal; size_t pLen; size_t outCap; } liveCalls[] = {
        {kCmdCancel, 0u, 0u, 0u},
        {kCmdGetCatacombState, 0u, 0u, 8u},
        {kCmdNoCatacomb, 0u, 4u, 0u},
        {kCmdDisplayStatusChanged, 1u, 0u, 0u},
        {kCmdSystemSleepStateChanged, 1u, 0u, 0u},
        {kCmdGetLastWakeFromHibernation, 0u, 0u, 8u},
        {kCmdSetLoggingDataCommand, 1u, 0u, 0u},
        {kCmdIsXARTAvailable, 0u, 0u, 1u},
    };
    for (const auto &tc : liveCalls) {
        assert(encodeBmRequest(inBuf, sizeof(inBuf), tc.cmd, 1, tc.inVal, payload, tc.pLen, inLen));
        fillCanary(outBuf, sizeof(outBuf));
        auto off = dispatchRequest(false, true, inBuf, inLen, inLen, outBuf, tc.outCap,
                                   kBaseNs, state, queue.get(), logger);
        assert(off.status == Status::Offline && off.outLen == 0 && !off.dryRunLogged);
        assertTailClean(outBuf, 0, sizeof(outBuf));

        auto denied = dispatchRequest(true, false, inBuf, inLen, inLen, outBuf, tc.outCap,
                                      kBaseNs, state, queue.get(), logger);
        assert(denied.status == Status::NotPermitted && denied.outLen == 0 && !denied.dryRunLogged);
        assertTailClean(outBuf, 0, sizeof(outBuf));

        // Every one of the 8 opcodes requires version == 1 (matching 26C62 driver checks).
        for (uint16_t badVer : {uint16_t(0u), uint16_t(2u)}) {
            assert(encodeBmRequest(inBuf, sizeof(inBuf), tc.cmd, badVer, tc.inVal, payload, tc.pLen, inLen));
            fillCanary(outBuf, sizeof(outBuf));
            auto bad = dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, tc.outCap,
                                       kBaseNs, state, queue.get(), logger);
            assert(bad.status == Status::BadArgument && bad.outLen == 0 && !bad.dryRunLogged);
            assertTailClean(outBuf, 0, sizeof(outBuf));
        }
    }
    assert(!state.cancelCount && !state.noCatacombGlobal && !state.displayOn &&
           !state.systemSleeping && !state.loggingState && logger.logged() == 0);

    // 0x0c Cancel increments cancelCount, clears pending notification tickets, and requests bridge cancel.
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdCancel, 1, 0, nullptr, 0, inLen));
    auto res = dispatchRequest(true, true, inBuf, inLen, inLen, nullptr, 0,
                               kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Ok && res.outLen == 0 && !res.dryRunLogged);
    assert(state.cancelCount == 1u && queue->count() == 0u &&
           res.bridgeAction == BridgeAction::CancelRelease);

    // 0x14 DisplayStatusChanged reads header inValue (+0x06) with 0 B payload.
    for (const auto &tc : {std::pair<uint16_t, bool>{0u, false}, {1u, true}, {2u, true}, {0u, false}}) {
        assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdDisplayStatusChanged, 1, tc.first, nullptr, 0, inLen));
        res = dispatchRequest(true, true, inBuf, inLen, inLen, nullptr, 0,
                              kBaseNs, state, queue.get(), logger);
        assert(res.status == Status::Ok && res.outLen == 0 && state.displayOn == tc.second);
    }

    // 0x57 SystemSleepStateChanged reads header inValue (+0x06) with 0 B payload.
    for (const auto &tc : {std::pair<uint16_t, bool>{0u, false}, {1u, true}, {0x00ffu, true}, {0u, false}}) {
        assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdSystemSleepStateChanged, 1, tc.first, nullptr, 0, inLen));
        res = dispatchRequest(true, true, inBuf, inLen, inLen, nullptr, 0,
                              kBaseNs, state, queue.get(), logger);
        assert(res.status == Status::Ok && res.outLen == 0 && state.systemSleeping == tc.second);
    }

    // 0x60 SetLoggingDataCommand requires bit 0 set and retains only non-SEP bit 0x2.
    state.loggingState = 0x0002u;
    for (uint16_t badVal : {uint16_t(0u), uint16_t(2u), uint16_t(0xfffcu)}) {
        assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdSetLoggingDataCommand, 1, badVal, nullptr, 0, inLen));
        res = dispatchRequest(true, true, inBuf, inLen, inLen, nullptr, 0,
                              kBaseNs, state, queue.get(), logger);
        assert(res.status == Status::BadArgument && res.outLen == 0 && state.loggingState == 0x0002u);
    }
    const struct { uint16_t inVal; uint16_t expected; } logCases[] = {
        {0x0001u, 0x0000u},
        {0x0003u, 0x0002u},
        {0xffffu, 0x0002u},
    };
    for (const auto &lc : logCases) {
        assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdSetLoggingDataCommand, 1, lc.inVal, nullptr, 0, inLen));
        res = dispatchRequest(true, true, inBuf, inLen, inLen, nullptr, 0,
                              kBaseNs, state, queue.get(), logger);
        assert(res.status == Status::Ok && res.outLen == 0 && state.loggingState == lc.expected);
    }

    // 0x4f GetLastWakeFromHibernation: 8 B LE, default 0, rejects short outputs.
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetLastWakeFromHibernation, 1, 0, nullptr, 0, inLen));
    for (size_t cap = 0; cap < 8u; ++cap) {
        fillCanary(outBuf, sizeof(outBuf));
        res = dispatchRequest(true, true, inBuf, inLen, inLen, cap ? outBuf : nullptr, cap,
                              kBaseNs, state, queue.get(), logger);
        assert(res.status == Status::NoSpace && res.outLen == 0);
        assertTailClean(outBuf, 0, sizeof(outBuf));
    }
    fillCanary(outBuf, sizeof(outBuf));
    res = dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, 8u,
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Ok && res.outLen == 8u && get64(outBuf) == 0u);
    assertTailClean(outBuf, 8u, sizeof(outBuf));
    state.lastWakeFromHibernation = 0x0102030405060708ULL;
    fillCanary(outBuf, sizeof(outBuf));
    res = dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, 8u,
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Ok && res.outLen == 8u && get64(outBuf) == 0x0102030405060708ULL);
    assertTailClean(outBuf, 8u, sizeof(outBuf));

    // 0x4c IsXARTAvailable: 1 B bool, default 0, rejects 0-byte/null outputs.
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdIsXARTAvailable, 1, 0, nullptr, 0, inLen));
    assert(dispatchRequest(true, true, inBuf, inLen, inLen, nullptr, 0,
                           kBaseNs, state, queue.get(), logger).status == Status::NoSpace);
    for (bool avail : {false, true}) {
        state.xartAvailable = avail;
        fillCanary(outBuf, sizeof(outBuf));
        res = dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, 1u,
                              kBaseNs, state, queue.get(), logger);
        assert(res.status == Status::Ok && res.outLen == 1u && outBuf[0] == (avail ? 1u : 0u));
        assertTailClean(outBuf, 1u, sizeof(outBuf));
    }

    // 0x3c GetCatacombState: empty returns 0 B when outCap >= 8, rejects outCap < 8.
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetCatacombState, 1, 0, nullptr, 0, inLen));
    for (size_t cap = 0; cap < sizeof(CatacombStateV1); ++cap) {
        fillCanary(outBuf, sizeof(outBuf));
        res = dispatchRequest(true, true, inBuf, inLen, inLen, cap ? outBuf : nullptr, cap,
                              kBaseNs, state, queue.get(), logger);
        assert(res.status == Status::NoSpace && res.outLen == 0);
        assertTailClean(outBuf, 0, sizeof(outBuf));
    }
    fillCanary(outBuf, sizeof(outBuf));
    res = dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, 8u,
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Ok && res.outLen == 0u);
    assertTailClean(outBuf, 0, sizeof(outBuf));

    // Populated 0x3c returns packed {state, userId} LE pairs and checks full capacity.
    state.catacombStates[0] = {0x00000005u, 501u};
    state.catacombStates[1] = {0x00000009u, 502u};
    state.catacombStateCount = 2u;
    fillCanary(outBuf, sizeof(outBuf));
    assert(dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, 15u,
                           kBaseNs, state, queue.get(), logger).status == Status::NoSpace);
    assertTailClean(outBuf, 0, sizeof(outBuf));
    res = dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, 16u,
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Ok && res.outLen == 16u);
    assert(get32(outBuf) == 5u && get32(outBuf + 4u) == 501u);
    assert(get32(outBuf + 8u) == 9u && get32(outBuf + 12u) == 502u);
    assertTailClean(outBuf, 16u, sizeof(outBuf));

    // 0x3c clamps count to kMaxCatacombStates.
    state.catacombStateCount = kMaxCatacombStates + 4u;
    fillCanary(outBuf, sizeof(outBuf));
    res = dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, sizeof(outBuf),
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Ok && res.outLen == kMaxCatacombStates * sizeof(CatacombStateV1));
    assertTailClean(outBuf, res.outLen, sizeof(outBuf));
    state.catacombStateCount = 2u;

    // 0x31 NoCatacomb: reject short payload and prefix-truncated copyin.
    for (size_t badLen = 0; badLen < 4u; ++badLen) {
        assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdNoCatacomb, 1, 0, payload, badLen, inLen));
        res = dispatchRequest(true, true, inBuf, inLen, inLen, nullptr, 0,
                              kBaseNs, state, queue.get(), logger);
        assert(res.status == Status::BadArgument && state.catacombStateCount == 2u);
    }
    put32(payload, 501u);
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdNoCatacomb, 1, 0, payload, 4u, inLen));
    assert(dispatchRequest(true, true, inBuf, 11u, 12u, nullptr, 0,
                           kBaseNs, state, queue.get(), logger).status == Status::BadArgument);
    assert(state.catacombStateCount == 2u && !state.noCatacombGlobal);

    // 0x31 for uid 501 removes only uid 501, keeps uid 502, wipes trailing slot.
    res = dispatchRequest(true, true, inBuf, inLen, inLen, nullptr, 0,
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Ok && res.outLen == 0 && !state.noCatacombGlobal);
    assert(state.lastNoCatacombUser == 501u && state.catacombStateCount == 1u);
    assert(state.catacombStates[0].userId == 502u && state.catacombStates[0].state == 9u);
    assert(state.catacombStates[1].userId == 0u && state.catacombStates[1].state == 0u);

    // 0x31 for wildcard 0xffffffff clears all entries and sets noCatacombGlobal.
    put32(payload, kNoCatacombAllUsers);
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdNoCatacomb, 1, 0, payload, 4u, inLen));
    res = dispatchRequest(true, true, inBuf, inLen, inLen, nullptr, 0,
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Ok && res.outLen == 0 && state.noCatacombGlobal);
    assert(state.lastNoCatacombUser == kNoCatacombAllUsers && state.catacombStateCount == 0u);
    assert(state.catacombStates[0].userId == 0u && state.catacombStates[0].state == 0u);

    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetCatacombState, 1, 0, nullptr, 0, inLen));
    res = dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, 8u,
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Ok && res.outLen == 0u);
    assert(logger.logged() == 0u && logger.suppressed() == 0u);
}

void testEnrollPrepOpcodes() {
    State state;
    state.initDefaults();
    std::unique_ptr<Queue> queue(new Queue(Queue::OverflowPolicy::RejectNew, 1));
    DryRunLogger logger;

    uint8_t inBuf[64] = {};
    uint8_t outBuf[128] = {};
    uint8_t payload[32] = {};
    size_t inLen = 0;

    // All 6 opcodes stay inert when disabled and fail closed without applemesa.allow.
    const struct { uint16_t cmd; uint16_t ver; size_t pLen; size_t outCap; } cases[] = {
        {kCmdGetCatacombGroupState, 1u, 0u, 0u},
        {kCmdGetBioDeviceInfo, 1u, sizeof(BioDeviceQueryV1), sizeof(BioDeviceInfoV1)},
        {kCmdGetProtectedConfig, 1u, 4u, sizeof(ProtectedConfigPairV1)},
        {kCmdGetFreeIdentityCount, 1u, 4u, 4u},
        {kCmdGetFreeIdentityCount, 2u, sizeof(FreeIdentityCountReqV2), 4u},
        {kCmdGetCatacombId, 1u, 4u, kUuidSize},
        {kCmdGetCatacombHash, 1u, 4u, sizeof(CatacombHashV1)},
    };
    for (const auto &tc : cases) {
        assert(encodeBmRequest(inBuf, sizeof(inBuf), tc.cmd, tc.ver, 0, payload, tc.pLen, inLen));
        fillCanary(outBuf, sizeof(outBuf));
        auto off = dispatchRequest(false, true, inBuf, inLen, inLen,
                                   tc.outCap ? outBuf : nullptr, tc.outCap,
                                   kBaseNs, state, queue.get(), logger);
        assert(off.status == Status::Offline && off.outLen == 0 && !off.dryRunLogged);
        assertTailClean(outBuf, 0, sizeof(outBuf));

        auto denied = dispatchRequest(true, false, inBuf, inLen, inLen,
                                      tc.outCap ? outBuf : nullptr, tc.outCap,
                                      kBaseNs, state, queue.get(), logger);
        assert(denied.status == Status::NotPermitted && denied.outLen == 0 && !denied.dryRunLogged);
        assertTailClean(outBuf, 0, sizeof(outBuf));
    }

    // 0x50 GetCatacombGroupState: ver==1, 0 B payload, returns 0 B even with outCap==0/null.
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetCatacombGroupState, 1u, 0, nullptr, 0, inLen));
    auto res = dispatchRequest(true, true, inBuf, inLen, inLen, nullptr, 0,
                               kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Ok && res.outLen == 0 && !res.dryRunLogged);
    fillCanary(outBuf, sizeof(outBuf));
    res = dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, kCatacombGroupStateEntrySize,
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Ok && res.outLen == 0 && !res.dryRunLogged);
    assertTailClean(outBuf, 0, sizeof(outBuf));
    assert(dispatchRequest(true, true, inBuf, inLen, inLen, nullptr, kCatacombGroupStateEntrySize,
                           kBaseNs, state, queue.get(), logger).status == Status::BadArgument);
    for (uint16_t badVer : {uint16_t(0u), uint16_t(2u)}) {
        assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetCatacombGroupState, badVer, 0, nullptr, 0, inLen));
        assert(dispatchRequest(true, true, inBuf, inLen, inLen, nullptr, 0,
                               kBaseNs, state, queue.get(), logger).status == Status::BadArgument);
    }
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetCatacombGroupState, 1u, 0, payload, 1, inLen));
    assert(dispatchRequest(true, true, inBuf, inLen, inLen, nullptr, 0,
                           kBaseNs, state, queue.get(), logger).status == Status::BadArgument);
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetCatacombGroupState, 1u, 0, nullptr, 0, inLen));
    assert(dispatchRequest(true, true, inBuf, inLen, inLen + 4u, nullptr, 0,
                           kBaseNs, state, queue.get(), logger).status == Status::BadArgument);

    // 0x54 GetBioDeviceInfo: ver==1, >=20 B payload, exact 83 B zeroed output (valid=0).
    put32(payload, kBioDeviceTypeBuiltin);
    for (size_t i = 0; i < kUuidSize; ++i) payload[4u + i] = uint8_t(0x10u + i);
    for (uint16_t badVer : {uint16_t(0u), uint16_t(2u)}) {
        assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetBioDeviceInfo, badVer, 0,
                               payload, sizeof(BioDeviceQueryV1), inLen));
        assert(dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, sizeof(BioDeviceInfoV1),
                               kBaseNs, state, queue.get(), logger).status == Status::BadArgument);
    }
    for (size_t badLen : {size_t(0u), size_t(4u), sizeof(BioDeviceQueryV1) - 1u}) {
        assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetBioDeviceInfo, 1u, 0, payload, badLen, inLen));
        assert(dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, sizeof(BioDeviceInfoV1),
                               kBaseNs, state, queue.get(), logger).status == Status::BadArgument);
    }
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetBioDeviceInfo, 1u, 0,
                           payload, sizeof(BioDeviceQueryV1), inLen));
    assert(dispatchRequest(true, true, inBuf, inLen - 1u, inLen, outBuf, sizeof(BioDeviceInfoV1),
                           kBaseNs, state, queue.get(), logger).status == Status::BadArgument);
    assert(dispatchRequest(true, true, inBuf, inLen, inLen, nullptr, 0,
                           kBaseNs, state, queue.get(), logger).status == Status::NoSpace);
    assert(dispatchRequest(true, true, inBuf, inLen, inLen, nullptr, sizeof(BioDeviceInfoV1),
                           kBaseNs, state, queue.get(), logger).status == Status::BadArgument);
    for (size_t shortCap : {size_t(0u), sizeof(BioDeviceInfoV1) - 1u}) {
        fillCanary(outBuf, sizeof(outBuf));
        res = dispatchRequest(true, true, inBuf, inLen, inLen, shortCap ? outBuf : nullptr, shortCap,
                              kBaseNs, state, queue.get(), logger);
        assert(res.status == Status::NoSpace && res.outLen == 0);
        assertTailClean(outBuf, 0, sizeof(outBuf));
    }
    for (size_t validLen : {sizeof(BioDeviceQueryV1), sizeof(BioDeviceQueryV1) + 4u}) {
        assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetBioDeviceInfo, 1u, 0, payload, validLen, inLen));
        fillCanary(outBuf, sizeof(outBuf));
        res = dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, sizeof(BioDeviceInfoV1),
                              kBaseNs, state, queue.get(), logger);
        assert(res.status == Status::Ok && res.outLen == sizeof(BioDeviceInfoV1) && !res.dryRunLogged);
        for (size_t i = 0; i < sizeof(BioDeviceInfoV1); ++i) assert(outBuf[i] == 0u);
        assertTailClean(outBuf, sizeof(BioDeviceInfoV1), sizeof(outBuf));
    }

    // 0x2e GetProtectedConfig: ver==1, >=4 B payload, exact 32 B {setCfg, effectiveCfg}.
    put32(payload, 501u);
    for (uint16_t badVer : {uint16_t(0u), uint16_t(2u)}) {
        assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetProtectedConfig, badVer, 0, payload, 4u, inLen));
        assert(dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, sizeof(ProtectedConfigPairV1),
                               kBaseNs, state, queue.get(), logger).status == Status::BadArgument);
    }
    for (size_t badLen : {size_t(0u), size_t(3u)}) {
        assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetProtectedConfig, 1u, 0, payload, badLen, inLen));
        assert(dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, sizeof(ProtectedConfigPairV1),
                               kBaseNs, state, queue.get(), logger).status == Status::BadArgument);
    }
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetProtectedConfig, 1u, 0, payload, 4u, inLen));
    assert(dispatchRequest(true, true, inBuf, inLen - 1u, inLen, outBuf, sizeof(ProtectedConfigPairV1),
                           kBaseNs, state, queue.get(), logger).status == Status::BadArgument);
    for (size_t shortCap : {size_t(0u), sizeof(ProtectedConfigPairV1) - 1u}) {
        fillCanary(outBuf, sizeof(outBuf));
        res = dispatchRequest(true, true, inBuf, inLen, inLen, shortCap ? outBuf : nullptr, shortCap,
                              kBaseNs, state, queue.get(), logger);
        assert(res.status == Status::NoSpace && res.outLen == 0);
        assertTailClean(outBuf, 0, sizeof(outBuf));
    }
    // Honest default: all 8 fields zeroed (disabled/unenrolled).
    fillCanary(outBuf, sizeof(outBuf));
    res = dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, sizeof(ProtectedConfigPairV1),
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Ok && res.outLen == sizeof(ProtectedConfigPairV1) && !res.dryRunLogged);
    for (size_t i = 0; i < sizeof(ProtectedConfigPairV1); ++i) assert(outBuf[i] == 0u);
    assertTailClean(outBuf, sizeof(ProtectedConfigPairV1), sizeof(outBuf));

    // Populated 0x2e verifies exact LE field order: unlock, identification, login, applePay.
    state.protectedConfig.setConfig = {0x11111111u, 0x22222222u, 0x33333333u, 0x44444444u};
    state.protectedConfig.effectiveConfig = {0x55555555u, 0x66666666u, 0x77777777u, 0x88888888u};
    fillCanary(outBuf, sizeof(outBuf));
    res = dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, sizeof(ProtectedConfigPairV1),
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Ok && res.outLen == sizeof(ProtectedConfigPairV1));
    assert(get32(outBuf + 0x00) == 0x11111111u && get32(outBuf + 0x04) == 0x22222222u &&
           get32(outBuf + 0x08) == 0x33333333u && get32(outBuf + 0x0c) == 0x44444444u);
    assert(get32(outBuf + 0x10) == 0x55555555u && get32(outBuf + 0x14) == 0x66666666u &&
           get32(outBuf + 0x18) == 0x77777777u && get32(outBuf + 0x1c) == 0x88888888u);
    assertTailClean(outBuf, sizeof(ProtectedConfigPairV1), sizeof(outBuf));

    // 0x41 GetFreeIdentityCount: v1 (>=4 B) and v2 (>=24 B, groupType at +0x04, groupUuid at +0x08).
    memset(payload, 0, sizeof(payload));
    put32(payload, 501u);
    put32(payload + 4u, kBioDeviceGroupTypeBuiltin);
    for (uint16_t badVer : {uint16_t(0u), uint16_t(3u)}) {
        assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetFreeIdentityCount, badVer, 0,
                               payload, sizeof(FreeIdentityCountReqV2), inLen));
        assert(dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, 4u,
                               kBaseNs, state, queue.get(), logger).status == Status::BadArgument);
    }
    // Reject transposed (old UUID-first) and non-builtin group descriptors.
    {
        uint8_t badGroup[sizeof(FreeIdentityCountReqV2)] = {};
        put32(badGroup, 501u);
        put32(badGroup + 0x14u, kBioDeviceGroupTypeBuiltin); // old wrong offset
        assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetFreeIdentityCount, 2u, 0,
                               badGroup, sizeof(badGroup), inLen));
        assert(dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, 4u,
                               kBaseNs, state, queue.get(), logger).status == Status::BadArgument);
        memset(badGroup, 0, sizeof(badGroup));
        put32(badGroup, 501u);
        put32(badGroup + 4u, 2u); // external accessory group
        assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetFreeIdentityCount, 2u, 0,
                               badGroup, sizeof(badGroup), inLen));
        assert(dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, 4u,
                               kBaseNs, state, queue.get(), logger).status == Status::BadArgument);
        put32(badGroup + 4u, kBioDeviceGroupTypeBuiltin);
        badGroup[8u] = 1u; // non-null UUID
        assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetFreeIdentityCount, 2u, 0,
                               badGroup, sizeof(badGroup), inLen));
        assert(dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, 4u,
                               kBaseNs, state, queue.get(), logger).status == Status::BadArgument);
    }
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetFreeIdentityCount, 1u, 0, payload, 3u, inLen));
    assert(dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, 4u,
                           kBaseNs, state, queue.get(), logger).status == Status::BadArgument);
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetFreeIdentityCount, 2u, 0, payload, 4u, inLen));
    assert(dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, 4u,
                           kBaseNs, state, queue.get(), logger).status == Status::BadArgument);
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetFreeIdentityCount, 2u, 0,
                           payload, sizeof(FreeIdentityCountReqV2) - 1u, inLen));
    assert(dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, 4u,
                           kBaseNs, state, queue.get(), logger).status == Status::BadArgument);
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetFreeIdentityCount, 2u, 0,
                           payload, sizeof(FreeIdentityCountReqV2), inLen));
    assert(dispatchRequest(true, true, inBuf, inLen - 1u, inLen, outBuf, 4u,
                           kBaseNs, state, queue.get(), logger).status == Status::BadArgument);
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetFreeIdentityCount, 1u, 0, payload, 4u, inLen));
    assert(dispatchRequest(true, true, inBuf, inLen - 1u, inLen, outBuf, 4u,
                           kBaseNs, state, queue.get(), logger).status == Status::BadArgument);
    for (size_t shortCap : {size_t(0u), size_t(3u)}) {
        fillCanary(outBuf, sizeof(outBuf));
        res = dispatchRequest(true, true, inBuf, inLen, inLen, shortCap ? outBuf : nullptr, shortCap,
                              kBaseNs, state, queue.get(), logger);
        assert(res.status == Status::NoSpace && res.outLen == 0);
        assertTailClean(outBuf, 0, sizeof(outBuf));
    }
    const struct { uint32_t enrolled; uint32_t expectedFree; } countCases[] = {
        {0u, 5u}, {1u, 4u}, {3u, 2u}, {5u, 0u}, {9u, 0u},
    };
    for (const auto &cc : countCases) {
        state.enrolledIdentityCount = cc.enrolled;
        for (const auto &vc : {std::pair<uint16_t, size_t>{1u, 4u},
                               {2u, sizeof(FreeIdentityCountReqV2)}}) {
            assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetFreeIdentityCount,
                                   vc.first, 0, payload, vc.second, inLen));
            fillCanary(outBuf, sizeof(outBuf));
            res = dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, 4u,
                                  kBaseNs, state, queue.get(), logger);
            assert(res.status == Status::Ok && res.outLen == 4u &&
                   get32(outBuf) == cc.expectedFree && !res.dryRunLogged);
            assertTailClean(outBuf, 4u, sizeof(outBuf));
        }
    }

    // 0x38 GetCatacombId: ver==1, >=4 B payload, exact 16 B UUID (default UUID_NULL).
    for (uint16_t badVer : {uint16_t(0u), uint16_t(2u)}) {
        assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetCatacombId, badVer, 0, payload, 4u, inLen));
        assert(dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, kUuidSize,
                               kBaseNs, state, queue.get(), logger).status == Status::BadArgument);
    }
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetCatacombId, 1u, 0, payload, 3u, inLen));
    assert(dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, kUuidSize,
                           kBaseNs, state, queue.get(), logger).status == Status::BadArgument);
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetCatacombId, 1u, 0, payload, 4u, inLen));
    assert(dispatchRequest(true, true, inBuf, inLen - 1u, inLen, outBuf, kUuidSize,
                           kBaseNs, state, queue.get(), logger).status == Status::BadArgument);
    assert(dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, kUuidSize - 1u,
                           kBaseNs, state, queue.get(), logger).status == Status::NoSpace);
    fillCanary(outBuf, sizeof(outBuf));
    res = dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, kUuidSize,
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Ok && res.outLen == kUuidSize && !res.dryRunLogged);
    for (size_t i = 0; i < kUuidSize; ++i) assert(outBuf[i] == 0u);
    assertTailClean(outBuf, kUuidSize, sizeof(outBuf));

    // 0x3a GetCatacombHash: ver==1, >=4 B payload, exact 33 B {valid, sha256[32]}.
    for (uint16_t badVer : {uint16_t(0u), uint16_t(2u)}) {
        assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetCatacombHash, badVer, 0, payload, 4u, inLen));
        assert(dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, sizeof(CatacombHashV1),
                               kBaseNs, state, queue.get(), logger).status == Status::BadArgument);
    }
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetCatacombHash, 1u, 0, payload, 3u, inLen));
    assert(dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, sizeof(CatacombHashV1),
                           kBaseNs, state, queue.get(), logger).status == Status::BadArgument);
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetCatacombHash, 1u, 0, payload, 4u, inLen));
    assert(dispatchRequest(true, true, inBuf, inLen - 1u, inLen, outBuf, sizeof(CatacombHashV1),
                           kBaseNs, state, queue.get(), logger).status == Status::BadArgument);
    assert(dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, sizeof(CatacombHashV1) - 1u,
                           kBaseNs, state, queue.get(), logger).status == Status::NoSpace);

    // Dirty hash bytes must NOT leak when catacombHashValid == false.
    memset(state.catacombHash, 0x5au, sizeof(state.catacombHash));
    state.catacombHashValid = false;
    fillCanary(outBuf, sizeof(outBuf));
    res = dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, sizeof(CatacombHashV1),
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Ok && res.outLen == sizeof(CatacombHashV1) && !res.dryRunLogged);
    for (size_t i = 0; i < sizeof(CatacombHashV1); ++i) assert(outBuf[i] == 0u);
    assertTailClean(outBuf, sizeof(CatacombHashV1), sizeof(outBuf));

    // Populated hash and UUID returned verbatim; NoCatacomb specific UID preserves global values,
    // wildcard 0xffffffff clears both.
    for (size_t i = 0; i < kUuidSize; ++i) state.catacombUuid[i] = uint8_t(0xc0u + i);
    for (size_t i = 0; i < kCatacombHashSize; ++i) state.catacombHash[i] = uint8_t(0x30u + i);
    state.catacombHashValid = true;
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetCatacombId, 1u, 0, payload, 4u, inLen));
    fillCanary(outBuf, sizeof(outBuf));
    res = dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, kUuidSize,
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Ok && res.outLen == kUuidSize);
    assert(memcmp(outBuf, state.catacombUuid, kUuidSize) == 0);
    assertTailClean(outBuf, kUuidSize, sizeof(outBuf));

    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetCatacombHash, 1u, 0, payload, 4u, inLen));
    fillCanary(outBuf, sizeof(outBuf));
    res = dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, sizeof(CatacombHashV1),
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Ok && res.outLen == sizeof(CatacombHashV1) && outBuf[0] == 1u);
    assert(memcmp(outBuf + 1u, state.catacombHash, kCatacombHashSize) == 0);
    assertTailClean(outBuf, sizeof(CatacombHashV1), sizeof(outBuf));

    put32(payload, 501u);
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdNoCatacomb, 1u, 0, payload, 4u, inLen));
    assert(dispatchRequest(true, true, inBuf, inLen, inLen, nullptr, 0,
                           kBaseNs, state, queue.get(), logger).status == Status::Ok);
    assert(state.catacombHashValid && state.catacombUuid[0] == 0xc0u);

    put32(payload, kNoCatacombAllUsers);
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdNoCatacomb, 1u, 0, payload, 4u, inLen));
    assert(dispatchRequest(true, true, inBuf, inLen, inLen, nullptr, 0,
                           kBaseNs, state, queue.get(), logger).status == Status::Ok);
    assert(!state.catacombHashValid);
    for (uint8_t b : state.catacombHash) assert(b == 0u);
    for (uint8_t b : state.catacombUuid) assert(b == 0u);
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetCatacombId, 1u, 0, payload, 4u, inLen));
    res = dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, kUuidSize,
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Ok && res.outLen == kUuidSize);
    for (size_t i = 0; i < kUuidSize; ++i) assert(outBuf[i] == 0u);
    assert(logger.logged() == 0u && logger.suppressed() == 0u);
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

    // Prefix-only read of a residual unimplemented command preserves exact total payload size.
    uint8_t secretPayload[16] = {0xde, 0xad, 0xbe, 0xef, 0xca, 0xfe, 0xba, 0xbe};
    assert(encodeBmRequest(inBuf, sizeof(inBuf), kCmdGetIdentityRecords, 1, 0x0033,
                           secretPayload, sizeof(secretPayload), inLen));
    auto res = dispatchRequest(true, true, inBuf, inLen, 8u + 3224u, outBuf, 128,
                               kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Unsupported && res.dryRunLogged);
    assert(res.dryRun.command == kCmdGetIdentityRecords && res.dryRun.version == 1 &&
           res.dryRun.inValue == 0x0033 && res.dryRun.inLen == 3224u && res.dryRun.outCap == 128u);
    assert(logger.logged() == 1u && logger.suppressed() == 0u);

    // Second hit of the same opcode is NOT logged again.
    res = dispatchRequest(true, true, inBuf, inLen, 8u + 68u, outBuf, 0,
                          kBaseNs, state, queue.get(), logger);
    assert(res.status == Status::Unsupported && !res.dryRunLogged);
    assert(logger.logged() == 1u && logger.suppressed() == 0u);

    // Residual opcodes remain dry-run logged for live capture.
    size_t unimplCount = 1u;
    for (uint16_t cmd = 0x02u; cmd < kCmdBiometricCommandCount; ++cmd) {
        if (cmd == kCmdGetIdentityRecords) continue;
        // Skip implemented opcodes.
        if (cmd == kCmdGetCmdProtocolVersion || cmd == kCmdRequestMaxIdentityCount ||
            cmd == kCmdGetProvisioningState || cmd == kCmdGetSensorCalibrationStatus ||
            cmd == kCmdGetModuleSerialNumber || cmd == kCmdGetSKSLockState ||
            cmd == kCmdGetBiometrickitdInfo || cmd == kCmdRequestMessageData ||
            cmd == kCmdGetEnabledForUnlock || cmd == kCmdGetSensorInfo ||
            cmd == kCmdGetLastMatchEvent || cmd == kCmdGetBioDeviceList ||
            cmd == kCmdIsSensorReady || cmd == kCmdCancel ||
            cmd == kCmdDisplayStatusChanged || cmd == kCmdNoCatacomb ||
            cmd == kCmdGetCatacombState || cmd == kCmdIsXARTAvailable ||
            cmd == kCmdGetLastWakeFromHibernation || cmd == kCmdSystemSleepStateChanged ||
            cmd == kCmdSetLoggingDataCommand || cmd == kCmdGetProtectedConfig ||
            cmd == kCmdGetCatacombId || cmd == kCmdGetCatacombHash ||
            cmd == kCmdGetFreeIdentityCount || cmd == kCmdGetCatacombGroupState ||
            cmd == kCmdGetBioDeviceInfo || cmd == kCmdEnrollMode ||
            cmd == kCmdEnrollContinue || cmd == kCmdRemoveTemplate ||
            cmd == kCmdMatchMode || cmd == kCmdSetProtectedConfig ||
            cmd == kCmdDropUnlockToken || cmd == kCmdPrepareSaveCatacomb ||
            cmd == kCmdCompleteSaveCatacomb || cmd == kCmdConfirmSaveCatacomb ||
            cmd == kCmdGetIdentitiesList || cmd == kCmdSetSystemProtectedConfig ||
            cmd == kCmdRemoveUserData) {
            continue;
        }
        assert(encodeBmRequest(inBuf, sizeof(inBuf), cmd, 1, 0, nullptr, 0, inLen));
        res = dispatchRequest(true, true, inBuf, inLen, inLen, outBuf, 0,
                              kBaseNs, state, queue.get(), logger);
        assert(res.status == Status::Unsupported && res.dryRunLogged);
        ++unimplCount;
    }
    assert(logger.logged() == unimplCount);
    assert(logger.hasSeen(kCmdLoadCatacomb));
    assert(logger.hasSeen(kCmdSaveBioLockoutRecord));
    assert(logger.hasSeen(kCmdLoadBioLockoutRecord));
    assert(logger.hasSeen(kCmdGetLoggingDataCommand));

    // Verify bounded cap kMaxDryRunLogs (64) on DryRunLogger directly.
    logger.reset();
    for (uint16_t cmd = 0x01u; cmd < kCmdBiometricCommandCount; ++cmd) {
        DryRunEntry e = {};
        (void)logger.record(true, cmd, 1u, 0u, 0u, 0u, e);
    }
    assert(logger.logged() == kMaxDryRunLogs && logger.suppressed() > 0u);
}

} // namespace

int main() {
    testSensorLogic();
    testDisabledInert();
    testCmcmAndEntitlements();
    testBmReadOnlyCommands();
    testHandshakeOpcodes();
    testEnrollPrepOpcodes();
    testRequestMessageDataPullAndExpiry();
    testDryRunLoggerAndMalformedFrames();
    puts("AppleBiometricServices & AppleBiometricSensor checks: PASS");
    return 0;
}
