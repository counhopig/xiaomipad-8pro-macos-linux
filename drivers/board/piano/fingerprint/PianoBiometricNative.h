// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

#include <MesaWire.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "PianoFingerprintAbi.h"
#include "PianoFingerprintWire.h"
#include "PianoMesaQueue.h"

namespace pianofp::native {

inline constexpr uint32_t kGoodixGroup = 0u;
inline constexpr uint32_t kInitCommonSize = 0x6cu;
inline constexpr uint32_t kModelChunkSize = 0x7cf9cu;
// Same-device 1111 layout used by userland/fingerprint/piano_gfpia.c.
// The extractor caps the raw weights independently of the wrapped request.
inline constexpr uint32_t kRawModelMax = 0x124800u;
inline constexpr uint32_t kModelBytes = 0x124ff4u;
inline constexpr uint32_t kModelData = 0x70u;
inline constexpr uint32_t kAspByteCount = 0x1248b8u;
inline constexpr uint32_t kPalmWordCount = 0x124ff0u;
static_assert(kInitCommonSize + kModelChunkSize == 0x7d008u && kModelData == kInitCommonSize + 4u);
static_assert(kModelData + kRawModelMax <= kAspByteCount && 2u * kModelChunkSize <= kAspByteCount &&
              kAspByteCount + 4u <= kPalmWordCount && kPalmWordCount + 4u == kModelBytes &&
              kModelBytes <= 3u * kModelChunkSize);
inline constexpr uint32_t kModelMinSize = 4096u;
inline constexpr uint32_t kModelTag = 1111u;
inline constexpr uint32_t kGoodixIrqPayloadSize = 0xd134u;
inline constexpr uint32_t kGoodixAuthTokenOffset = 0x2acu;
inline constexpr uint32_t kGoodixAuthTokenBytes = 0x45u;
inline constexpr uint32_t kGoodixStep8WipeOffset = 0x2f4u;
inline constexpr uint32_t kGoodixStep8WipeBytes = 0x5a20u;
inline constexpr uint32_t kGoodixNoMatchPrimary = 1006u;
inline constexpr uint32_t kGoodixNoMatchAlt = 1064u;
inline constexpr uint32_t kPollSliceMs = 200u;     // matches piano_gfpia.c wait_irq slice
inline constexpr uint32_t kEnrollTimeoutMs = 30000u; // bounded native capture window
inline constexpr uint32_t kMatchTimeoutMs = 30000u;  // bounded native identify window
inline constexpr uint32_t kPauseWaitMs = 5000u;      // bounded wait for 0x0e EnrollContinue
inline constexpr unsigned kMaxIrqRounds = 32u;
inline constexpr unsigned kMaxEnrollEvents = 64u;
inline constexpr unsigned kMaxHighServices = 4u;
inline constexpr uint32_t kLockoutThreshold = 5u;
// Software backoff matches the 30 s cooldown window (spec section 4.3).
inline constexpr uint64_t kLockoutBackoffNs = 30ULL * 1000ULL * 1000ULL * 1000ULL;
inline constexpr size_t kMaxUserConfigs = 8u;
inline constexpr char kGoodixDbPath[] = "/data/vendor_de/0/fpdata";

struct InitPacketSpec {
    uint32_t command;
    uint32_t size;
    uint32_t chunk;
    const char *path;
};

inline constexpr InitPacketSpec kInitSpecs[] = {
    {PianoFpDetect,     0x00280u, 0u, "init/payload-1000.bin"},
    {PianoFpSensorInit, 0x00168u, 0u, "init/payload-1001.bin"},
    {PianoFpModel,      0x7d014u, 0u, "init/payload-1113-asp-0.bin"},
    {PianoFpModel,      0x7d014u, 1u, "init/payload-1113-asp-1.bin"},
    {PianoFpModel,      0x7d014u, 2u, "init/payload-1113-asp-2.bin"},
    {PianoFpModel,      0x7d014u, 0u, "init/payload-1113-palm-0.bin"},
    {PianoFpModel,      0x7d014u, 1u, "init/payload-1113-palm-1.bin"},
    {PianoFpModel,      0x7d014u, 2u, "init/payload-1113-palm-2.bin"},
    {PianoFpInitDone,   0x00074u, 0u, "init/payload-1005.bin"},
    {PianoFpDbLoad,     0x00270u, 0u, "init/payload-1014.bin"},
};
inline constexpr size_t kInitSpecCount = sizeof(kInitSpecs) / sizeof(kInitSpecs[0]);

inline bool validModelSize(uint32_t size) {
    return size >= kModelMinSize && size <= kModelBytes && (size & 3u) == 0u;
}

inline bool validRawModel(uint32_t size, bool palm) {
    return size >= kModelMinSize && size <= kRawModelMax && (palm || !(size & 3u));
}

inline void synthesizeInitPayload(size_t index, const uint8_t *aspData, uint32_t aspSize,
                                  const uint8_t *palmData, uint32_t palmSize,
                                  uint8_t *out, uint32_t outCap) {
    if (index >= kInitSpecCount || !out || outCap < kInitSpecs[index].size) return;
    const auto &spec = kInitSpecs[index];
    memset(out, 0, spec.size);
    wire::put32(out + 0x44u, uint32_t(index));
    if (spec.command == PianoFpDetect) {
        out[0x278u] = 4u;
    } else if (spec.command == PianoFpModel) {
        const bool isPalm = index >= 5u;
        const uint8_t *src = isPalm ? palmData : aspData;
        const uint32_t srcLen = isPalm ? palmSize : aspSize;
        if (!src || !validRawModel(srcLen, isPalm)) return;
        // Project the wrapped request into one already zeroed 1113 slice.
        const uint32_t offset = spec.chunk * kModelChunkSize;
        uint8_t *slice = out + kInitCommonSize;
        if (!spec.chunk) wire::put32(slice + kInitCommonSize, isPalm ? 1u : 0u);
        const uint32_t start = offset > kModelData ? offset : kModelData;
        uint32_t end = kModelData + srcLen;
        if (end > offset + kModelChunkSize) end = offset + kModelChunkSize;
        if (start < end) memcpy(slice + (start - offset), src + (start - kModelData), end - start);
        if (spec.chunk == 2u) {
            const uint32_t field = isPalm ? kPalmWordCount : kAspByteCount;
            wire::put32(slice + (field - offset), isPalm ? (srcLen + 3u) / 4u : srcLen);
        }
        wire::put32(out + 0x7d008u, spec.chunk);
        wire::put32(out + 0x7d00cu, kModelBytes);
        wire::put32(out + 0x7d010u, kModelTag);
    } else if (spec.command == PianoFpDbLoad) {
        wire::put32(out + kInitCommonSize, kGoodixGroup);
        memcpy(out + kInitCommonSize + 4u, kGoodixDbPath, sizeof(kGoodixDbPath));
    }
}

inline bool validateInitPayload(size_t index, const uint8_t *p, uint32_t size, uint32_t &modelTotal,
                                uint32_t rawSize = 0) {
    if (index >= kInitSpecCount || !p) return false;
    const auto &spec = kInitSpecs[index];
    if (size != spec.size || wire::get32(p + 0x44u) != uint32_t(index)) return false;
    if (spec.command == PianoFpDetect && p[0x278u] != 4u) return false;
    if (spec.command == PianoFpModel) {
        const uint32_t total = wire::get32(p + 0x7d00cu);
        if (wire::get32(p + 0x7d008u) != spec.chunk || !validModelSize(total) ||
            wire::get32(p + 0x7d010u) != kModelTag) {
            return false;
        }
        // Legacy packets have their own aligned, consistent total. A synthesized
        // packet must describe the fixed inner record and the actual raw asset.
        if (rawSize) {
            const bool palm = index >= 5u;
            const auto *slice = p + kInitCommonSize;
            if (!validRawModel(rawSize, palm) || total != kModelBytes) return false;
            if (!spec.chunk && wire::get32(slice + kInitCommonSize) != uint32_t(palm)) return false;
            if (spec.chunk == 2u) {
                const uint32_t field = palm ? kPalmWordCount : kAspByteCount;
                if (wire::get32(slice + (field - 2u * kModelChunkSize)) !=
                    (palm ? (rawSize + 3u) / 4u : rawSize)) return false;
            }
        }
        if (spec.chunk == 0u) modelTotal = total;
        else if (total != modelTotal) return false;
        const uint32_t offset = spec.chunk * kModelChunkSize;
        for (uint32_t i = total > offset ? total - offset : 0u; i < kModelChunkSize; ++i) {
            if (p[kInitCommonSize + i] != 0u) return false;
        }
    }
    if (spec.command == PianoFpDbLoad) {
        if (wire::get32(p + kInitCommonSize) != kGoodixGroup ||
            memcmp(p + kInitCommonSize + 4u, kGoodixDbPath, sizeof(kGoodixDbPath)) != 0) {
            return false;
        }
    }
    return true;
}

inline bool constantTimeEqual(const uint8_t *a, const uint8_t *b, size_t n) {
    uint8_t diff = 0;
    for (size_t i = 0; i < n; ++i) diff |= uint8_t(a[i] ^ b[i]);
    return diff == 0u;
}

// Self-contained FIPS 180-4 SHA-256 and RFC 2104 HMAC-SHA256 so catacomb
// sealing/verification adds zero kext imports or host OpenSSL dependencies.
class Sha256 {
public:
    Sha256() { reset(); }
    ~Sha256() { mesawire::wipe(this, sizeof(*this)); }

