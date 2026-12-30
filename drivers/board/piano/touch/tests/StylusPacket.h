// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "StylusSolver.h"
#include <array>
#include <cassert>

namespace fixture {
static std::array<uint8_t, 5160> packet;

static void put(size_t offset, uint32_t value, unsigned bytes = 2)
{
  for (unsigned i = 0; i < bytes; ++i) packet[offset + i] = uint8_t(value >> (8 * i));
}

static void checksum(size_t header, size_t end)
{
  uint32_t sum = 0;
  for (size_t i = 20; i < end; i += 2) sum += pianotouch::le16(packet.data() + i);
  const uint32_t words = (end - 20) / 4;
  put(header + 4, 0u - sum);
  put(header + 8, words, 4);
  put(header + 12, ~(0u - sum));
  put(header + 16, ~words, 4);
}

static void reset(int32_t baseline = 0)
{
  packet.fill(0);
  packet[0] = 0xa5;
  packet[48] = 60;
  packet[49] = 40;
  packet[56] = 29;
  packet[71] = 12;
  packet[72] = 40;
  packet[73] = 60;
  packet[74] = 8;
  packet[75] = 1;
  put(76, 1200);
  for (size_t i = 100; i < 3940; i += 2) put(i, baseline);
}

static void peak(bool ring, unsigned x, unsigned y, int32_t amplitude = 1016)
{
  assert(x < 60 && y < 40);
  put((ring ? 2020 : 100) + 2 * (y * 12 + 11), amplitude);
  put((ring ? 2980 : 1060) + 2 * (7 * 60 + x), amplitude);
}
}  // namespace fixture
