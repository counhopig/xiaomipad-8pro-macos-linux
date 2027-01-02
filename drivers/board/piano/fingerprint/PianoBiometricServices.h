// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

#include <MesaWire.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "PianoMesaQueue.h"
#include "PianoBiometricNative.h"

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
// Bounded prefix read covering the 8 B header and all fixed-size command inputs.
inline constexpr size_t kMaxHandledInputSize = 256u;
// Bounded heap input cap for 0x04 MatchMode with optional selectedIdentitiesBlob.
inline constexpr size_t kMaxMatchFrameSize =
    mesawire::kRequestHeaderSize + sizeof(mesawire::MatchReqV1) + mesawire::kMaxSelectedIdentitiesSize;
// Bounded stack output buffer for non-queue command responses.
inline constexpr size_t kMaxInlineOutputSize = 256u;
// Inline notification buffer size (fits 0xe3ff8003 v1 = 60 B and >= kMcInlineTotalLimit 63 B).
inline constexpr size_t kNotifyBufSize = 64u;
static_assert(kNotifyBufSize >= mesawire::kMcInlineTotalLimit, "notifyBuf must hold max inline frame");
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
    NotReady,
    Busy,
    LockedOut,
    Unsupported,
    Offline,
    NoMemory,
};

enum class BridgeAction : uint8_t {
    None,
    StartEnroll,
    ContinueEnroll,
    StartMatch,
    RemoveTemplate,
    RemoveUserData,
    Cancel,
    CancelRelease,
};

