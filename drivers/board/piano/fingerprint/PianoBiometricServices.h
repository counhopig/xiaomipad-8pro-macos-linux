// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

#include <MesaWire.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "PianoMesaQueue.h"

namespace pianofp::biometric {

// macOS 27.3 (26C62) AppleBiometricServices interoperability constants.
inline constexpr char kMesaEntitlement[] = "com.apple.private.applemesa.allow";
// Deterministic non-secret module serial (17 B ASCII, <= kMaxModuleSerialSize).
inline constexpr char kModuleSerial[] = "PIANOMESAV3000001";
inline constexpr size_t kModuleSerialLen = sizeof(kModuleSerial) - 1u;
static_assert(kModuleSerialLen <= mesawire::kMaxModuleSerialSize, "module serial exceeds contract cap");

// cmd 0x28 GetBiometrickitdInfo fixed payload size (0x17 B).
inline constexpr size_t kBiometrickitdInfoSize = 0x17u;
// Bounded table of cached catacomb_state_v1_t (8 B) user entries for cmd 0x3c.
inline constexpr size_t kMaxCatacombStates = 8u;
// Bounded prefix read covering the 8 B header and all read-only handshake inputs.
inline constexpr size_t kMaxHandledInputSize = 256u;
// Bounded stack output buffer for non-queue read-only handshake responses.
inline constexpr size_t kMaxInlineOutputSize = 256u;
// Bounded one-shot dry-run logger cap across valid opcodes (0x01..0x61).
inline constexpr size_t kMaxDryRunLogs = 64u;
// Ticket queue TTL matching Bio::kReceiptMs (10 s) in PianoFingerprintBio.h.
inline constexpr uint64_t kTicketTtlNs = 10ULL * 1000ULL * 1000ULL * 1000ULL;
inline constexpr size_t kQueueCapacity = 32u;
inline constexpr size_t kQueueMaxPayload = 4096u;
inline constexpr uint32_t kOpenType = 0u;
inline constexpr uint32_t kExternalSelector = 0u;

using Queue = PianoMesaQueue<kQueueCapacity, kQueueMaxPayload>;

enum class Status : uint8_t {
    Ok,
    BadArgument,
    NotPermitted,
    NoSpace,
    NotFound,
    Unsupported,
    Offline,
    NoMemory,
};

struct DryRunEntry {
    uint16_t command = 0;
    uint16_t version = 0;
    uint16_t inValue = 0;
    size_t inLen = 0;
    size_t outCap = 0;
};

// Bounded one-shot logger recording only opcode, version, inValue, inLen, and outCap.
class DryRunLogger {
public:
    bool record(bool nativeEnabled, uint16_t command, uint16_t version, uint16_t inValue,
                size_t inLen, size_t outCap, DryRunEntry &out) {
        out = {};
        if (!nativeEnabled || !mesawire::isValidBmOpcode(command)) return false;
        const size_t word = command >> 6u;
        const uint64_t bit = 1ULL << (command & 63u);
        if (seen_[word] & bit) return false;
        seen_[word] |= bit;
        if (logged_ >= kMaxDryRunLogs) {
            ++suppressed_;
            return false;
        }
        ++logged_;
        out = {command, version, inValue, inLen, outCap};
        return true;
    }

    bool hasSeen(uint16_t command) const {
        if (!mesawire::isValidBmOpcode(command)) return false;
        return (seen_[command >> 6u] & (1ULL << (command & 63u))) != 0;
    }

    size_t logged() const { return logged_; }
    size_t suppressed() const { return suppressed_; }

