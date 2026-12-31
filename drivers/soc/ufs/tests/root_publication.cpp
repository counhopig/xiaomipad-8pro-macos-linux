// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan+UBSan tests for RootLayout.h: where NativeUfs publishes the root from. The root is the system disk whose store fills
// the one Apple APFS partition named "macos" on LUN 0; that partition is also the only range NativeUfs writes. The GPT fixtures
// use the tablet's LUN 0 geometry and an independent CRC32 and GUID encoder.
#include <cassert>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <map>
#include <strings.h>
#include <vector>

#include "Piano.h"
#include "RootDiagnostics.h"

namespace {
// The kernel types and services RootLayout.h uses (RootCommands.h and NativeUfs.cpp provide them in the driver).
using IOReturn = int;
constexpr IOReturn kIOReturnSuccess = 0, kIOReturnIOError = 1;
struct PartitionRange { uint64_t first, last; };
UfsRootDiagnostics gRootDiagnostic;
unsigned gLogLines;
void IOLog (const char *, ...) { ++gLogLines; }
void rootStage (const char *stage) { gRootDiagnostic.stage = stage; }

struct Read { uint8_t lun; uint64_t lba; uint32_t blocks; };
std::map<uint64_t, std::vector<uint8_t>> gBlocks;
std::vector<Read> gReads;
FILE *gImage;
void (*gTrace) (Read);
uint64_t gFailLba = UINT64_MAX;

IOReturn hostRead4k (uint8_t lun, uint64_t lba, uint32_t blocks, void *dst)
{
  gReads.push_back ({lun, lba, blocks});
  if (gTrace) gTrace (gReads.back ());
  if (gImage) {
    assert (!lun);
    if (fseeko (gImage, lba * 4096, SEEK_SET) || fread (dst, 4096, blocks, gImage) != blocks)
      return kIOReturnIOError;
    return kIOReturnSuccess;
  }
  if (lba <= gFailLba && gFailLba < lba + blocks) return kIOReturnIOError;
  for (uint32_t i = 0; i < blocks; ++i) {
    auto block = gBlocks.find (lba + i);
    uint8_t *at = static_cast<uint8_t *> (dst) + i * 4096;
    if (block == gBlocks.end ()) memset (at, 0, 4096);
    else memcpy (at, block->second.data (), 4096);
  }
  return kIOReturnSuccess;
}

#include "RootLayout.h"

uint32_t crc32 (const uint8_t *data, size_t bytes)
{
  static uint32_t table[256];
  if (!table[1])
    for (uint32_t n = 0; n < 256; ++n) {
      uint32_t c = n;
      for (int k = 0; k < 8; ++k) c = c & 1 ? 0xedb88320U ^ (c >> 1) : c >> 1;
      table[n] = c;
    }
  uint32_t crc = 0xffffffffU;
  for (size_t i = 0; i < bytes; ++i) crc = table[(crc ^ data[i]) & 0xff] ^ (crc >> 8);
  return ~crc;
}

void put32 (uint8_t *at, uint32_t v) { for (int i = 0; i < 4; ++i) at[i] = uint8_t (v >> (8 * i)); }
void put64 (uint8_t *at, uint64_t v) { for (int i = 0; i < 8; ++i) at[i] = uint8_t (v >> (8 * i)); }

// A GUID string in GPT's mixed-endian byte order.
void putGuid (uint8_t *at, const char *text)
{
  unsigned v[16];
  sscanf (text, "%2x%2x%2x%2x-%2x%2x-%2x%2x-%2x%2x-%2x%2x%2x%2x%2x%2x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6],
          &v[7], &v[8], &v[9], &v[10], &v[11], &v[12], &v[13], &v[14], &v[15]);
  static const int order[16] = {3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15};
  for (int i = 0; i < 16; ++i) at[i] = uint8_t (v[order[i]]);
}

constexpr const char *kApfs = "7C3457EF-0000-11AA-AA11-00306543ECAC";
constexpr const char *kLinux = "0FC63DAF-8483-4772-8E79-3D69D8477DE4";
constexpr const char *kEsp = "C12A7328-F81F-11D2-BA4B-00A0C93EC93B";
constexpr const char *kAndroid = "1B81E7E6-F50D-419B-A739-2AEEF8DA3335";
constexpr const char *kNvram = "7E0056A9-C6BC-4A77-BDBA-D5535F1C827B";
constexpr const char *kUnused = "00000000-0000-0000-0000-000000000000";

struct Part { const char *type; uint64_t first, last; const char *name; };

// boards/piano/board.toml [installer], 512 GB LUN 0. The default android-linux-macos plan from
// tools/installer/layout.py, with the 33 protected entries collapsed into a single occupied range.
constexpr uint64_t kLastUsable = 124552186;
struct Gpt {
  uint64_t backup = 124552191, firstUsable = 6, lastUsable = kLastUsable, entriesLba = 2;
  uint32_t count = 128, revision = 0x00010000;
  std::vector<Part> parts = {{kLinux, 6, 3632127, "protected"},
                             {kAndroid, 3632128, 7826431, "userdata"},
                             {kLinux, 7827456, 23556095, "linux_rootfs"},
                             {kLinux, 23556096, 66189311, "linux_data"},
                             {kEsp, 66189312, 66451455, "macos_esp"},
                             {kNvram, 66451456, 66453503, "macos_nvram"},
                             {kApfs, 66453504, kLastUsable, "macos"}};
  size_t lastSlot = 0;  // when set, the last partition's entry index
  bool breakHeaderCrc = false, breakEntriesCrc = false;

