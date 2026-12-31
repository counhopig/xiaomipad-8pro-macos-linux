// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "FirmwareSha256.h"

// Match ReadBundle's 1 MiB progress bound. Never hash allocation padding.
extern "C" void DarwinHash(const uint8_t *input, size_t bytes, uint8_t digest[32], void (*feed)())
{
    fwsha::Sha256 state;
    while (bytes) {
        size_t chunk = bytes > (1U << 20) ? (1U << 20) : bytes;
        fwsha::sha256Update(state, input, chunk);
        input += chunk;
        bytes -= chunk;
        feed();
    }
    fwsha::sha256Final(state, digest);
}