struct AksContext {
    bool authorized = false;
    bool unlocked = false;
    bool enrollActive = false;
    uint32_t uid = 0;
    uint64_t session = 0;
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

inline void upsertCatacombState(State &state, uint32_t userId, uint32_t stateVal) {
    const size_t count = state.catacombStateCount <= kMaxCatacombStates
        ? state.catacombStateCount : kMaxCatacombStates;
    for (size_t i = 0; i < count; ++i) {
        if (state.catacombStates[i].userId == userId) {
            state.catacombStates[i].state = stateVal;
            return;
        }
    }
    if (count < kMaxCatacombStates) {
        state.catacombStates[count] = {stateVal, userId};
        state.catacombStateCount = count + 1u;
    } else {
        state.catacombStates[kMaxCatacombStates - 1u] = {stateVal, userId};
    }
}

inline bool aksMatches(const AksContext *aks, uint32_t userId, bool allowWildcard) {
    if (!aks || !aks->authorized || !aks->session) return false;
    if (allowWildcard && userId == mesawire::kNoCatacombAllUsers) return true;
    return aks->uid == userId;
}

inline bool needsAksBegin(uint16_t command) {
    switch (command) {
        case mesawire::kCmdEnrollMode:
        case mesawire::kCmdMatchMode:
        case mesawire::kCmdRemoveTemplate:
        case mesawire::kCmdRemoveUserData:
        case mesawire::kCmdPrepareSaveCatacomb:
        case mesawire::kCmdCompleteSaveCatacomb:
        case mesawire::kCmdConfirmSaveCatacomb:
        case mesawire::kCmdGetEnabledForUnlock:
        case mesawire::kCmdSetProtectedConfig:
        case mesawire::kCmdSetSystemProtectedConfig:
        case mesawire::kCmdDropUnlockToken:
            return true;
        default:
            return false;
    }
}

struct DispatchOutput {
    Status status = Status::Offline;
    size_t outLen = 0;
    bool emitNotify = false;
    uint8_t notifyBuf[kNotifyBufSize] = {};
    size_t notifyLen = 0;
    bool dryRunLogged = false;
    DryRunEntry dryRun = {};
    bool catacombStaged = false;
    bool catacombConsumed = false;
    uint64_t saveSequence = 0;
    BridgeAction bridgeAction = BridgeAction::None;
    uint32_t bridgeUserId = 0;
    uint8_t bridgeUuid[mesawire::kUuidSize] = {};
    uint32_t bridgeMatchFlags = 0;
    uint32_t bridgeAcmCtxLen = 0;
    uint8_t bridgeAcmContext[mesawire::kAcmContextMaxSize] = {};
    uint32_t bridgeSelectedCount = 0;
    mesawire::IdentityV1 bridgeSelected[mesawire::kMaxIdentityCount] = {};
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
                                      State &state, Queue *queue, DryRunLogger &logger,
                                      native::NativeState *native,
                                      const AksContext *aks = nullptr) {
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
        case mesawire::kCmdEnrollMode: {
            if (req.inValue != 0u) {
                res.status = Status::BadArgument;
                return res;
            }
            const size_t minPayload = req.version == 1u ? sizeof(mesawire::EnrollReqV1)
                : (req.version == 2u ? sizeof(mesawire::EnrollReqV2) : 0u);
            if (minPayload == 0u || payloadLen < minPayload || payloadAvail < minPayload) {
                res.status = Status::BadArgument;
                return res;
            }
            uint8_t authData[mesawire::kAuthDataSize] = {};
            memcpy(authData, payload + 8u, sizeof(authData));
            mesawire::wipe(authData, sizeof(authData));
            if (mesawire::get32(payload) != 0u) {
                res.status = Status::BadArgument;
                return res;
            }
            const uint32_t userId = mesawire::get32(payload + 4u);
            if (req.version == 2u) {
                mesawire::BioGroupV1 group = {};
                group.groupType = mesawire::get32(payload + 0x30u);
                memcpy(group.groupUuid, payload + 0x34u, mesawire::kUuidSize);
                if (!mesawire::isBuiltinGroup(group)) {
                    res.status = Status::BadArgument;
                    return res;
                }
            }
            const uint32_t enrolled = native ? native->occupiedSlots() : state.enrolledIdentityCount;
            if (enrolled >= mesawire::kMaxIdentityCount) {
                res.status = Status::NoSpace;
                return res;
            }
            // Enforce unlocked session UID and active password-verified enroll window before arming.
            if (!aksMatches(aks, userId, false) || !aks->unlocked || !aks->enrollActive) {
                res.status = Status::NotPermitted;
                return res;
            }
            // Defer clearing catacombStaging/queue until bridge start succeeds (prevents premature wipe).
            res.bridgeAction = BridgeAction::StartEnroll;
            res.bridgeUserId = userId;
            res.outLen = 0;
            res.status = Status::Ok;
            return res;
        }
        case mesawire::kCmdEnrollContinue:
            if (req.version != 1u || req.inValue != 0u || payloadLen != 0u) {
                res.status = Status::BadArgument;
                return res;
            }
            if (native && native->enrollActive && native->enrollPaused) {
                native->enrollPaused = false;
            }
            res.bridgeAction = BridgeAction::ContinueEnroll;
            res.outLen = 0;
            res.status = Status::Ok;
            return res;
        case mesawire::kCmdRemoveTemplate: {
            if (req.version != 1u || req.inValue != 0u || payloadLen < mesawire::kIdentityV1Size ||
                payloadAvail < mesawire::kIdentityV1Size) {
                res.status = Status::BadArgument;
                return res;
            }
            const uint32_t userId = mesawire::get32(payload);
            const uint8_t *uuid = payload + 4u;
            if (!aksMatches(aks, userId, false) || !aks->unlocked) {
                res.status = Status::NotPermitted;
                return res;
            }
            if (!native || !native->findByUserUuid(userId, uuid)) {
                res.status = Status::NotFound;
                return res;
            }
            res.bridgeAction = BridgeAction::RemoveTemplate;
            res.bridgeUserId = userId;
            memcpy(res.bridgeUuid, uuid, mesawire::kUuidSize);
            res.outLen = 0;
            res.status = Status::Ok;
            return res;
        }
        case mesawire::kCmdMatchMode: {
            if (req.version != 1u || req.inValue != 0u || payloadLen < sizeof(mesawire::MatchReqV1) ||
                payloadAvail < sizeof(mesawire::MatchReqV1)) {
                res.status = Status::BadArgument;
                return res;
            }
            const size_t extraLen = payloadLen - sizeof(mesawire::MatchReqV1);
            if (extraLen > mesawire::kMaxSelectedIdentitiesSize ||
                (extraLen % mesawire::kIdentityV1Size) != 0u ||
                (extraLen / mesawire::kIdentityV1Size) > mesawire::kMaxIdentityCount ||
                payloadAvail < payloadLen) {
                res.status = Status::BadArgument;
                return res;
            }
            const uint32_t processedFlags = mesawire::get32(payload);
            const uint32_t userId = mesawire::get32(payload + 4u);
            // Fail-closed: interpret +0x08 as acmCtxLen <= 32 until extend/noBioLockout flows are defined.
            const uint32_t acmCtxLen = mesawire::get32(payload + 8u);
            if (acmCtxLen > mesawire::kAcmContextMaxSize) {
                res.status = Status::BadArgument;
                return res;
            }
            if (!aksMatches(aks, userId, true)) {
                res.status = Status::NotPermitted;
                return res;
            }
            if (native) {
                const bool wasLocked = native->lockout.lockedOut;
                if (native->lockout.isLockedOut(nowNs)) {
                    res.status = Status::LockedOut;
                    return res;
                }
                if (wasLocked && (state.lockStateMask & mesawire::kLockStateBioLockout) != 0u) {
                    state.lockStateMask = uint16_t(state.lockStateMask & ~mesawire::kLockStateBioLockout);
                    if (native::buildLockState(aks ? aks->uid : 0u, state.lockStateMask, nowNs,
                                               res.notifyBuf, sizeof(res.notifyBuf), res.notifyLen)) {
                        res.emitNotify = true;
                    }
                }
            }
            // Defer clearing catacombStaging/queue until bridge start succeeds.
            res.bridgeAction = BridgeAction::StartMatch;
            res.bridgeUserId = userId;
            res.bridgeMatchFlags = processedFlags;
            res.bridgeAcmCtxLen = acmCtxLen;
            if (acmCtxLen > 0u) memcpy(res.bridgeAcmContext, payload + 0x0cu, acmCtxLen);
            const uint32_t selCount = uint32_t(extraLen / mesawire::kIdentityV1Size);
            res.bridgeSelectedCount = selCount;
            for (uint32_t i = 0; i < selCount; ++i) {
                const uint8_t *entry = payload + sizeof(mesawire::MatchReqV1) + i * mesawire::kIdentityV1Size;
                res.bridgeSelected[i].userId = mesawire::get32(entry);
                memcpy(res.bridgeSelected[i].uuid, entry + 4u, mesawire::kUuidSize);
            }
            res.outLen = 0;
            res.status = Status::Ok;
            return res;
        }
        case mesawire::kCmdCancel:
            if (req.version != 1u) {
                res.status = Status::BadArgument;
                return res;
            }
            ++state.cancelCount;
            if (native) native->clearTransient();
            if (queue) queue->cancel();
            res.bridgeAction = BridgeAction::CancelRelease;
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
        case mesawire::kCmdSetProtectedConfig: {
            if (req.version != 1u || req.inValue != 0u ||
                payloadLen < sizeof(mesawire::SetProtectedConfigReqV1) ||
                payloadAvail < sizeof(mesawire::SetProtectedConfigReqV1)) {
                res.status = Status::BadArgument;
                return res;
            }
            uint8_t authData[mesawire::kAuthDataSize] = {};
            memcpy(authData, payload + 0x14u, sizeof(authData));
            mesawire::wipe(authData, sizeof(authData));
            const uint32_t userId = mesawire::get32(payload);
            const uint32_t unlockVal = mesawire::get32(payload + 0x04u);
            const uint32_t identVal = mesawire::get32(payload + 0x08u);
            const uint32_t loginVal = mesawire::get32(payload + 0x0cu);
            const uint32_t applePayVal = mesawire::get32(payload + 0x10u);
            if (!mesawire::isValidProtectedConfigValue(unlockVal) ||
                !mesawire::isValidProtectedConfigValue(identVal) ||
                !mesawire::isValidProtectedConfigValue(loginVal) ||
                !mesawire::isValidProtectedConfigValue(applePayVal)) {
                res.status = Status::BadArgument;
                return res;
            }
            const bool enablingAny = unlockVal == 1u || identVal == 1u ||
                                     loginVal == 1u || applePayVal == 1u;
            if (!aksMatches(aks, userId, false) || !aks->unlocked ||
                (enablingAny && !aks->enrollActive)) {
                res.status = Status::NotPermitted;
                return res;
            }
            mesawire::ProtectedConfigPairV1 pair = native
                ? native->getProtectedConfig(userId) : state.protectedConfig;
            if (unlockVal != mesawire::kProtectedConfigUnchanged) {
                pair.setConfig.unlockEnabled = unlockVal;
                pair.effectiveConfig.unlockEnabled = unlockVal;
            }
            if (identVal != mesawire::kProtectedConfigUnchanged) {
                pair.setConfig.identificationEnabled = identVal;
                pair.effectiveConfig.identificationEnabled = identVal;
            }
            if (loginVal != mesawire::kProtectedConfigUnchanged) {
                pair.setConfig.loginEnabled = loginVal;
                pair.effectiveConfig.loginEnabled = loginVal;
            }
            if (applePayVal != mesawire::kProtectedConfigUnchanged) {
                pair.setConfig.applePayEnabled = applePayVal;
            }
            // Piano has no SEP or Apple Pay support; keep effective applePayEnabled at 0.
            pair.effectiveConfig.applePayEnabled = 0u;
            if (native) {
                auto *slot = native->findOrCreateProtectedConfig(userId);
                if (!slot) {
                    res.status = Status::NoSpace;
                    return res;
                }
                slot->pair = pair;
            } else {
                state.protectedConfig = pair;
            }
            if (!native) state.enabledForUnlock = pair.effectiveConfig.unlockEnabled != 0u;
            res.outLen = 0;
            res.status = Status::Ok;
            return res;
        }
        case mesawire::kCmdDropUnlockToken: {
            if (req.version != 1u || req.inValue != 0u || payloadLen != 0u) {
                res.status = Status::BadArgument;
                return res;
            }
            if (native) native->clearTransient();
            if (queue) queue->cancel();
            state.lockStateMask = uint16_t(state.lockStateMask & ~mesawire::kLockStateUnlockTokenPresent);
            if (native::buildLockState(aks ? aks->uid : 0u, state.lockStateMask, nowNs,
                                       res.notifyBuf, sizeof(res.notifyBuf), res.notifyLen)) {
                res.emitNotify = true;
            }
            res.bridgeAction = BridgeAction::CancelRelease;
            res.outLen = 0;
            res.status = Status::Ok;
            return res;
        }
        case mesawire::kCmdPrepareSaveCatacomb: {
            if (req.inValue != 0u) {
                res.status = Status::BadArgument;
                return res;
            }
            uint32_t userId = 0;
            uint8_t compKey[mesawire::kCatacombComponentV2Size] = {};
            if (!native::parseComponentKey(req.version, payload,
                                           payloadLen < payloadAvail ? payloadLen : payloadAvail,
                                           userId, compKey, false) ||
                payloadLen < (req.version == 1u ? 4u : mesawire::kCatacombComponentV2Size)) {
                res.status = Status::BadArgument;
                return res;
            }
            if (!aksMatches(aks, userId, true) || !aks->unlocked) {
                res.status = Status::NotPermitted;
                return res;
            }
            if (!native) {
                res.status = Status::NotReady;
                return res;
            }
            // Wipe any prior abandoned staging buffer before checking outCap or re-staging.
            native->catacombStaging.clear();
            native->clearPendingHash();
            if (!outBuf || outCap < 4u) {
                res.catacombConsumed = true;
                res.status = Status::NoSpace;
                return res;
            }
            size_t stagedLen = 0;
            if (!native::encodeCatacombBlob(*native, userId, compKey, native->catacombGeneration + 1u,
                                            native->catacombStaging.data,
                                            sizeof(native->catacombStaging.data), stagedLen) ||
                stagedLen == 0u || stagedLen > UINT32_MAX) {
                native->catacombStaging.clear();
                res.catacombConsumed = true;
                res.status = Status::NotReady;
                return res;
            }
            memcpy(native->catacombStaging.key, compKey, sizeof(compKey));
            native->catacombStaging.size = stagedLen;
            native::sha256(native->catacombStaging.data, stagedLen, native->catacombStaging.digest);
            native->catacombStaging.valid = true;
            res.catacombStaged = true;
            res.saveSequence = native->saveSequence;
            mesawire::put32(outBuf, uint32_t(stagedLen));
            res.outLen = 4u;
            res.status = Status::Ok;
            return res;
        }
        case mesawire::kCmdCompleteSaveCatacomb: {
            if (req.inValue != 0u) {
                res.status = Status::BadArgument;
                return res;
            }
            uint32_t userId = 0;
            uint8_t compKey[mesawire::kCatacombComponentV2Size] = {};
            if (!native::parseComponentKey(req.version, payload,
                                           payloadLen < payloadAvail ? payloadLen : payloadAvail,
                                           userId, compKey, false) ||
                payloadLen < (req.version == 1u ? 4u : mesawire::kCatacombComponentV2Size)) {
                res.status = Status::BadArgument;
                return res;
            }
            if (!aksMatches(aks, userId, true) || !aks->unlocked) {
                res.status = Status::NotPermitted;
                return res;
            }
            if (!native || !native->catacombStaging.valid) {
                res.status = Status::NotReady;
                return res;
            }
            if (!native::constantTimeEqual(compKey, native->catacombStaging.key, sizeof(compKey))) {
                native->catacombStaging.clear();
                native->clearPendingHash();
                res.catacombConsumed = true;
                res.status = Status::BadArgument;
                return res;
            }
            if (!outBuf || outCap < native->catacombStaging.size) {
                native->catacombStaging.clear();
                native->clearPendingHash();
                res.catacombConsumed = true;
                res.status = Status::NoSpace;
                return res;
            }
            const size_t n = native->catacombStaging.size;
            memcpy(outBuf, native->catacombStaging.data, n);
            memcpy(native->pendingHash, native->catacombStaging.digest, mesawire::kCatacombHashSize);
            memcpy(native->pendingHashKey, native->catacombStaging.key, sizeof(native->pendingHashKey));
            // The digest is provisional until writeOutput delivers the entire blob.
            res.saveSequence = native->saveSequence;
            native->catacombStaging.clear();
            res.catacombConsumed = true;
            res.outLen = n;
            res.status = Status::Ok;
            return res;
        }
        case mesawire::kCmdConfirmSaveCatacomb: {
            if (req.inValue != 0u) {
                res.status = Status::BadArgument;
                return res;
            }
            uint32_t userId = 0;
            uint8_t compKey[mesawire::kCatacombComponentV2Size] = {};
            if (!native::parseComponentKey(req.version, payload,
                                           payloadLen < payloadAvail ? payloadLen : payloadAvail,
                                           userId, compKey, true) ||
                payloadLen < (req.version == 1u ? 4u : mesawire::kCatacombComponentV2Size)) {
                res.status = Status::BadArgument;
                return res;
            }
            if (!aksMatches(aks, userId, true) || !aks->unlocked) {
                res.status = Status::NotPermitted;
                return res;
            }
            if (!native) {
                res.status = Status::NotReady;
                return res;
            }
            if (userId == mesawire::kNoCatacombAllUsers) {
                native->catacombGlobalCommitNs = nowNs;
                res.outLen = 0;
                res.status = Status::Ok;
                return res;
            }
            if (!native->pendingHashValid) {
                res.status = Status::NotReady;
                return res;
            }
            res.catacombConsumed = true;
            if (!native::constantTimeEqual(compKey, native->pendingHashKey, sizeof(compKey))) {
                native->clearPendingHash();
                res.status = Status::BadArgument;
                return res;
            }
            upsertCatacombState(state, userId, 1u);
            memcpy(state.catacombHash, native->pendingHash, mesawire::kCatacombHashSize);
            state.catacombHashValid = true;
            native->clearPendingHash();
            ++native->catacombGeneration;
            native->catacombDirty = false;
            res.outLen = 0;
            res.status = Status::Ok;
            return res;
        }
        case mesawire::kCmdGetProtectedConfig: {
            if (req.version != 1u || payloadLen < 4u || payloadAvail < 4u) {
                res.status = Status::BadArgument;
                return res;
            }
            if (!outBuf || outCap < sizeof(mesawire::ProtectedConfigPairV1)) {
                res.status = Status::NoSpace;
                return res;
            }
            const uint32_t userId = mesawire::get32(payload);
            const mesawire::ProtectedConfigPairV1 pair = native
                ? native->getProtectedConfig(userId) : state.protectedConfig;
            writeProtectedConfig(outBuf + offsetof(mesawire::ProtectedConfigPairV1, setConfig),
                                 pair.setConfig);
            writeProtectedConfig(outBuf + offsetof(mesawire::ProtectedConfigPairV1, effectiveConfig),
                                 pair.effectiveConfig);
            res.outLen = sizeof(mesawire::ProtectedConfigPairV1);
            res.status = Status::Ok;
            return res;
        }
        case mesawire::kCmdGetEnabledForUnlock:
            if (!outBuf || outCap < 1u) {
                res.status = Status::NoSpace;
                return res;
            }
            outBuf[0] = native
                ? (aks && aks->authorized && aks->session &&
                   native->getProtectedConfig(aks->uid).effectiveConfig.unlockEnabled ? 1u : 0u)
                : (state.enabledForUnlock ? 1u : 0u);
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
            (void)mesawire::get32(payload);
            if (req.version == 2u) {
                mesawire::BioGroupV1 group = {};
                group.groupType = mesawire::get32(payload + 4u);
                memcpy(group.groupUuid, payload + 8u, mesawire::kUuidSize);
                if (!mesawire::isBuiltinGroup(group)) {
                    res.status = Status::BadArgument;
                    return res;
                }
            }
            if (!outBuf || outCap < 4u) {
                res.status = Status::NoSpace;
                return res;
            }
            const uint32_t used = native ? native->occupiedSlots() : state.enrolledIdentityCount;
            const uint32_t freeCount = used < mesawire::kMaxIdentityCount
                ? (mesawire::kMaxIdentityCount - used)
                : 0u;
            mesawire::put32(outBuf, freeCount);
            res.outLen = 4u;
            res.status = Status::Ok;
            return res;
        }
        case mesawire::kCmdGetIdentitiesList: {
            uint32_t userId = 0;
            uint8_t compKey[mesawire::kCatacombComponentV2Size] = {};
            if (!native::parseComponentKey(req.version, payload,
                                           payloadLen < payloadAvail ? payloadLen : payloadAvail,
                                           userId, compKey, true) ||
                payloadLen < (req.version == 1u ? 4u : mesawire::kCatacombComponentV2Size)) {
                res.status = Status::BadArgument;
                return res;
            }
            size_t count = 0u;
            if (native) {
                for (const auto &id : native->identities) {
                    if (id.active && (userId == mesawire::kNoCatacombAllUsers || id.userId == userId)) {
                        ++count;
                    }
                }
            }
            const size_t needed = count * mesawire::kIdentityV1Size;
            if (needed > 0u && (!outBuf || outCap < needed)) {
                res.status = Status::NoSpace;
                return res;
            }
            size_t off = 0u;
            if (native) {
                for (const auto &id : native->identities) {
                    if (!id.active || (userId != mesawire::kNoCatacombAllUsers && id.userId != userId)) {
                        continue;
                    }
                    mesawire::put32(outBuf + off, id.userId);
                    memcpy(outBuf + off + 4u, id.uuid, mesawire::kUuidSize);
                    off += mesawire::kIdentityV1Size;
                }
            }
            res.outLen = off;
            res.status = Status::Ok;
            return res;
        }
        case mesawire::kCmdSetSystemProtectedConfig: {
            const size_t minPayload = req.version == 1u ? sizeof(mesawire::SetSystemProtectedConfigV1)
                : (req.version == 2u ? sizeof(mesawire::SetSystemProtectedConfigV2) : 0u);
            if (minPayload == 0u || payloadLen < minPayload || payloadAvail < minPayload) {
                res.status = Status::BadArgument;
                return res;
            }
            uint8_t expanded[sizeof(mesawire::SetSystemProtectedConfigV2)] = {};
            size_t expandedLen = 0u;
            bool ok = false;
            if (req.version == 1u) {
                ok = mesawire::expandSetSystemProtectedConfigV1ToV2(payload, payloadAvail,
                                                                     expanded, sizeof(expanded),
                                                                     expandedLen);
            } else {
                memcpy(expanded, payload, sizeof(expanded));
                expandedLen = sizeof(expanded);
                ok = true;
            }
            if (!ok || expandedLen != sizeof(mesawire::SetSystemProtectedConfigV2)) {
                mesawire::wipe(expanded, sizeof(expanded));
                res.status = Status::BadArgument;
                return res;
            }
            if (!aks || !aks->authorized || !aks->session || !aks->unlocked || !aks->enrollActive) {
                mesawire::wipe(expanded, sizeof(expanded));
                res.status = Status::NotPermitted;
                return res;
            }
            if (native) {
                memcpy(native->systemProtCfgV2, expanded, sizeof(mesawire::SystemProtectedConfigV2));
                native->systemProtCfgValid = true;
            }
            mesawire::wipe(expanded, sizeof(expanded));
            res.outLen = 0;
            res.status = Status::Ok;
            return res;
        }
        case mesawire::kCmdRemoveUserData: {
            if (req.version != 1u || payloadLen < 4u || payloadAvail < 4u) {
                res.status = Status::BadArgument;
                return res;
            }
            const uint32_t userId = mesawire::get32(payload);
            if (!aksMatches(aks, userId, true) || !aks->unlocked) {
                res.status = Status::NotPermitted;
                return res;
            }
            res.bridgeAction = BridgeAction::RemoveUserData;
            res.bridgeUserId = userId;
            res.outLen = 0;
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
            if (state.systemSleeping) {
                if (native) native->clearTransient();
                if (queue) queue->cancel();
                res.bridgeAction = BridgeAction::CancelRelease;
            }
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

inline DispatchOutput dispatchRequest(bool nativeEnabled, bool hasMesaEntitlement,
                                      const uint8_t *inBuf, size_t inCopiedLen, size_t totalInLen,
                                      uint8_t *outBuf, size_t outCap, uint64_t nowNs,
                                      State &state, Queue *queue, DryRunLogger &logger) {
    return dispatchRequest(nativeEnabled, hasMesaEntitlement, inBuf, inCopiedLen, totalInLen,
                           outBuf, outCap, nowNs, state, queue, logger, nullptr, nullptr);
}

} // namespace pianofp::biometric

#if !defined(PIANO_BIOMETRIC_LOGIC_ONLY)

#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>

class AppleBiometricServicesUserClient;

namespace pianofp::biometric {

struct NativeBridge {
    void *ctx = nullptr;
    bool (*aksBegin)(void *ctx, AksContext &out) = nullptr;
    IOReturn (*startEnroll)(void *ctx, uint32_t userId, uint64_t epoch) = nullptr;
    IOReturn (*continueEnroll)(void *ctx) = nullptr;
    IOReturn (*startMatch)(void *ctx, uint32_t userId, uint32_t flags,
                           const uint8_t *acmCtx, uint32_t acmCtxLen,
                           const mesawire::IdentityV1 *selected, uint32_t selectedCount,
                           uint64_t epoch) = nullptr;
    bool (*aksRemove)(void *ctx, uint32_t fid) = nullptr;
    bool (*sendRemove)(void *ctx, uint32_t fid) = nullptr;
    IOReturn (*cancelOp)(void *ctx, uint64_t epoch, bool forRemoval) = nullptr;
    void (*finishRemoval)(void *ctx, uint64_t epoch) = nullptr;
};

} // namespace pianofp::biometric

class AppleBiometricServices : public IOService {
    OSDeclareDefaultStructors(AppleBiometricServices)

public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;
    IOReturn newUserClient(task_t task, void *security, UInt32 type,
                           OSDictionary *properties, IOUserClient **out) override;
    IOReturn newUserClient(task_t task, void *security, UInt32 type, IOUserClient **out) override;

