// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro, 751a0a12a6169c1af1d1d9f3e2b7ae2a8bd004cb
// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../args.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
  struct arguments args;
  assert(parse_arguments(1, (char *[]){"piano-torch"}, &args) && args.command == STATUS);
  assert(parse_arguments(2, (char *[]){"piano-torch", "status"}, &args) && args.command == STATUS);
  assert(parse_arguments(2, (char *[]){"piano-torch", "off"}, &args) && args.command == OFF && !args.ma && !args.seconds);
  assert(!parse_arguments(2, (char *[]){"piano-torch", "on"}, &args));
  assert(!parse_arguments(2, (char *[]){"piano-torch", "toggle"}, &args));
  assert(!parse_arguments(3, (char *[]){"piano-torch", "on", "10"}, &args));
  assert(!parse_arguments(3, (char *[]){"piano-torch", "off", "1"}, &args));
  assert(!parse_arguments(3, (char *[]){"piano-torch", "status", "on"}, &args));
  assert(!parse_arguments(5, (char *[]){"piano-torch", "on", "10", "1", "0"}, &args));

  char number[16];
  for (int i = 0; i <= 500; ++i) {
    snprintf(number, sizeof number, "%d", i);
    bool supported = i >= 10 && i <= 100 && i % 10 == 0;
    assert(parse_arguments(4, (char *[]){"piano-torch", "on", number, "1"}, &args) == supported);
    if (supported) assert(args.command == ON && args.ma == i && args.seconds == 1);
    assert(parse_arguments(4, (char *[]){"piano-torch", "on", "100", number}, &args) == (i > 0 && i <= 300));
    if (i > 0 && i <= 300) assert(args.command == ON && args.ma == 100 && args.seconds == i);

    bool flashMa = i >= 25 && i <= 400 && i % 25 == 0;
    assert(parse_arguments(4, (char *[]){"piano-torch", "flash", number, "100"}, &args) == flashMa);
    if (flashMa) assert(args.command == FLASH && args.ma == i && args.ms == 100);
    bool flashMs = i >= 10 && i <= 300 && i % 10 == 0;
    assert(parse_arguments(4, (char *[]){"piano-torch", "flash", "400", number}, &args) == flashMs);
    if (flashMs) assert(args.command == FLASH && args.ma == 400 && args.ms == i);
  }

  assert(!parse_arguments(2, (char *[]){"piano-torch", "flash"}, &args));
  assert(!parse_arguments(3, (char *[]){"piano-torch", "flash", "400"}, &args));
  assert(!parse_arguments(5, (char *[]){"piano-torch", "flash", "400", "100", "0"}, &args));

  char *invalid[] = {"", "-1", "+10", "10 ", " 10", "1e2", "100.0", "10s", "999999999999999999999999999999999"};
  for (unsigned i = 0; i < sizeof invalid / sizeof *invalid; ++i) {
    assert(!parse_arguments(4, (char *[]){"piano-torch", "on", invalid[i], "1"}, &args));
    assert(!parse_arguments(4, (char *[]){"piano-torch", "on", "10", invalid[i]}, &args));
    assert(!parse_arguments(4, (char *[]){"piano-torch", "flash", invalid[i], "100"}, &args));
    assert(!parse_arguments(4, (char *[]){"piano-torch", "flash", "100", invalid[i]}, &args));
  }
  return 0;
}
