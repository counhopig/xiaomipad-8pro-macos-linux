// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace mesawire {

constexpr uint16_t kBmMagic = 0x4d42u;       // "BM" little-endian
constexpr uint32_t kCmcmMagic = 0x4d434d43u; // "CMCM" little-endian
constexpr uint64_t kCmcmAllowedMask = 0x0040000008000002ULL;
constexpr uint8_t kCmcmMaxCmd = 0x36u;
constexpr uint8_t kCmcmResetSensor = 0x01u;
constexpr uint8_t kCmcmGetProvisioningState = 0x1bu;
constexpr uint8_t kCmcmGetModuleSerialNumber = 0x36u;

constexpr size_t kRequestHeaderSize = 8u;
constexpr size_t kMaxRequestFrameSize = 0x100000u;
constexpr size_t kMcMessageHeaderSize = 0x28u;
constexpr size_t kMcInlineTotalLimit = 0x3fu;
constexpr size_t kMcInlineMaxPayload = kMcInlineTotalLimit - kMcMessageHeaderSize; // 23 bytes

constexpr uint32_t kMaxCmdProtocolVersion = 3u;
constexpr uint32_t kMaxIdentityCount = 5u;
constexpr size_t kMaxModuleSerialSize = 128u;
constexpr size_t kUuidSize = 16u;
constexpr size_t kIdentityV1Size = 20u;
constexpr size_t kBioGroupV1Size = 20u;
constexpr size_t kCatacombComponentV2Size = 24u;
constexpr size_t kAuthDataSize = 40u;
constexpr size_t kAcmContextMaxSize = 32u;
constexpr size_t kMaxSelectedIdentitiesSize = 512u;
constexpr size_t kMaxCatacombBlobSize = 4096u;
constexpr size_t kCatacombHashSize = 32u;
constexpr size_t kCatacombMacSize = 32u;
constexpr uint32_t kCatacombBlobMagic = 0x43415450u; // "PTAC" little-endian
constexpr uint32_t kCatacombBlobVersion = 1u;
constexpr size_t kSetSysProtCfgTailSize = 40u;
constexpr uint32_t kNoCatacombAllUsers = 0xffffffffu;
constexpr uint32_t kProtectedConfigUnchanged = 0xffffffffu;
constexpr uint16_t kLoggingCmdEnableBit = 0x0001u;
constexpr uint16_t kLoggingStateNonSepMask = 0x0002u;
constexpr size_t kCatacombGroupStateEntrySize = 0x1cu; // 28 B stride for opcode 0x50.
constexpr size_t kBioDeviceInfoTransportSize = 16u;
constexpr size_t kBioDeviceInfoSerialSize = 64u;
constexpr size_t kEnrollProgressV1Size = 0xc80u;
constexpr size_t kEnrollProgressV2Size = 0xc98u;
constexpr size_t kEnrollProgressV2PrefixSize = 0xc60u;
constexpr size_t kTemplateListV1Size = 0xc6au;
constexpr size_t kTemplateListV2Size = 0xc99u;
constexpr size_t kBioStatusV1BaseSize = 0x71u;
constexpr size_t kBioStatusV2BaseSize = 0x89u;
constexpr size_t kBioStatusMaxTailSize = 0x7cu;
constexpr uint64_t kBioStatusFingerDown = 0x3fu;
constexpr uint64_t kBioStatusFingerUp = 0x40u;
constexpr uint64_t kBioStatusTemplateListUpdated = 0x49u;
constexpr uint64_t kBioStatusEnrollProgressBase = 0x64u;
constexpr uint32_t kMatchFlagUnlockGate = 0x109u;
constexpr uint32_t kMatchFlagBypass = 0x2000u;
constexpr uint16_t kLockStateLocked = 1u << 0;
constexpr uint16_t kLockStatePasscodeLockout = 1u << 1;
constexpr uint16_t kLockStateBioLockout = 1u << 2;
constexpr uint16_t kLockStateUnlockTokenPresent = 1u << 3;
constexpr uint16_t kLockStateBeforeFirstUnlock = 1u << 4;
constexpr uint16_t kLockStatePasscodeValidated = 1u << 5;
constexpr uint16_t kLockStateIdentLockout = 1u << 6;
constexpr uint16_t kLockStateSyncTemplates = 1u << 7;

// 0x52 GetBioDeviceList built-in internal sensor record constants (26C62).
constexpr uint32_t kBioDeviceTypeBuiltin = 1u;
constexpr uint32_t kBioDeviceGroupTypeBuiltin = 1u;
constexpr uint32_t kBioDeviceFlagRemovable = 1u << 0;
constexpr uint32_t kBioDeviceFlagConnected = 1u << 1;
constexpr uint32_t kBioDeviceFlagAuthorized = 1u << 2;
constexpr uint32_t kBioDeviceFlagsBuiltin = kBioDeviceFlagConnected | kBioDeviceFlagAuthorized; // 6: non-removable, connected, authorized

constexpr uint32_t kMessageTypeVendor = 0xe3ff8000u;

// 0xe3ff8002 match result v2->v1 layout translation constants.
constexpr size_t kMatchResultV1BaseSize = 0xc70u;
constexpr size_t kMatchResultV2BaseSize = 0xc88u;
constexpr size_t kMatchResultPrefixSize = 0x64u;
constexpr size_t kMatchResultGapSize = 0x18u;
constexpr size_t kMatchResultTailOffsetV2 = kMatchResultPrefixSize + kMatchResultGapSize;
constexpr size_t kMatchResultBodySize = kMatchResultV2BaseSize - kMatchResultTailOffsetV2; // 0xc0c
constexpr size_t kMatchResultCountOffsetV1 = 0xc6cu;
constexpr size_t kMatchResultCountOffsetV2 = 0xc84u;
constexpr size_t kMatchResultEntrySize = 4u;

