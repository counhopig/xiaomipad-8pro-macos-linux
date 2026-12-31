// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../gunyah/p9_wire.h"
#include <assert.h>
#include <errno.h>

static void put_size(uint8_t *p, uint32_t n)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)(n >> (8 * i));
}

// Independent 9P2000.L payloads, with unaligned input and output.
static void check(struct p9_msg *m, unsigned type, const char *body, size_t len)
{
    uint8_t a[260], b[260], *frame = a + 1, *out = b + 1;
    size_t n = 7 + len;
    assert(n + 2 < sizeof(a));
    put_size(frame, n);
    frame[4] = type;
    frame[5] = 0xcd;
    frame[6] = 0xab;
    memcpy(frame + 7, body, len);
    assert(p9_encode(out, n, n, m) == n);
    assert(!memcmp(frame, out, n));

    struct p9_msg r = {0};
    assert(p9_decode(frame, n, n, &r));
    assert(r.type == type && r.tag == 0xabcd);
    memset(out, 0, n);
    assert(p9_encode(out, n, n, &r) == n && !memcmp(frame, out, n));
    assert(!p9_decode(frame, n, n - 1, &r));
    assert(!p9_encode(out, n, n - 1, m));
    for (size_t i = 0; i < n; i++) {
        memset(b, 0xa5, sizeof(b));
        assert(!p9_encode(out, i, n, m));
        assert(out[i] == 0xa5 && b[0] == 0xa5);
        put_size(frame, n);
        assert(!p9_decode(frame, i, n, &r));
        put_size(frame, i);
        assert(!p9_decode(frame, i, n, &r));
    }
    frame[n] = 0xff;
    put_size(frame, n);
    assert(!p9_header(frame, n + 1, n + 1, &r));
    put_size(frame, n + 1);
    assert(!p9_decode(frame, n + 1, n + 1, &r));
    put_size(frame, UINT32_MAX);
    assert(!p9_header(frame, n, UINT32_MAX, &r));
}

#define STR(s) {(const uint8_t *)(s), sizeof(s) - 1}
#define QID "\x80\x12\x34\x56\x78\x01\x02\x03\x04\x05\x06\x07\x88"
#define FID "\x44\x33\x22\x11"
#define D(n) n "\0\0\0"
#define Q(n) D(n) "\0\0\0\0"
#define VECTOR(op, id, bytes) do { \
    m.type = op; \
    check(&m, id, bytes, sizeof(bytes) - 1); \
} while (0)

