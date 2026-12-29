// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <stddef.h>
#include <stdint.h>

// Invalid scale requests must return before reaching vImage.
typedef uint8_t Pixel_8888[4];
typedef struct { void *data; size_t height, width, rowBytes; } vImage_Buffer;
enum { kvImageNoFlags, kvImageDoNotTile, kvImageNoError = 0 };
int vImageBufferFill_ARGB8888(const vImage_Buffer *, const Pixel_8888, int);
int vImageScale_ARGB8888(const vImage_Buffer *, const vImage_Buffer *, void *, int);
int vImageScale_Planar8(const vImage_Buffer *, const vImage_Buffer *, void *, int);
int vImageScale_CbCr8(const vImage_Buffer *, const vImage_Buffer *, void *, int);