constexpr size_t kSysProtCfgV1GapOffset = 0x1cu;
constexpr size_t kSysProtCfgV1GapSize = 8u;

// ACM biometry matched credential contract (macOS 27.3 / 26C62).
constexpr uint32_t kAcmCredTypeBiometryMatched = 3u;
constexpr uint32_t kAcmEnvBiometryTypePresent = 6u;
constexpr uint32_t kAcmEnvBuiltinBiometry = 30u;
constexpr uint64_t kAcmBioPermissionMask = 0x0002090000000000ULL;
constexpr size_t kAcmBioRequirementCopySize = 0x44u;
constexpr uint32_t kAcmBioFlagCheckParams = 0x001u;
constexpr uint32_t kAcmBioFlagPrearm = 0x002u;
constexpr uint32_t kAcmBioFlagTouchId = 0x004u;
constexpr uint32_t kAcmBioFlagFaceId = 0x008u;
constexpr uint32_t kAcmBioFlagContinuityUsed = 0x100u;
constexpr uint32_t kAcmBioFlagOpticOrContinuity = 0x180u;

enum bm_opcode_t : uint16_t {
    kCmdGetCmdProtocolVersion       = 0x01,
    kCmdResetSensor                 = 0x02,
    kCmdEnrollMode                  = 0x03,
    kCmdMatchMode                   = 0x04,
    kCmdReadCatacombSU              = 0x05,
    kCmdAlignmentData               = 0x08,
    kCmdCancel                      = 0x0c,
    kCmdRemoveTemplate              = 0x0d,
    kCmdEnrollContinue              = 0x0e,
    kCmdRequestMaxIdentityCount     = 0x0f,
    kCmdGetProvisioningState        = 0x10,
    kCmdRequestTopologyOfTemplate   = 0x11,
    kCmdProvisionSensor             = 0x12,
    kCmdDisplayStatusChanged        = 0x14,
    kCmdThermalLevelChanged         = 0x18,
    kCmdGetSignedCalibrationData    = 0x19,
    kCmdGetCalibrationDataInfo      = 0x1a,
    kCmdGetSerialisedTemplates      = 0x1b,
    kCmdGetSensorCalibrationStatus  = 0x1d,
    kCmdTemplatesExistsAtBoot       = 0x1e,
    kCmdPrepareSerialisedTemplates  = 0x1f,
    kCmdSetCalibrationData          = 0x20,
    kCmdRequestCalibrationData      = 0x21,
    kCmdGetModuleSerialNumber       = 0x22,
    kCmdCacheCustomPatch            = 0x24,
    kCmdCalibrateSensorFDET         = 0x25,
    kCmdFingerDetectMode            = 0x26,
    kCmdGetSKSLockState             = 0x27,
    kCmdGetBiometrickitdInfo        = 0x28,
    kCmdDiagnostics                 = 0x29,
    kCmdRequestMessageData          = 0x2b,
    kCmdGetProtectedConfig          = 0x2e,
    kCmdSetProtectedConfig          = 0x2f,
    kCmdGetEnabledForUnlock         = 0x30,
    kCmdNoCatacomb                  = 0x31,
    kCmdGetTemplatesValidity        = 0x32,
    kCmdGetTimestampCollection      = 0x33,
    kCmdGetSensorInfo               = 0x35,
    kCmdIsDisableTheDevGidSet       = 0x36,
    kCmdUnprovisionSensor           = 0x37,
    kCmdGetCatacombId               = 0x38,
    kCmdDropUnlockToken             = 0x39,
    kCmdGetCatacombHash             = 0x3a,
    kCmdGetSensorSerialNumber       = 0x3b,
    kCmdGetCatacombState            = 0x3c,
    kCmdPrepareSaveCatacomb         = 0x3d,
    kCmdCompleteSaveCatacomb        = 0x3e,
    kCmdConfirmSaveCatacomb         = 0x3f,
    kCmdLoadCatacomb                = 0x40,
    kCmdGetFreeIdentityCount        = 0x41,
    kCmdGetIdentitiesList           = 0x42,
    kCmdGetSystemProtectedConfig    = 0x43,
    kCmdSetSystemProtectedConfig    = 0x44,
    kCmdEnableBackgroundFdet        = 0x45,
    kCmdTouchIDButtonPressed        = 0x46,
    kCmdRemoveUserData              = 0x48,
    kCmdForceBioLockout             = 0x49,
    kCmdSaveBioLockoutRecord        = 0x4a,
    kCmdLoadBioLockoutRecord        = 0x4b,
    kCmdIsXARTAvailable             = 0x4c,
    kCmdSeaCookieHandleMessage      = 0x4d,
    kCmdGetLastMatchEvent           = 0x4e,
    kCmdGetLastWakeFromHibernation  = 0x4f,
    kCmdGetCatacombGroupState       = 0x50,
    kCmdGetIdentityRecords          = 0x51,
    kCmdGetBioDeviceList            = 0x52,
    kCmdIsSensorReady               = 0x53,
    kCmdGetBioDeviceInfo            = 0x54,
    kCmdGetBioDeviceSensorInfo      = 0x55,
    kCmdGetBioDeviceCalibrationData = 0x56,
    // 26C62 AppleMesaSEPDriver::enumMesaCommandToString opcode table.
    kCmdSystemSleepStateChanged     = 0x57,
    kCmdSetFactoryOptions           = 0x59,
    kCmdPhysicalPresence            = 0x5a,
    kCmdGetFactoryOptions           = 0x5b,
    kCmdSetMSRkDataCommand          = 0x5c,
    kCmdSetSensorPowerCommand       = 0x5d,
    kCmdLoadANENetCommand           = 0x5e,
    kCmdGetSBIOInfoCommand          = 0x5f,
    kCmdSetLoggingDataCommand       = 0x60,
    kCmdGetLoggingDataCommand       = 0x61,
    kCmdBiometricCommandCount       = 0x62,
};