static void vectors(void)
{
    struct p9_msg m = {
        .tag = 0xabcd, .ecode = 30, .msize = 65536, .version = STR("9P2000.L"),
        .fid = 0x11223344, .afid = UINT32_MAX, .n_uname = 1000,
        .uname = STR("u"), .aname = STR(""), .newfid = 2,
        .qid = {128, 0x78563412, UINT64_C(0x8807060504030201)},
        .names = {STR("abc"), STR("\xff")}, .flags = 4, .iounit = 5,
        .mask = 6, .mode = 7, .uid = 8, .gid = 9, .nlink = 10, .rdev = 11,
        .size = 12, .blksize = 13, .blocks = 14, .atime = 15, .atime_ns = 16,
        .mtime = 17, .mtime_ns = 18, .ctime = 19, .ctime_ns = 20,
        .btime = 21, .btime_ns = 22, .gen = 23, .data_version = 24,
        .offset = UINT64_MAX, .count = 3, .data = (const uint8_t *)"x\0y",
        .fs_type = 1, .bsize = 2, .bfree = 3, .bavail = 4, .files = 5,
        .ffree = 6, .fsid = 7, .namelen = 8, .oldtag = 0x1234
    };
    VECTOR(P9_RLERROR, 7, D("\x1e"));
    VECTOR(P9_TVERSION, 100, "\0\0\1\0\10\0" "9P2000.L");
    VECTOR(P9_RVERSION, 101, "\0\0\1\0\10\0" "9P2000.L");
    VECTOR(P9_TATTACH, 104, FID "\xff\xff\xff\xff\1\0u\0\0\xe8\3\0\0");
    VECTOR(P9_RATTACH, 105, QID);
    VECTOR(P9_TWALK, 110, FID D("\2") "\0\0");
    VECTOR(P9_RWALK, 111, "\0\0");
    m.nw = 2;
    m.qids[1] = m.qid;
    VECTOR(P9_TWALK, 110, FID D("\2") "\2\0\3\0abc\1\0\xff");
    VECTOR(P9_RWALK, 111, "\2\0\0" D("\0") Q("\0") QID);
    VECTOR(P9_TLOPEN, 12, FID D("\4"));
    VECTOR(P9_RLOPEN, 13, QID D("\5"));
    VECTOR(P9_TGETATTR, 24, FID Q("\6"));
    VECTOR(P9_RGETATTR, 25, Q("\6") QID D("\7") D("\x08") D("\x09")
           Q("\x0a") Q("\x0b") Q("\x0c") Q("\x0d") Q("\x0e") Q("\x0f")
           Q("\x10") Q("\x11") Q("\x12") Q("\x13") Q("\x14") Q("\x15")
           Q("\x16") Q("\x17") Q("\x18"));
    VECTOR(P9_TREAD, 116, FID "\xff\xff\xff\xff\xff\xff\xff\xff" D("\3"));
    VECTOR(P9_TREADDIR, 40, FID "\xff\xff\xff\xff\xff\xff\xff\xff" D("\3"));
    VECTOR(P9_RREAD, 117, D("\3") "x\0y");
    VECTOR(P9_RREADDIR, 41, D("\3") "x\0y");
    m.count = 0;
    m.data = NULL;
    VECTOR(P9_RREAD, 117, D("\0"));
    VECTOR(P9_RREADDIR, 41, D("\0"));
    VECTOR(P9_TSTATFS, 8, FID);
    VECTOR(P9_RSTATFS, 9, D("\1") D("\2") Q("\x0e") Q("\3") Q("\4")
           Q("\5") Q("\6") Q("\7") D("\x08"));
    VECTOR(P9_TCLUNK, 120, FID);
    VECTOR(P9_RCLUNK, 121, "");
    VECTOR(P9_TFLUSH, 108, "\x34\x12");
    VECTOR(P9_RFLUSH, 109, "");
}

static void walks(void)
{
    uint8_t buf[256];
    for (unsigned type = 110; type <= 111; type++) {
        struct p9_msg m = {.type = type, .nw = 16}, r;
        size_t pos = type == 110 ? 15 : 7;
        size_t elem = type == 110 ? 2 : 13;
        size_t n = pos + 2 + 16 * elem;
        assert(p9_encode(buf, sizeof(buf), 256, &m) == n);
        assert(p9_decode(buf, n, 256, &r) && r.nw == 16);
        m.nw++;
        assert(!p9_encode(buf, sizeof(buf), 256, &m));
        memset(buf + pos, 0, 2 + 17 * elem);
        put_size(buf, n + elem);
        buf[pos] = 17;
        assert(!p9_decode(buf, n + elem, 256, &r));
        buf[pos] = buf[pos + 1] = 255;
        assert(!p9_decode(buf, n + elem, 256, &r));
    }
}

static void primitives(void)
{
    uint8_t buf[15], a = UINT8_MAX;
    uint16_t b = UINT16_MAX;
    uint32_t c = UINT32_MAX;
    uint64_t d = UINT64_MAX;
    struct p9_cursor w = {NULL, buf, sizeof(buf)}, r = {buf, NULL, sizeof(buf)};
    assert(p9_u8(&w, &a) && p9_u16(&w, &b) && p9_u32(&w, &c) && p9_u64(&w, &d));
    assert(!w.left && !p9_u8(&w, &a) && !p9_u16(&w, &b));
    assert(!p9_u32(&w, &c) && !p9_u64(&w, &d));
    a = b = c = d = 0;
    assert(p9_u8(&r, &a) && p9_u16(&r, &b) && p9_u32(&r, &c) && p9_u64(&r, &d));
    assert(a == UINT8_MAX && b == UINT16_MAX && c == UINT32_MAX && d == UINT64_MAX);
    assert(!r.left && !p9_u8(&r, &a) && !p9_u16(&r, &b));
    assert(!p9_u32(&r, &c) && !p9_u64(&r, &d));
}

