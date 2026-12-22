// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "Sm8750MetalPlugin.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>

static unsigned gChecks = 0;

static void check(bool ok, const char *expr, int line)
{
  ++gChecks;
  if (!ok) {
    std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
    std::exit(1);
  }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

int main()
{
  // Default mode 0, targetPid 0: every caller stays on Turnip V1.
  CHECK(!sm8750MetalPluginUseV2(0, 0, 1));
  CHECK(!sm8750MetalPluginUseV2(0, 0, 501));
  CHECK(!sm8750MetalPluginUseV2(0, 0, 0));
  CHECK(!sm8750MetalPluginUseV2(0, -1, -1));
  CHECK(std::strcmp(sm8750MetalPluginValue(0, 0, 501, "MetalPluginName"), kSm8750MetalV1Name) == 0);
  CHECK(std::strcmp(sm8750MetalPluginValue(0, 0, 501, "MetalPluginClassName"), kSm8750MetalV1Class) == 0);
  CHECK(sm8750MetalPluginValue(0, 0, 501, "SafeEjectRequested") == nullptr);
  CHECK(sm8750MetalPluginValue(0, 0, 501, nullptr) == nullptr);

  // Per-PID opt-in while global mode is 0: only the matching positive PID switches to V2.
  CHECK(sm8750MetalPluginUseV2(0, 4242, 4242));
  CHECK(!sm8750MetalPluginUseV2(0, 4242, 4243));
  CHECK(!sm8750MetalPluginUseV2(0, 4242, 0));
  CHECK(!sm8750MetalPluginUseV2(0, 4242, -5));
  CHECK(std::strcmp(sm8750MetalPluginValue(0, 4242, 4242, "MetalPluginName"), kSm8750MetalV2Name) == 0);
  CHECK(std::strcmp(sm8750MetalPluginValue(0, 4242, 4242, "MetalPluginClassName"), kSm8750MetalV2Class) == 0);
  CHECK(std::strcmp(sm8750MetalPluginValue(0, 4242, 100, "MetalPluginName"), kSm8750MetalV1Name) == 0);
  CHECK(std::strcmp(sm8750MetalPluginValue(0, 4242, 100, "MetalPluginClassName"), kSm8750MetalV1Class) == 0);
  CHECK(sm8750MetalPluginValue(0, 4242, 4242, "IOClass") == nullptr);

  // Global V2 mode enabled: every caller gets V2 regardless of targetPid.
  CHECK(sm8750MetalPluginUseV2(1, 0, 1));
  CHECK(sm8750MetalPluginUseV2(1, 0, 9999));
  CHECK(sm8750MetalPluginUseV2(1, 4242, 100));
  CHECK(std::strcmp(sm8750MetalPluginValue(1, 0, 100, "MetalPluginName"), kSm8750MetalV2Name) == 0);
  CHECK(std::strcmp(sm8750MetalPluginValue(1, 0, 100, "MetalPluginClassName"), kSm8750MetalV2Class) == 0);
  CHECK(sm8750MetalPluginValue(1, 0, 100, "Removable") == nullptr);

  // AGXAccelerator::setProperties("piano-metal-v2") privilege and range validation.
  uint32_t mode = 99u;
  CHECK(sm8750MetalPluginValidateSet(false, true, 1u, mode) == Sm8750MetalPluginSetResult::NotPrivileged);
  CHECK(sm8750MetalPluginValidateSet(false, true, 0u, mode) == Sm8750MetalPluginSetResult::NotPrivileged);
  CHECK(sm8750MetalPluginValidateSet(false, false, 0u, mode) == Sm8750MetalPluginSetResult::NotPrivileged);
  CHECK(mode == 99u);
  CHECK(sm8750MetalPluginValidateSet(true, false, 0u, mode) == Sm8750MetalPluginSetResult::BadArgument);
  CHECK(sm8750MetalPluginValidateSet(true, true, 2u, mode) == Sm8750MetalPluginSetResult::BadArgument);
  CHECK(sm8750MetalPluginValidateSet(true, true, UINT64_MAX, mode) == Sm8750MetalPluginSetResult::BadArgument);
  CHECK(mode == 99u);
  CHECK(sm8750MetalPluginValidateSet(true, true, 1u, mode) == Sm8750MetalPluginSetResult::Apply && mode == 1u);
  CHECK(sm8750MetalPluginValidateSet(true, true, 0u, mode) == Sm8750MetalPluginSetResult::Apply && mode == 0u);

  std::printf("PASS: %u metal-plugin-select checks\n", gChecks);
  return 0;
}
