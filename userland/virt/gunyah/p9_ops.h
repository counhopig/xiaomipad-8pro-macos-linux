// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef GUNYAH_P9_OPS_H
#define GUNYAH_P9_OPS_H
#include "p9_fid.h"
#include <dirent.h>
#include <sys/statvfs.h>
// Zero-init off stack, borrow a pinned root and serialize through teardown.
struct p9_session {
    struct p9_fids fids;
    uint32_t msize;
    uint8_t data[P9_MAX_FRAME];
};
// Linux wire errno. The common POSIX errors through EROFS agree on Darwin.
static inline uint32_t p9_linux_error(int e)
{
    switch (e) {
    case ELOOP: return 40;
    case ENAMETOOLONG: return 36;
    case ESTALE: return 116;
    case EOPNOTSUPP: return 95;
    case EOVERFLOW: return 75;
    case EAGAIN: return 11;
    default: return e > 0 && e <= EROFS ? e : EIO;
    }
}
// Stable tree, ordinal cookies over visible entries only. Duplicates share
// the file offset, so restart each scan even for cloned directory fids.
static inline int p9_entries(struct p9_fid *f, dev_t dev, uint64_t offset,
                             uint8_t *data, uint32_t count)
{
    int fd = fcntl(f->fd, F_DUPFD_CLOEXEC, 0);
    if (fd < 0) return -1;
    DIR *dir = lseek(fd, 0, SEEK_SET) < 0 ? NULL : fdopendir(fd);
    if (!dir) {
        int error = errno;
        close(fd);
        return gh_fs_fail(error);
    }
    struct p9_cursor c = {NULL, data, count};
    uint64_t cookie = 0;
    int error = 0;
    while (c.left) {
        errno = 0;
        struct dirent *e = readdir(dir);
        if (!e) { error = errno; break; }
        const char *name = e->d_name;
        if (!strcmp(name, ".") || !strcmp(name, "..")) continue;
        struct stat st;
        if (fstatat(f->fd, name, &st, AT_SYMLINK_NOFOLLOW)) { error = errno; break; }
        if (gh_fs_allowed(&st, dev) || ++cookie <= offset) continue;
        struct p9_string s = {(const uint8_t *)name, strlen(name)};
        if (s.len + 24 > c.left) break; // qid, cookie, type, string length
        struct p9_qid q = {S_ISDIR(st.st_mode) ? 0x80 : 0, 0, st.st_ino};
        uint8_t type = q.type ? 4 : 8; // Linux DT_DIR, DT_REG
        p9_qid(&c, &q);
        p9_u64(&c, &cookie);
        p9_u8(&c, &type);
        p9_str(&c, &s);
    }
    if (closedir(dir)) return -1;
    return error ? gh_fs_fail(error) : (int)(count - c.left);
}
// Rstatfs has no mount flags field. Keep ST_RDONLY in the local view.
static inline int p9_statfs(int fd, struct statvfs *v, struct p9_msg *r)
{
    if (fstatvfs(fd, v)) return -1;
    v->f_flag |= ST_RDONLY;
    r->fs_type = 0x01021997; // V9FS_MAGIC
    r->bsize = v->f_frsize;
    r->blocks = v->f_blocks;
    r->bfree = v->f_bfree;
    r->bavail = v->f_bavail;
    r->files = v->f_files;
    r->ffree = v->f_ffree;
    r->fsid = v->f_fsid;
    r->namelen = v->f_namemax;
    return 0;
}

static inline int p9_getattr(int fd, uint64_t mask, struct p9_msg *r)
{
    struct stat st;
    if (fstat(fd, &st)) return -1;
    r->mask = mask & 0x7ff; // P9_STATS_BASIC, inode in qid.path
    r->mode = st.st_mode;
    r->uid = st.st_uid;
    r->gid = st.st_gid;
    r->nlink = st.st_nlink;
    r->rdev = st.st_rdev;
    r->size = st.st_size;
    r->blksize = st.st_blksize;
    r->blocks = st.st_blocks;
#ifdef __APPLE__
#define P9_TIME(x) st.st_##x##timespec
#else
#define P9_TIME(x) st.st_##x##tim
#endif
    r->atime = P9_TIME(a).tv_sec;
    r->atime_ns = P9_TIME(a).tv_nsec;
    r->mtime = P9_TIME(m).tv_sec;
    r->mtime_ns = P9_TIME(m).tv_nsec;
    r->ctime = P9_TIME(c).tv_sec;
    r->ctime_ns = P9_TIME(c).tv_nsec;
#undef P9_TIME
    return 0;
}

