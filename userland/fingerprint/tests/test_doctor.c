// SPDX-License-Identifier: BSD-2-Clause-Patent
// Test the CLI and real packet parser against a socket pair supplied on stdin.
#include <stdlib.h>
#include "ipc.inc"

int fp_connect(void) {
    return getenv("NO_BROKER") ? -1 : dup(STDIN_FILENO);
}
