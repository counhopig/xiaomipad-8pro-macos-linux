// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "CameraSurvey.h"

namespace sm8750camera {

// A bare name is true to PE_parse_boot_argn. Require exactly one explicit opt-in.
inline bool pianoSurveyEnabled(const char *args)
{
  constexpr char key[] = "sm8750-camera";
  constexpr size_t n = sizeof key - 1;
  bool enabled = false;
  if (!args) return false;
  while (*args) {
    while (*args == ' ' || *args == '\t') ++args;
    const char *begin = args;
    while (*args && *args != ' ' && *args != '\t') ++args;
    const size_t length = args - begin;
    if (length < n || memcmp(begin, key, n) || (length > n && begin[n] != '=')) continue;
    if (enabled || length != n + 2 || begin[n + 1] != '1') return false;
    enabled = true;
  }
  return enabled;
}

inline void pianoSurvey(const Loader &loader, Survey &out)
{
  // GCC and TLMM only, even if firmware left a camera domain clocked.
  survey(loader, {}, SurveyOptions{false, false, false, false, false, false}, out);
}

}  // namespace sm8750camera