    void reset() {
        h_[0] = 0x6a09e667u; h_[1] = 0xbb67ae85u;
        h_[2] = 0x3c6ef372u; h_[3] = 0xa54ff53au;
        h_[4] = 0x510e527fu; h_[5] = 0x9b05688cu;
        h_[6] = 0x1f83d9abu; h_[7] = 0x5be0cd19u;
        total_ = 0;
        bufLen_ = 0;
        mesawire::wipe(buf_, sizeof(buf_));
    }

    void update(const uint8_t *data, size_t len) {
        if (!data || !len) return;
        total_ += uint64_t(len);
        size_t pos = 0;
        if (bufLen_ > 0u) {
            const size_t take = (64u - bufLen_) < len ? (64u - bufLen_) : len;
            memcpy(buf_ + bufLen_, data, take);
            bufLen_ += take;
            pos += take;
            if (bufLen_ == 64u) {
                compress(buf_);
                bufLen_ = 0;
            }
        }
        while (len - pos >= 64u) {
            compress(data + pos);
            pos += 64u;
        }
        if (pos < len) {
            bufLen_ = len - pos;
            memcpy(buf_, data + pos, bufLen_);
        }
    }

    void final(uint8_t out[32]) {
        const uint64_t bits = total_ * 8ULL;
        buf_[bufLen_++] = 0x80u;
        if (bufLen_ > 56u) {
            while (bufLen_ < 64u) buf_[bufLen_++] = 0u;
            compress(buf_);
            bufLen_ = 0;
        }
        while (bufLen_ < 56u) buf_[bufLen_++] = 0u;
        for (unsigned i = 0; i < 8u; ++i) buf_[56u + i] = uint8_t(bits >> (56u - i * 8u));
        compress(buf_);
        for (unsigned i = 0; i < 8u; ++i) {
            out[i * 4u + 0u] = uint8_t(h_[i] >> 24);
            out[i * 4u + 1u] = uint8_t(h_[i] >> 16);
            out[i * 4u + 2u] = uint8_t(h_[i] >> 8);
            out[i * 4u + 3u] = uint8_t(h_[i]);
        }
        reset();
    }

private:
    static uint32_t rotr(uint32_t x, unsigned n) { return (x >> n) | (x << (32u - n)); }

    void compress(const uint8_t block[64]) {
        static constexpr uint32_t k[64] = {
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
            0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
            0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
            0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
            0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
            0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
        };
        uint32_t w[64];
        for (unsigned i = 0; i < 16u; ++i) {
            w[i] = (uint32_t(block[i * 4u]) << 24) | (uint32_t(block[i * 4u + 1u]) << 16) |
                   (uint32_t(block[i * 4u + 2u]) << 8) | uint32_t(block[i * 4u + 3u]);
        }
        for (unsigned i = 16u; i < 64u; ++i) {
            const uint32_t s0 = rotr(w[i - 15u], 7) ^ rotr(w[i - 15u], 18) ^ (w[i - 15u] >> 3);
            const uint32_t s1 = rotr(w[i - 2u], 17) ^ rotr(w[i - 2u], 19) ^ (w[i - 2u] >> 10);
            w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
        }
        uint32_t a = h_[0], b = h_[1], c = h_[2], d = h_[3];
        uint32_t e = h_[4], f = h_[5], g = h_[6], h = h_[7];
        for (unsigned i = 0; i < 64u; ++i) {
            const uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const uint32_t ch = (e & f) ^ ((~e) & g);
            const uint32_t t1 = h + S1 + ch + k[i] + w[i];
            const uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t t2 = S0 + maj;
            h = g; g = f; f = e; e = d + t1;
            d = c; c = b; b = a; a = t1 + t2;
        }
        h_[0] += a; h_[1] += b; h_[2] += c; h_[3] += d;
        h_[4] += e; h_[5] += f; h_[6] += g; h_[7] += h;
        mesawire::wipe(w, sizeof(w));
    }

    uint32_t h_[8] = {};
    uint64_t total_ = 0;
    uint8_t buf_[64] = {};
    size_t bufLen_ = 0;
};

inline void sha256(const uint8_t *data, size_t len, uint8_t out[32]) {
    Sha256 s;
    s.update(data, len);
    s.final(out);
}

inline void hmacSha256(const uint8_t *key, size_t keyLen, const uint8_t *data, size_t dataLen,
                       uint8_t out[32]) {
    uint8_t kpad[64] = {};
    if (keyLen > sizeof(kpad)) {
        sha256(key, keyLen, kpad);
    } else if (keyLen > 0u) {
        memcpy(kpad, key, keyLen);
    }
    uint8_t ipad[64];
    uint8_t opad[64];
    for (size_t i = 0; i < 64u; ++i) {
        ipad[i] = uint8_t(kpad[i] ^ 0x36u);
        opad[i] = uint8_t(kpad[i] ^ 0x5cu);
    }
    uint8_t inner[32];
    Sha256 s;
    s.update(ipad, sizeof(ipad));
    s.update(data, dataLen);
    s.final(inner);
    s.update(opad, sizeof(opad));
    s.update(inner, sizeof(inner));
    s.final(out);
    mesawire::wipe(kpad, sizeof(kpad));
    mesawire::wipe(ipad, sizeof(ipad));
    mesawire::wipe(opad, sizeof(opad));
    mesawire::wipe(inner, sizeof(inner));
}

struct NativeIdentity {
    bool active = false;
    uint32_t userId = 0;
    uint32_t fid = 0;
    uint8_t uuid[mesawire::kUuidSize] = {};
    uint64_t createdNs = 0;
    bool removalPending = false; // revoked, retained only for explicit deletion retry
};

struct MatchRequest {
    bool active = false;
    uint32_t processedFlags = 0;
    uint32_t userId = 0;
    uint32_t acmCtxLen = 0;
    uint8_t acmContext[mesawire::kAcmContextMaxSize] = {};
    uint64_t challenge = 0;
    uint32_t selectedCount = 0;
    mesawire::IdentityV1 selected[mesawire::kMaxIdentityCount] = {};