enum McNotifyCode : uint32_t {
    kMsgBioStatus          = 0xe3ff8001u,
    kMsgMatchResult        = 0xe3ff8002u,
    kMsgEnrollResult       = 0xe3ff8003u,
    kMsgStatistics         = 0xe3ff8004u,
    kMsgSensorStatus       = 0xe3ff8005u,
    kMsgButtonPressed      = 0xe3ff8006u,
    kMsgButtonReleased     = 0xe3ff8007u,
    kMsgLogging            = 0xe3ff8008u,
    kMsgReserved09         = 0xe3ff8009u,
    kMsgLockState          = 0xe3ff800au,
    kMsgMatchEvent         = 0xe3ff800bu,
    kMsgAccessoryChanged   = 0xe3ff800cu,
    kMsgServiceReady       = 0xe3ff800du,
    kMsgReserved0e         = 0xe3ff800eu,
    kMsgAccessoryIntReport = 0xe3ff800fu,
    kMsgReserved10         = 0xe3ff8010u,
};

struct __attribute__((packed)) BmHeader {
    uint16_t magic;
    uint16_t command;
    uint16_t version;
    uint16_t inValue;
};
static_assert(sizeof(BmHeader) == 8, "BmHeader must be 8 bytes");
static_assert(offsetof(BmHeader, magic) == 0, "BmHeader.magic offset");
static_assert(offsetof(BmHeader, command) == 2, "BmHeader.command offset");
static_assert(offsetof(BmHeader, version) == 4, "BmHeader.version offset");
static_assert(offsetof(BmHeader, inValue) == 6, "BmHeader.inValue offset");

struct __attribute__((packed)) CmcmHeader {
    uint32_t magic;
    uint8_t legacyCmd;
    uint8_t inValue;
    uint16_t ignored; // Callers may leave bytes +6/+7 uninitialized.
};
static_assert(sizeof(CmcmHeader) == 8, "CmcmHeader must be 8 bytes");
static_assert(offsetof(CmcmHeader, magic) == 0, "CmcmHeader.magic offset");
static_assert(offsetof(CmcmHeader, legacyCmd) == 4, "CmcmHeader.legacyCmd offset");
static_assert(offsetof(CmcmHeader, inValue) == 5, "CmcmHeader.inValue offset");
static_assert(offsetof(CmcmHeader, ignored) == 6, "CmcmHeader.ignored offset");

struct __attribute__((packed)) McMessageHeader {
    uint64_t ticket;
    uint32_t type;
    uint32_t version;
    uint64_t timestamp;
    uint64_t ordinal;
    uint64_t dataLength;
};
static_assert(sizeof(McMessageHeader) == 0x28, "McMessageHeader must be 40 bytes");
static_assert(offsetof(McMessageHeader, ticket) == 0x00, "McMessageHeader.ticket offset");
static_assert(offsetof(McMessageHeader, type) == 0x08, "McMessageHeader.type offset");
static_assert(offsetof(McMessageHeader, version) == 0x0c, "McMessageHeader.version offset");
static_assert(offsetof(McMessageHeader, timestamp) == 0x10, "McMessageHeader.timestamp offset");
static_assert(offsetof(McMessageHeader, ordinal) == 0x18, "McMessageHeader.ordinal offset");
static_assert(offsetof(McMessageHeader, dataLength) == 0x20, "McMessageHeader.dataLength offset");

struct __attribute__((packed)) LockStateV1 {
    uint32_t userId;
    uint16_t stateMask;
};
static_assert(sizeof(LockStateV1) == 6, "LockStateV1 must be 6 bytes");
static_assert(offsetof(LockStateV1, userId) == 0x00, "LockStateV1.userId offset");
static_assert(offsetof(LockStateV1, stateMask) == 0x04, "LockStateV1.stateMask offset");

struct __attribute__((packed)) MatchEventV1 {
    uint64_t timestamp;
    uint8_t matched;
    uint8_t identity[kIdentityV1Size];
};
static_assert(sizeof(MatchEventV1) == 0x1d, "MatchEventV1 must be 29 bytes");
static_assert(offsetof(MatchEventV1, timestamp) == 0x00, "MatchEventV1.timestamp offset");
static_assert(offsetof(MatchEventV1, matched) == 0x08, "MatchEventV1.matched offset");
static_assert(offsetof(MatchEventV1, identity) == 0x09, "MatchEventV1.identity offset");

struct __attribute__((packed)) SensorInfoV1 {
    uint32_t version;
    uint32_t size;
    uint32_t sensorState;
};
static_assert(sizeof(SensorInfoV1) == 0x0c, "SensorInfoV1 must be 12 bytes");
static_assert(offsetof(SensorInfoV1, version) == 0x00, "SensorInfoV1.version offset");
static_assert(offsetof(SensorInfoV1, size) == 0x04, "SensorInfoV1.size offset");
static_assert(offsetof(SensorInfoV1, sensorState) == 0x08, "SensorInfoV1.sensorState offset");

struct __attribute__((packed)) CatacombHashV1 {
    uint8_t valid;
    uint8_t hash[kCatacombHashSize];
};
static_assert(sizeof(CatacombHashV1) == 0x21, "CatacombHashV1 must be 33 bytes");
static_assert(offsetof(CatacombHashV1, valid) == 0x00, "CatacombHashV1.valid offset");
static_assert(offsetof(CatacombHashV1, hash) == 0x01, "CatacombHashV1.hash offset");

struct __attribute__((packed)) CatacombStateV1 {
    uint32_t state;
    uint32_t userId;
};
static_assert(sizeof(CatacombStateV1) == 8, "CatacombStateV1 must be 8 bytes");
static_assert(offsetof(CatacombStateV1, state) == 0x00, "CatacombStateV1.state offset");
static_assert(offsetof(CatacombStateV1, userId) == 0x04, "CatacombStateV1.userId offset");