    void reset() {
        mesawire::wipe(seen_, sizeof(seen_));
        logged_ = 0;
        suppressed_ = 0;
    }

private:
    uint64_t seen_[2] = {};
    size_t logged_ = 0;
    size_t suppressed_ = 0;
};

struct State {
    uint32_t activeProtoVer = 0;
    uint32_t provisioningState = 0;
    uint32_t sensorState = 0;
    uint16_t lockStateMask = 0;
    bool calibrationStatus = false;
    bool enabledForUnlock = false;
    bool sensorReady = false;
    uint8_t biometrickitdInfo[kBiometrickitdInfoSize] = {};
    bool lastMatchValid = false;
    uint64_t lastMatchTimestamp = 0;
    uint8_t lastMatchIdentity[mesawire::kIdentityV1Size] = {};
    uint8_t moduleSerial[mesawire::kMaxModuleSerialSize] = {};
    size_t moduleSerialLen = 0;
    uint32_t cancelCount = 0;
    mesawire::CatacombStateV1 catacombStates[kMaxCatacombStates] = {};
    size_t catacombStateCount = 0;
    bool noCatacombGlobal = false;
    uint32_t lastNoCatacombUser = 0;
    bool displayOn = false;
    bool systemSleeping = false;
    uint64_t lastWakeFromHibernation = 0;
    uint16_t loggingState = 0;
    bool xartAvailable = false;
    mesawire::ProtectedConfigPairV1 protectedConfig = {};
    uint32_t enrolledIdentityCount = 0;
    bool catacombHashValid = false;
    uint8_t catacombHash[mesawire::kCatacombHashSize] = {};
    uint8_t catacombUuid[mesawire::kUuidSize] = {};