    void clear() { mesawire::wipe(this, sizeof(*this)); }
};

struct CatacombStaging {
    bool valid = false;
    uint8_t key[mesawire::kCatacombComponentV2Size] = {};
    uint8_t data[mesawire::kMaxCatacombBlobSize] = {};
    size_t size = 0;
    uint8_t digest[mesawire::kCatacombHashSize] = {};

    void clear() { mesawire::wipe(this, sizeof(*this)); }
};

struct UserProtectedConfig {
    bool valid = false;
    uint32_t userId = 0;
    mesawire::ProtectedConfigPairV1 pair = {};
};

struct LockoutState {
    uint32_t failedAttempts = 0;
    uint64_t lockoutUntilNs = 0;
    bool lockedOut = false;

    bool isLockedOut(uint64_t nowNs) {
        if (!lockedOut) return false;
        if (nowNs >= lockoutUntilNs) {
            lockedOut = false;
            lockoutUntilNs = 0;
            failedAttempts = 0;
            return false;
        }
        return true;
    }

    bool recordFailure(uint64_t nowNs) {
        (void)isLockedOut(nowNs);
        if (failedAttempts < UINT32_MAX) ++failedAttempts;
        if (failedAttempts >= kLockoutThreshold) {
            lockedOut = true;
            lockoutUntilNs = kLockoutBackoffNs > (UINT64_MAX - nowNs) ? UINT64_MAX : nowNs + kLockoutBackoffNs;
        }
        return lockedOut;
    }

    void reset() { mesawire::wipe(this, sizeof(*this)); }
};

// Always heap-allocate NativeState in kernel (~4.5 KiB for CatacombStaging).
struct NativeState {
    NativeIdentity identities[mesawire::kMaxIdentityCount] = {};
    UserProtectedConfig userProtectedConfigs[kMaxUserConfigs] = {};
    MatchRequest matchReq = {};
    CatacombStaging catacombStaging = {};
    LockoutState lockout = {};
    uint8_t catacombKey[mesawire::kCatacombMacSize] = {};
    bool hasCatacombKey = false;
    uint64_t catacombGeneration = 0;
    uint64_t catacombGlobalCommitNs = 0;
    uint8_t pendingHash[mesawire::kCatacombHashSize] = {};
    uint8_t pendingHashKey[mesawire::kCatacombComponentV2Size] = {};
    bool pendingHashValid = false;
    uint64_t saveSequence = 0; // also advances on invalidation, even without a commit
    bool catacombDirty = false;
    bool systemProtCfgValid = false;
    uint8_t systemProtCfgV2[sizeof(mesawire::SystemProtectedConfigV2)] = {};
    bool enrollActive = false;
    bool enrollPaused = false;
    uint32_t activeOpUserId = 0;
    uint64_t activeEpoch = 0;
    uint64_t lastEmittedEpoch = 0;

    void setCatacombKey(const uint8_t key[mesawire::kCatacombMacSize]) {
        memcpy(catacombKey, key, sizeof(catacombKey));
        hasCatacombKey = true;
    }

    void clearPendingHash() {
        ++saveSequence;
        mesawire::wipe(pendingHash, sizeof(pendingHash));
        mesawire::wipe(pendingHashKey, sizeof(pendingHashKey));
        pendingHashValid = false;
    }

    void clearOperation() {
        matchReq.clear();
        enrollActive = false;
        enrollPaused = false;
        activeOpUserId = 0;
    }

    void clearTransient() {
        clearOperation();
        catacombStaging.clear();
        clearPendingHash();
    }

    void finishSaveOutput(uint64_t sequence, bool delivered) {
        if (sequence != saveSequence || !sequence || pendingHashValid) return;
        if (delivered) pendingHashValid = true;
        else clearPendingHash();
    }

    mesawire::ProtectedConfigPairV1 getProtectedConfig(uint32_t userId) const {
        for (const auto &entry : userProtectedConfigs) {
            if (entry.valid && entry.userId == userId) return entry.pair;
        }
        return {};
    }

    UserProtectedConfig *findOrCreateProtectedConfig(uint32_t userId) {
        for (auto &entry : userProtectedConfigs) {
            if (entry.valid && entry.userId == userId) return &entry;
        }
        for (auto &entry : userProtectedConfigs) {
            if (!entry.valid) {
                entry.valid = true;
                entry.userId = userId;
                entry.pair = {};
                return &entry;
            }
        }
        return nullptr;
    }

    void clearUserProtectedConfig(uint32_t userId) {
        for (auto &entry : userProtectedConfigs) {
            if (entry.valid && (userId == mesawire::kNoCatacombAllUsers || entry.userId == userId)) {
                mesawire::wipe(&entry, sizeof(entry));
            }
        }
    }

    void wipeAll() { mesawire::wipe(this, sizeof(*this)); }

    uint32_t countAll() const {
        uint32_t n = 0;
        for (const auto &id : identities) if (id.active) ++n;
        return n;
    }

    uint32_t occupiedSlots() const {
        uint32_t n = 0;
        for (const auto &id : identities) if (id.active || id.removalPending) ++n;
        return n;
    }

    uint32_t countForUser(uint32_t userId) const {
        uint32_t n = 0;
        for (const auto &id : identities) {
            if (id.active && (userId == mesawire::kNoCatacombAllUsers || id.userId == userId)) ++n;
        }
        return n;
    }

    NativeIdentity *findByUserUuid(uint32_t userId, const uint8_t uuid[mesawire::kUuidSize]) {
        for (auto &id : identities) {
            if ((id.active || id.removalPending) && id.userId == userId &&
                constantTimeEqual(id.uuid, uuid, mesawire::kUuidSize)) {
                return &id;
            }
        }
        return nullptr;
    }

    NativeIdentity *findByFid(uint32_t fid, bool includeRevoked = false) {
        if (!fid) return nullptr;
        for (auto &id : identities) {
            if ((id.active || (includeRevoked && id.removalPending)) && id.fid == fid) return &id;
        }
        return nullptr;
    }

    bool insertIdentity(uint32_t userId, uint32_t fid, const uint8_t uuid[mesawire::kUuidSize], uint64_t nowNs) {
        if (!fid || mesawire::isZeroBytes(uuid, mesawire::kUuidSize)) return false;
        if (findByFid(fid, true) || findByUserUuid(userId, uuid)) return false;
        for (auto &id : identities) {
            if (!id.active && !id.removalPending) {
                id.active = true;
                id.userId = userId;
                id.fid = fid;
                memcpy(id.uuid, uuid, mesawire::kUuidSize);
                id.createdNs = nowNs;
                catacombDirty = true;
                return true;
            }
        }
        return false;
    }

    // Logical revocation is irreversible even when the TA cannot be reached.
    // The UUID and FID stay reserved for a retry, but are no longer matchable.
    bool markRevoked(uint32_t fid) {
        auto *id = findByFid(fid);
        if (!id) return false;
        id->active = false;
        id->removalPending = true;
        catacombDirty = true;
        return true;
    }

    void confirmRemoval(uint32_t fid) {
        auto *id = findByFid(fid, true);
        if (id && id->removalPending) mesawire::wipe(id, sizeof(*id));
    }

