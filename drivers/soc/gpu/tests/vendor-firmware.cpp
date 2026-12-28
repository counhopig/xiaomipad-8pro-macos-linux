// SPDX-License-Identifier: BSD-2-Clause-Patent
// Xiaomi GPU firmware validation and staging tests.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include <IOKit/IOReturn.h>
constexpr IOReturn kIOReturnBadMedia = static_cast<IOReturn>(0xe00002d3u);

#define IOMallocType(T) new T
#define IOFreeType(p, T) delete (p)
#include "VendorFirmwarePolicy.h"
#include "NativeAdrenoSha256.h"
#include "A830Cp.h"
#include "A830Zap.h"
#include "A830Regs.h"

static unsigned gChecks, gFailures;
#define CHECK(cond)                                                                                              \
  do {                                                                                                           \
    ++gChecks;                                                                                                   \
    if (!(cond)) {                                                                                               \
      ++gFailures;                                                                                               \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                       \
    }                                                                                                            \
  } while (0)

struct BlobMap {
  std::map<std::string, std::vector<uint8_t>> files;
  std::map<std::string, std::vector<uint8_t>> fakeHashes;
};

static IOReturn runFakeMatch(const BlobMap &m, Adreno830Firmware out[4], VendorFirmwareBoard *board)
{
  return matchVendorFirmwareProfiles(
      [&](const char *name, const uint8_t **bytes, size_t *len) {
        auto it = m.files.find(name);
        if (it == m.files.end()) return false;
        *bytes = it->second.data();
        *len = it->second.size();
        return true;
      },
      [&](const uint8_t *bytes, size_t len, uint8_t digest[32]) {
        for (const auto &[name, data] : m.files) {
          if (data.data() == bytes && data.size() == len) {
            auto hit = m.fakeHashes.find(name);
            if (hit != m.fakeHashes.end() && hit->second.size() == 32) {
              std::memcpy(digest, hit->second.data(), 32);
              return;
            }
          }
        }
        NativeAdrenoSha256::hash(bytes, len, digest);
      },
      out, board);
}

static BlobMap makeSet(const piano_stock_firmware::StockFirmwareFile *profile = piano_stock_firmware::kFiles)
{
  BlobMap m;
  for (unsigned i = 0; i < 4; ++i) {
    const char *name = profile[i].name;
    const size_t len = profile[i].length;
    const uint8_t *dig = profile[i].digest;
    m.files[name] = std::vector<uint8_t>(len, uint8_t(i + 0x20));
    m.fakeHashes[name] = std::vector<uint8_t>(dig, dig + 32);
  }
  return m;
}

static void testProfileMatching()
{
  Adreno830Firmware out[4] = {};
  VendorFirmwareBoard board = kVendorFirmwareNone;

  BlobMap piano = makeSet();
  CHECK(runFakeMatch(piano, out, &board) == kIOReturnSuccess);
  CHECK(board == kVendorFirmwarePiano && std::strcmp(vendorFirmwareLabel(board), "piano") == 0);
  CHECK(out[0].length == 88896u && out[1].length == 111476u && out[2].length == 25044u && out[3].length == 12088u);

  BlobMap os4 = makeSet(piano_stock_firmware::kFilesOS4);
  CHECK(runFakeMatch(os4, out, &board) == kIOReturnSuccess);
  CHECK(out[0].length == 88896u && out[1].length == 111892u && out[2].length == 25340u && out[3].length == 12088u);

  // A corrupted final file must not publish a partially matched set.
  BlobMap badZap = piano;
  badZap.fakeHashes["gen80000_zap.mbn"][0] ^= 1u;
  Adreno830Firmware untouched[4] = {};
  board = kVendorFirmwareNone;
  CHECK(runFakeMatch(badZap, untouched, &board) == kIOReturnBadMedia);
  CHECK(board == kVendorFirmwareNone);
  for (const auto &file : untouched) CHECK(file.bytes == nullptr && file.length == 0);

  A830ZapImage zap{};
  zap.loads = 1;
  zap.span = A830ZapRegionBytes;
  CHECK(A830Zap::parseMdt(piano.files["gen80000_zap.mbn"].data(), 4, &zap) == kIOReturnBadArgument);
  CHECK(zap.loads == 0 && zap.span == 0 && zap.error == A830ZapErrorShort);

  BlobMap mixedLen = piano;
  mixedLen.files["gen80000_aqe.fw"].pop_back();
  CHECK(runFakeMatch(mixedLen, out, &board) == kIOReturnBadArgument);

  // Single-bit digest corruption fails with BadMedia.
  BlobMap corrupt = piano;
  corrupt.fakeHashes["gen80000_sqe.fw"][0] ^= 1u;
  CHECK(runFakeMatch(corrupt, out, &board) == kIOReturnBadMedia);

  // Missing file fails with BadArgument.
  BlobMap missing = piano;
  missing.files.erase("gen80000_gmu.bin");
  CHECK(runFakeMatch(missing, out, &board) == kIOReturnBadArgument);
}

