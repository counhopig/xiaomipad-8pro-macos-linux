// SPDX-License-Identifier: BSD-2-Clause-Patent
// Per-run isolated context for Sm8750Wifi's deferred log printer so a stalled helper thread
// from an earlier run can never race with or trigger a premature buffer free on a later run.
#pragma once
#include <stdint.h>

namespace sm8750wifi {

template <class WaiterT>
struct DeferLogCtx {
  char *buffer = nullptr;
  unsigned count = 0;
  unsigned dropped = 0;
  unsigned printed = 0;
  uint64_t since = 0;
  void *thread = nullptr;
  uint32_t phase = 0;
  uint32_t run = 0;
  uint32_t exited = 0;
  WaiterT work{};
};

}  // namespace sm8750wifi