    bool matchesSelection(const MatchRequest &req, const NativeIdentity &id) const {
        if (req.userId != mesawire::kNoCatacombAllUsers && req.userId != id.userId) return false;
        if (req.selectedCount == 0u) return true;
        const uint32_t limit = req.selectedCount <= mesawire::kMaxIdentityCount
            ? req.selectedCount : mesawire::kMaxIdentityCount;
        for (uint32_t i = 0; i < limit; ++i) {
            if (req.selected[i].userId == id.userId &&
                constantTimeEqual(req.selected[i].uuid, id.uuid, mesawire::kUuidSize)) {
                return true;
            }
        }
        return false;
    }
};

inline bool parseComponentKey(uint16_t version, const uint8_t *payload, size_t payloadLen,
                              uint32_t &outUserId, uint8_t outKey[mesawire::kCatacombComponentV2Size],
                              bool allowWildcard = false) {
    outUserId = 0;
    memset(outKey, 0, mesawire::kCatacombComponentV2Size);
    if (!payload) return false;
    if (version == 1u) {
        if (payloadLen < 4u) return false;
        outUserId = mesawire::get32(payload);
        mesawire::put32(outKey, outUserId);
        return true;
    }
    if (version == 2u) {
        if (payloadLen < mesawire::kCatacombComponentV2Size) return false;
        outUserId = mesawire::get32(payload);
        mesawire::BioGroupV1 group = {};
        group.groupType = mesawire::get32(payload + 4u);
        memcpy(group.groupUuid, payload + 8u, mesawire::kUuidSize);
        const bool wildcardZero = allowWildcard && outUserId == mesawire::kNoCatacombAllUsers &&
                                  group.groupType == 0u && mesawire::isZeroBytes(group.groupUuid, mesawire::kUuidSize);
        if (!wildcardZero && !mesawire::isBuiltinGroup(group)) return false;
        memcpy(outKey, payload, mesawire::kCatacombComponentV2Size);
        return true;
    }
    return false;
}

inline void computeCatacombMac(const uint8_t key[mesawire::kCatacombMacSize],
                               const uint8_t *blob, size_t blobLen, uint8_t outMac[mesawire::kCatacombMacSize]) {
    // MAC covers header prefix [0x00..0x2f] followed by all entry records [0x50..blobLen).
    constexpr size_t kPrefixLen = offsetof(mesawire::CatacombBlobHeaderV1, mac);
    constexpr size_t kHdrLen = sizeof(mesawire::CatacombBlobHeaderV1);
    uint8_t kpad[64] = {};
    memcpy(kpad, key, mesawire::kCatacombMacSize);
    uint8_t ipad[64], opad[64];
    for (size_t i = 0; i < 64u; ++i) {
        ipad[i] = uint8_t(kpad[i] ^ 0x36u);
        opad[i] = uint8_t(kpad[i] ^ 0x5cu);
    }
    uint8_t inner[32];
    Sha256 s;
    s.update(ipad, sizeof(ipad));
    s.update(blob, kPrefixLen);
    if (blobLen > kHdrLen) s.update(blob + kHdrLen, blobLen - kHdrLen);
    s.final(inner);
    s.update(opad, sizeof(opad));
    s.update(inner, sizeof(inner));
    s.final(outMac);
    mesawire::wipe(kpad, sizeof(kpad));
    mesawire::wipe(ipad, sizeof(ipad));
    mesawire::wipe(opad, sizeof(opad));
    mesawire::wipe(inner, sizeof(inner));
}

inline bool encodeCatacombBlob(const NativeState &state, uint32_t userId,
                               const uint8_t componentKey[mesawire::kCatacombComponentV2Size],
                               uint64_t generation, uint8_t *out, size_t outCap, size_t &outLen) {
    outLen = 0;
    if (!out || !state.hasCatacombKey) return false;
    uint32_t entryCount = 0;
    for (const auto &id : state.identities) {
        if (id.active && (userId == mesawire::kNoCatacombAllUsers || id.userId == userId)) ++entryCount;
    }
    const size_t total = sizeof(mesawire::CatacombBlobHeaderV1) +
                         size_t(entryCount) * sizeof(mesawire::CatacombEntryV1);
    if (total > outCap || total > mesawire::kMaxCatacombBlobSize) return false;
    memset(out, 0, total);
    mesawire::put32(out + offsetof(mesawire::CatacombBlobHeaderV1, magic), mesawire::kCatacombBlobMagic);
    mesawire::put32(out + offsetof(mesawire::CatacombBlobHeaderV1, version), mesawire::kCatacombBlobVersion);
    mesawire::put32(out + offsetof(mesawire::CatacombBlobHeaderV1, userId), userId);
    // Store canonical built-in group descriptor even when v1 key had zero-padded group bytes.
    mesawire::put32(out + offsetof(mesawire::CatacombBlobHeaderV1, group), mesawire::kBioDeviceGroupTypeBuiltin);
    if (mesawire::get32(componentKey + 4u) != 0u) {
        memcpy(out + offsetof(mesawire::CatacombBlobHeaderV1, group),
               componentKey + 4u, mesawire::kBioGroupV1Size);
    }
    mesawire::put64(out + offsetof(mesawire::CatacombBlobHeaderV1, generation), generation);
    mesawire::put32(out + offsetof(mesawire::CatacombBlobHeaderV1, entryCount), entryCount);
    size_t off = sizeof(mesawire::CatacombBlobHeaderV1);
    for (const auto &id : state.identities) {
        if (!id.active || (userId != mesawire::kNoCatacombAllUsers && id.userId != userId)) continue;
        mesawire::put32(out + off + offsetof(mesawire::CatacombEntryV1, userId), id.userId);
        mesawire::put32(out + off + offsetof(mesawire::CatacombEntryV1, fid), id.fid);
        memcpy(out + off + offsetof(mesawire::CatacombEntryV1, uuid), id.uuid, mesawire::kUuidSize);
        mesawire::put64(out + off + offsetof(mesawire::CatacombEntryV1, createdNs), id.createdNs);
        off += sizeof(mesawire::CatacombEntryV1);
    }
    uint8_t mac[mesawire::kCatacombMacSize] = {};
    computeCatacombMac(state.catacombKey, out, total, mac);
    memcpy(out + offsetof(mesawire::CatacombBlobHeaderV1, mac), mac, sizeof(mac));
    mesawire::wipe(mac, sizeof(mac));
    outLen = total;
    return true;
}

inline bool decodeCatacombBlob(const uint8_t key[mesawire::kCatacombMacSize], bool hasKey,
                               const uint8_t *blob, size_t blobLen, uint32_t expectedUserId,
                               uint64_t &outGeneration,
                               NativeIdentity outIdentities[mesawire::kMaxIdentityCount],
                               uint32_t &outCount) {
    outGeneration = 0;
    outCount = 0;
    mesawire::wipe(outIdentities, sizeof(NativeIdentity) * mesawire::kMaxIdentityCount);
    if (!hasKey || !blob || blobLen < sizeof(mesawire::CatacombBlobHeaderV1) ||
        blobLen > mesawire::kMaxCatacombBlobSize) {
        return false;
    }
    const uint32_t magic = mesawire::get32(blob + offsetof(mesawire::CatacombBlobHeaderV1, magic));
    const uint32_t version = mesawire::get32(blob + offsetof(mesawire::CatacombBlobHeaderV1, version));
    const uint32_t userId = mesawire::get32(blob + offsetof(mesawire::CatacombBlobHeaderV1, userId));
    const uint32_t count = mesawire::get32(blob + offsetof(mesawire::CatacombBlobHeaderV1, entryCount));
    const uint32_t reserved = mesawire::get32(blob + offsetof(mesawire::CatacombBlobHeaderV1, reserved));
    mesawire::BioGroupV1 group = {};
    group.groupType = mesawire::get32(blob + offsetof(mesawire::CatacombBlobHeaderV1, group));
    memcpy(group.groupUuid, blob + offsetof(mesawire::CatacombBlobHeaderV1, group) + 4u, mesawire::kUuidSize);
    if (magic != mesawire::kCatacombBlobMagic || version != mesawire::kCatacombBlobVersion ||
        reserved != 0u || !mesawire::isBuiltinGroup(group) || count > mesawire::kMaxIdentityCount) {
        return false;
    }
    if (expectedUserId != mesawire::kNoCatacombAllUsers && userId != expectedUserId) return false;
    const size_t expectedLen = sizeof(mesawire::CatacombBlobHeaderV1) +
                               size_t(count) * sizeof(mesawire::CatacombEntryV1);
    if (blobLen != expectedLen) return false;
    uint8_t computedMac[mesawire::kCatacombMacSize] = {};
    computeCatacombMac(key, blob, blobLen, computedMac);
    const bool macOk = constantTimeEqual(computedMac,
                                         blob + offsetof(mesawire::CatacombBlobHeaderV1, mac),
                                         mesawire::kCatacombMacSize);
    mesawire::wipe(computedMac, sizeof(computedMac));
    if (!macOk) return false;

    size_t off = sizeof(mesawire::CatacombBlobHeaderV1);
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t eUid = mesawire::get32(blob + off + offsetof(mesawire::CatacombEntryV1, userId));
        const uint32_t eFid = mesawire::get32(blob + off + offsetof(mesawire::CatacombEntryV1, fid));
        const uint8_t *eUuid = blob + off + offsetof(mesawire::CatacombEntryV1, uuid);
        const uint64_t eCreated = mesawire::get64(blob + off + offsetof(mesawire::CatacombEntryV1, createdNs));
        if (!eFid || mesawire::isZeroBytes(eUuid, mesawire::kUuidSize) ||
            (expectedUserId != mesawire::kNoCatacombAllUsers && eUid != expectedUserId)) {
            mesawire::wipe(outIdentities, sizeof(NativeIdentity) * mesawire::kMaxIdentityCount);
            return false;
        }
        for (uint32_t j = 0; j < i; ++j) {
            if (outIdentities[j].fid == eFid ||
                constantTimeEqual(outIdentities[j].uuid, eUuid, mesawire::kUuidSize)) {
                mesawire::wipe(outIdentities, sizeof(NativeIdentity) * mesawire::kMaxIdentityCount);
                return false;
            }
        }
        outIdentities[i].active = true;
        outIdentities[i].userId = eUid;
        outIdentities[i].fid = eFid;
        memcpy(outIdentities[i].uuid, eUuid, mesawire::kUuidSize);
        outIdentities[i].createdNs = eCreated;
        off += sizeof(mesawire::CatacombEntryV1);
    }
    outGeneration = mesawire::get64(blob + offsetof(mesawire::CatacombBlobHeaderV1, generation));
    outCount = count;
    return true;
}

