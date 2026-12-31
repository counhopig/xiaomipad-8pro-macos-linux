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

// Keep the incremental SHA state private to C++. The first read includes the bundle header.
extern "C" int DarwinHashStream(void *file, uint8_t *scratch, size_t capacity, size_t bytes,
                               int (*readChunk)(void *, uint8_t *, size_t, size_t), uint8_t digest[32])
{
    fwsha::Sha256 state;
    for (size_t left = bytes; left; ) {
        size_t chunk = left < capacity ? left : capacity;
        if (!readChunk(file, scratch, chunk, left == bytes ? bytes : 0)) return 0;
        fwsha::sha256Update(state, scratch, chunk);
        left -= chunk;
    }
    fwsha::sha256Final(state, digest);
    return 1;
}
