/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Built-in speakers' stereo routing by the orientation sm8750-rotated confirms (CGDisplayRotation
 * clockwise degrees): the four PCM channels are piano's corner speakers in TDM slot order:
 * FL (0x35, top-left), FR (0x37, top-right), LS (0x34, bottom-left), RS (0x36, bottom-right). */
#ifndef PIANO_AUDIO_SPEAKER_ROUTE_H
#define PIANO_AUDIO_SPEAKER_ROUTE_H

#include <stdint.h>
#include "PianoAudioBoard.h"

static inline int piano_speaker_rotation_valid(unsigned degrees)
{
    return degrees == 0u || degrees == 90u || degrees == 180u || degrees == 270u;
}

/* Route row for degrees (0, 90, 180, 270): four entries, 0 left and 1 right, in PCM channel order
 * FL, FR, LS, RS. Invalid angles fall back to the 0-degree row. */
static inline const unsigned *piano_speaker_route_for(unsigned degrees)
{
    return &piano_speaker_route[(piano_speaker_rotation_valid(degrees) ? degrees : 0u) / 90u * 4u];
}

static inline void piano_speaker_frame(int16_t *dst, int left, int right, const unsigned *route)
{
    dst[0] = (int16_t)(route[0] ? right : left);
    dst[1] = (int16_t)(route[1] ? right : left);
    dst[2] = (int16_t)(route[2] ? right : left);
    dst[3] = (int16_t)(route[3] ? right : left);
}

#endif