// Notification payload builders (0xe3ff8001, 0xe3ff8002, 0xe3ff8003, 0xe3ff800a, 0xe3ff800b).
inline bool buildEnrollProgress(uint32_t activeProtoVer, uint32_t percent,
                                uint8_t *buf, size_t bufCap, size_t &outLen,
                                uint64_t &outOrdinal, uint32_t &outVer) {
    outLen = 0;
    outOrdinal = 0;
    outVer = activeProtoVer >= 2u ? 2u : 1u;
    if (!buf) return false;
    const size_t size = outVer == 2u ? mesawire::kEnrollProgressV2Size : mesawire::kEnrollProgressV1Size;
    if (bufCap < size) return false;
    memset(buf, 0, size);
    if (outVer == 2u) mesawire::put32(buf + mesawire::kEnrollProgressV2PrefixSize, 1u);
    const uint32_t pct = percent > 100u ? 100u : percent;
    outOrdinal = mesawire::kBioStatusEnrollProgressBase + pct;
    outLen = size;
    return true;
}

inline bool buildTemplateListUpdated(uint32_t activeProtoVer, uint8_t *buf, size_t bufCap,
                                     size_t &outLen, uint64_t &outOrdinal, uint32_t &outVer) {
    outLen = 0;
    outOrdinal = mesawire::kBioStatusTemplateListUpdated;
    outVer = activeProtoVer >= 2u ? 2u : 1u;
    if (!buf) return false;
    const size_t size = outVer == 2u ? mesawire::kTemplateListV2Size : mesawire::kTemplateListV1Size;
    if (bufCap < size) return false;
    memset(buf, 0, size);
    if (outVer == 2u) mesawire::put32(buf + mesawire::kTemplateListV1Size, 1u);
    outLen = size;
    return true;
}

inline bool buildBioStatus(uint32_t activeProtoVer, uint8_t *buf, size_t bufCap,
                           size_t &outLen, uint32_t &outVer) {
    outLen = 0;
    outVer = activeProtoVer >= 2u ? 2u : 1u;
    if (!buf) return false;
    const size_t size = outVer == 2u ? mesawire::kBioStatusV2BaseSize : mesawire::kBioStatusV1BaseSize;
    if (bufCap < size) return false;
    memset(buf, 0, size);
    outLen = size;
    return true;
}

inline bool buildMatchResult(uint32_t activeProtoVer, uint32_t userId,
                             const uint8_t uuid[mesawire::kUuidSize],
                             const uint32_t *lotlIds, size_t lotlCount,
                             uint8_t *buf, size_t bufCap, size_t &outLen, uint32_t &outVer) {
    outLen = 0;
    outVer = activeProtoVer >= 2u ? 2u : 1u;
    if (!buf || lotlCount > mesawire::kMaxIdentityCount || (lotlCount > 0u && !lotlIds)) return false;
    const size_t v2Len = mesawire::kMatchResultV2BaseSize + lotlCount * mesawire::kMatchResultEntrySize;
    if (bufCap < v2Len) return false;
    memset(buf, 0, v2Len);
    mesawire::put32(buf, userId);
    if (uuid && userId != mesawire::kNoCatacombAllUsers) memcpy(buf + 4u, uuid, mesawire::kUuidSize);
    mesawire::put32(buf + mesawire::kMatchResultCountOffsetV2, uint32_t(lotlCount));
    for (size_t i = 0; i < lotlCount; ++i) {
        mesawire::put32(buf + mesawire::kMatchResultV2BaseSize + i * mesawire::kMatchResultEntrySize,
                        lotlIds[i]);
    }
    if (outVer == 2u) {
        outLen = v2Len;
        return true;
    }
    return mesawire::translateMatchResultV2ToV1(buf, v2Len, buf, bufCap, outLen);
}

template<typename QueueT>
inline bool buildEnrollResult(uint32_t activeProtoVer, uint64_t timestampNs,
                              uint32_t userId, const uint8_t uuid[mesawire::kUuidSize],
                              QueueT *queue, uint8_t *notifyBuf, size_t notifyCap, size_t &notifyLen) {
    notifyLen = 0;
    if (!notifyBuf || !uuid) return false;
    if (activeProtoVer < 2u) {
        uint8_t body[sizeof(mesawire::EnrollResultV1)] = {};
        mesawire::put32(body, userId);
        memcpy(body + 4u, uuid, mesawire::kUuidSize);
        const bool ok = mesawire::encodeMcMessage(notifyBuf, notifyCap, 0u,
                                                  mesawire::kMsgEnrollResult, 1u, timestampNs, 0u,
                                                  body, sizeof(body), notifyLen);
        mesawire::wipe(body, sizeof(body));
        return ok;
    }
    if (!queue) return false;
    uint8_t body[sizeof(mesawire::EnrollResultV2)] = {};
    mesawire::put32(body, userId);
    memcpy(body + 4u, uuid, mesawire::kUuidSize);
    mesawire::put32(body + 0x14u, mesawire::kBioDeviceGroupTypeBuiltin);
    mesawire::McMessageHeader hdr = {};
    const bool pushed = queue->push(mesawire::kMsgEnrollResult, 2u, timestampNs, 0u,
                                    body, sizeof(body), hdr);
    mesawire::wipe(body, sizeof(body));
    if (!pushed) return false;
    return mesawire::encodeMcMessage(notifyBuf, notifyCap, hdr.ticket,
                                     mesawire::kMsgEnrollResult, 2u, timestampNs, 0u,
                                     nullptr, sizeof(mesawire::EnrollResultV2), notifyLen);
}