static void testOwnerSet()
{
  BlobMap ota;
  auto put = [](std::vector<uint8_t> &v, unsigned at, uint32_t n) {
    for (unsigned i = 0; i < 4; ++i) v.at(at + i) = uint8_t(n >> (8 * i));
  };
  auto &gmu = ota.files["gen80000_gmu.bin"];
  gmu.resize(20);
  put(gmu, 4, 4);
  gmu[16] = 1;
  ota.files["gen80000_aqe.fw"].resize(25344, 2);
  ota.files["gen80000_sqe.fw"].resize(111896, 3);
  auto &zap = ota.files["gen80000_zap.mbn"];
  zap.resize(8192);
  std::memcpy(zap.data(), "\x7f" "ELF\1\1\1", 7);
  put(zap, 28, 52);
  put(zap, 42, 32 | (3 << 16));
  put(zap, 52 + 16, 148);
  put(zap, 84, 1);
  put(zap, 84 + 4, 4096);
  put(zap, 84 + 16, 256);
  put(zap, 84 + 20, 4096);
  put(zap, 84 + 24, A830ZapMdtRelocatable);
  put(zap, 116 + 4, 7904);
  put(zap, 116 + 16, 288);
  put(zap, 116 + 24, A830ZapMdtTypeHash);

  Adreno830Firmware images[4]{};
  VendorFirmwareBoard board = kVendorFirmwareNone;
  CHECK(runFakeMatch(ota, images, &board) == kIOReturnSuccess && board == kVendorFirmwarePiano);
  for (const auto &image : images) {
    uint8_t digest[32];
    NativeAdrenoSha256::hash(image.bytes, image.length, digest);
    CHECK(!std::memcmp(digest, image.sha256, sizeof digest));
  }
  auto reject = [](const BlobMap &m) {
    Adreno830Firmware out[4]{};
    VendorFirmwareBoard result = kVendorFirmwareNone;
    CHECK(runFakeMatch(m, out, &result) != kIOReturnSuccess && result == kVendorFirmwareNone);
    for (const auto &image : out) CHECK(!image.bytes && !image.length);
  };
  for (unsigned i : {1u, 2u}) {
    const auto *name = piano_stock_firmware::kFiles[i].name;
    auto set = ota;
    auto &code = set.files[name];
    put(code, 4, 0);   // rest of payload still non-zero
    reject(set);
    put(code, 4, 1);
    const size_t minimum = i == 1 ? 32768 : 8192;
    code.resize(minimum);
    CHECK(runFakeMatch(set, images, &board) == kIOReturnSuccess);
    code.resize(minimum - 4);
    reject(set);
    code.resize(8);    // version but no executable body
    reject(set);
  }
  for (const auto &[name, data] : ota.files) {
    auto bad = ota;
    auto &file = bad.files[name];
    file.pop_back();
    reject(bad);
    file.assign(data.size(), 0);
    reject(bad);
    file.resize(4);
    reject(bad);
    file.clear();
    reject(bad);
    file.resize(256 * 1024 + 4, 1);
    reject(bad);
    bad.files.erase(name);
    reject(bad);
  }
  zap[0] = 0;
  reject(ota);
  zap[0] = 127;
  put(zap, 116 + 4, 8192);
  reject(ota);
  put(zap, 116 + 4, 7904);
  put(gmu, 4, 8);
  reject(ota);
  put(gmu, 4, 4);
  gmu[16] = 0;
  reject(ota);
}

