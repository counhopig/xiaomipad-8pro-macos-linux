// SPDX-License-Identifier: BSD-2-Clause-Patent
// The owning worker is the sole reader and releases its image on exit. No IRQ,
// power callback chooses the file. Only current may use the owner inventory.
#pragma once
#include "FatVolume.h"
#include "FirmwareIndex.h"
#include "FirmwareSha256.h"
#include <IOKit/IOLib.h>

extern "C" {
int native_ufs_part_find(const char *name, uint32_t *lun, uint64_t *first, uint64_t *blocks);
int native_ufs_part_read(uint32_t lun, uint64_t lba, uint32_t blocks, void *dst);
}

namespace espfw {

struct Pin {
    const char *stem;
    const char *extension;
    uint32_t bytes;
    uint32_t sha[8]; // FIPS 180-4 words in host byte order
};

struct Volume {
    FatVolume fat;
    uint32_t lun;
    uint64_t first, blocks, cached;
    uint8_t block[4096]; // NativeUfs exports 4 KiB LBAs regardless of FAT sector size.

    static int read(void *context, uint64_t offset, void *to, size_t length) {
        auto &v = *static_cast<Volume *>(context);
        auto *out = static_cast<uint8_t *>(to);
        while (length) {
            const uint64_t lba = offset / sizeof(v.block);
            if (lba >= v.blocks) return -1;
            if (v.cached != lba) {
                v.cached = UINT64_MAX;
                if (!native_ufs_part_read(v.lun, v.first + lba, 1, v.block)) return -1;
                v.cached = lba;
            }
            const size_t within = offset % sizeof(v.block);
            const size_t left = sizeof(v.block) - within;
            const size_t n = length < left ? length : left;
            memcpy(out, v.block + within, n);
            out += n;
            offset += n;
            length -= n;
        }
        return 0;
    }

    bool indexed(const char *name, uint32_t size, const uint8_t digest[32]) {
        FatFile file;
        if (fat_open(&fat, "EFI/DARWIN/firmware/current/COMPLETE", &file) || file.directory ||
            !file.size || file.size > 65536) return false;
        auto *json = static_cast<uint8_t *>(IOMallocData(file.size));
        if (!json) return false;
        const bool ok = !fat_read(&fat, &file, 0, json, file.size) &&
                        FirmwareIndex(json, file.size).matches(name, size, digest);
        IOFreeData(json, file.size);
        return ok;
    }

    bool mount(bool legacyEsp, const bool *stopping) {
        // NativeUfs starts concurrently. Bound discovery by the audio worker's
        // 2 s shutdown budget, in 100 ms ticks. Never retry a bad volume.
        for (unsigned retry = 0; ; ++retry) {
            if (stopping && __atomic_load_n(stopping, __ATOMIC_ACQUIRE)) return false;
            if (native_ufs_part_find("macos_esp", &lun, &first, &blocks) ||
                (legacyEsp && native_ufs_part_find("esp", &lun, &first, &blocks))) break;
            if (retry == 20) return false;
            IOSleep(100);
        }
        cached = UINT64_MAX;
        return blocks && blocks <= UINT64_MAX / sizeof(block) && first <= UINT64_MAX - blocks &&
               fat_mount(&fat, blocks * sizeof(block), read, this) == FatOk && fat.fat32;
    }
};

struct Image {
    const uint8_t *data = nullptr;
    uint32_t bytes = 0;
    const Pin *loaded = nullptr;

    void reset() {
        if (loaded) IOFreeData(const_cast<uint8_t *>(data), bytes);
        data = nullptr;
        bytes = 0;
        loaded = nullptr;
    }

    static bool verify(Volume &vol, const Pin &pin, const char *name, const uint8_t *buf, uint32_t size) {
        fwsha::Sha256 state;
        uint8_t digest[32];
        fwsha::sha256Update(state, buf, size);
        fwsha::sha256Final(state, digest);
        bool pinned = size == pin.bytes;
        for (unsigned i = 0; i < 8; ++i) {
            const uint8_t *w = digest + 4 * i;
            if ((uint32_t(w[0]) << 24 | uint32_t(w[1]) << 16 | uint32_t(w[2]) << 8 | w[3]) != pin.sha[i])
                pinned = false;
        }
        return pinned || (name && vol.indexed(name, size, digest));
    }

    bool load(const Pin &pin, const bool *stopping = nullptr, bool audio = false) {
        if (loaded) return loaded == &pin;
        if (!pin.bytes || pin.bytes > 245760) return false; // largest supported NT36532 image
        auto *vol = IOMallocType(Volume);
        if (!vol) return false;
        if (vol->mount(audio, stopping)) {
            static const char *const roots[] = {
                "EFI/DARWIN/firmware/current/", "EFI/UniXNU/firmware/",
                "EFI/UniXNU/firmware/PianoAudio/", "EFI/UniXNU/piano-", "EFI/DARWIN/piano-"
            };
            for (unsigned i = 0; i < (audio ? 5u : 2u); ++i) {
                char path[96];
                const int n = snprintf(path, sizeof(path), "%s%s.%s", roots[i], pin.stem, pin.extension);
                if (n < 0 || size_t(n) >= sizeof(path)) break;
                FatFile file;
                const int rc = fat_open(&vol->fat, path, &file);
                if (rc == FatNotFound) continue;
                // Do not silently downgrade an existing corrupt generation.
                if (rc || file.directory || !file.size || file.size > 245760 || (i && file.size != pin.bytes)) break;
                const char *name = i ? nullptr : path + strlen(roots[0]);
                auto *buf = static_cast<uint8_t *>(IOMallocData(file.size));
                if (!buf) break;
                if (!fat_read(&vol->fat, &file, 0, buf, file.size) && verify(*vol, pin, name, buf, file.size)) {
                    data = buf;
                    bytes = file.size;
                    loaded = &pin;
                } else {
                    IOFreeData(buf, file.size);
                }
                break;
            }
        }
        IOFreeType(vol, Volume);
        return loaded != nullptr;
    }
};

} // namespace espfw