  void write () const
  {
    gBlocks.clear ();
    gReads.clear ();
    // At least the largest table the parser accepts; the CRC covers the declared count.
    std::vector<uint8_t> entries (size_t (count > 128 ? count + 31 : 128) / 32 * 32 * 128);
    for (size_t i = 0; i < parts.size (); ++i) {
      uint8_t *e = entries.data () + (lastSlot && i + 1 == parts.size () ? lastSlot : i) * 128;
      putGuid (e, parts[i].type);
      put64 (e + 16, 0x1000 + i);
      put64 (e + 32, parts[i].first);
      put64 (e + 40, parts[i].last);
      for (size_t c = 0; parts[i].name[c]; ++c) e[56 + 2 * c] = uint8_t (parts[i].name[c]);
    }
    std::vector<uint8_t> header (4096);
    memcpy (header.data (), "EFI PART", 8);
    put32 (&header[8], revision);
    put32 (&header[12], 92);
    put64 (&header[24], 1);
    put64 (&header[32], backup);
    put64 (&header[40], firstUsable);
    put64 (&header[48], lastUsable);
    put64 (&header[72], entriesLba);
    put32 (&header[80], count);
    put32 (&header[84], 128);
    put32 (&header[88], crc32 (entries.data (), size_t (count) * 128) ^ breakEntriesCrc);
    put32 (&header[16], crc32 (header.data (), 92) ^ breakHeaderCrc);
    gBlocks[1] = header;
    for (size_t b = 0; b < entries.size () / 4096; ++b)
      gBlocks[entriesLba + b].assign (entries.begin () + b * 4096, entries.begin () + (b + 1) * 4096);
  }
};

struct Found { bool ok; const char *why; StoreLayout layout; };

Found find (const Gpt &gpt)
{
  gpt.write ();
  gRootDiagnostic = {};
  Found found {false, "", {}};
  found.ok = findStoreLayout (&found.layout, &found.why);
  return found;
}

bool refused (const Gpt &gpt, const char *why)
{
  Found found = find (gpt);
  return !found.ok && !strcmp (found.why, why) && !gRootDiagnostic.first;
}

void testTabletLayout ()
{
  Gpt gpt;
  const unsigned lines = gLogLines;
  Found found = find (gpt);
  assert (found.ok);
  assert (gLogLines - lines == gpt.parts.size ());  // one console line per used entry
  assert (found.layout.macos.first == 66453504 && found.layout.macos.last == kLastUsable);
  assert (gRootDiagnostic.first == 66453504 && gRootDiagnostic.last == kLastUsable);
  // The persistent store compares these GPT facts before and after it writes.
  assert (found.layout.gptEntriesLba == 2 && found.layout.gptEntryCount == 128);
  assert (found.layout.gptHeaderCrc == le32 (gBlocks[1].data () + 16));
  assert (found.layout.gptEntriesCrc == le32 (gBlocks[1].data () + 88));
  // One header read and one read of the four entry blocks, all on LUN 0: the parser fits the driver's scratch.
  assert (gReads.size () == 2);
  assert (gReads[0].lun == 0 && gReads[0].lba == 1 && gReads[0].blocks == 1);
  assert (gReads[1].lun == 0 && gReads[1].lba == 2 && gReads[1].blocks == 4);
  assert (!strcmp (gRootDiagnostic.stage, "GPT entries"));
  // An Android and macOS layout: the partition may start anywhere in the usable range.
  gpt.parts.resize (2);
  gpt.parts.push_back ({kEsp, 7827456, 8089599, "macos_esp"});
  gpt.parts.push_back ({kNvram, 8089600, 8091647, "macos_nvram"});
  gpt.parts.push_back ({kApfs, 8091648, kLastUsable, "macos"});
  found = find (gpt);
  assert (found.ok && found.layout.macos.first == 8091648 && found.layout.macos.last == kLastUsable);
}

void testNoSystemDisk ()
{
  Gpt gpt;
  // Earlier versions kept the system volume and the Data overlay in two partitions: neither is the system disk.
  gpt.parts.back () = {kApfs, 66453504, 110835711, "macos_root"};
  gpt.parts.push_back ({kApfs, 110835712, kLastUsable, "macos_data"});
  assert (refused (gpt, "no macos partition"));
  // Only the Apple APFS type with the exact name counts.
  gpt = {};
  gpt.parts.back ().type = kLinux;
  assert (refused (gpt, "no macos partition"));
  gpt = {};
  gpt.parts.back ().name = "macos1";
  assert (refused (gpt, "no macos partition"));
  gpt = {};
  gpt.parts.back ().name = "maco";
  assert (refused (gpt, "no macos partition"));
  gpt = {};
  gpt.parts.back ().name = "MACOS";
  assert (refused (gpt, "no macos partition"));
  gpt = {};
  gpt.parts.pop_back ();
  assert (refused (gpt, "no macos partition"));
}

void testEntryCount ()
{
  // Every entry of the declared count is searched, in each of the four entry blocks.
  Gpt gpt;
  gpt.lastSlot = 127;
  Found found = find (gpt);
  assert (found.ok && found.layout.macos.first == 66453504);
  // A table of eight entries is one block; entries past the declared count are not part of the table.
  gpt = {};
  gpt.count = 8;
  found = find (gpt);
  assert (found.ok && gReads.size () == 2 && gReads[1].blocks == 1);
  gpt.count = 4;
  assert (refused (gpt, "no macos partition"));
  assert (gReads.size () == 2 && gReads[1].blocks == 1);
  // An entry with no type GUID is unused, whatever its name.
  gpt = {};
  gpt.parts.back ().type = kUnused;
  found = find (gpt);
  assert (!found.ok && !strcmp (found.why, "no macos partition"));
}

void testDuplicate ()
{
  Gpt gpt;
  gpt.parts.back () = {kApfs, 66453504, 110835711, "macos"};
  gpt.parts.push_back ({kApfs, 110835712, kLastUsable, "macos"});
  Found found = find (gpt);
  assert (!found.ok && !strcmp (found.why, "duplicate macos partition"));
  assert (!gRootDiagnostic.first);
}

void testPartitionChecks ()
{
  Gpt gpt;
  gpt.parts.back ().last = kLastUsable + 1;
  assert (refused (gpt, "GPT partition bounds"));
  gpt = {};
  gpt.parts.back ().first = kLastUsable + 1;
  gpt.parts.back ().last = kLastUsable;
  assert (refused (gpt, "GPT partition bounds"));
  gpt = {};
  gpt.parts[0].first = 5;
  assert (refused (gpt, "GPT partition bounds"));
  // A write range that overlaps another partition is refused whichever entry comes first.
  gpt = {};
  gpt.parts.back ().first = 66453503;
  assert (refused (gpt, "GPT partition overlap"));
  gpt = {};
  gpt.parts.insert (gpt.parts.begin (), gpt.parts.back ());
  gpt.parts.back () = {kLinux, kLastUsable - 1, kLastUsable, "linux_tail"};
  assert (refused (gpt, "GPT partition overlap"));
}

void testHeaderChecks ()
{
  Gpt gpt;
  gpt.breakHeaderCrc = true;
  assert (refused (gpt, "GPT header CRC/revision"));
  gpt = {};
  gpt.revision = 0x00020000;
  assert (refused (gpt, "GPT header CRC/revision"));
  gpt = {};
  gpt.breakEntriesCrc = true;
  assert (refused (gpt, "GPT entries CRC"));
  gpt = {};
  gpt.write ();
  gBlocks[1][0] = 'X';
  Found found {false, "", {}};
  gRootDiagnostic = {};
  found.ok = findStoreLayout (&found.layout, &found.why);
  assert (!found.ok && !strcmp (found.why, "GPT header") && gReads.size () == 1);
  gpt = {};
  gpt.entriesLba = 65;
  assert (refused (gpt, "GPT geometry"));
  gpt = {};
  gpt.count = 129;
  assert (refused (gpt, "GPT geometry"));
  gpt = {};
  gpt.count = 0;
  assert (refused (gpt, "GPT geometry"));
  // The path reads with READ(10): a backup header past its 32-bit LBA range is refused, as is a usable range that
  // runs into the entries or the backup entries.
  gpt = {};
  gpt.backup = uint64_t (UINT32_MAX) + 1;
  assert (refused (gpt, "GPT usable range"));
  gpt = {};
  gpt.firstUsable = 5;
  assert (refused (gpt, "GPT usable range"));
  gpt = {};
  gpt.lastUsable = kLastUsable + 1;
  gpt.parts.back ().last = kLastUsable + 1;
  assert (refused (gpt, "GPT usable range"));
}

void testReadFailures ()
{
  Gpt gpt;
  gFailLba = 1;
  assert (refused (gpt, "GPT header read"));
  assert (gReads.size () == 1);
  gFailLba = 4;
  assert (refused (gpt, "GPT entries read"));
  assert (gReads.size () == 2);
  gFailLba = UINT64_MAX;
}

void testGptEntryGeometry ()
{
  assert (ufsGptEntryGeometryValid (128, 128));
  assert (ufsGptEntryGeometryValid (128, 512));
  assert (ufsGptEntryGeometryValid (256, 16));
  assert (ufsGptEntryGeometryValid (512, 8));
  assert (ufsGptEntryGeometryValid (1024, 4));
  assert (ufsGptEntryGeometryValid (2048, 2));
  assert (ufsGptEntryGeometryValid (4096, 1));
  assert (!ufsGptEntryGeometryValid (0, 1));
  assert (!ufsGptEntryGeometryValid (64, 1));
  assert (!ufsGptEntryGeometryValid (130, 32));
  assert (!ufsGptEntryGeometryValid (4095, 2));
  assert (!ufsGptEntryGeometryValid (8192, 1));
  assert (!ufsGptEntryGeometryValid (128, 513));

  auto buildHeader = [] (uint64_t entriesLba, uint32_t count, uint32_t size, bool corruptCrc) {
    std::vector<uint8_t> h (4096, 0);
    memcpy (h.data (), "EFI PART", 8);
    put32 (h.data () + 8, 0x00010000U);
    put32 (h.data () + 12, 92);
    put64 (h.data () + 24, 1);
    put64 (h.data () + 72, entriesLba);
    put32 (h.data () + 80, count);
    put32 (h.data () + 84, size);
    put32 (h.data () + 88, 0x12345678U);
    uint32_t hdrCrc = rootCrc32 (h.data (), 92, true);
    if (corruptCrc) hdrCrc ^= 1U;
    put32 (h.data () + 16, hdrCrc);
    return h;
  };
  uint64_t lba = 0;
  uint32_t count = 0, size = 0, entriesCrc = 0;
  auto ok = buildHeader (2, 128, 128, false);
  assert (ufsGptPartHeaderValid (ok.data (), &lba, &count, &size, &entriesCrc));
  assert (lba == 2 && count == 128 && size == 128 && entriesCrc == 0x12345678U);
  assert (!ufsGptPartHeaderValid (buildHeader (0, 128, 128, false).data (), &lba, &count, &size, &entriesCrc));
  assert (!ufsGptPartHeaderValid (buildHeader (1, 128, 128, false).data (), &lba, &count, &size, &entriesCrc));
  assert (!ufsGptPartHeaderValid (buildHeader (2, 128, 128, true).data (), &lba, &count, &size, &entriesCrc));
  assert (!ufsGptPartHeaderValid (buildHeader (2, 0, 128, false).data (), &lba, &count, &size, &entriesCrc));
  assert (!ufsGptPartHeaderValid (buildHeader (UINT32_MAX, 128, 128, false).data (), &lba, &count, &size, &entriesCrc));
  assert (rootCrc32Step (rootCrc32Step (0xffffffffU, reinterpret_cast<const uint8_t *> ("1234"), 4),
                         reinterpret_cast<const uint8_t *> ("56789"), 5) == ~0xcbf43926U);
}
}