static void testPianoMicrocodeSizes()
{
  std::vector<uint8_t> sqe(piano_stock_firmware::kFiles[1].length, 0x5au);
  std::vector<uint8_t> aqe(piano_stock_firmware::kFiles[2].length, 0xa5u);
  std::vector<uint8_t> sqeDst(A830_GPU_VA_SQE_BYTES, 0xffu);
  std::vector<uint8_t> aqeDst(A830_GPU_VA_AQE_BYTES, 0xffu);
  size_t sqeCopied = 0, aqeCopied = 0;
  CHECK(A830Cp::stageMicrocode(sqe.data(), sqe.size(), sqeDst.data(), sqeDst.size(), &sqeCopied) == kIOReturnSuccess);
  CHECK(sqeCopied == 111476u - A830_FW_HEADER_BYTES);
  CHECK(A830Cp::stageMicrocode(aqe.data(), aqe.size(), aqeDst.data(), aqeDst.size(), &aqeCopied) == kIOReturnSuccess);
  CHECK(aqeCopied == 25044u - A830_FW_HEADER_BYTES);
}

static bool readFile(const std::string &path, std::vector<uint8_t> &out)
{
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return !out.empty();
}

static void testRealPianoFirmwareIfPresent()
{
  const char *dir = std::getenv("PIANO_GPU_FW_DIR");
  if (!dir || !*dir) return;
  const std::string base(dir);
  std::map<std::string, std::vector<uint8_t>> files;
  const std::pair<const char *, std::string> paths[4] = {
      {"gen80000_gmu.bin", base + "/gen80000_gmu.bin"},
      {"gen80000_sqe.fw", base + "/gen80000_sqe.fw"},
      {"gen80000_aqe.fw", base + "/gen80000_aqe.fw"},
      {"gen80000_zap.mbn", base + "/gen80000_zap.mbn"},
  };
  for (const auto &[name, path] : paths) {
    std::vector<uint8_t> data;
    CHECK(readFile(path, data));
    files[name] = std::move(data);
  }
  Adreno830Firmware out[4] = {};
  VendorFirmwareBoard board = kVendorFirmwareNone;
  const IOReturn r = matchVendorFirmwareProfiles(
      [&](const char *name, const uint8_t **bytes, size_t *len) {
        auto it = files.find(name);
        if (it == files.end()) return false;
        *bytes = it->second.data();
        *len = it->second.size();
        return true;
      },
      [](const uint8_t *bytes, size_t len, uint8_t digest[32]) {
        NativeAdrenoSha256::hash(bytes, len, digest);
      },
      out, &board);
  CHECK(r == kIOReturnSuccess && board == kVendorFirmwarePiano);

  for (const char *name : {"gen80000_sqe.fw", "gen80000_aqe.fw"}) {
    BlobMap bad{files, {}};
    auto &code = bad.files[name];
    CHECK(code.size() >= 8 && (code[4] || code[5] || code[6] || code[7]));
    code.resize(8);
    CHECK(runFakeMatch(bad, out, &board) != kIOReturnSuccess);
    code = files.at(name);
    std::memset(code.data() + 4, 0, 4);
    CHECK(runFakeMatch(bad, out, &board) != kIOReturnSuccess);
  }

  // Verify real Xiaomi-signed ZAP parses cleanly with A830Zap::parseMdt.
  A830ZapImage zap{};
  CHECK(A830Zap::parseMdt(files["gen80000_zap.mbn"].data(), files["gen80000_zap.mbn"].size(), &zap) == kIOReturnSuccess);
  CHECK(zap.loads == 1u && zap.span <= A830ZapRegionBytes && zap.metadata_bytes <= A830ZapMetadataMax);
}

int main()
{
  testProfileMatching();
  testPianoMicrocodeSizes();
  testOwnerSet();
  testRealPianoFirmwareIfPresent();
  std::printf("vendor-firmware: %u checks, %u failures\n", gChecks, gFailures);
  return gFailures ? 1 : 0;
}
