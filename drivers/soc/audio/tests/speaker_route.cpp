// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "SpeakerRoute.h"

#include <cstdio>
#include <cstdlib>

static unsigned gChecks;
#define CHECK(expr)                                                                                 \
    do {                                                                                            \
        if (!(expr)) {                                                                              \
            std::fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #expr);           \
            std::exit(1);                                                                           \
        }                                                                                           \
        ++gChecks;                                                                                  \
    } while (0)

namespace {

// CGDisplayRotation clockwise degrees (TouchRotation.h: 90 = the panel's physical bottom edge is
// the viewer's left side, 180 = upside down, 270 = the physical top edge is the viewer's left side)
// against piano's four playback PCM channels in TDM slot order:
//   slot 0: FL (0x35, gpio129, top-left at 0 deg)
//   slot 1: FR (0x37, gpio108, top-right at 0 deg)
//   slot 2: LS (0x34, gpio128, bottom-left at 0 deg)
//   slot 3: RS (0x36, gpio107, bottom-right at 0 deg)
// Values: 0 left, 1 right. Hardcoded here rather than derived from the generated header.
const unsigned kDegrees[4] = {0, 90, 180, 270};
const unsigned kExpected[4][4] = {
    {0, 1, 0, 1},  // 0 deg:   TL=L, TR=R, BL=L, BR=R
    {1, 1, 0, 0},  // 90 deg:  TL->TR=R, TR->BR=R, BL->TL=L, BR->BL=L
    {1, 0, 1, 0},  // 180 deg: TL->BR=R, TR->BL=L, BL->TR=R, BR->TL=L
    {0, 0, 1, 1},  // 270 deg: TL->BL=L, TR->TL=L, BL->BR=R, BR->TR=R
};
const int kLeft = 1234, kRight = -2345;

// Confirm the generated amp channel table matches board.toml's slot order (0x34..0x37 -> 2,0,3,1).
void checkSlotOrder()
{
    CHECK(sizeof(piano_amp_channels) / sizeof(piano_amp_channels[0]) == 4u);
    CHECK(piano_amp_channels[0] == 2u && piano_amp_channels[1] == 0u &&
          piano_amp_channels[2] == 3u && piano_amp_channels[3] == 1u);
    CHECK(sizeof(piano_amp_addresses) / sizeof(piano_amp_addresses[0]) == 4u);
    CHECK(piano_amp_addresses[0] == 0x35u && piano_amp_addresses[1] == 0x37u &&
          piano_amp_addresses[2] == 0x34u && piano_amp_addresses[3] == 0x36u);
    CHECK(sizeof(piano_speaker_route) / sizeof(piano_speaker_route[0]) == 16u);
}

// The previous fill() wrote L, R, L, R in every orientation; it must match only at 0 degrees.
void oldFixedMapping(int16_t out[4], int left, int right)
{
    out[0] = int16_t(left);
    out[1] = int16_t(right);
    out[2] = int16_t(left);
    out[3] = int16_t(right);
}

} // namespace

int main()
{
    checkSlotOrder();

    for (unsigned i = 0; i < 4; ++i) {
        CHECK(piano_speaker_rotation_valid(kDegrees[i]) == 1);
        const unsigned *route = piano_speaker_route_for(kDegrees[i]);
        for (unsigned c = 0; c < 4; ++c)
            CHECK(route[c] == kExpected[i][c]);

        int16_t leftOnly[4];
        piano_speaker_frame(leftOnly, kLeft, 0, route);
        for (unsigned c = 0; c < 4; ++c)
            CHECK(leftOnly[c] == (kExpected[i][c] ? 0 : kLeft));

        int16_t rightOnly[4];
        piano_speaker_frame(rightOnly, 0, kRight, route);
        for (unsigned c = 0; c < 4; ++c)
            CHECK(rightOnly[c] == (kExpected[i][c] ? kRight : 0));

        int16_t both[4];
        piano_speaker_frame(both, kLeft, kRight, route);
        for (unsigned c = 0; c < 4; ++c)
            CHECK(both[c] == (kExpected[i][c] ? kRight : kLeft));

        // Verify left/right balance: exactly two speakers carry L and two carry R.
        unsigned leftCount = 0, rightCount = 0;
        for (unsigned c = 0; c < 4; ++c) {
            if (route[c] == 0) ++leftCount;
            else ++rightCount;
        }
        CHECK(leftCount == 2u && rightCount == 2u);

        int16_t old[4];
        oldFixedMapping(old, kLeft, kRight);
        bool oldMatches = true;
        for (unsigned c = 0; c < 4; ++c)
            if (old[c] != both[c])
                oldMatches = false;
        CHECK(oldMatches == (kDegrees[i] == 0));
    }

    // Invalid angles fall back to the 0-degree row.
    const unsigned invalid[] = {1, 45, 89, 181, 359, 360, ~0u};
    for (unsigned degrees : invalid) {
        CHECK(piano_speaker_rotation_valid(degrees) == 0);
        const unsigned *route = piano_speaker_route_for(degrees);
        for (unsigned c = 0; c < 4; ++c)
            CHECK(route[c] == kExpected[0][c]);
    }

    std::printf("audio speaker route host: %u checks (slot order, four orientations, L/R balance, invalid angles)\n", gChecks);
    return 0;
}