    void initDefaults() {
        *this = {};
        memcpy(moduleSerial, kModuleSerial, kModuleSerialLen);
        moduleSerialLen = kModuleSerialLen;
    }
};

inline void writeProtectedConfig(uint8_t *out, const mesawire::ProtectedConfigV1 &cfg) {
    mesawire::put32(out + offsetof(mesawire::ProtectedConfigV1, unlockEnabled), cfg.unlockEnabled);
    mesawire::put32(out + offsetof(mesawire::ProtectedConfigV1, identificationEnabled),
                    cfg.identificationEnabled);
    mesawire::put32(out + offsetof(mesawire::ProtectedConfigV1, loginEnabled), cfg.loginEnabled);
    mesawire::put32(out + offsetof(mesawire::ProtectedConfigV1, applePayEnabled),
                    cfg.applePayEnabled);
}

inline void clearCatacombState(State &state, uint32_t userId) {
    state.lastNoCatacombUser = userId;
    if (userId == mesawire::kNoCatacombAllUsers) {
        state.noCatacombGlobal = true;
        mesawire::wipe(state.catacombStates, sizeof(state.catacombStates));
        state.catacombStateCount = 0;
        state.catacombHashValid = false;
        mesawire::wipe(state.catacombHash, sizeof(state.catacombHash));
        mesawire::wipe(state.catacombUuid, sizeof(state.catacombUuid));
        return;
    }
    const size_t count = state.catacombStateCount <= kMaxCatacombStates
        ? state.catacombStateCount
        : kMaxCatacombStates;
    size_t kept = 0;
    for (size_t i = 0; i < count; ++i) {
        if (state.catacombStates[i].userId != userId) {
            state.catacombStates[kept++] = state.catacombStates[i];
        }
    }
    if (kept < kMaxCatacombStates) {
        mesawire::wipe(&state.catacombStates[kept],
                       (kMaxCatacombStates - kept) * sizeof(mesawire::CatacombStateV1));
    }
    state.catacombStateCount = kept;
}

struct DispatchOutput {
    Status status = Status::Offline;
    size_t outLen = 0;
    bool emitNotify = false;
    uint8_t notifyBuf[mesawire::kMcMessageHeaderSize + sizeof(mesawire::LockStateV1)] = {};
    size_t notifyLen = 0;
    bool dryRunLogged = false;
    DryRunEntry dryRun = {};
};

inline Status writeSerial(const State &state, uint8_t *outBuf, size_t outCap, size_t &outLen) {
    const size_t len = state.moduleSerialLen <= mesawire::kMaxModuleSerialSize
        ? state.moduleSerialLen
        : mesawire::kMaxModuleSerialSize;
    if (len > 0 && (!outBuf || outCap < len)) return Status::NoSpace;
    if (len > 0) memcpy(outBuf, state.moduleSerial, len);
    outLen = len;
    return Status::Ok;
}

inline DispatchOutput dispatchRequest(bool nativeEnabled, bool hasMesaEntitlement,
                                      const uint8_t *inBuf, size_t inCopiedLen, size_t totalInLen,
                                      uint8_t *outBuf, size_t outCap, uint64_t nowNs,
                                      State &state, Queue *queue, DryRunLogger &logger) {
    DispatchOutput res;
    if (!nativeEnabled) {
        res.status = Status::Offline;
        return res;
    }
    if (!inBuf || inCopiedLen < mesawire::kRequestHeaderSize ||
        totalInLen < mesawire::kRequestHeaderSize || totalInLen < inCopiedLen ||
        totalInLen > mesawire::kMaxRequestFrameSize || (outCap > 0 && !outBuf)) {
        res.status = Status::BadArgument;
        return res;
    }

    if (mesawire::get32(inBuf) == mesawire::kCmcmMagic) {
        if (totalInLen != mesawire::kRequestHeaderSize) {
            res.status = Status::BadArgument;
            return res;
        }
        if (!mesawire::isAllowedCmcmCmd(inBuf[4])) {
            res.status = Status::NotPermitted;
            return res;
        }
        mesawire::ParsedRequest req;
        if (!mesawire::parseRequestHeader(inBuf, mesawire::kRequestHeaderSize, req)) {
            res.status = Status::NotPermitted;
            return res;
        }
        // Read-only legacy subset for libMobileGestalt; bytes +6/+7 are ignored.
        switch (req.command) {
            case mesawire::kCmdResetSensor:
                // Read-only stand-in: intentional 0 B no-op (never resets hardware here).
                res.outLen = 0;
                res.status = Status::Ok;
                return res;
            case mesawire::kCmdGetProvisioningState:
                if (!outBuf || outCap < 4u) {
                    res.status = Status::NoSpace;
                    return res;
                }
                mesawire::put32(outBuf, state.provisioningState);
                res.outLen = 4u;
                res.status = Status::Ok;
                return res;
            case mesawire::kCmdGetModuleSerialNumber:
                res.status = writeSerial(state, outBuf, outCap, res.outLen);
                return res;
            default:
                res.status = Status::NotPermitted;
                return res;
        }
    }

    if (mesawire::get16(inBuf) != mesawire::kBmMagic) {
        res.status = Status::BadArgument;
        return res;
    }
    // Gate all "BM" commands before opcode parsing or dry-run logging.
    if (!hasMesaEntitlement) {
        res.status = Status::NotPermitted;
        return res;
    }

    mesawire::ParsedRequest req;
    if (!mesawire::parseRequestHeader(inBuf, mesawire::kRequestHeaderSize, req)) {
        res.status = Status::BadArgument;
        return res;
    }
    const uint8_t *payload = inBuf + mesawire::kRequestHeaderSize;
    const size_t payloadAvail = inCopiedLen - mesawire::kRequestHeaderSize;
    const size_t payloadLen = totalInLen - mesawire::kRequestHeaderSize;

    switch (req.command) {
        case mesawire::kCmdGetCmdProtocolVersion: {
            if (payloadLen < 4u || payloadAvail < 4u) {
                res.status = Status::BadArgument;
                return res;
            }
            if (!outBuf || outCap < 4u) {
                res.status = Status::NoSpace;
                return res;
            }
            const uint32_t hostVer = mesawire::get32(payload);
            state.activeProtoVer = hostVer < mesawire::kMaxCmdProtocolVersion
                ? hostVer
                : mesawire::kMaxCmdProtocolVersion;
            mesawire::put32(outBuf, mesawire::kMaxCmdProtocolVersion);
            res.outLen = 4u;
            res.status = Status::Ok;
            return res;
        }
        case mesawire::kCmdCancel:
            if (req.version != 1u) {
                res.status = Status::BadArgument;
                return res;
            }
            // Read-only stand-in has no active sensor op; keep queued notifications intact.
            ++state.cancelCount;
            res.outLen = 0;
            res.status = Status::Ok;
            return res;
        case mesawire::kCmdRequestMaxIdentityCount:
            if (!outBuf || outCap < 4u) {
                res.status = Status::NoSpace;
                return res;
            }
            mesawire::put32(outBuf, mesawire::kMaxIdentityCount);
            res.outLen = 4u;
            res.status = Status::Ok;
            return res;
        case mesawire::kCmdGetProvisioningState:
            if (!outBuf || outCap < 4u) {
                res.status = Status::NoSpace;
                return res;
            }
            mesawire::put32(outBuf, state.provisioningState);
            res.outLen = 4u;
            res.status = Status::Ok;
            return res;
        case mesawire::kCmdDisplayStatusChanged:
            if (req.version != 1u) {
                res.status = Status::BadArgument;
                return res;
            }
            // 26C62 passes display state in header inValue (+0x06) with 0 B payload.
            state.displayOn = (req.inValue != 0u);
            res.outLen = 0;
            res.status = Status::Ok;
            return res;
        case mesawire::kCmdGetSensorCalibrationStatus:
            if (!outBuf || outCap < 1u) {
                res.status = Status::NoSpace;
                return res;
            }
            outBuf[0] = state.calibrationStatus ? 1u : 0u;
            res.outLen = 1u;
            res.status = Status::Ok;
            return res;
        case mesawire::kCmdGetModuleSerialNumber:
            res.status = writeSerial(state, outBuf, outCap, res.outLen);
            return res;
        case mesawire::kCmdGetSKSLockState: {
            if (payloadLen < 4u || payloadAvail < 4u) {
                res.status = Status::BadArgument;
                return res;
            }
            uint8_t lockBody[sizeof(mesawire::LockStateV1)] = {};
            mesawire::put32(lockBody, mesawire::get32(payload));
            mesawire::put16(lockBody + 4u, state.lockStateMask);
            if (!mesawire::encodeMcMessage(res.notifyBuf, sizeof(res.notifyBuf), 0u,
                                           mesawire::kMsgLockState, 1u, nowNs, 0u,
                                           lockBody, sizeof(lockBody), res.notifyLen)) {
                res.status = Status::BadArgument;
                return res;
            }
            res.emitNotify = true;
            res.outLen = 0;
            res.status = Status::Ok;
            return res;
        }
        case mesawire::kCmdGetBiometrickitdInfo:
            if (!outBuf || outCap < kBiometrickitdInfoSize) {
                res.status = Status::NoSpace;
                return res;
            }
            memcpy(outBuf, state.biometrickitdInfo, kBiometrickitdInfoSize);
            res.outLen = kBiometrickitdInfoSize;
            res.status = Status::Ok;
            return res;
        case mesawire::kCmdRequestMessageData: {
            if (payloadLen < 8u || payloadAvail < 8u) {
                res.status = Status::BadArgument;
                return res;
            }
            const uint64_t ticket = mesawire::get64(payload);
            if (ticket == 0u) {
                res.status = Status::BadArgument;
                return res;
            }
            if (!queue) {
                res.status = Status::NotFound;
                return res;
            }
            // Supply a non-null destination with zero cap so short/null pulls report NoSpace.
            uint8_t sentinel = 0;
            uint8_t *dst = outBuf ? outBuf : &sentinel;
            const size_t cap = outBuf ? outCap : 0u;
            size_t pulled = 0;
            if (!queue->pull(ticket, dst, cap, pulled, nowNs, kTicketTtlNs)) {
                res.status = pulled > 0u ? Status::NoSpace : Status::NotFound;
                return res;
            }
            res.outLen = pulled;
            res.status = Status::Ok;
            return res;
        }
        case mesawire::kCmdGetProtectedConfig:
            if (req.version != 1u || payloadLen < 4u || payloadAvail < 4u) {
                res.status = Status::BadArgument;
                return res;
            }
            if (!outBuf || outCap < sizeof(mesawire::ProtectedConfigPairV1)) {
                res.status = Status::NoSpace;
                return res;
            }
            writeProtectedConfig(outBuf + offsetof(mesawire::ProtectedConfigPairV1, setConfig),
                                 state.protectedConfig.setConfig);
            writeProtectedConfig(outBuf + offsetof(mesawire::ProtectedConfigPairV1, effectiveConfig),
                                 state.protectedConfig.effectiveConfig);
            res.outLen = sizeof(mesawire::ProtectedConfigPairV1);
            res.status = Status::Ok;
            return res;
        case mesawire::kCmdGetEnabledForUnlock:
            if (!outBuf || outCap < 1u) {
                res.status = Status::NoSpace;
                return res;
            }
            outBuf[0] = state.enabledForUnlock ? 1u : 0u;
            res.outLen = 1u;
            res.status = Status::Ok;
            return res;
        case mesawire::kCmdNoCatacomb:
            if (req.version != 1u || payloadLen < 4u || payloadAvail < 4u) {
                res.status = Status::BadArgument;
                return res;
            }
            clearCatacombState(state, mesawire::get32(payload));
            res.outLen = 0;
            res.status = Status::Ok;
            return res;
        case mesawire::kCmdGetSensorInfo:
            if (!outBuf || outCap < sizeof(mesawire::SensorInfoV1)) {
                res.status = Status::NoSpace;
                return res;
            }
            mesawire::put32(outBuf, 1u);
            mesawire::put32(outBuf + 4u, uint32_t(sizeof(mesawire::SensorInfoV1)));
            mesawire::put32(outBuf + 8u, state.sensorState);
            res.outLen = sizeof(mesawire::SensorInfoV1);
            res.status = Status::Ok;
            return res;
        case mesawire::kCmdGetCatacombId:
            if (req.version != 1u || payloadLen < 4u || payloadAvail < 4u) {
                res.status = Status::BadArgument;
                return res;
            }
            if (!outBuf || outCap < mesawire::kUuidSize) {
                res.status = Status::NoSpace;
                return res;
            }
            memcpy(outBuf, state.catacombUuid, mesawire::kUuidSize);
            res.outLen = mesawire::kUuidSize;
            res.status = Status::Ok;
            return res;
        case mesawire::kCmdGetCatacombHash:
            if (req.version != 1u || payloadLen < 4u || payloadAvail < 4u) {
                res.status = Status::BadArgument;
                return res;
            }
            if (!outBuf || outCap < sizeof(mesawire::CatacombHashV1)) {
                res.status = Status::NoSpace;
                return res;
            }
            // Clear the full 33 B output so valid=0 never leaks stale hash bytes.
            memset(outBuf, 0, sizeof(mesawire::CatacombHashV1));
            if (state.catacombHashValid) {
                outBuf[0] = 1u;
                memcpy(outBuf + offsetof(mesawire::CatacombHashV1, hash),
                       state.catacombHash, mesawire::kCatacombHashSize);
            }
            res.outLen = sizeof(mesawire::CatacombHashV1);
            res.status = Status::Ok;
            return res;
        case mesawire::kCmdGetCatacombState: {
            if (req.version != 1u) {
                res.status = Status::BadArgument;
                return res;
            }
            const size_t count = state.catacombStateCount <= kMaxCatacombStates
                ? state.catacombStateCount
                : kMaxCatacombStates;
            const size_t needed = count * sizeof(mesawire::CatacombStateV1);
            const size_t minCap = needed > 0u ? needed : sizeof(mesawire::CatacombStateV1);
            if (!outBuf || outCap < minCap) {
                res.status = Status::NoSpace;
                return res;
            }
            for (size_t i = 0; i < count; ++i) {
                const size_t off = i * sizeof(mesawire::CatacombStateV1);
                mesawire::put32(outBuf + off, state.catacombStates[i].state);
                mesawire::put32(outBuf + off + 4u, state.catacombStates[i].userId);
            }
            res.outLen = needed;
            res.status = Status::Ok;
            return res;
        }
        case mesawire::kCmdGetFreeIdentityCount: {
            const size_t minPayload = req.version == 1u ? 4u
                : (req.version == 2u ? sizeof(mesawire::FreeIdentityCountReqV2) : 0u);
            if (minPayload == 0u || payloadLen < minPayload || payloadAvail < minPayload) {
                res.status = Status::BadArgument;
                return res;
            }
            if (!outBuf || outCap < 4u) {
                res.status = Status::NoSpace;
                return res;
            }
            const uint32_t freeCount = state.enrolledIdentityCount < mesawire::kMaxIdentityCount
                ? (mesawire::kMaxIdentityCount - state.enrolledIdentityCount)
                : 0u;
            mesawire::put32(outBuf, freeCount);
            res.outLen = 4u;
            res.status = Status::Ok;
            return res;
        }
        case mesawire::kCmdIsXARTAvailable:
            if (req.version != 1u) {
                res.status = Status::BadArgument;
                return res;
            }
            if (!outBuf || outCap < 1u) {
                res.status = Status::NoSpace;
                return res;
            }
            // Non-SEP platform has no hardware xART support unless explicitly configured.
            outBuf[0] = state.xartAvailable ? 1u : 0u;
            res.outLen = 1u;
            res.status = Status::Ok;
            return res;
        case mesawire::kCmdGetLastMatchEvent:
            if (!outBuf || outCap < sizeof(mesawire::MatchEventV1)) {
                res.status = Status::NoSpace;
                return res;
            }
            if (state.lastMatchValid) {
                mesawire::put64(outBuf, state.lastMatchTimestamp);
                outBuf[8] = 1u;
                memcpy(outBuf + 9u, state.lastMatchIdentity, mesawire::kIdentityV1Size);
            } else {
                mesawire::put64(outBuf, 0u);
                outBuf[8] = 0u;
                memset(outBuf + 9u, 0xff, mesawire::kIdentityV1Size);
            }
            res.outLen = sizeof(mesawire::MatchEventV1);
            res.status = Status::Ok;
            return res;
        case mesawire::kCmdGetLastWakeFromHibernation:
            if (req.version != 1u) {
                res.status = Status::BadArgument;
                return res;
            }
            if (!outBuf || outCap < sizeof(uint64_t)) {
                res.status = Status::NoSpace;
                return res;
            }
            mesawire::put64(outBuf, state.lastWakeFromHibernation);
            res.outLen = sizeof(uint64_t);
            res.status = Status::Ok;
            return res;
        case mesawire::kCmdGetCatacombGroupState:
            if (req.version != 1u || payloadLen != 0u) {
                res.status = Status::BadArgument;
                return res;
            }
            // No catacomb group entries exist in the read-only stand-in; 0 B is a valid
            // multiple of the 28 B entry stride even when the caller passes outCap == 0.
            res.outLen = 0u;
            res.status = Status::Ok;
            return res;
        case mesawire::kCmdGetBioDeviceList:
            if (req.version != 1u || payloadLen != 0u) {
                res.status = Status::BadArgument;
                return res;
            }
            if (!outBuf || outCap < sizeof(mesawire::BioDeviceRecordV1)) {
                res.status = Status::NoSpace;
                return res;
            }
            // Return one built-in non-removable, connected, authorized Touch ID record (44 B).
            memset(outBuf, 0, sizeof(mesawire::BioDeviceRecordV1));
            mesawire::put32(outBuf + offsetof(mesawire::BioDeviceRecordV1, type),
                            mesawire::kBioDeviceTypeBuiltin);
            mesawire::put32(outBuf + offsetof(mesawire::BioDeviceRecordV1, groupType),
                            mesawire::kBioDeviceGroupTypeBuiltin);
            mesawire::put32(outBuf + offsetof(mesawire::BioDeviceRecordV1, flags),
                            mesawire::kBioDeviceFlagsBuiltin);
            res.outLen = sizeof(mesawire::BioDeviceRecordV1);
            res.status = Status::Ok;
            return res;
        case mesawire::kCmdIsSensorReady:
            if (!outBuf || outCap < 1u) {
                res.status = Status::NoSpace;
                return res;
            }
            outBuf[0] = state.sensorReady ? 1u : 0u;
            res.outLen = 1u;
            res.status = Status::Ok;
            return res;
        case mesawire::kCmdGetBioDeviceInfo:
            if (req.version != 1u ||
                payloadLen < sizeof(mesawire::BioDeviceQueryV1) ||
                payloadAvail < sizeof(mesawire::BioDeviceQueryV1)) {
                res.status = Status::BadArgument;
                return res;
            }
            if (!outBuf || outCap < sizeof(mesawire::BioDeviceInfoV1)) {
                res.status = Status::NoSpace;
                return res;
            }
            // Built-in sensor has no external HID accessory metadata; return 83 zero bytes (valid=0).
            memset(outBuf, 0, sizeof(mesawire::BioDeviceInfoV1));
            res.outLen = sizeof(mesawire::BioDeviceInfoV1);
            res.status = Status::Ok;
            return res;
        case mesawire::kCmdSystemSleepStateChanged:
            if (req.version != 1u) {
                res.status = Status::BadArgument;
                return res;
            }
            // 26C62 passes sleep state in header inValue (+0x06) with 0 B payload.
            state.systemSleeping = (req.inValue != 0u);
            res.outLen = 0;
            res.status = Status::Ok;
            return res;
        case mesawire::kCmdSetLoggingDataCommand:
            if (req.version != 1u ||
                (req.inValue & mesawire::kLoggingCmdEnableBit) == 0u) {
                res.status = Status::BadArgument;
                return res;
            }
            // Matches 26C62 IOMesaLogging::setDataCommand for non-SEP capability (< 2).
            state.loggingState = uint16_t(req.inValue & mesawire::kLoggingStateNonSepMask);
            res.outLen = 0;
            res.status = Status::Ok;
            return res;
        default:
            res.dryRunLogged = logger.record(nativeEnabled, req.command, req.version,
                                             req.inValue, payloadLen, outCap, res.dryRun);
            res.status = Status::Unsupported;
            return res;
    }
}

} // namespace pianofp::biometric