template<typename QueueT>
inline bool buildMatchEvent(uint64_t timestampNs, bool matched, uint32_t userId,
                            const uint8_t uuid[mesawire::kUuidSize],
                            QueueT *queue, uint8_t *notifyBuf, size_t notifyCap, size_t &notifyLen) {
    notifyLen = 0;
    if (!queue || !notifyBuf) return false;
    uint8_t body[sizeof(mesawire::MatchEventV1)] = {};
    mesawire::put64(body, timestampNs);
    body[8u] = matched ? 1u : 0u;
    if (matched && uuid) {
        mesawire::put32(body + 9u, userId);
        memcpy(body + 13u, uuid, mesawire::kUuidSize);
    } else {
        memset(body + 9u, 0xffu, mesawire::kIdentityV1Size);
    }
    mesawire::McMessageHeader hdr = {};
    const bool pushed = queue->push(mesawire::kMsgMatchEvent, 1u, timestampNs, 0u,
                                    body, sizeof(body), hdr);
    mesawire::wipe(body, sizeof(body));
    if (!pushed) return false;
    return mesawire::encodeMcMessage(notifyBuf, notifyCap, hdr.ticket,
                                     mesawire::kMsgMatchEvent, 1u, timestampNs, 0u,
                                     nullptr, sizeof(mesawire::MatchEventV1), notifyLen);
}

inline bool buildLockState(uint32_t userId, uint16_t stateMask, uint64_t timestampNs,
                           uint8_t *notifyBuf, size_t notifyCap, size_t &notifyLen) {
    uint8_t body[sizeof(mesawire::LockStateV1)] = {};
    mesawire::put32(body, userId);
    mesawire::put16(body + 4u, stateMask);
    return mesawire::encodeMcMessage(notifyBuf, notifyCap, 0u,
                                     mesawire::kMsgLockState, 1u, timestampNs, 0u,
                                     body, sizeof(body), notifyLen);
}

enum class OpStatus : uint8_t {
    Ok,
    Cancelled,
    TimedOut,
    NotReady,
    NotPermitted,
    NotFound,
    NoSpace,
    ProtocolError,
    NoMatch,
    LockedOut,
    IoError,
    NoMemory,
};

struct IrqInfo {
    uint32_t count = 0;
    uint32_t level = 0;
    uint32_t flags = 0;
    uint32_t generation = 0;
};

struct Transport {
    void *ctx = nullptr;
    bool (*send)(void *ctx, uint32_t cmd, uint8_t *payload, uint32_t bytes,
                 uint32_t &cmdStatus, bool &stale) = nullptr;
    bool (*rearm)(void *ctx, IrqInfo &out) = nullptr;
    bool (*waitIrq)(void *ctx, uint32_t lastCount, uint32_t timeoutMs, IrqInfo &out) = nullptr;
    bool (*cancelRequested)(void *ctx) = nullptr;
    bool (*waitContinue)(void *ctx, uint32_t timeoutMs) = nullptr;
    bool (*beginSession)(void *ctx, uint32_t cmd, uint32_t userId, bool requireExactUid) = nullptr;
    bool (*bindSession)(void *ctx, uint32_t fid) = nullptr;
    bool (*verifyReceipt)(void *ctx, uint64_t challenge, uint32_t fid, uint32_t userId) = nullptr;
    void (*clearReceipt)(void *ctx) = nullptr;
    void (*randomBytes)(void *ctx, uint8_t *out, size_t n) = nullptr;
    uint64_t (*nowMs)(void *ctx) = nullptr;
    uint64_t (*nowNs)(void *ctx) = nullptr;
    void (*onStatus)(void *ctx, uint64_t ordinal) = nullptr;
    void (*onProgress)(void *ctx, uint32_t percent) = nullptr;
    void (*onEnrolled)(void *ctx, const NativeIdentity &id) = nullptr;
    void (*onMatched)(void *ctx, const NativeIdentity &id, uint64_t timestampNs) = nullptr;
    void (*onNoMatch)(void *ctx, uint32_t userId, bool lockedOut, uint64_t timestampNs) = nullptr;
    bool (*reconnect)(void *ctx) = nullptr;
    bool (*removeOrphan)(void *ctx, uint32_t fid) = nullptr;
    uint8_t *irqBuf = nullptr; // heap-allocated kGoodixIrqPayloadSize bytes (wiped on exit)
};

inline uint64_t addDeadline(uint64_t now, uint32_t timeoutMs) {
    return timeoutMs > (UINT64_MAX - now) ? UINT64_MAX : now + timeoutMs;
}

inline bool sendZero(Transport &t, uint32_t cmd, uint32_t bytes, uint32_t &cmdStatus, bool &stale) {
    uint8_t buf[0xcc] = {};
    if (bytes > sizeof(buf)) return false;
    const bool ok = t.send(t.ctx, cmd, buf, bytes, cmdStatus, stale);
    wire::wipe(buf, sizeof(buf));
    return ok;
}

inline bool listTemplates(Transport &t, uint32_t fids[mesawire::kMaxIdentityCount], size_t &count) {
    count = 0;
    uint8_t buf[0xc0] = {};
    uint32_t cmdStatus = 0;
    bool stale = false;
    const bool ok = t.send(t.ctx, PianoFpListTemplates, buf, sizeof(buf), cmdStatus, stale);
    bool valid = ok && !stale && !cmdStatus && wire::get32(buf + 0x6cu) <= mesawire::kMaxIdentityCount;
    if (valid) {
        for (unsigned i = 0; i < mesawire::kMaxIdentityCount; ++i) {
            const uint32_t gid = wire::get32(buf + 0x70u + 4u * i);
            const uint32_t fid = wire::get32(buf + 0x98u + 4u * i);
            if (!fid) continue;
            if (gid != kGoodixGroup) { valid = false; break; }
            for (size_t j = 0; j < count; ++j) {
                if (fids[j] == fid) { valid = false; break; }
            }
            if (!valid) break;
            fids[count++] = fid;
        }
    }
    valid = valid && count == wire::get32(buf + 0x6cu);
    wire::wipe(buf, sizeof(buf));
    return valid;
}

inline bool sendRemoveFid(Transport &t, uint32_t fid) {
    if (!fid) return false;
    uint8_t buf[0xcc] = {};
    wire::put32(buf + 0x6cu, kGoodixGroup);
    wire::put32(buf + 0x70u, fid);
    uint32_t cmdStatus = 0;
    bool stale = false;
    const bool ok = t.send(t.ctx, PianoFpRemoveTemplate, buf, sizeof(buf), cmdStatus, stale);
    wire::wipe(buf, sizeof(buf));
    return ok && !stale && !cmdStatus;
}

inline void wipeIrqSecrets(uint8_t *p) {
    wire::wipe(p + kGoodixAuthTokenOffset, kGoodixAuthTokenBytes);
}

