// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Host tests only. Include after RootLayout.h. Caller supplies an immutable LUN0 snapshot via
// hostRead4k and private off-stack scratch sized for piano's 1 GiB ESP.
namespace EspNext {
enum Error { Ok, ReadError, Primary, Backup, Tables, Bounds, Overlap, Guid, MissingEsp, DuplicateEsp,
             Bpb, Dirty, HardError, Mirrors, Name, Alias, CrossLink, Loop, Cluster, BadCluster,
             Truncated, LongChain, Fragmented, Alignment, Size, MissingPath, Snapshot, Records, RecordOverlap, RecordUsed };
struct Pins {
  uint64_t lastLba, espBase, espBlocks, records[2];
  uint8_t uuid[16]; // canonical partition UUID from independent install evidence
};
struct Range { uint64_t startLba, blockCount; uint8_t uuid[16]; };
struct Directory { uint32_t start, parent, level; };
struct Scratch {
  uint8_t block[4096], other[4096], entries[16384], fat[1 << 20];
  uint32_t owner[1 << 18];
  char aliases[4096][12];
  Directory dirs[4096]; // refuse larger trees instead of recursing on the kernel stack
};
inline unsigned word (const uint8_t *p) { return p[0] | (unsigned (p[1]) << 8); }
inline bool equal (const char *a, const char *b)
{
  while (*a && *b) {
    char c = *a++;
    if ((c >= 'a' && c <= 'z' ? c - 32 : c) != *b++) return false;
  }
  return *a == *b;
}
// The host models exclusive ownership with a stable nonzero generation.
template<class SnapshotId>
inline Error validate (Scratch &s, uint64_t lastLba, const Pins &pins, SnapshotId snapshot,
                       uint32_t expected, Range &out)
{
  out = {};
  Range result = {};
  auto generation = snapshot ();
  if (!generation) return Snapshot;
  auto read = [&] (uint64_t lba, uint8_t *p, unsigned n = 1) {
    return snapshot () == generation && hostRead4k (0, lba, n, p) == kIOReturnSuccess;
  };
  auto p = s.block, q = s.other;
  uint64_t table;
  uint32_t count, size, crc;
  if (lastLba != pins.lastLba || lastLba < 11 || lastLba > UINT32_MAX) return Bounds;
  if (!read (1, p) || !read (lastLba, q)) return ReadError;
  if (!ufsGptPartHeaderValid (p, &table, &count, &size, &crc) || le32 (p+12) != 92 ||
      le64 (p+32) != lastLba || size != 128 || count != 128) return Primary;
  uint64_t first = le64 (p+40), last = le64 (p+48), mirror = le64 (q+72);
  if (memcmp (p, q, 16) || le32 (q+20) || rootCrc32 (q, 92, true) != le32 (q+16) ||
      le64 (q+24) != lastLba || le64 (q+32) != 1 || memcmp (p+40, q+40, 32) || memcmp (p+80, q+80, 12))
    return Backup;
  // Piano uses four 4 KiB entry blocks immediately inside each GPT header.
  if (table != 2 || first != 6 || last != lastLba-5 || mirror != lastLba-4) return Bounds;
  if (!read (table, s.entries, 4)) return ReadError;
  if (rootCrc32 (s.entries, sizeof s.entries) != crc) return Tables;
  for (unsigned i = 0; i < 4; ++i) {
    if (!read (mirror+i, q)) return ReadError;
    if (memcmp (q, s.entries+i*4096, 4096)) return Tables;
  }
  static const uint8_t esp[] = {0x28,0x73,0x2a,0xc1,0x1f,0xf8,0xd2,0x11,0xba,0x4b,0,0xa0,0xc9,0x3e,0xc9,0x3b};
  // Match EspVolume.c through the UTF-16LE NUL, ignoring GPT padding.
  static const uint8_t label[] = {'m',0,'a',0,'c',0,'o',0,'s',0,'_',0,'e',0,'s',0,'p',0,0,0};
  uint64_t base = 0, blocks = 0;
  for (auto e = s.entries; e < s.entries + sizeof s.entries; e += 128) {
    if (!rootEntryUsed (e)) continue;
    uint64_t lo = le64 (e+32), hi = le64 (e+40);
    if (lo < first || hi < lo || hi > last) return Bounds;
    if (!rootEntryUsed (e+16)) return Guid;
    for (auto a = s.entries; a < e; a += 128) if (rootEntryUsed (a)) {
      if (lo <= le64 (a+40) && hi >= le64 (a+32)) return Overlap;
      if (!memcmp (e+16, a+16, 16)) return Guid;
    }
    if (memcmp (e+56, label, sizeof label)) continue;
    if (base) return DuplicateEsp;
    if (memcmp (e, esp, sizeof esp)) return Guid;
    base = lo;
    blocks = hi-lo+1;
    // DarwinEvidence.h reverses the first three mixed-endian GPT fields.
    constexpr unsigned order[] = {3,2,1,0,5,4,7,6,8,9,10,11,12,13,14,15};
    for (unsigned i = 0; i < 16; ++i) result.uuid[i] = e[16+order[i]];
  }
  if (!base) return MissingEsp;
  if (base != pins.espBase || blocks != pins.espBlocks || blocks != (1U<<18)) return Bounds;
  if (memcmp (result.uuid, pins.uuid, 16)) return Guid;
  if (!read (base, p)) return ReadError;
  unsigned spc = p[13], reserved = word (p+14), fats = le32 (p+36), root = le32 (p+44);
  unsigned info = word (p+48), backup = word (p+50);
  if ((info >= reserved && info != 0xffff) || (backup >= reserved && backup != 0xffff)) return Bpb;
  if (word (p+510) != 0xaa55 || word (p+11) != 4096 || !spc || (spc & (spc-1)) ||
      !reserved || p[16] != 2 || word (p+17) || word (p+19) || word (p+22) || p[21] != 0xf8 ||
      le32 (p+32) != blocks || le32 (p+40) || !fats || fats > sizeof s.fat/4096 ||
      reserved+2*fats >= blocks) return Bpb;
  uint64_t data = base+reserved+2*fats;
  unsigned limit = 2+(blocks-reserved-2*fats)/spc;
  if (limit < 65525+2 || limit > fats*1024 || root < 2 || root >= limit) return Bpb;
  // Initial provisioning only. Exclude both three-sector boot regions and FSInfo copies.
  if (pins.records[0] == pins.records[1]) return Records;
  for (auto record : pins.records) {
    if (record < base) return RecordOverlap;
    uint64_t index = record-base;
    if (index < 3 || index >= reserved || index == info || index == backup+info ||
        (index >= backup && index < backup+3)) return RecordOverlap;
  }
  for (auto record : pins.records) {
    if (!read (record, q)) return ReadError;
    for (auto byte : s.other) if (byte) return RecordUsed;
  }
  for (unsigned i = 0; i < fats; ++i) {
    auto dest = s.fat+i*4096;
    if (!read (base+reserved+i, dest) || !read (base+reserved+fats+i, q)) return ReadError;
    if (memcmp (dest, q, 4096)) return Mirrors;
  }
  constexpr unsigned mask = (1U << 28)-1, firstEoc = mask-7; // FAT32 low 28 bits, last eight values are EOC
  auto next = [&] (unsigned c) { return le32 (s.fat+4*c) & mask; };
  if (!(next (1) & (1U << 27))) return Dirty;
  if (!(next (1) & (1U << 26))) return HardError;
  if (next (0) != firstEoc || next (1) != mask) return Bpb;
  auto lba = [&] (unsigned c) { return data+uint64_t (c-2)*spc; };
  memset (s.owner, 0, sizeof s.owner);
  unsigned queued = 0;
  // Mark every chain before queuing any directory reads. A repeated start
  // is an alias, a repeated interior cluster belongs to this or another chain.
  auto claim = [&] (unsigned start, unsigned bytes, bool dir, unsigned parent, unsigned level) {
    unsigned c = start, left = bytes, unit = spc*4096;
    bool contiguous = true;
    if (start < limit && s.owner[start] == start) return Alias;
    for (;;) {
      if (c == firstEoc-1) return BadCluster;
      if (c < 2 || c >= limit) return Cluster;
      if (s.owner[c] == start) return Loop;
      if (s.owner[c]) return CrossLink;
      s.owner[c] = start;
      unsigned n = next (c);
      if (!dir && !left) return LongChain;
      left = left > unit ? left-unit : 0;
      if (n >= firstEoc) break;
      if (n != c+1) contiguous = false;
      c = n;
    }
    if (left) return Truncated;
    if (dir) {
      if (queued >= sizeof s.dirs / sizeof *s.dirs) return Bounds;
      s.dirs[queued++] = {start, parent, level};
    } else if (level == 3) {
      if (!contiguous) return Fragmented;
      result.startLba = lba (start);
      result.blockCount = bytes/4096;
    }
    return Ok;
  };
  Error err = claim (root, 0, true, 0, 0);
  if (err != Ok) return err;
  const char *shortNames[] = {"EFI        ", "DARWIN     ", ""};
  const char *names[] = {"EFI", "DARWIN", "BOOT.NEXT.BIN"};
  bool found[3] = {};
  for (unsigned d = 0; d < queued; ++d) {
    Directory path = s.dirs[d];
    unsigned used = 0, level = path.level, seq = 0, sum = 0;
    char name[261] = {};
    bool end = false, pending = false;
    for (unsigned c = path.start; !end && c < limit; c = next (c))
      for (unsigned b = 0; !end && b < spc; ++b) {
        if (!read (lba (c)+b, p)) return ReadError;
        for (auto e = p; e < p+4096; e += 32) {
          if (!*e) { end = true; break; }
          if (*e == 0xe5) { pending = false; continue; }
          unsigned attr = e[11], start = word (e+26) | (word (e+20)<<16), bytes = le32 (e+28);
          if (attr == 15) {
            if (*e & 64) {
              if (pending) return Name;
              pending = true;
              seq = *e ^ 64;
              sum = e[13];
              if (!seq || seq > 20) return Name;
              name[seq*13] = 0;
            }
            if (!pending || !seq || (*e & ~64) != seq || e[13] != sum || e[12] || word (e+26)) return Name;
            --seq;
            for (unsigned i = 0; i < 13; ++i) {
              unsigned ch = word (e+2*i+(i < 5 ? 1 : i < 11 ? 4 : 6));
              if (ch && (ch < 32 || ch > 126) && ch != 0xffff) return Name;
              if (ch == 0xffff || !ch) {
                if (!(*e & 64) || !i || (name[seq*13+i-1] == 0) != (ch == 0xffff)) return Name;
              } else if ((i && !name[seq*13+i-1]) || seq*13+i >= 255) return Name;
              name[seq*13+i] = ch == 0xffff ? 0 : char (ch);
            }
            continue;
          }
          char alias[12] = {};
          memcpy (alias, e, 11);
          for (unsigned i = 0; i < 11; ++i)
            if (e[i] < 32 || e[i] > 126 || (e[i] == '.' && *e != '.')) return Name;
          if ((attr & 0xc0) || (pending && (*e == '.' || (attr & 8)))) return Name;
          if (pending) {
            uint8_t check = 0;
            for (unsigned i = 0; i < 11; ++i) check = (check>>1) + (check<<7) + e[i];
            if (seq || check != sum || !*name) return Name;
          }
          // Reject ambiguous short aliases even when the LFNs differ.
          if (used >= sizeof s.aliases / sizeof *s.aliases) return Bounds;
          for (unsigned i = 0; i < used; ++i)
            if (equal (alias, s.aliases[i])) return Alias;
          for (unsigned i = 0; i < 12; ++i)
            s.aliases[used][i] = alias[i] >= 'a' && alias[i] <= 'z' ? alias[i]-32 : alias[i];
          ++used;
          bool match = level < 3 && (equal (alias, shortNames[level]) || (pending && equal (name, names[level])));
          if (match && level == 2 && (equal (alias, "BOOT    BIN") || equal (alias, "UNIXNU  EFI"))) return Alias;
          pending = false;
          bool dir = attr & 16;
          if (attr & 8) {
            if (match || dir || start || bytes) return Name;
            continue;
          }
          if (*e == '.') {
            if (!d || !dir || bytes || match || (equal (alias, ".          ") ? start != path.start :
                !equal (alias, "..         ") || start != path.parent)) return Name;
            continue;
          }
          if (match) {
            if (found[level]) return Alias;
            found[level] = true;
            if (dir != (level < 2)) return Name;
            if (!dir && bytes % 4096) return Alignment;
            if (!dir && (!bytes || bytes != expected)) return Size;
          }
          if (dir && bytes) return Name;
          if (!dir && !bytes && !start) continue;
          err = claim (start, bytes, dir, d ? path.start : 0, match ? level+1 : 4);
          if (err != Ok) return err;
        }
      }
    if (pending) return Name;
  }
  if (!found[2]) return MissingPath;
  for (unsigned c = 2; c < limit; ++c)
    if (!s.owner[c] && next (c) >= 2 && next (c) < limit && s.owner[next (c)]) return CrossLink;
  if (snapshot () != generation) return Snapshot;
  out = result;
  return Ok;
}
}