static void limits(void)
{
    static uint8_t buf[65537], data[65536];
    struct p9_msg m = {.type = P9_RREAD, .count = 65536 - 11, .data = data}, r;
    assert(p9_encode(buf, SIZE_MAX, UINT32_MAX, &m) == 65536);
    assert(p9_decode(buf, 65536, UINT32_MAX, &r) && r.data == buf + 11);
    m.count++;
    assert(!p9_encode(buf, sizeof(buf), UINT32_MAX, &m));
    put_size(buf, sizeof(buf));
    put_size(buf + 7, m.count);
    assert(!p9_decode(buf, sizeof(buf), UINT32_MAX, &r));
    put_size(buf, 11);
    put_size(buf + 7, UINT32_MAX);
    assert(!p9_decode(buf, 11, UINT32_MAX, &r));
    m.count = UINT32_MAX;
    assert(!p9_encode(buf, sizeof(buf), UINT32_MAX, &m));
    m.data = NULL;
    m.count = 1;
    assert(!p9_encode(buf, sizeof(buf), UINT32_MAX, &m));
    assert(!p9_encode(NULL, 7, 7, &m));
    assert(!p9_decode(NULL, 7, 7, &r));

    memset(data, 'x', sizeof(data));
    struct p9_string s = {data, UINT16_MAX}, t;
    struct p9_cursor w = {NULL, buf, sizeof(buf)}, read = {buf, NULL, sizeof(buf)};
    assert(p9_str(&w, &s) && !w.left);
    assert(p9_str(&read, &t) && !read.left && t.len == UINT16_MAX && t.data == buf + 2);
    w = (struct p9_cursor){NULL, buf, sizeof(buf)};
    s.len++;
    assert(!p9_str(&w, &s));
    s.len = SIZE_MAX;
    assert(!p9_str(&w, &s));
    assert(!p9_bytes(&w, &s.data, SIZE_MAX));
    m.type = P9_TVERSION;
    m.version = (struct p9_string){data, 3};
    for (int i = 0; i < 3; i++) {
        data[i] = 0;
        assert(!p9_encode(buf, sizeof(buf), 64, &m));
        data[i] = 'x';
        assert(p9_encode(buf, sizeof(buf), 64, &m) == 16);
        buf[13 + i] = 0;
        assert(!p9_decode(buf, 16, 64, &r));
    }
    buf[13 + 2] = 'x';
    buf[11] = buf[12] = 255;
    assert(!p9_decode(buf, 16, 64, &r));
}

static void dispatch(void)
{
    const int errors[256] = {
        [14] = EROFS, [16] = EROFS, [18] = EROFS, [20] = EROFS,
        [26] = EROFS, [32] = EROFS, [70] = EROFS, [72] = EROFS,
        [74] = EROFS, [76] = EROFS, [118] = EROFS, [122] = EROFS
    };
    uint8_t buf[7] = {7, 0, 0, 0, 0, 255, 255};
    struct p9_msg m = {0};
    for (unsigned i = 0; i < 256; i++) {
        buf[4] = i;
        assert(p9_header(buf, 7, 7, &m) && m.type == i && m.tag == UINT16_MAX);
        assert((p9_mutating(m.type) ? EROFS : 0) == errors[i]);
        if (errors[i] || i == 255) {
            assert(!p9_decode(buf, 7, 7, &m));
            assert(!p9_encode(buf, 7, 7, &m));
        }
    }
}

int main(void)
{
    primitives();
    vectors();
    walks();
    limits();
    dispatch();
    return 0;
}
