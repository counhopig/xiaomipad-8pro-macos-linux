# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile the entry and completion blocks from the XNU patch with a fake clock."""
from pathlib import Path
import sys

patch = Path(sys.argv[1]).read_text()
added = '\n'.join(line[1:] for line in patch.splitlines() if line.startswith('+'))


def block(start):
    return added[added.index(start):].split('#endif', 1)[0]


start = block('if (sm8750_sleep_enabled()')
finish = block('if (sm8750SleepEnterMs &&')
print('''
#include "Policy.h"
#include <cassert>
#include <cstddef>
#include <initializer_list>
constexpr unsigned kSystemTransitionCapability = 1, kSystemTransitionSleep = 2;
constexpr unsigned kIOPMSystemCapabilityGraphics = 1, kIOPMNotDone = 2;
constexpr unsigned kSm8750SleepEntry = 0x875, NSEC_PER_MSEC = 1000000;
uint64_t sm8750SleepEnterMs, now, policyEntry;
bool sm8750WakePending;
bool sm8750_sleep_enabled() { return true; }
bool CAP_LOSS(unsigned) { return true; }
uint64_t mach_absolute_time() { return now * NSEC_PER_MSEC; }
void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
void messageClients(unsigned, void *entry) { policyEntry = uintptr_t(entry); }

void begin(unsigned _systemTransitionType) {
''', start, '''
}
void done(unsigned _systemTransitionType, unsigned changeFlags, unsigned _pendingCapability) {
''', finish, '''
}
int main() {
  using namespace sm8750policy;
  for (unsigned abort : {0u, kIOPMNotDone}) {
    now += 100;
    begin(kSystemTransitionCapability);
    const auto queued = policyEntry;
    assert(cancelSleep(queued, ++now, Lid::open, kWakePowerKey));
    done(kSystemTransitionCapability, 0, 0);
    ++now;
    begin(kSystemTransitionSleep);
    assert(queued && queued == sm8750SleepEnterMs && policyEntry == queued);
    done(kSystemTransitionSleep, abort, 0);
    assert(!policyEntry && !sm8750SleepEnterMs);
    ++now;
    begin(kSystemTransitionSleep);
    assert(policyEntry == now && sm8750SleepEnterMs != queued);
    done(kSystemTransitionSleep, 0, 0);
  }
}
''')
