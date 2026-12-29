// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

namespace gopswap {

// Legacy drop owns TAILQ_REMOVE. On 26C62 the caller must remove the
// request and retire unwired layers itself. Either drop can free it.
template<bool unwired, class Unlink, class Drop>
bool take(bool drop, Unlink unlink, Drop discard)
{
    if (unwired || !drop)
        unlink();
    if (drop)
        discard();
    return !drop;
}

template<class Fence, class Surface, class Complete, class Release>
void clearLayer(Fence *&fence, Surface *&surface, Complete complete, Release release)
{
    if (fence) {
        complete(fence);
        release(fence);
        fence = nullptr;
    }
    if (surface) {
        release(surface);
        surface = nullptr;
    }
}

} // namespace gopswap
