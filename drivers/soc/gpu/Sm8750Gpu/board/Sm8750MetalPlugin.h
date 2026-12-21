// SPDX-License-Identifier: BSD-2-Clause-Patent
// Dual-backend Metal plugin selection policy for AGXAccelerator (Sm8750Gpu):
// defaults to the Turnip-backed V1 plugin (NativeAdrenoMetal / NativeAdrenoMetalDevice)
// and switches to the zero-translation V2 plugin (NativeAdrenoMetalV2 /
// NativeAdrenoMetalV2Device) when enabled globally (sm8750-metal-v2=1 or sysctl
// machdep.sm8750_gpu_metal_v2=1) or for a single PID (sysctl
// machdep.sm8750_gpu_metal_v2_pid=<pid>). Uses caller PID only (never proc_selfname).
#pragma once
#include <stdint.h>
#include <string.h>

inline constexpr const char *kSm8750MetalV1Name = "NativeAdrenoMetal";
inline constexpr const char *kSm8750MetalV1Class = "NativeAdrenoMetalDevice";
inline constexpr const char *kSm8750MetalV2Name = "NativeAdrenoMetalV2";
inline constexpr const char *kSm8750MetalV2Class = "NativeAdrenoMetalV2Device";

inline bool sm8750MetalPluginUseV2(uint32_t globalMode, int32_t targetPid, int32_t callerPid)
{
  if (globalMode != 0) return true;
  return targetPid > 0 && callerPid > 0 && callerPid == targetPid;
}

// Returns the active plugin string for MetalPluginName / MetalPluginClassName,
// or nullptr for any unrelated IORegistry key.
inline const char *sm8750MetalPluginValue(uint32_t globalMode, int32_t targetPid, int32_t callerPid, const char *key)
{
  if (!key) return nullptr;
  const bool useV2 = sm8750MetalPluginUseV2(globalMode, targetPid, callerPid);
  if (!strcmp(key, "MetalPluginName")) return useV2 ? kSm8750MetalV2Name : kSm8750MetalV1Name;
  if (!strcmp(key, "MetalPluginClassName")) return useV2 ? kSm8750MetalV2Class : kSm8750MetalV1Class;
  return nullptr;
}
