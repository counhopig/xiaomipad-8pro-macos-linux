// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro, 751a0a12a6169c1af1d1d9f3e2b7ae2a8bd004cb
// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef PIANO_TORCH_ARGS_H
#define PIANO_TORCH_ARGS_H

#include <stdbool.h>
#include <string.h>

enum command { STATUS, ON, OFF };

struct arguments {
  enum command command;
  long long ma;
  long long seconds;
};

static inline bool decimal(const char *text, unsigned limit, long long *value)
{
  if (!*text) return false;
  long long n = 0;
  for (; *text; ++text) {
    if (*text < '0' || *text > '9') return false;
    n = n * 10 + (*text - '0');
    if (n > limit) return false;
  }
  *value = n;
  return n > 0;
}

static inline bool parse_arguments(int argc, char *const argv[], struct arguments *args)
{
  *args = (struct arguments){.command = STATUS};
  if (argc == 1) return true;
  if (argc == 2) {
    if (strcmp(argv[1], "off") == 0) args->command = OFF;
    else if (strcmp(argv[1], "status") != 0) return false;
    return true;
  }
  // FlashHw.h: two channels at 5 mA per step, 100 mA total. TorchCore.h: at most 300 s continuously.
  if (argc != 4 || strcmp(argv[1], "on") != 0 || !decimal(argv[2], 100, &args->ma) || args->ma % 10 ||
      !decimal(argv[3], 300, &args->seconds)) return false;
  args->command = ON;
  return true;
}

#endif