static inline int p9_execute(struct p9_session *s, struct p9_msg *m,
                             struct p9_msg *r, size_t cap)
{
    if (m->type == P9_TVERSION) {
        // Minimum Rlopen frame and space for Rversion with "9P2000.L".
        if (m->msize < 24 || cap < 21) return gh_fs_fail(EINVAL);
        p9_fids_reset(&s->fids);
        bool ok = m->version.len == 8 && !memcmp(m->version.data, "9P2000.L", 8);
        r->version = ok ? m->version : (struct p9_string){(const uint8_t *)"unknown", 7};
        r->msize = m->msize < P9_MAX_FRAME ? m->msize : P9_MAX_FRAME;
        s->msize = ok ? r->msize : 0;
        return 0;
    }
    if (!s->msize) return gh_fs_fail(EINVAL);
    if (m->type == P9_TFLUSH) return 0;
    if (m->type == P9_TATTACH || m->type == P9_TWALK ||
        m->type == P9_TLOPEN || m->type == P9_TCLUNK) {
        size_t need = m->type == P9_TWALK ? 9 + 13 * m->nw :
                      m->type == P9_TATTACH ? 20 : m->type == P9_TLOPEN ? 24 : 7;
        if (cap < need) return gh_fs_fail(EINVAL);
        return p9_fid_request(&s->fids, m, r);
    }
    struct p9_fid *f = p9_find(&s->fids, m->fid);
    if (!f) return gh_fs_fail(EBADF);
    r->qid = f->qid;
    struct statvfs v;
    if (m->type == P9_TSTATFS) return p9_statfs(f->fd, &v, r);
    if (m->type == P9_TGETATTR) return p9_getattr(f->fd, m->mask, r);
    if (m->type != P9_TREAD && m->type != P9_TREADDIR) return gh_fs_fail(EOPNOTSUPP);
    if (!f->opened) return gh_fs_fail(EBADF);
    if (m->type == P9_TREAD && f->qid.type) return gh_fs_fail(EISDIR);
    if (m->type == P9_TREADDIR && !f->qid.type) return gh_fs_fail(ENOTDIR);
    uint32_t n = m->count < cap - 11 ? m->count : cap - 11;
    ssize_t got = m->type == P9_TREAD ? gh_fs_pread(f->fd, s->data, n, n, m->offset) :
                  p9_entries(f, s->fids.root.dev, m->offset, s->data, n);
    if (got < 0) return -1;
    r->count = got;
    r->data = s->data;
    return 0;
}

// Stable disjoint buffers. Return zero for bad framing or no room for an error.
static inline size_t p9_dispatch(struct p9_session *s, const uint8_t *in, size_t len,
                                 uint8_t *out, size_t cap)
{
    uint32_t limit = s->msize ? s->msize : P9_MAX_FRAME;
    struct p9_msg m = {0};
    if (!out || cap < 11 || !p9_header(in, len, limit, &m)) return 0;
    if (cap > limit) cap = limit;
    struct p9_msg r = {.type = m.type + 1, .tag = m.tag};
    int error = EOPNOTSUPP;
    if (p9_mutating(m.type)) {
        error = EROFS;
        // Tremove consumes a live fid even when the export is read-only.
        if (s->msize && m.type == P9_TREMOVE) {
            struct p9_cursor c = {in + 7, NULL, len - 7};
            m.type = P9_TCLUNK;
            if (p9_body(&c, &m) && !c.left) {
                if (!p9_find(&s->fids, m.fid)) error = EBADF;
                else p9_fid_request(&s->fids, &m, &r);
            }
        }
    } else if (!(m.type & 1) && p9_decode(in, len, limit, &m)) {
        if (p9_execute(s, &m, &r, cap)) error = errno;
        else {
            size_t n = p9_encode(out, cap, limit, &r);
            if (n) return n;
            error = EINVAL;
        }
    }
    r = (struct p9_msg){.type = P9_RLERROR, .tag = m.tag, .ecode = p9_linux_error(error)};
    return p9_encode(out, cap, limit, &r);
}
#endif