inline OpStatus runEnroll(Transport &t, uint32_t userId, uint32_t activeCount,
                          NativeIdentity &outId, bool pauseAfterProgress = false) {
    outId = {};
    if (!t.send || !t.rearm || !t.waitIrq || !t.beginSession || !t.bindSession ||
        !t.clearReceipt || !t.randomBytes || !t.nowMs || !t.nowNs || !t.irqBuf) {
        return OpStatus::NotReady;
    }
    if (activeCount >= mesawire::kMaxIdentityCount) return OpStatus::NoSpace;
    if (t.cancelRequested && t.cancelRequested(t.ctx)) return OpStatus::Cancelled;

    uint32_t preFids[mesawire::kMaxIdentityCount] = {};
    size_t preCount = 0;
    if (!listTemplates(t, preFids, preCount)) return OpStatus::IoError;
    if (preCount >= mesawire::kMaxIdentityCount) return OpStatus::NoSpace;

    IrqInfo irq = {};
    if (!t.rearm(t.ctx, irq)) return OpStatus::IoError;
    const uint32_t generation = irq.generation;
    if (!t.beginSession(t.ctx, PianoFpEnrollStart, userId, true)) return OpStatus::NotPermitted;

    uint8_t pre[0x78] = {};
    uint8_t enroll[0xbcu] = {};
    uint32_t cmdStatus = 0;
    bool stale = false;
    bool started = true;
    bool dbSaveIoLost = false;
    OpStatus status = OpStatus::IoError;
    uint32_t newFid = 0;

    if (!t.send(t.ctx, PianoFpEnrollStart, pre, sizeof(pre), cmdStatus, stale) || stale || cmdStatus) {
        goto cleanup;
    }
    memcpy(enroll + 0x77u, pre + 0x70u, 8u);
    if (!t.beginSession(t.ctx, PianoFpEnrollStep, userId, true)) {
        status = OpStatus::NotPermitted;
        goto cleanup;
    }
    if (!t.send(t.ctx, PianoFpEnrollStep, enroll, sizeof(enroll), cmdStatus, stale) || stale || cmdStatus) {
        goto cleanup;
    }

    {
        const uint64_t deadline = addDeadline(t.nowMs(t.ctx), kEnrollTimeoutMs);
        uint32_t initialRemaining = 0;
        uint32_t lastPercent = 0;
        unsigned highServices = 0;
        bool suppressed = false;
        bool captured = false;

        for (unsigned loop = 0; loop < kMaxEnrollEvents && !captured; ++loop) {
            if (t.cancelRequested && t.cancelRequested(t.ctx)) { status = OpStatus::Cancelled; goto cleanup; }
            const uint64_t now = t.nowMs(t.ctx);
            if (now >= deadline) { status = OpStatus::TimedOut; goto cleanup; }
            const uint64_t rem = deadline - now;
            if (!t.waitIrq(t.ctx, irq.count, rem < kPollSliceMs ? uint32_t(rem) : kPollSliceMs, irq)) {
                status = OpStatus::IoError;
                goto cleanup;
            }
            if (irq.generation != generation) { status = OpStatus::NotReady; goto cleanup; }
            if (!irq.level || (irq.flags & PianoFpIrqChanged)) {
                suppressed = false;
                highServices = 0;
            }
            if (!(irq.flags & PianoFpIrqChanged) && (!irq.level || suppressed)) continue;

            const uint32_t beforeCount = irq.count;
            memset(t.irqBuf, 0, kGoodixIrqPayloadSize);
            wire::put32(t.irqBuf + 0x98u, 1u);
            wire::put32(t.irqBuf + 0xa8u, 0x200u);
            bool sawTerminal = false;
            bool sawProgress = false;
            for (unsigned round = 0; round < kMaxIrqRounds; ++round) {
                if (t.cancelRequested && t.cancelRequested(t.ctx)) { status = OpStatus::Cancelled; goto cleanup; }
                const bool ok = t.send(t.ctx, PianoFpServiceIrq, t.irqBuf, kGoodixIrqPayloadSize,
                                       cmdStatus, stale);
                const uint32_t mask = wire::get32(t.irqBuf + 0x6cu);
                const uint32_t op = wire::get32(t.irqBuf + 0x70u);
                const uint32_t gid = wire::get32(t.irqBuf + 0x80u);
                const uint32_t fid = wire::get32(t.irqBuf + 0x84u);
                const uint32_t remaining = uint32_t(t.irqBuf[0x88u]) | (uint32_t(t.irqBuf[0x89u]) << 8);
                const uint32_t step = wire::get32(t.irqBuf + 0x98u);
                wipeIrqSecrets(t.irqBuf);
                if (step == 8u) wire::wipe(t.irqBuf + kGoodixStep8WipeOffset, kGoodixStep8WipeBytes);
                if (!ok || stale) { status = OpStatus::IoError; goto cleanup; }

                if (mask & 0x80u) {
                    if (op == 0u && !cmdStatus) {
                        if (gid != kGoodixGroup || !fid) { status = OpStatus::ProtocolError; goto cleanup; }
                        if (remaining == 0u) {
                            newFid = fid;
                            sawTerminal = true;
                        } else {
                            if (initialRemaining == 0u) initialRemaining = remaining + 1u;
                            const uint32_t done = initialRemaining > remaining ? initialRemaining - remaining : 1u;
                            uint32_t pct = (done * 100u) / initialRemaining;
                            if (pct > 99u) pct = 99u;
                            if (pct <= lastPercent) pct = lastPercent < 99u ? lastPercent + 1u : 99u;
                            lastPercent = pct;
                            sawProgress = true;
                            if (t.onProgress) t.onProgress(t.ctx, pct);
                        }
                    }
                } else if ((mask & 2u) && t.onStatus) {
                    t.onStatus(t.ctx, mesawire::kBioStatusFingerDown);
                } else if ((mask & 4u) && t.onStatus) {
                    t.onStatus(t.ctx, mesawire::kBioStatusFingerUp);
                }
                if (step != 2u && step != 4u && step != 5u && step != 8u) {
                    if (step != 1u && step != 3u && step != 6u && step != 7u) {
                        status = OpStatus::ProtocolError;
                        goto cleanup;
                    }
                    break;
                }
            }
            if (!t.rearm(t.ctx, irq) || irq.generation != generation) {
                status = OpStatus::IoError;
                goto cleanup;
            }
            if (irq.count != beforeCount) highServices = 0;
            else ++highServices;
            suppressed = highServices >= kMaxHighServices;
            if (sawTerminal) {
                captured = true;
            } else if (sawProgress && pauseAfterProgress && t.waitContinue) {
                if (!t.waitContinue(t.ctx, kPauseWaitMs)) {
                    status = (t.cancelRequested && t.cancelRequested(t.ctx)) ? OpStatus::Cancelled : OpStatus::TimedOut;
                    goto cleanup;
                }
            }
        }
        if (!captured) { status = OpStatus::TimedOut; goto cleanup; }
    }

    for (size_t i = 0; i < preCount; ++i) {
        if (preFids[i] == newFid) { status = OpStatus::ProtocolError; goto cleanup; }
    }
    if (!t.beginSession(t.ctx, PianoFpEnrollFinish, userId, true)) {
        status = OpStatus::NotPermitted;
        goto cleanup;
    }
    if (!sendZero(t, PianoFpEnrollFinish, 0x6cu, cmdStatus, stale) || stale || cmdStatus) goto cleanup;
    if (t.cancelRequested && t.cancelRequested(t.ctx)) { status = OpStatus::Cancelled; goto cleanup; }

    {
        uint8_t save[0x78] = {};
        wire::put32(save + 0x6cu, kGoodixGroup);
        wire::put32(save + 0x70u, newFid);
        const bool ok = t.send(t.ctx, PianoFpDbSave, save, sizeof(save), cmdStatus, stale);
        wire::wipe(save, sizeof(save));
        if (!ok || stale || cmdStatus) {
            dbSaveIoLost = !ok;
            goto cleanup;
        }
    }
    if (!t.bindSession(t.ctx, newFid)) {
        // TA saved but AKS refused binding; attempt scoped orphan removal and never advertise.
        const bool removed = t.removeOrphan ? t.removeOrphan(t.ctx, newFid) : sendRemoveFid(t, newFid);
        status = removed ? OpStatus::NotPermitted : OpStatus::IoError;
        goto cleanup;
    }
    outId.active = true;
    outId.userId = userId;
    outId.fid = newFid;
    t.randomBytes(t.ctx, outId.uuid, mesawire::kUuidSize);
    if (mesawire::isZeroBytes(outId.uuid, mesawire::kUuidSize)) outId.uuid[0] = 1u;
    outId.createdNs = t.nowNs(t.ctx);
    started = false;
    t.clearReceipt(t.ctx);
    if (t.onProgress) t.onProgress(t.ctx, 100u);
    if (t.onEnrolled) t.onEnrolled(t.ctx, outId);
    wire::wipe(pre, sizeof(pre));
    wire::wipe(enroll, sizeof(enroll));
    wire::wipe(t.irqBuf, kGoodixIrqPayloadSize);
    return OpStatus::Ok;

cleanup:
    wire::wipe(pre, sizeof(pre));
    wire::wipe(enroll, sizeof(enroll));
    wire::wipe(t.irqBuf, kGoodixIrqPayloadSize);
    t.clearReceipt(t.ctx);
    if (started) {
        uint32_t cancelStatus = 0;
        bool cancelStale = false;
        sendZero(t, PianoFpCancel, 0x6cu, cancelStatus, cancelStale);
    }
    if (dbSaveIoLost && t.reconnect && t.reconnect(t.ctx)) {
        uint32_t postFids[mesawire::kMaxIdentityCount] = {};
        size_t postCount = 0;
        // Both lists are complete and duplicate-free. Require every old FID and
        // exactly the attempted addition, independent of TA enumeration order.
        if (listTemplates(t, postFids, postCount) && postCount == preCount + 1u) {
            bool exact = true;
            for (size_t i = 0; i < postCount; ++i) {
                bool known = postFids[i] == newFid;
                for (size_t j = 0; j < preCount; ++j) known |= postFids[i] == preFids[j];
                if (!known) exact = false;
            }
            if (exact) {
                const bool removed = t.removeOrphan ? t.removeOrphan(t.ctx, newFid) : sendRemoveFid(t, newFid);
                if (!removed) return OpStatus::IoError;
            }
        }
    }
    return status;
}

