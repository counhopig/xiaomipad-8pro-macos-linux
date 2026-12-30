// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: yzddmr6/onepluspad-2pro-macos 952414d4, GunyahMachine.cpp memory ownership.
#pragma once
#include <stdint.h>

namespace gunyah {

// Reserve at most half of host RAM across all machines, shared regions included.
inline bool reserveMemory(uint64_t *total, uint64_t ram, uint64_t guest, uint64_t shared)
{
  const uint64_t cap = ram / 2;
  if (guest > cap || shared > cap - guest) return false;
  uint64_t used = __atomic_load_n(total, __ATOMIC_RELAXED);
  do {
    if (used > cap - guest - shared) return false;
  } while (!__atomic_compare_exchange_n(total, &used, used + guest + shared, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED));
  return true;
}

// Only a successful reclaim of a known handle returns ownership to the host.
enum class Owner : uint8_t { host, rm, unknown };
inline Owner afterLend(bool success, bool lostReply)
{
  return lostReply ? Owner::unknown : success ? Owner::rm : Owner::host;
}
inline Owner afterReclaim(Owner before, bool success)
{
  return before == Owner::rm && success ? Owner::host : before;
}

}  // namespace gunyah
