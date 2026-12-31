// SPDX-License-Identifier: BSD-2-Clause-Patent
// Shares root_publication.cpp's sparse tablet, independent CRC and GPT encoder.
#include "EspNextLayout.h"

namespace {
constexpr unsigned espBase = 66189312, fatBase = espBase + 32, dataBase = fatBase + 512;
constexpr unsigned backup = 124552191, eoc = 0x0fffffff;

uint8_t *sector (unsigned lba)
{
  gBlocks[lba].resize (4096);
  return gBlocks[lba].data ();
}

void fatEntry (unsigned cluster, unsigned value)
{
  for (unsigned copy : {fatBase, fatBase + 256})
    put32 (sector (copy + cluster/1024) + 4*(cluster%1024), value);
}

void entry (uint8_t *p, const char *name, unsigned start, unsigned bytes = 0)
{
  assert (strlen (name) == 11);
  memcpy (p, name, 11);
  p[11] = bytes ? 32 : 16;
  p[26] = start;
  put32 (p + 28, bytes);
}

void longFile (uint8_t *p, const char *name, const char *alias, unsigned start, unsigned bytes)
{
  assert (strlen (name) == 13);
  entry (p + 32, alias, start, bytes);
  p[0] = 0x41;
  p[11] = 15;
  for (unsigned i = 0; i < 11; ++i)
    p[13] = uint8_t (((p[13] & 1) ? 128 : 0) + (p[13] / 2) + alias[i]);
  const int offsets[] = {1,3,5,7,9,14,16,18,20,22,24,28,30};
  for (unsigned i = 0; i < 13; ++i) p[offsets[i]] = name[i];
}

void mirrorGpt ()
{
  std::vector<uint8_t> table;
  for (unsigned i = 0; i < 4; ++i) {
    auto &block = gBlocks[2+i];
    table.insert (table.end (), block.begin (), block.end ());
    gBlocks[backup-4+i] = block;
  }
  auto header = sector (1);
  put32 (header + 88, crc32 (table.data (), table.size ()));
  put32 (header + 16, 0);
  put32 (header + 16, crc32 (header, 92));
  gBlocks[backup] = gBlocks[1];
  header = sector (backup);
  put64 (header + 24, backup);
  put64 (header + 32, 1);
  put64 (header + 72, backup-4);
  put32 (header + 16, 0);
  put32 (header + 16, crc32 (header, 92));
}

void image ()
{
  Gpt ().write ();
  gFailLba = UINT64_MAX;
  mirrorGpt ();
  auto b = sector (espBase);
  b[12] = 16;
  b[13] = 1;
  b[14] = 32;
  b[16] = 2;
  b[21] = 0xf8;
  put32 (b+32, 262144);
  put32 (b+36, 256);
  b[44] = 2;
  b[48] = 1;
  b[50] = 6;
  b[510] = 0x55;
  b[511] = 0xaa;
  fatEntry (0, 0xffffff8);
  for (unsigned i = 1; i <= 10; ++i) fatEntry (i, eoc);
  fatEntry (8, 9);
  fatEntry (9, 10);
  entry (sector (dataBase), "efi        ", 3);
  for (unsigned i : {1, 2}) {
    entry (sector (dataBase+i), ".          ", 2+i);
    entry (sector (dataBase+i)+32, "..         ", i == 1 ? 0 : 3);
  }
  entry (sector (dataBase+1)+64, "Darwin     ", 4);
  auto dir = sector (dataBase+2)+64;
  entry (dir, "UNIXNU  EFI", 5, 128);
  entry (dir+32, "BOOT    BIN", 6, 1024);
  longFile (dir+64, "BOOT.PREV.BIN", "BOOTPR~1BIN", 7, 4096);
  longFile (dir+128, "Boot.Next.Bin", "BOOTNE~1BIN", 8, 12288);
}

enum class Owner { Exclusive, Busy, Unknown };
struct Source {
  Owner owner = Owner::Exclusive;
  uint64_t changeAt = UINT64_MAX;
  unsigned operator() () const
  {
    if (owner != Owner::Exclusive) return 0;
    return gReads.size () >= changeAt ? 2 : 1;
  }
};

const EspNext::Pins *active;
void traceRead (Read r)
{
  // Require the exact GPT prefix. Only the verified partition may follow.
  auto last = active->lastLba;
  const uint64_t gpt[] = {1, last, 2, last-4, last-3, last-2, last-1};
  auto i = gReads.size ()-1;
  assert (!r.lun && r.blocks == (i == 2 ? 4U : 1U));
  if (i < 7) assert (r.lba == gpt[i]);
  else assert (r.lba >= active->espBase && r.lba-active->espBase < active->espBlocks);
}

EspNext::Error scan (uint64_t last, const EspNext::Pins &pins, unsigned expected,
                     EspNext::Range &range, Source source = {})
{
  static EspNext::Scratch scratch;
  const auto before = gBlocks;
  gReads.clear ();
  active = &pins;
  gTrace = traceRead;
  range = {1, 1, {1}};
  auto error = EspNext::validate (scratch, last, pins, source, expected, range);
  gTrace = nullptr;
  active = nullptr;
  assert (before == gBlocks); // File fixtures are opened read-only.
  if (error != EspNext::Ok) {
    assert (!range.startLba && !range.blockCount);
    for (auto byte : range.uuid) assert (!byte);
  }
  return error;
}

int testEspNext ()
{
  using namespace EspNext;
  const Pins normal = {backup, espBase, 262144, {espBase+30, espBase+31}, {0,0,0x10,4}};
  Pins pins;
  Source source;
  unsigned cases = 0;
  auto check = [&] (Error want, auto inject, unsigned expected = 12288) {
    image ();
    pins = normal;
    source = {};
    auto dir = sector (dataBase+2)+64;
    inject (dir);
    Range range;
    auto got = scan (backup, pins, expected, range, source);
    ++cases;
    if (got != want) fprintf (stderr, "case %u got %d expected %d\n", cases, got, want);
    assert (got == want);
    if (want == Ok) {
      assert (!memcmp (range.uuid, normal.uuid, 16));
      assert (range.startLba == dataBase+6 && range.blockCount == 3);
    }
  };
  check (Ok, [] (auto) {});
  auto reads = gReads.size ();
  for (auto owner : {Owner::Busy, Owner::Unknown}) {
    check (Snapshot, [&] (auto) { source.owner = owner; });
    assert (gReads.empty ());
  }
  check (ReadError, [&] (auto) { source.changeAt = 20; });
  assert (gReads.size () == 20);
  check (Snapshot, [&] (auto) { source.changeAt = reads; });
  check (Bounds, [&] (auto) { --pins.lastLba; });
  assert (gReads.empty ());
  check (Bounds, [] (auto) {
    put64 (sector (1)+40, 7);
    put64 (sector (1)+72, 3);
    mirrorGpt ();
  });
  assert (gReads.size () == 2);
  check (Bounds, [&] (auto) { ++pins.espBase; });
  assert (gReads.size () == 7);
  check (Bounds, [&] (auto) { --pins.espBlocks; });
  assert (gReads.size () == 7);
  check (Guid, [&] (auto) { pins.uuid[15] ^= 1; });
  assert (gReads.size () == 7);
  check (Records, [&] (auto) { pins.records[1] = pins.records[0]; });
  check (RecordOverlap, [] (auto) { sector (espBase)[48] = 31; });
  check (RecordUsed, [] (auto) { sector (espBase+31)[4095] = 1; });
  check (Ok, [] (auto p) {
    // Continue a pending LFN across a nonadjacent directory cluster.
    fatEntry (4, 17);
    fatEntry (17, eoc);
    memcpy (sector (dataBase+15), p+160, 32);
    memcpy (sector (dataBase+2)+4064, p+128, 32);
    memset (p+128, 0xe5, 4064-192);
  });
  check (Alias, [] (auto p) { entry (p+192, "bootne~1bin", 11, 4096); });
  check (Primary, [] (auto) { sector (1)[16] ^= 1; });
  check (Backup, [] (auto) { sector (backup)[16] ^= 1; });
  check (Tables, [] (auto) { sector (backup-1)[4095] ^= 1; });
  check (Tables, [] (auto) { sector (2)[0] ^= 1; });
  check (Overlap, [] (auto) { put64 (sector (2)+6*128+32, espBase); mirrorGpt (); });
  check (MissingEsp, [] (auto) { sector (2)[4*128+57] = 1; mirrorGpt (); });
  check (MissingEsp, [] (auto) { memset (sector (2)+4*128, 0, 128); mirrorGpt (); });
  check (DuplicateEsp, [] (auto) { memcpy (sector (2)+5*128+56, sector (2)+4*128+56, 72); mirrorGpt (); });
  check (DuplicateEsp, [] (auto) {
    auto src = sector (2)+4*128, dst = src+128;
    memcpy (dst, src, 16); // ESP type, distinct partition UUID and extent
    memcpy (dst+56, src+56, 72);
    dst[76] = 88; // after the UTF-16 terminator
    mirrorGpt ();
  });
  check (MissingEsp, [] (auto) { sector (2)[4*128+75] = 1; mirrorGpt (); });
  check (Guid, [] (auto) { sector (2)[4*128] ^= 1; mirrorGpt (); });
  check (Guid, [] (auto) { put64 (sector (2)+4*128+16, 0); mirrorGpt (); });
  for (unsigned offset : {12, 13, 14, 16, 21, 34, 37, 44, 510})
    check (Bpb, [=] (auto) { sector (espBase)[offset] = 0; });
  check (Dirty, [] (auto) { fatEntry (1, 0x7ffffff); });
  check (HardError, [] (auto) { fatEntry (1, 0xbffffff); });
  check (Mirrors, [] (auto) { sector (dataBase-1)[4095] = 1; });
  check (Fragmented, [] (auto) { fatEntry (9, 11); fatEntry (11, eoc); });
  check (CrossLink, [] (auto) {
    entry (sector (dataBase+1)+96, "OTHER      ", 11);
    fatEntry (11, eoc);
    auto sibling = sector (dataBase+9);
    entry (sibling, ".          ", 11);
    entry (sibling+32, "..         ", 3);
    entry (sibling+64, "SHARED  BIN", 9, 8192);
  });
  check (CrossLink, [] (auto p) { p[32+26] = 9; put32 (p+32+28, 8192); });
  check (CrossLink, [] (auto p) { p[96+26] = 10; });
  check (CrossLink, [] (auto) { fatEntry (15, 9); });
  check (CrossLink, [] (auto) { entry (sector (dataBase)+32, "OTHER      ", 10, 1); });
  check (Alias, [] (auto p) { entry (p+192, "ALIAS   BIN", 8, 12288); });
  check (Alias, [] (auto p) {
    fatEntry (11, eoc);
    longFile (p+192, "BOOT.NEXT.BIN", "BOOTNE~2BIN", 11, 4096);
  });
  check (Alias, [] (auto p) { memcpy (p+192, p+128, 64); });
  check (Alias, [] (auto) { entry (sector (dataBase)+32, "OTHER      ", 3); });
  check (Loop, [] (auto) { fatEntry (10, 8); });
  check (Loop, [] (auto) { fatEntry (3, 3); });
  check (BadCluster, [] (auto) { fatEntry (9, 0xffffff7); });
  check (Cluster, [] (auto) { fatEntry (9, 262144); });
  check (Truncated, [] (auto) { fatEntry (9, eoc); });
  check (LongChain, [] (auto) { fatEntry (10, 11); fatEntry (11, eoc); });
  check (Alignment, [] (auto p) { p[160+28] = 1; });
  check (Size, [] (auto p) { put32 (p+160+28, 0); });
  check (Size, [] (auto) {}, 8192);
  check (Name, [] (auto p) { p[128+13] ^= 1; });
  check (Name, [] (auto p) { p[128] = 0x42; });
  check (Name, [] (auto p) { p[160+11] = 8; });
  check (Name, [] (auto p) { p[160+11] = 16; });
  check (MissingPath, [] (auto p) { p[128] = p[160] = 0xe5; });
  for (unsigned lba : {1U, backup, backup-2, espBase, espBase+30, espBase+31, fatBase+256, dataBase+2})
    check (ReadError, [=] (auto) { gFailLba = lba; });
  printf ("ESP NEXT: %u cases passed\n", cases);
  return 0;
}
}