// Opaque 28-byte (0x1c) entry stride expected by 26C62 opcode 0x50 (GetCatacombGroupState).
struct __attribute__((packed)) CatacombGroupStateV1 {
    uint8_t opaque[kCatacombGroupStateEntrySize];
};
static_assert(sizeof(CatacombGroupStateV1) == 0x1c, "CatacombGroupStateV1 must be 28 bytes");

// 20-byte (0x14) device selector payload for opcode 0x54 (GetBioDeviceInfo).
struct __attribute__((packed)) BioDeviceQueryV1 {
    uint32_t type;
    uint8_t uuid[kUuidSize];
};
static_assert(sizeof(BioDeviceQueryV1) == 0x14, "BioDeviceQueryV1 must be 20 bytes");
static_assert(offsetof(BioDeviceQueryV1, type) == 0x00, "BioDeviceQueryV1.type offset");
static_assert(offsetof(BioDeviceQueryV1, uuid) == 0x04, "BioDeviceQueryV1.uuid offset");

// Packed 83-byte (0x53) external accessory metadata payload returned by opcode 0x54.
struct __attribute__((packed)) BioDeviceInfoV1 {
    uint8_t valid;
    uint16_t productId;
    char transport[kBioDeviceInfoTransportSize];
    char serialNumber[kBioDeviceInfoSerialSize];
};
static_assert(sizeof(BioDeviceInfoV1) == 0x53, "BioDeviceInfoV1 must be 83 bytes");
static_assert(offsetof(BioDeviceInfoV1, valid) == 0x00, "BioDeviceInfoV1.valid offset");
static_assert(offsetof(BioDeviceInfoV1, productId) == 0x01, "BioDeviceInfoV1.productId offset");
static_assert(offsetof(BioDeviceInfoV1, transport) == 0x03, "BioDeviceInfoV1.transport offset");
static_assert(offsetof(BioDeviceInfoV1, serialNumber) == 0x13, "BioDeviceInfoV1.serialNumber offset");

// 16-byte per-user protected configuration returned twice (set, effective) by opcode 0x2e.
struct __attribute__((packed)) ProtectedConfigV1 {
    uint32_t unlockEnabled;
    uint32_t identificationEnabled;
    uint32_t loginEnabled;
    uint32_t applePayEnabled;
};
static_assert(sizeof(ProtectedConfigV1) == 0x10, "ProtectedConfigV1 must be 16 bytes");
static_assert(offsetof(ProtectedConfigV1, unlockEnabled) == 0x00, "ProtectedConfigV1.unlockEnabled offset");
static_assert(offsetof(ProtectedConfigV1, identificationEnabled) == 0x04, "ProtectedConfigV1.identificationEnabled offset");
static_assert(offsetof(ProtectedConfigV1, loginEnabled) == 0x08, "ProtectedConfigV1.loginEnabled offset");
static_assert(offsetof(ProtectedConfigV1, applePayEnabled) == 0x0c, "ProtectedConfigV1.applePayEnabled offset");

struct __attribute__((packed)) ProtectedConfigPairV1 {
    ProtectedConfigV1 setConfig;
    ProtectedConfigV1 effectiveConfig;
};
static_assert(sizeof(ProtectedConfigPairV1) == 0x20, "ProtectedConfigPairV1 must be 32 bytes");
static_assert(offsetof(ProtectedConfigPairV1, setConfig) == 0x00, "ProtectedConfigPairV1.setConfig offset");
static_assert(offsetof(ProtectedConfigPairV1, effectiveConfig) == 0x10, "ProtectedConfigPairV1.effectiveConfig offset");

// Canonical 20-byte (0x14) biometric group descriptor shared across 0x03 v2,
// 0x3d..0x3f v2, 0x41 v2, 0x52, and 0xe3ff8003 v2 (groupType precedes groupUuid).
struct __attribute__((packed)) BioGroupV1 {
    uint32_t groupType;
    uint8_t groupUuid[kUuidSize];
};
static_assert(sizeof(BioGroupV1) == kBioGroupV1Size, "BioGroupV1 must be 20 bytes");
static_assert(offsetof(BioGroupV1, groupType) == 0x00, "BioGroupV1.groupType offset");
static_assert(offsetof(BioGroupV1, groupUuid) == 0x04, "BioGroupV1.groupUuid offset");

struct __attribute__((packed)) IdentityV1 {
    uint32_t userId;
    uint8_t uuid[kUuidSize];
};
static_assert(sizeof(IdentityV1) == kIdentityV1Size, "IdentityV1 must be 20 bytes");
static_assert(offsetof(IdentityV1, userId) == 0x00, "IdentityV1.userId offset");
static_assert(offsetof(IdentityV1, uuid) == 0x04, "IdentityV1.uuid offset");

struct __attribute__((packed)) CatacombComponentV2 {
    uint32_t userId;
    BioGroupV1 group;
};
static_assert(sizeof(CatacombComponentV2) == kCatacombComponentV2Size, "CatacombComponentV2 must be 24 bytes");
static_assert(offsetof(CatacombComponentV2, userId) == 0x00, "CatacombComponentV2.userId offset");
static_assert(offsetof(CatacombComponentV2, group) == 0x04, "CatacombComponentV2.group offset");

// 24-byte (0x18) version-2 request payload for opcode 0x41 (GetFreeIdentityCount).
struct __attribute__((packed)) FreeIdentityCountReqV2 {
    uint32_t userId;
    BioGroupV1 group;
};
static_assert(sizeof(FreeIdentityCountReqV2) == 0x18, "FreeIdentityCountReqV2 must be 24 bytes");
static_assert(offsetof(FreeIdentityCountReqV2, userId) == 0x00, "FreeIdentityCountReqV2.userId offset");
static_assert(offsetof(FreeIdentityCountReqV2, group) == 0x04, "FreeIdentityCountReqV2.group offset");
static_assert(offsetof(FreeIdentityCountReqV2, group) + offsetof(BioGroupV1, groupType) == 0x04,
              "FreeIdentityCountReqV2.group.groupType offset");
