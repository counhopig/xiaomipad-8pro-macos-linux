// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro, 751a0a12a6169c1af1d1d9f3e2b7ae2a8bd004cb
// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef PIANO_TORCH_ARGS_H
#define PIANO_TORCH_ARGS_H

#include <stdbool.h>
#include <string.h>

enum command { STATUS, ON, FLASH, OFF };

struct arguments {
  enum command command;
  long long ma;
  long long seconds;
  long long ms;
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
  if (argc != 4) return false;
  // FlashHw.h: two channels at 5 mA/ch (10..100 mA continuous, <=300 s) or 12.5 mA/ch (25..400 mA flash pulse, 10..300 ms).
  if (strcmp(argv[1], "on") == 0) {
    if (!decimal(argv[2], 100, &args->ma) || args->ma % 10 || !decimal(argv[3], 300, &args->seconds)) return false;
    args->command = ON;
    return true;
  }
  if (strcmp(argv[1], "flash") == 0) {
    if (!decimal(argv[2], 400, &args->ma) || args->ma < 25 || args->ma % 25 ||
        !decimal(argv[3], 300, &args->ms) || args->ms < 10 || args->ms % 10)
      return false;
    args->command = FLASH;
    return true;
  }
  return false;
}

#endif
