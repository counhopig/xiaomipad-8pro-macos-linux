// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef GUNYAH_P9_WIRE_H
#define GUNYAH_P9_WIRE_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

// 9P2000.L (Linux include/net/9p/9p.h and net/9p/protocol.c).
enum {
    P9_RLERROR = 7, P9_TSTATFS = 8, P9_RSTATFS, P9_TLOPEN = 12, P9_RLOPEN,
    P9_TLCREATE = 14, P9_TSYMLINK = 16, P9_TMKNOD = 18, P9_TRENAME = 20,
    P9_TGETATTR = 24, P9_RGETATTR, P9_TSETATTR = 26, P9_TXATTRCREATE = 32,
    P9_TREADDIR = 40, P9_RREADDIR, P9_TLINK = 70, P9_TMKDIR = 72,
    P9_TRENAMEAT = 74, P9_TUNLINKAT = 76, P9_TVERSION = 100, P9_RVERSION,
    P9_TATTACH = 104, P9_RATTACH, P9_TFLUSH = 108, P9_RFLUSH,
    P9_TWALK = 110, P9_RWALK, P9_TREAD = 116, P9_RREAD, P9_TWRITE = 118,
    P9_TCLUNK = 120, P9_RCLUNK, P9_TREMOVE = 122,
    P9_MAXWELEM = 16, P9_MAX_FRAME = 65536
};
static inline bool p9_mutating(uint8_t type)
{
    switch (type) {
    case P9_TLCREATE: case P9_TMKDIR: case P9_TSYMLINK: case P9_TMKNOD:
    case P9_TRENAME: case P9_TRENAMEAT: case P9_TWRITE: case P9_TSETATTR:
    case P9_TUNLINKAT: case P9_TLINK: case P9_TXATTRCREATE: case P9_TREMOVE:
        return true;
    default: return false;
    }
}

struct p9_string { const uint8_t *data; size_t len; };
struct p9_qid { uint8_t type; uint32_t version; uint64_t path; };
struct p9_msg {
    uint8_t type;
    uint16_t tag, oldtag, nw;
    uint32_t ecode, msize, fid, afid, n_uname, newfid, flags, iounit, count;
    struct p9_string version, uname, aname, names[P9_MAXWELEM];
    struct p9_qid qid, qids[P9_MAXWELEM];
    const uint8_t *data;
    uint32_t mode, uid, gid, fs_type, bsize, namelen;
    uint64_t offset, mask, nlink, rdev, size, blksize, blocks;
    uint64_t atime, atime_ns, mtime, mtime_ns, ctime, ctime_ns, btime, btime_ns;
    uint64_t gen, data_version, bfree, bavail, files, ffree, fsid;
};