static_assert(offsetof(FreeIdentityCountReqV2, group) + offsetof(BioGroupV1, groupUuid) == 0x08,
              "FreeIdentityCountReqV2.group.groupUuid offset");

struct __attribute__((packed)) EnrollReqV1 {
    uint32_t reserved;
    uint32_t userId;
    uint8_t authData[kAuthDataSize];
};
static_assert(sizeof(EnrollReqV1) == 0x30, "EnrollReqV1 must be 48 bytes");
static_assert(offsetof(EnrollReqV1, reserved) == 0x00, "EnrollReqV1.reserved offset");
static_assert(offsetof(EnrollReqV1, userId) == 0x04, "EnrollReqV1.userId offset");
static_assert(offsetof(EnrollReqV1, authData) == 0x08, "EnrollReqV1.authData offset");

struct __attribute__((packed)) EnrollReqV2 {
    uint32_t reserved;
    uint32_t userId;
    uint8_t authData[kAuthDataSize];
    BioGroupV1 group;
};
static_assert(sizeof(EnrollReqV2) == 0x44, "EnrollReqV2 must be 68 bytes");
static_assert(offsetof(EnrollReqV2, reserved) == 0x00, "EnrollReqV2.reserved offset");
static_assert(offsetof(EnrollReqV2, userId) == 0x04, "EnrollReqV2.userId offset");
static_assert(offsetof(EnrollReqV2, authData) == 0x08, "EnrollReqV2.authData offset");
static_assert(offsetof(EnrollReqV2, group) == 0x30, "EnrollReqV2.group offset");

struct __attribute__((packed)) MatchCredSetBodyV1 {
    uint32_t acmCtxLen;
    uint8_t acmContext[kAcmContextMaxSize];
    uint8_t reserved[24];
};
static_assert(sizeof(MatchCredSetBodyV1) == 0x3c, "MatchCredSetBodyV1 must be 60 bytes");
static_assert(offsetof(MatchCredSetBodyV1, acmCtxLen) == 0x00, "MatchCredSetBodyV1.acmCtxLen offset");
static_assert(offsetof(MatchCredSetBodyV1, acmContext) == 0x04, "MatchCredSetBodyV1.acmContext offset");
static_assert(offsetof(MatchCredSetBodyV1, reserved) == 0x24, "MatchCredSetBodyV1.reserved offset");

struct __attribute__((packed)) MatchReqV1 {
    uint32_t processedFlags;
    uint32_t userId;
    uint8_t body[0x3c];
};
static_assert(sizeof(MatchReqV1) == 0x44, "MatchReqV1 must be 68 bytes");
static_assert(offsetof(MatchReqV1, processedFlags) == 0x00, "MatchReqV1.processedFlags offset");
static_assert(offsetof(MatchReqV1, userId) == 0x04, "MatchReqV1.userId offset");
static_assert(offsetof(MatchReqV1, body) == 0x08, "MatchReqV1.body offset");

struct __attribute__((packed)) SetProtectedConfigReqV1 {
    uint32_t userId;
    ProtectedConfigV1 config;
    uint8_t authData[kAuthDataSize];
};
static_assert(sizeof(SetProtectedConfigReqV1) == 0x3c, "SetProtectedConfigReqV1 must be 60 bytes");
static_assert(offsetof(SetProtectedConfigReqV1, userId) == 0x00, "SetProtectedConfigReqV1.userId offset");
static_assert(offsetof(SetProtectedConfigReqV1, config) == 0x04, "SetProtectedConfigReqV1.config offset");
static_assert(offsetof(SetProtectedConfigReqV1, authData) == 0x14, "SetProtectedConfigReqV1.authData offset");

struct __attribute__((packed)) EnrollResultV1 {
    uint32_t userId;
    uint8_t identityUuid[kUuidSize];
};
static_assert(sizeof(EnrollResultV1) == 0x14, "EnrollResultV1 must be 20 bytes");
static_assert(offsetof(EnrollResultV1, userId) == 0x00, "EnrollResultV1.userId offset");
static_assert(offsetof(EnrollResultV1, identityUuid) == 0x04, "EnrollResultV1.identityUuid offset");

struct __attribute__((packed)) EnrollResultV2 {
    uint32_t userId;
    uint8_t identityUuid[kUuidSize];
    BioGroupV1 group;
};
static_assert(sizeof(EnrollResultV2) == 0x28, "EnrollResultV2 must be 40 bytes");
static_assert(offsetof(EnrollResultV2, userId) == 0x00, "EnrollResultV2.userId offset");
static_assert(offsetof(EnrollResultV2, identityUuid) == 0x04, "EnrollResultV2.identityUuid offset");
static_assert(offsetof(EnrollResultV2, group) == 0x14, "EnrollResultV2.group offset");

// Authenticated sealed catacomb metadata container (0x3d..0x3f).
struct __attribute__((packed)) CatacombEntryV1 {
    uint32_t userId;
    uint32_t fid;
    uint8_t uuid[kUuidSize];
    uint64_t createdNs;
};
static_assert(sizeof(CatacombEntryV1) == 0x20, "CatacombEntryV1 must be 32 bytes");
static_assert(offsetof(CatacombEntryV1, userId) == 0x00, "CatacombEntryV1.userId offset");
static_assert(offsetof(CatacombEntryV1, fid) == 0x04, "CatacombEntryV1.fid offset");
static_assert(offsetof(CatacombEntryV1, uuid) == 0x08, "CatacombEntryV1.uuid offset");
static_assert(offsetof(CatacombEntryV1, createdNs) == 0x18, "CatacombEntryV1.createdNs offset");

