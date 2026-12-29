// SPDX-License-Identifier: BSD-2-Clause
#include <assert.h>
#include <stdlib.h>
#include "../CameraOutput.h"

int vImageScale_Planar8(const vImage_Buffer *src, const vImage_Buffer *dst, void *tmp, int flags)
{
  (void)src; (void)dst; (void)tmp; (void)flags;
  abort();
}

int vImageScale_CbCr8(const vImage_Buffer *src, const vImage_Buffer *dst, void *tmp, int flags)
{
  return vImageScale_Planar8(src, dst, tmp, flags);
}

static void lengths(void)
{
  assert(pianoNv12FrameValid(1920, 1080, 1920, 3110400));
  assert(pianoNv12FrameValid(4, 4, 6, 36));
  assert(!pianoNv12FrameValid(4, 4, 6, 35));
  assert(!pianoNv12FrameValid(4, 4, 6, 37));
  assert(!pianoNv12FrameValid(4, 4, 3, 18));
  assert(!pianoNv12FrameValid(3, 4, 4, 24));
  assert(!pianoNv12FrameValid(4, 3, 4, 18));
  assert(!pianoNv12FrameValid(0, 4, 4, 24));
  assert(!pianoNv12FrameValid(4, 0, 4, 0));

  // The total fits even though three times the luma size does not.
  assert(pianoNv12FrameValid(2, 1u << 31, UINT32_MAX, UINT64_C(13835058052060938240)));
  const uint64_t y = (uint64_t)UINT32_MAX * (UINT32_MAX - 1);
  assert(!pianoNv12FrameValid(2, UINT32_MAX - 1, UINT32_MAX, (y * 3) / 2));
  assert(!pianoNv12FrameValid(2, UINT32_MAX - 1, UINT32_MAX, y + y / 2));
}

static uint8_t src[36], y[28], uv[16];

static void rejected(PixelBuffer pb)
{
  assert(!pianoNv12CopyToPixelBuffer(src, 6, 4, 4, &pb));
  assert(!pb.locked && pb.unlocks == !pb.failLock);
  for (size_t i = 0; i < sizeof(y); ++i) assert(y[i] == 0xff);
  for (size_t i = 0; i < sizeof(uv); ++i) assert(uv[i] == 0xff);
}

static void copy(void)
{
  for (size_t i = 0; i < sizeof(src); ++i) src[i] = (uint8_t)i;
  memset(y, 0xff, sizeof(y));
  memset(uv, 0xff, sizeof(uv));
  PixelBuffer pb = {2, {{y, 7, 4}, {uv, 8, 2}}, 0, 0, 0};
  PixelBuffer bad = pb;
  bad.failLock = 1;
  rejected(bad);
  bad = pb;
  bad.count = 1;
  rejected(bad);
  bad.count = 0;
  rejected(bad);
  for (unsigned i = 0; i < 2; ++i) {
    bad = pb;
    bad.planes[i].base = NULL;
    rejected(bad);
    bad = pb;
    --bad.planes[i].height;
    rejected(bad);
    bad = pb;
    bad.planes[i].stride = 3;
    rejected(bad);
    bad.planes[i].stride = SIZE_MAX;
    rejected(bad);
  }
  assert(pianoNv12CopyToPixelBuffer(src, 6, 4, 4, &pb));
  assert(!pb.locked && pb.unlocks == 1);
  for (size_t i = 0; i < sizeof(y); ++i)
    assert(y[i] == (i % 7 < 4 ? src[i / 7 * 6 + i % 7] : 0xff));
  for (size_t i = 0; i < sizeof(uv); ++i)
    assert(uv[i] == (i % 8 < 4 ? src[24 + i / 8 * 6 + i % 8] : 0xff));

  pb = (PixelBuffer){2, {{y, 4, 4}, {uv, 4, 2}}, 0, 0, 0};
  assert(pianoNv12CopyToPixelBuffer(src, 4, 4, 4, &pb));
  assert(!memcmp(y, src, 16) && !memcmp(uv, src + 16, 8));
}

static void scale(void)
{
  for (unsigned i = 0; i < 4; ++i) {
    size_t strides[] = {4, 4, 4, 4};
    const size_t invalid[] = {3, SIZE_MAX};
    for (unsigned j = 0; j < 2; ++j) {
      strides[i] = invalid[j];
      assert(!pianoNv12Scale(src, strides[0], src + 16, strides[1], 4, 4, y, strides[2], uv, strides[3], 4, 4));
    }
  }
}

int main(void)
{
  lengths();
  copy();
  scale();
  return 0;
}
