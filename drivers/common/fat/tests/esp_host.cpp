// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <cstdio>
#include <initializer_list>
#include <cstdlib>
#include <cstring>
#include <string>
#include "EspPins.h"

static FILE *disk;
static unsigned waits, reads;
static bool unavailable;
void IOSleep(unsigned ms) { assert(ms == 100); ++waits; }

extern "C" int native_ufs_part_find(const char *name, uint32_t *lun, uint64_t *first, uint64_t *blocks)
{
    assert(!strcmp(name, "macos_esp"));
    if (unavailable || waits < 2) return 0;
    *lun = 3;
    *first = 89;
    *blocks = 16384;
    return 1;
}

extern "C" int native_ufs_part_read(uint32_t lun, uint64_t lba, uint32_t blocks, void *dst)
{
    assert(lun == 3 && blocks == 1 && lba >= 89 && lba < 89 + 16384);
    ++reads;
    return !fseek(disk, long((lba - 89) * 4096), SEEK_SET) && fread(dst, 4096, 1, disk) == 1;
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    disk = fopen(argv[1], "rb");
    assert(disk);
    espfw::Image image;
    unavailable = true;
    assert(!image.load(boePin) && waits == 20 && !reads);
    waits = 0;
    unavailable = false;
    bool stopped = true;
    assert(!image.load(boePin, &stopped) && !waits);
    for (const espfw::Pin *pin : {&boePin, &csotPin, &mcuPin, &presetPin}) {
        auto bad = *pin;
        bad.sha[0] ^= 1;
        assert(!image.load(bad, nullptr, pin == &presetPin) && !image.data && !image.bytes);
        assert(waits == 2);
        bad = *pin;
        bad.bytes--;
        assert(!image.load(bad) && !image.data);
        bad = *pin;
        bad.stem = "missing";
        assert(!image.load(bad) && !image.data);
        assert(image.load(*pin, nullptr, pin == &presetPin));
        const uint8_t *saved = image.data;
        const unsigned before = reads;
        // A controller restart or detached cover uses the retained image.
        unavailable = true;
        for (int n = 0; n < 100; ++n)
            assert(image.load(*pin) && image.data == saved && image.bytes == pin->bytes);
        assert(!image.load(bad) && reads == before && waits == 2);
        image.reset();
        image.reset();
        assert(!image.data && !image.bytes);
        unavailable = false;
    }
    assert(!image.load(corruptPin)); // valid legacy file must not hide bad current data
    auto large = boePin;
    ++large.bytes;
    const unsigned before = reads;
    assert(!image.load(large) && reads == before);
    assert(image.load(changedPin) && image.bytes == 8192);
    image.reset();
    assert(image.load(resizedPin) && image.bytes == 16640);
    image.reset();
    assert(!image.load(unlistedPin));
    assert(!image.load(oversizePin));
    uint8_t digest[32] = {};
    const auto match = [&](const std::string &json) {
        return espfw::FirmwareIndex(reinterpret_cast<const uint8_t *>(json.data()), json.size())
            .matches("MCU_Upgrade.bin", 27, digest);
    };
    const std::string hash(64, '0');
    const std::string base = R"({"schema":1,"board":"piano","files":{)";
    const std::string entry = R"("MCU_Upgrade.bin":")" + hash + '"';
    const std::string valid = base + entry + "}}";
    assert(match(valid));
    assert(match(base + entry + R"(},"sizes":{"MCU_Upgrade.bin":27}})"));
    assert(!match(base + entry + R"(},"sizes":{"MCU_Upgrade.bin":28}})"));
    assert(!match(base + entry + R"(},"schema":1})"));
    assert(!match(base + entry + "," + entry + "}}"));
    assert(!match(base + R"("else/MCU_Upgrade.bin":")" + hash + R"("}})"));
    assert(!match(base + R"("MCU_Upgrade.bin":")" + hash + R"(a"}})"));
    assert(!match(base + R"("MCU_Upgrade.bin":")" + hash.substr(1) + R"(g"}})"));
    assert(!match(valid + "x") && !match(valid + std::string(65536, ' ')));
    for (size_t n = 0; n < valid.size(); ++n) assert(!match(valid.substr(0, n)));
    fclose(disk);
}