struct __attribute__((packed)) CatacombBlobHeaderV1 {
    uint32_t magic;
    uint32_t version;
    uint32_t userId;
    BioGroupV1 group;
    uint64_t generation;
    uint32_t entryCount;
    uint32_t reserved;
    uint8_t mac[kCatacombMacSize];
};
static_assert(sizeof(CatacombBlobHeaderV1) == 0x50, "CatacombBlobHeaderV1 must be 80 bytes");
static_assert(offsetof(CatacombBlobHeaderV1, magic) == 0x00, "CatacombBlobHeaderV1.magic offset");
static_assert(offsetof(CatacombBlobHeaderV1, version) == 0x04, "CatacombBlobHeaderV1.version offset");
static_assert(offsetof(CatacombBlobHeaderV1, userId) == 0x08, "CatacombBlobHeaderV1.userId offset");
static_assert(offsetof(CatacombBlobHeaderV1, group) == 0x0c, "CatacombBlobHeaderV1.group offset");
static_assert(offsetof(CatacombBlobHeaderV1, generation) == 0x20, "CatacombBlobHeaderV1.generation offset");
static_assert(offsetof(CatacombBlobHeaderV1, entryCount) == 0x28, "CatacombBlobHeaderV1.entryCount offset");
static_assert(offsetof(CatacombBlobHeaderV1, reserved) == 0x2c, "CatacombBlobHeaderV1.reserved offset");
static_assert(offsetof(CatacombBlobHeaderV1, mac) == 0x30, "CatacombBlobHeaderV1.mac offset");

// Packed 44-byte (0x2c) device entry returned by opcode 0x52 (GetBioDeviceList).
struct __attribute__((packed)) BioDeviceRecordV1 {
    uint32_t type;
    uint8_t uuid[kUuidSize];
    uint32_t groupType;
    uint8_t groupUuid[kUuidSize];
    uint32_t flags;
};
static_assert(sizeof(BioDeviceRecordV1) == 0x2c, "BioDeviceRecordV1 must be 44 bytes");
static_assert(offsetof(BioDeviceRecordV1, type) == 0x00, "BioDeviceRecordV1.type offset");
static_assert(offsetof(BioDeviceRecordV1, uuid) == 0x04, "BioDeviceRecordV1.uuid offset");
static_assert(offsetof(BioDeviceRecordV1, groupType) == 0x14, "BioDeviceRecordV1.groupType offset");
static_assert(offsetof(BioDeviceRecordV1, groupUuid) == 0x18, "BioDeviceRecordV1.groupUuid offset");
static_assert(offsetof(BioDeviceRecordV1, flags) == 0x28, "BioDeviceRecordV1.flags offset");

// Outer sizes (28/36/68/76 B) and the 8-byte v1->v2 gap at +0x1c are fixed on
// the 26C62 driver boundary; inner bytes are SEP-opaque pass-through payloads.
struct __attribute__((packed)) SystemProtectedConfigV1 {
    uint8_t opaque[0x1c];
};
static_assert(sizeof(SystemProtectedConfigV1) == 0x1c, "SystemProtectedConfigV1 must be 28 bytes");

struct __attribute__((packed)) SystemProtectedConfigV2 {
    uint8_t opaqueV1[0x1c];
    uint8_t opaqueV2Ext[kSysProtCfgV1GapSize];
};
static_assert(sizeof(SystemProtectedConfigV2) == 0x24, "SystemProtectedConfigV2 must be 36 bytes");
static_assert(offsetof(SystemProtectedConfigV2, opaqueV2Ext) == 0x1c, "SystemProtectedConfigV2.opaqueV2Ext offset");

struct __attribute__((packed)) SetSystemProtectedConfigV1 {
    SystemProtectedConfigV1 config;
    uint8_t opaqueTail[kSetSysProtCfgTailSize];
};
static_assert(sizeof(SetSystemProtectedConfigV1) == 0x44, "SetSystemProtectedConfigV1 must be 68 bytes");
static_assert(offsetof(SetSystemProtectedConfigV1, opaqueTail) == 0x1c, "SetSystemProtectedConfigV1.opaqueTail offset");

struct __attribute__((packed)) SetSystemProtectedConfigV2 {
    SystemProtectedConfigV2 config;
    uint8_t opaqueTail[kSetSysProtCfgTailSize];
};
static_assert(sizeof(SetSystemProtectedConfigV2) == 0x4c, "SetSystemProtectedConfigV2 must be 76 bytes");
static_assert(offsetof(SetSystemProtectedConfigV2, opaqueTail) == 0x24, "SetSystemProtectedConfigV2.opaqueTail offset");

struct __attribute__((packed)) AcmBiometryMatchedData {
    uint32_t flags;
    uint8_t identity[16];
    uint8_t catacombUuid[kUuidSize];
    uint8_t dbHash[kCatacombHashSize];
    uint32_t reserved;
    uint8_t keybagUuid[kUuidSize];
    uint8_t trailing[217];
};
static_assert(sizeof(AcmBiometryMatchedData) == 0x131, "AcmBiometryMatchedData must be 305 bytes");
static_assert(offsetof(AcmBiometryMatchedData, flags) == 0x00, "AcmBiometryMatchedData.flags offset");
static_assert(offsetof(AcmBiometryMatchedData, identity) == 0x04, "AcmBiometryMatchedData.identity offset");
static_assert(offsetof(AcmBiometryMatchedData, catacombUuid) == 0x14, "AcmBiometryMatchedData.catacombUuid offset");
static_assert(offsetof(AcmBiometryMatchedData, dbHash) == 0x24, "AcmBiometryMatchedData.dbHash offset");
static_assert(offsetof(AcmBiometryMatchedData, reserved) == 0x44, "AcmBiometryMatchedData.reserved offset");
static_assert(offsetof(AcmBiometryMatchedData, keybagUuid) == 0x48, "AcmBiometryMatchedData.keybagUuid offset");
static_assert(offsetof(AcmBiometryMatchedData, trailing) == 0x58, "AcmBiometryMatchedData.trailing offset");

