// SPDX-License-Identifier: BSD-2-Clause-Patent
// Adapted from yzddmr6/onepluspad-2pro-macos #1137 (a76ec31fa2).
#ifndef SM8750_WIFI_HANDSHAKE_TIMEOUT_H
#define SM8750_WIFI_HANDSHAKE_TIMEOUT_H

#include <errno.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>

#include "../../../drivers/soc/wifi/Sm8750Wifi/Sm8750WifiNet.h"

// Preserve Piano commit 364bc4f1ef2d, sm8750-wifi-supplicant.c handshake_wait_expired (10 s).
enum { SM8750_WIFI_M1_TIMEOUT_MS = 10000 };

static inline bool link_arms_handshake(uint32_t state, uint8_t security)
{
  return state == SM8750_WIFI_8021X_STATE_ASSOCIATED && security != 0;
}

// A new generation supersedes the previous deadline. Duplicate link reports
// must not postpone M1, but SAE may become ready on a same-generation refresh.
static inline void update_m1_timer(bool *armed, uint64_t *start, bool new_generation,
                                   bool secure, bool ready, uint64_t now)
{
  if (new_generation || !secure) {
    *armed = false;
    *start = 0;
  }
  if (secure && ready && !*armed) {
    *start = now;
    *armed = true;
  }
}

static inline int supplicant_m1_wait_ms(int state, bool armed, uint64_t start, uint64_t now)
{
  if (state != 0 || !armed) return -1;
  if (now <= start) return SM8750_WIFI_M1_TIMEOUT_MS;
  uint64_t elapsed = now - start;
  return elapsed >= SM8750_WIFI_M1_TIMEOUT_MS ? 0 : (int)(SM8750_WIFI_M1_TIMEOUT_MS - elapsed);
}

// Return 1 for input, 0 for M1 expiry, or -1 with errno for a lost port.
// Check before every poll, even when the previous receive found data.
static inline int wait_for_m1_or_input(int fd, int state, bool armed, uint64_t start,
                                       uint64_t (*now_ms)(void), int (*wait_fn)(struct pollfd *, nfds_t, int))
{
  for (;;) {
    int ms = supplicant_m1_wait_ms(state, armed, start, now_ms());
    if (ms == 0) return 0;
    struct pollfd pfd = { .fd = fd, .events = POLLIN };
    int rc = wait_fn(&pfd, 1, ms);
    if (rc < 0 && errno == EINTR) continue;
    if (rc < 0) return -1;
    if (rc == 0) continue;
    if (pfd.revents & (POLLHUP | POLLERR | POLLNVAL)) {
      errno = (pfd.revents & POLLNVAL) ? EBADF : EIO;
      return -1;
    }
    if (pfd.revents & POLLIN) return 1;
  }
}

#endif