#if !defined(PIANO_BIOMETRIC_LOGIC_ONLY)

#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>

class AppleBiometricServicesUserClient;

class AppleBiometricServices : public IOService {
    OSDeclareDefaultStructors(AppleBiometricServices)

public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;
    IOReturn newUserClient(task_t task, void *security, UInt32 type,
                           OSDictionary *properties, IOUserClient **out) override;
    IOReturn newUserClient(task_t task, void *security, UInt32 type, IOUserClient **out) override;

    void deactivate();
    IOReturn handleCommand(bool hasMesaEntitlement, IOExternalMethodArguments *args);

private:
    IOLock *lock_ = nullptr;
    pianofp::biometric::State state_ = {};
    pianofp::biometric::Queue *queue_ = nullptr;
    pianofp::biometric::DryRunLogger logger_;
    bool stopping_ = false;
};

class AppleBiometricServicesUserClient : public IOUserClient {
    OSDeclareDefaultStructors(AppleBiometricServicesUserClient)

public:
    bool initWithTask(task_t task, void *security, UInt32 type, OSDictionary *properties) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;
    IOReturn clientClose() override;
    IOReturn clientDied() override;
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
                            IOExternalMethodDispatch *dispatch, OSObject *target,
                            void *reference) override;

private:
    task_t task_ = nullptr;
    AppleBiometricServices *service_ = nullptr;
    bool hasMesaEntitlement_ = false;
};

namespace pianofp {
AppleBiometricServices *startBiometricServices(IOService *provider, const char *bootArgs);
void stopBiometricServices(AppleBiometricServices *&service);
} // namespace pianofp

#endif // !PIANO_BIOMETRIC_LOGIC_ONLY