inline OpStatus runMatch(Transport &t, NativeState &state, const MatchRequest &req) {
    if (!t.send || !t.rearm || !t.waitIrq || !t.beginSession || !t.verifyReceipt ||
        !t.clearReceipt || !t.nowMs || !t.nowNs || !t.irqBuf || !req.challenge) {
        return OpStatus::NotReady;
    }
    if (state.lockout.isLockedOut(t.nowNs(t.ctx))) return OpStatus::LockedOut;
    if (t.cancelRequested && t.cancelRequested(t.ctx)) return OpStatus::Cancelled;

    const bool wildcard = (req.userId == mesawire::kNoCatacombAllUsers);
    IrqInfo irq = {};
    if (!t.rearm(t.ctx, irq)) return OpStatus::IoError;
    const uint32_t generation = irq.generation;
    if (!t.beginSession(t.ctx, PianoFpIdentify, req.userId, !wildcard)) return OpStatus::NotPermitted;

    uint8_t auth[0x80] = {};
    wire::put64(auth + 0x70u, req.challenge);
    wire::put32(auth + 0x78u, UINT32_MAX);
    uint32_t cmdStatus = 0;
    bool stale = false;
    const bool idOk = t.send(t.ctx, PianoFpIdentify, auth, sizeof(auth), cmdStatus, stale);
    wire::wipe(auth, sizeof(auth));
    OpStatus status = OpStatus::IoError;
    bool keepReceipt = false;
    bool sentDown = false;
    if (!idOk || stale || cmdStatus) goto cleanup;

    {
        const uint64_t deadline = addDeadline(t.nowMs(t.ctx), kMatchTimeoutMs);
        unsigned highServices = 0;
        bool suppressed = false;
        while (true) {
            if (t.cancelRequested && t.cancelRequested(t.ctx)) { status = OpStatus::Cancelled; goto cleanup; }
            const uint64_t now = t.nowMs(t.ctx);
            if (now >= deadline) { status = OpStatus::TimedOut; goto cleanup; }
            const uint64_t rem = deadline - now;
            if (!t.waitIrq(t.ctx, irq.count, rem < kPollSliceMs ? uint32_t(rem) : kPollSliceMs, irq)) {
                status = OpStatus::IoError;
                goto cleanup;
            }
            if (irq.generation != generation) { status = OpStatus::NotReady; goto cleanup; }
            if (!irq.level || (irq.flags & PianoFpIrqChanged)) {
                suppressed = false;
                highServices = 0;
            }
            if (!(irq.flags & PianoFpIrqChanged) && (!irq.level || suppressed)) continue;

            const uint32_t beforeCount = irq.count;
            memset(t.irqBuf, 0, kGoodixIrqPayloadSize);
            wire::put32(t.irqBuf + 0x98u, 1u);
            wire::put32(t.irqBuf + 0xa8u, 0x200u);
            bool sawMatch = false;
            bool sawNoMatch = false;
            uint32_t matchedFid = 0;

            for (unsigned round = 0; round < kMaxIrqRounds; ++round) {
                if (t.cancelRequested && t.cancelRequested(t.ctx)) { status = OpStatus::Cancelled; goto cleanup; }
                const bool ok = t.send(t.ctx, PianoFpServiceIrq, t.irqBuf, kGoodixIrqPayloadSize,
                                       cmdStatus, stale);
                const uint32_t mask = wire::get32(t.irqBuf + 0x6cu);
                const uint32_t op = wire::get32(t.irqBuf + 0x70u);
                const uint32_t gid = wire::get32(t.irqBuf + 0x80u);
                const uint32_t fid = wire::get32(t.irqBuf + 0x84u);
                const uint32_t step = wire::get32(t.irqBuf + 0x98u);
                wipeIrqSecrets(t.irqBuf);
                if (step == 8u) wire::wipe(t.irqBuf + kGoodixStep8WipeOffset, kGoodixStep8WipeBytes);
                if (!ok || stale) { status = OpStatus::IoError; goto cleanup; }

                if (mask & 0x80u) {
                    if (op == 1u || op == 2u) {
                        if (!cmdStatus && fid && gid == kGoodixGroup) {
                            matchedFid = fid;
                            sawMatch = true;
                        } else if (cmdStatus == kGoodixNoMatchPrimary || cmdStatus == kGoodixNoMatchAlt) {
                            sawNoMatch = true;
                        }
                    }
                } else if ((mask & 2u) && !sentDown) {
                    sentDown = true;
                    if (t.onStatus) t.onStatus(t.ctx, mesawire::kBioStatusFingerDown);
                } else if ((mask & 4u) && t.onStatus) {
                    t.onStatus(t.ctx, mesawire::kBioStatusFingerUp);
                }
                if (step != 2u && step != 4u && step != 5u && step != 8u) {
                    if (step != 1u && step != 3u && step != 6u && step != 7u) {
                        status = OpStatus::ProtocolError;
                        goto cleanup;
                    }
                    break;
                }
            }
            if (!t.rearm(t.ctx, irq) || irq.generation != generation) {
                status = OpStatus::IoError;
                goto cleanup;
            }
            if (irq.count != beforeCount) highServices = 0;
            else ++highServices;
            suppressed = highServices >= kMaxHighServices;

            const uint64_t tsNs = t.nowNs(t.ctx);
            if (sawNoMatch) {
                t.clearReceipt(t.ctx);
                const bool locked = state.lockout.recordFailure(tsNs);
                if (t.onNoMatch) t.onNoMatch(t.ctx, req.userId, locked, tsNs);
                status = locked ? OpStatus::LockedOut : OpStatus::NoMatch;
                goto cleanup;
            }
            if (sawMatch) {
                NativeIdentity *id = state.findByFid(matchedFid);
                if (!id || !state.matchesSelection(req, *id) ||
                    !t.verifyReceipt(t.ctx, req.challenge, id->fid, id->userId)) {
                    status = OpStatus::NotPermitted;
                    goto cleanup;
                }
                state.lockout.reset();
                keepReceipt = true;
                status = OpStatus::Ok;
                if (t.onMatched) t.onMatched(t.ctx, *id, tsNs);
                goto cleanup;
            }
        }
    }

cleanup:
    wire::wipe(t.irqBuf, kGoodixIrqPayloadSize);
    if (!keepReceipt) t.clearReceipt(t.ctx);
    uint32_t cancelStatus = 0;
    bool cancelStale = false;
    sendZero(t, PianoFpCancel, 0x6cu, cancelStatus, cancelStale);
    return status;
}

} // namespace pianofp::native