#include "esp_next.h"

int main (int argc, char **argv)
{
  // Python supplies independent full-disk pins, including two absolute record LBAs.
  if (argc >= 2 && !strcmp (argv[1], "--layout")) {
    auto number = [] (const char *arg, auto &value, int radix = 10) {
      auto end = arg + strlen (arg);
      auto parsed = std::from_chars (arg, end, value, radix);
      return parsed.ec == std::errc () && parsed.ptr == end;
    };
    EspNext::Pins pins = {};
    uint32_t expected;
    if (argc != 10 || !number (argv[3], expected) || !number (argv[4], pins.lastLba) ||
        !number (argv[5], pins.espBase) || !number (argv[6], pins.espBlocks) ||
        strlen (argv[7]) != 32 || !number (argv[8], pins.records[0]) || !number (argv[9], pins.records[1])) {
      puts ("reject");
      return 0;
    }
    for (unsigned i = 0; i < 16; ++i) {
      char pair[] = {argv[7][2*i], argv[7][2*i+1], 0};
      if (!number (pair, pins.uuid[i], 16)) return 1;
    }
    gImage = fopen (argv[2], "rb");
    if (!gImage || fseeko (gImage, 0, SEEK_END)) return 1;
    auto bytes = ftello (gImage);
    if (bytes <= 0 || bytes % 4096) return 1;
    EspNext::Range range;
    auto error = scan (bytes/4096-1, pins, expected, range);
    fclose (gImage);
    if (error == EspNext::ReadError) return 1;
    if (error != EspNext::Ok) {
      puts ("reject");
    } else {
      for (auto byte : range.uuid) printf ("%02x", unsigned (byte));
      printf (" %llu %llu\n", (unsigned long long) range.startLba, (unsigned long long) range.blockCount);
    }
    return 0;
  }
  if (argc == 2 && !strcmp (argv[1], "--esp-next")) return testEspNext ();
  assert (rootCrc32 (reinterpret_cast<const uint8_t *> ("123456789"), 9) == 0xcbf43926U);
  assert (crc32 (reinterpret_cast<const uint8_t *> ("123456789"), 9) == 0xcbf43926U);
  assert (!strcmp (kMacosName, "macos"));
  // The scratch the driver allocates; the parser reads at most four blocks (128 entries) into it.
  std::vector<uint8_t> scratch (4 * 4096);
  gScratch = scratch.data ();
  testTabletLayout ();
  testNoSystemDisk ();
  testEntryCount ();
  testDuplicate ();
  testPartitionChecks ();
  testHeaderChecks ();
  testReadFailures ();
  testGptEntryGeometry ();
  assert (gLogLines);
  puts ("root publication: ok");
}