// Exactly one buffer is active. Check remaining space before every advance.
struct p9_cursor { const uint8_t *in; uint8_t *out; size_t left; };
#define P9_INT(bits) \
static inline bool p9_u##bits(struct p9_cursor *c, uint##bits##_t *v) \
{ \
    if (c->left < sizeof(*v)) return false; \
    c->left -= sizeof(*v); \
    if (c->out) { \
        for (unsigned i = 0; i < bits; i += 8) *c->out++ = (uint8_t)(*v >> i); \
    } else { \
        uint64_t n = 0; \
        for (unsigned i = 0; i < bits; i += 8) n |= (uint64_t)*c->in++ << i; \
        *v = (uint##bits##_t)n; \
    } \
    return true; \
}
P9_INT(8)
P9_INT(16)
P9_INT(32)
P9_INT(64)
#undef P9_INT

static inline bool p9_bytes(struct p9_cursor *c, const uint8_t **p, size_t n)
{
    if (n > c->left) return false;
    if (c->out) {
        if (n && !*p) return false;
        if (n) memcpy(c->out, *p, n);
        c->out += n;
    } else {
        *p = c->in;
        c->in += n;
    }
    c->left -= n;
    return true;
}
static inline bool p9_str(struct p9_cursor *c, struct p9_string *s)
{
    if (c->out && s->len > UINT16_MAX) return false;
    uint16_t n = c->out ? (uint16_t)s->len : 0;
    if (!p9_u16(c, &n) || !p9_bytes(c, &s->data, n)) return false;
    if (!c->out) s->len = n;
    return !n || !memchr(s->data, 0, n);
}
static inline bool p9_qid(struct p9_cursor *c, struct p9_qid *q)
{
    return p9_u8(c, &q->type) && p9_u32(c, &q->version) && p9_u64(c, &q->path);
}
static inline bool p9_body(struct p9_cursor *c, struct p9_msg *m)
{
#define P9_U16(f) p9_u16(c, &m->f)
#define P9_U32(f) p9_u32(c, &m->f)
#define P9_U64(f) p9_u64(c, &m->f)
    switch (m->type) {
    case P9_RLERROR: return P9_U32(ecode);
    case P9_TVERSION: case P9_RVERSION: return P9_U32(msize) && p9_str(c, &m->version);
    case P9_TATTACH: return P9_U32(fid) && P9_U32(afid) && p9_str(c, &m->uname) &&
                            p9_str(c, &m->aname) && P9_U32(n_uname);
    case P9_RATTACH: return p9_qid(c, &m->qid);
    case P9_TWALK: case P9_RWALK:
        if (m->type == P9_TWALK && !(P9_U32(fid) && P9_U32(newfid))) return false;
        if (!P9_U16(nw) || m->nw > P9_MAXWELEM) return false;
        for (unsigned i = 0; i < m->nw; i++)
            if (!(m->type == P9_TWALK ? p9_str(c, &m->names[i]) :
                                      p9_qid(c, &m->qids[i]))) return false;
        return true;
    case P9_TLOPEN: return P9_U32(fid) && P9_U32(flags);
    case P9_RLOPEN: return p9_qid(c, &m->qid) && P9_U32(iounit);
    case P9_TGETATTR: return P9_U32(fid) && P9_U64(mask);
    case P9_RGETATTR:
        return P9_U64(mask) && p9_qid(c, &m->qid) && P9_U32(mode) && P9_U32(uid) && P9_U32(gid) &&
               P9_U64(nlink) && P9_U64(rdev) && P9_U64(size) && P9_U64(blksize) && P9_U64(blocks) &&
               P9_U64(atime) && P9_U64(atime_ns) && P9_U64(mtime) && P9_U64(mtime_ns) &&
               P9_U64(ctime) && P9_U64(ctime_ns) && P9_U64(btime) && P9_U64(btime_ns) &&
               P9_U64(gen) && P9_U64(data_version);
    case P9_TREAD: case P9_TREADDIR: return P9_U32(fid) && P9_U64(offset) && P9_U32(count);
    case P9_RREAD: case P9_RREADDIR: return P9_U32(count) && p9_bytes(c, &m->data, m->count);
    case P9_TSTATFS: case P9_TCLUNK: return P9_U32(fid);
    case P9_RSTATFS:
        return P9_U32(fs_type) && P9_U32(bsize) && P9_U64(blocks) && P9_U64(bfree) &&
               P9_U64(bavail) && P9_U64(files) && P9_U64(ffree) && P9_U64(fsid) && P9_U32(namelen);
    case P9_TFLUSH: return P9_U16(oldtag);
    case P9_RCLUNK: case P9_RFLUSH: return true;
    default: return false;
    }
#undef P9_U16
#undef P9_U32
#undef P9_U64
}

// Header alone permits dispatch to EROFS before interpreting unsupported bodies.
static inline bool p9_header(const uint8_t *buf, size_t len, uint32_t msize, struct p9_msg *m)
{
    struct p9_cursor c = {buf, NULL, len};
    uint32_t size;
    return buf && len >= 7 && len <= msize && len <= P9_MAX_FRAME &&
           p9_u32(&c, &size) && size == len && p9_u8(&c, &m->type) && p9_u16(&c, &m->tag);
}
// Decoded spans borrow stable input. Discard partial results on any failure.
static inline bool p9_decode(const uint8_t *buf, size_t len, uint32_t msize, struct p9_msg *m)
{
    if (!p9_header(buf, len, msize, m)) return false;
    struct p9_cursor c = {buf + 7, NULL, len - 7};
    return p9_body(&c, m) && !c.left;
}
// Output must be disjoint from input spans. Zero indicates failure.
static inline size_t p9_encode(uint8_t *buf, size_t cap, uint32_t msize, struct p9_msg *m)
{
    if (cap > msize) cap = msize;
    if (cap > P9_MAX_FRAME) cap = P9_MAX_FRAME;
    if (!buf || cap < 7) return 0;
    struct p9_cursor c = {NULL, buf + 4, cap - 4};
    if (!p9_u8(&c, &m->type) || !p9_u16(&c, &m->tag) || !p9_body(&c, m)) return 0;
    uint32_t size = (uint32_t)(cap - c.left);
    struct p9_cursor header = {NULL, buf, 4};
    return p9_u32(&header, &size) ? size : 0;
}
#endif