    void setBridge(const pianofp::biometric::NativeBridge *bridge);
    void setSensorReady(uint64_t epoch, bool ready);
    bool copyNativeIdentities(pianofp::native::NativeIdentity out[mesawire::kMaxIdentityCount],
                              uint32_t &outCount, pianofp::native::LockoutState &outLockout);
    void deactivate();
    void onClientClose(AppleBiometricServicesUserClient *client, bool hasEntitlement);
    uint64_t onSleepCancel();
    void onNativeFinished(uint64_t epoch, pianofp::native::OpStatus status, bool ready);
    void onNativeStatus(uint64_t epoch, uint64_t ordinal);
    void onNativeProgress(uint64_t epoch, uint32_t percent);
    void onNativeEnrolled(uint64_t epoch, const pianofp::native::NativeIdentity &id);
    void onNativeMatched(uint64_t epoch, const pianofp::native::NativeIdentity &id,
                         uint64_t timestampNs, uint8_t *buf);
    void onNativeNoMatch(uint64_t epoch, uint32_t userId, bool lockedOut, uint64_t timestampNs, uint8_t *buf);
    IOReturn removeIdentities(const pianofp::biometric::NativeBridge &bridge,
                              const pianofp::biometric::DispatchOutput &res, uint64_t epoch, bool &changed);
    IOReturn handleCommand(AppleBiometricServicesUserClient *client, bool hasMesaEntitlement,
                           IOExternalMethodArguments *args);

private:
    IOLock *lock_ = nullptr;
    pianofp::biometric::State state_ = {};
    pianofp::native::NativeState *native_ = nullptr;
    pianofp::biometric::Queue *queue_ = nullptr;
    pianofp::biometric::DryRunLogger logger_;
    pianofp::biometric::NativeBridge bridge_ = {};
    AppleBiometricServicesUserClient *activeClient_ = nullptr;
    AppleBiometricServicesUserClient *stagingClient_ = nullptr;
    uint32_t inFlightBridge_ = 0;
    bool hasBridge_ = false;
    bool removing_ = false;
    bool stopping_ = false;

    bool enterBridge(pianofp::biometric::NativeBridge &out);
    void leaveBridge();
    void emitNotification(const uint8_t *msg, size_t len);
    void emitTemplateListUpdated();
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
AppleBiometricServices *startBiometricServices(IOService *provider, const char *bootArgs,
                                               const biometric::NativeBridge *bridge = nullptr);
void stopBiometricServices(AppleBiometricServices *&service);
} // namespace pianofp

#endif // !PIANO_BIOMETRIC_LOGIC_ONLY