inline uint16_t get16(const void *in) {
    const auto *p = static_cast<const uint8_t *>(in);
    return uint16_t(uint16_t(p[0]) | (uint16_t(p[1]) << 8));
}

inline uint32_t get32(const void *in) {
    const auto *p = static_cast<const uint8_t *>(in);
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

inline uint64_t get64(const void *in) {
    const auto *p = static_cast<const uint8_t *>(in);
    return uint64_t(get32(p)) | (uint64_t(get32(p + 4)) << 32);
}

inline void put16(void *out, uint16_t v) {
    auto *p = static_cast<uint8_t *>(out);
    p[0] = uint8_t(v);
    p[1] = uint8_t(v >> 8);
}

inline void put32(void *out, uint32_t v) {
    auto *p = static_cast<uint8_t *>(out);
    for (unsigned i = 0; i < 4u; ++i) p[i] = uint8_t(v >> (i * 8u));
}

inline void put64(void *out, uint64_t v) {
    auto *p = static_cast<uint8_t *>(out);
    put32(p, uint32_t(v));
    put32(p + 4, uint32_t(v >> 32));
}

inline void wipe(void *out, size_t n) {
    if (!out || n == 0) return;
    auto *p = static_cast<volatile uint8_t *>(out);
    while (n--) *p++ = 0;
#if defined(__GNUC__) || defined(__clang__)
    __asm__ volatile("" : : "r"(out) : "memory");
#endif
}

inline bool disjointOrSame(const uint8_t *src, size_t srcLen, const uint8_t *dst, size_t dstLen) {
    if (src == dst) return true;
    const uintptr_t s = reinterpret_cast<uintptr_t>(src);
    const uintptr_t d = reinterpret_cast<uintptr_t>(dst);
    return (s < d && srcLen <= d - s) || (d < s && dstLen <= s - d);
}

constexpr bool isAllowedCmcmCmd(uint8_t legacyCmd) {
    return legacyCmd <= kCmcmMaxCmd && ((1ULL << legacyCmd) & kCmcmAllowedMask) != 0;
}

constexpr uint16_t mapCmcmCommand(uint8_t legacyCmd) {
    return legacyCmd == kCmcmResetSensor ? uint16_t(kCmdResetSensor)
         : legacyCmd == kCmcmGetProvisioningState ? uint16_t(kCmdGetProvisioningState)
         : legacyCmd == kCmcmGetModuleSerialNumber ? uint16_t(kCmdGetModuleSerialNumber)
         : uint16_t(0);
}

inline bool isZeroBytes(const uint8_t *p, size_t n) {
    uint8_t acc = 0;
    for (size_t i = 0; i < n; ++i) acc |= p[i];
    return acc == 0;
}

inline bool isBuiltinGroup(const BioGroupV1 &g) {
    return g.groupType == kBioDeviceGroupTypeBuiltin && isZeroBytes(g.groupUuid, kUuidSize);
}

inline bool isValidProtectedConfigValue(uint32_t v) {
    return v == 0u || v == 1u || v == kProtectedConfigUnchanged;
}

inline bool isValidBmOpcode(uint16_t command) {
    return command >= kCmdGetCmdProtocolVersion && command < kCmdBiometricCommandCount;
}

constexpr bool isValidNotifyCode(uint32_t type) {
    return type >= kMsgBioStatus && type <= kMsgReserved10;
}

constexpr bool isInlineMessage(size_t dataLength) {
    return dataLength <= kMcInlineMaxPayload;
}

constexpr bool requiresTicket(size_t dataLength) {
    return dataLength > kMcInlineMaxPayload;
}

enum class FrameKind : uint8_t { Invalid, Bm, Cmcm };

struct ParsedRequest {
    FrameKind kind = FrameKind::Invalid;
    uint16_t command = 0;
    uint16_t version = 0;
    uint16_t inValue = 0;
    size_t payloadOffset = 0;
    size_t payloadLength = 0;
};

inline bool parseRequestHeader(const uint8_t *buf, size_t len, ParsedRequest &out,
                               size_t maxFrameSize = kMaxRequestFrameSize) {
    out = {};
    if (!buf || len < kRequestHeaderSize || len > maxFrameSize) return false;
    if (get32(buf) == kCmcmMagic) {
        const uint8_t legacyCmd = buf[4];
        if (len != kRequestHeaderSize || !isAllowedCmcmCmd(legacyCmd)) return false;
        out.kind = FrameKind::Cmcm;
        out.command = mapCmcmCommand(legacyCmd);
        out.version = 1;
        out.inValue = buf[5]; // Bytes +6/+7 are intentionally ignored.
        out.payloadOffset = kRequestHeaderSize;
        out.payloadLength = 0;
        return out.command != 0;
    }
    if (get16(buf) == kBmMagic) {
        const uint16_t command = get16(buf + 2);
        if (!isValidBmOpcode(command)) return false;
        out.kind = FrameKind::Bm;
        out.command = command;
        out.version = get16(buf + 4);
        out.inValue = get16(buf + 6);
        out.payloadOffset = kRequestHeaderSize;
        out.payloadLength = len - kRequestHeaderSize;
        return true;
    }
    return false;
}

inline bool encodeBmRequest(uint8_t *out, size_t outCap, uint16_t command, uint16_t version,
                            uint16_t inValue, const uint8_t *payload, size_t payloadLen,
                            size_t &outLen, size_t maxFrameSize = kMaxRequestFrameSize) {
    outLen = 0;
    if (!out || outCap < kRequestHeaderSize || maxFrameSize < kRequestHeaderSize ||
        !isValidBmOpcode(command)) {
        return false;
    }
    if (payloadLen > outCap - kRequestHeaderSize || payloadLen > maxFrameSize - kRequestHeaderSize) return false;
    if (payloadLen > 0 && !payload) return false;
    if (payloadLen > 0) memmove(out + kRequestHeaderSize, payload, payloadLen);
    put16(out, kBmMagic);
    put16(out + 2, command);
    put16(out + 4, version);
    put16(out + 6, inValue);
    outLen = kRequestHeaderSize + payloadLen;
    return true;
}

inline bool encodeCmcmRequest(uint8_t *out, size_t outCap, uint8_t legacyCmd,
                              uint8_t inValue = 0, uint16_t padBytes = 0) {
    if (!out || outCap < kRequestHeaderSize || !isAllowedCmcmCmd(legacyCmd)) return false;
    put32(out, kCmcmMagic);
    out[4] = legacyCmd;
    out[5] = inValue;
    put16(out + 6, padBytes);
    return true;
}

inline bool encodeMcMessage(uint8_t *out, size_t outCap, uint64_t ticket, uint32_t type,
                            uint32_t version, uint64_t timestamp, uint64_t ordinal,
                            const uint8_t *payload, size_t dataLength, size_t &outLen) {
    outLen = 0;
    if (!out || outCap < kMcMessageHeaderSize || !isValidNotifyCode(type)) return false;
    if (isInlineMessage(dataLength)) {
        if (ticket != 0 || dataLength > outCap - kMcMessageHeaderSize) return false;
        if (dataLength > 0 && !payload) return false;
        if (dataLength > 0) memmove(out + kMcMessageHeaderSize, payload, dataLength);
        outLen = kMcMessageHeaderSize + dataLength;
    } else {
        if (ticket == 0) return false;
        outLen = kMcMessageHeaderSize;
    }
    put64(out, ticket);
    put32(out + 0x08, type);
    put32(out + 0x0c, version);
    put64(out + 0x10, timestamp);
    put64(out + 0x18, ordinal);
    put64(out + 0x20, uint64_t(dataLength));
    return true;
}

inline bool parseMcMessageHeader(const uint8_t *buf, size_t len, McMessageHeader &out,
                                 size_t &inlinePayloadLen) {
    out = {};
    inlinePayloadLen = 0;
    if (!buf || len < kMcMessageHeaderSize) return false;
    const uint64_t ticket = get64(buf);
    const uint32_t type = get32(buf + 0x08);
    const uint32_t version = get32(buf + 0x0c);
    const uint64_t timestamp = get64(buf + 0x10);
    const uint64_t ordinal = get64(buf + 0x18);
    const uint64_t dataLength = get64(buf + 0x20);
    if (!isValidNotifyCode(type)) return false;
    if (ticket == 0) {
        if (dataLength > kMcInlineMaxPayload) return false;
        const size_t payloadBytes = static_cast<size_t>(dataLength);
        if (len != kMcMessageHeaderSize + payloadBytes) return false;
        inlinePayloadLen = payloadBytes;
    } else {
        if (dataLength <= kMcInlineMaxPayload || len != kMcMessageHeaderSize) return false;
    }
    out.ticket = ticket;
    out.type = type;
    out.version = version;
    out.timestamp = timestamp;
    out.ordinal = ordinal;
    out.dataLength = dataLength;
    return true;
}

// Translates a 0xe3ff8002 match result payload from v2 (0xc88 + 4*N) to v1
// (0xc70 + 4*N) by removing the 0x18-byte gap at v2 [0x64..0x7b]. Supports
// disjoint buffers or exact in-place conversion (v1 == v2).
inline bool translateMatchResultV2ToV1(const uint8_t *v2, size_t v2Len,
                                       uint8_t *v1, size_t v1Cap, size_t &outLen) {
    outLen = 0;
    if (!v2 || !v1 || v2Len < kMatchResultV2BaseSize) return false;
    const uint32_t count = get32(v2 + kMatchResultCountOffsetV2);
    const size_t tailBytes = v2Len - kMatchResultV2BaseSize;
    if ((tailBytes % kMatchResultEntrySize) != 0 || (tailBytes / kMatchResultEntrySize) != count) return false;
    if (v1Cap < kMatchResultV1BaseSize || tailBytes > v1Cap - kMatchResultV1BaseSize) return false;
    if (v1 == v2 && v1Cap < v2Len) return false;
    const size_t resultLen = kMatchResultV1BaseSize + tailBytes;
    if (!disjointOrSame(v2, v2Len, v1, resultLen)) return false;
    if (v1 != v2) memcpy(v1, v2, kMatchResultPrefixSize);
    memmove(v1 + kMatchResultPrefixSize, v2 + kMatchResultTailOffsetV2, kMatchResultBodySize + tailBytes);
    if (v1 == v2) wipe(v1 + resultLen, kMatchResultGapSize);
    outLen = resultLen;
    return true;
}

inline bool expandSetSystemProtectedConfigV1ToV2(const uint8_t *v1, size_t v1Len,
                                                 uint8_t *v2, size_t v2Cap, size_t &outLen) {
    outLen = 0;
    if (!v1 || !v2 || v1Len < sizeof(SetSystemProtectedConfigV1) || v2Cap < sizeof(SetSystemProtectedConfigV2)) {
        return false;
    }
    if (!disjointOrSame(v1, sizeof(SetSystemProtectedConfigV1), v2, sizeof(SetSystemProtectedConfigV2))) {
        return false;
    }
    if (v1 != v2) memcpy(v2, v1, kSysProtCfgV1GapOffset);
    memmove(v2 + kSysProtCfgV1GapOffset + kSysProtCfgV1GapSize, v1 + kSysProtCfgV1GapOffset, kSetSysProtCfgTailSize);
    memset(v2 + kSysProtCfgV1GapOffset, 0xff, kSysProtCfgV1GapSize);
    outLen = sizeof(SetSystemProtectedConfigV2);
    return true;
}

} // namespace mesawire
