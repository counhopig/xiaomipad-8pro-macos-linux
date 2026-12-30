// SPDX-License-Identifier: BSD-2-Clause
#include <assert.h>
#include <stdlib.h>
#include "../CameraOutput.h"
#include "../CameraDenoise.h"

void *dispatch_get_global_queue(int qos, int flags)
{
  assert(qos == QOS_CLASS_USER_INITIATED && !flags);
  return NULL;
}

void dispatch_apply_f(size_t n, void *queue, void *context, void (*run)(void *, size_t))
{
  assert(!queue);
  // Process strips in reverse to catch dependencies on previous strips.
  while (n) run(context, --n);
}

static void parity(uint32_t w, uint32_t h, size_t ys, size_t cs)
{
  const size_t bytes = ys * h + cs * (h / 2);
  uint8_t *a = malloc(bytes), *b = malloc(bytes);
  PianoDenoise ref = {0}, fast = {0};
  assert(a && b);
  unsigned random = 71;
  for (int frame = 0; frame < 12; ++frame) {
    for (size_t i = 0; i < bytes; ++i) {
      random = random * 1664525u + 1013904223u;
      const unsigned r = random >> 24;
      a[i] = frame == 0 ? 0 : frame == 1 ? 255 : frame < 4 ? r :
             frame == 4 ? 100 : frame == 5 ? 104 : frame < 9 ? 100 + r % 21 : 80 + r % 60;
    }
    memcpy(b, a, bytes);
    if (frame == 4) ref.valid = fast.valid = 0;
    const int level = frame == 9 ? 0 : frame == 10 ? 1 : frame == 11 ? 121 : 256;
    pianoDenoise420v(&ref, a, ys, a + ys * h, cs, w, h, level, 1);
    pianoDenoise420v(&fast, b, ys, b + ys * h, cs, w, h, level, 0);
    assert(!memcmp(a, b, bytes));
    assert(ref.valid == fast.valid && fast.valid == (level != 0));
    if (!level) continue;
    assert(!memcmp(ref.storage, fast.storage, (size_t)3 * w * h));
    for (uint32_t row = 0; row < h + h / 2; ++row) {
      const int color = row >= h;
      const size_t stride = color ? cs : ys;
      const size_t offset = color ? ys * h + cs * (row - h) : ys * row;
      const uint8_t *prev = fast.storage + (size_t)3 * w * h / 2 + (size_t)row * w;
      assert(!memcmp(prev, b + offset, w));
      for (size_t x = 0; x < stride; ++x) {
        const uint8_t v = b[offset + x];
        if (x >= w) {
          if (frame <= 1) assert(v == (frame ? 255 : 0));
          continue;
        }
        assert(v >= 16 && v <= (color ? 240 : 235));
        if (frame == 0) assert(v == 16);
        if (frame == 1) assert(v == (color ? 240 : 235));
        if (frame == 5) assert(v == 102);  // 2x2 sum diff 16, in the temporal ramp.
      }
    }
  }
  free(ref.storage);
  free(fast.storage);
  free(a);
  free(b);
}

static void motionEdges(void)
{
  // Put the impulse in the first vector of the first interior UV row.
  uint8_t image[24 * 15], *uv = image + 240;
  PianoDenoise state = {0};
  memset(image, 100, sizeof image);
  image[4 * 24 + 4] = 120;
  uv[2 * 24 + 4] = 120;
  pianoDenoise420v(&state, image, 24, uv, 24, 24, 10, 256, 0);
  assert(image[4 * 24 + 4] == 104 && uv[2 * 24 + 4] == 104);
  // Motion at the strict thresholds must reject temporal blending, including
  // both chroma lanes if only one exceeds the chroma gate.
  for (int change = 0; change <= 9; ++change) {
    memset(state.storage + sizeof image, 100, sizeof image);
    memset(image, 100 + change, 240);
    memset(uv, 110, 120);
    for (unsigned i = 1; i < 120; i += 2) uv[i] = 120;
    pianoDenoise420v(&state, image, 24, uv, 24, 24, 10, 256, 0);
    assert(uv[2 * 24 + 4] == 110 && uv[2 * 24 + 5] == 120);
    if (change == 9) assert(image[4 * 24 + 4] == 109 && uv[0] == 110);
    if (!change) assert(image[0] == 100);
  }
  // Resizing the frame invalidates history even if the allocation still fits.
  memset(image, 106, sizeof image);
  pianoDenoise420v(&state, image, 24, uv, 24, 24, 8, 256, 0);
  assert(image[0] == 106);
  free(state.storage);
}

static void denoise(void)
{
  // 420v requires complete 2x2 blocks. Odd frame dimensions invalidate history without touching either plane.
  PianoDenoise state = {0};
  uint8_t data[96];
  memset(data, 1, sizeof data);
  for (unsigned h = 1; h < 9; h += 2) {
    state.valid = 1;
    pianoDenoise420v(&state, data, 8, data + 64, 8, 8, h, 256, 0);
    assert(!state.valid && !state.storage);
  }
  pianoDenoise420v(&state, data, 8, data + 64, 8, 7, 8, 256, 0);
  pianoDenoise420v(&state, data, 7, data + 64, 8, 8, 8, 256, 0);
  pianoDenoise420v(&state, data, 8, data + 64, SIZE_MAX, 8, 8, 256, 0);
  assert(!state.storage);
  for (size_t i = 0; i < sizeof data; ++i) assert(data[i] == 1);
  for (unsigned w = 2; w <= 68; w += 2)
    for (unsigned h = 2; h <= 18; h += 2) parity(w, h, w + 3, w + 7);
  parity(640, 480, 640, 640);
  parity(1280, 34, 1301, 1314);
  parity(1920, 22, 1939, 1923);
}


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
  motionEdges();
  denoise();
  copy();
  scale();
  return 0;
}
