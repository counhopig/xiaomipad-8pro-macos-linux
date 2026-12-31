// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef GUNYAH_P9_FID_H
#define GUNYAH_P9_FID_H

#include "fs_walk.h"
#include "p9_wire.h"

// Stage 15 share limits. Zero-initialize off stack and borrow one pinned
// root for the session. Serialize all operations, including reset.
enum { P9_MAX_FIDS = 256, P9_DEPTH = 32 };
struct p9_fid {
    bool live, opened;
    uint32_t id;
    int fd;
    struct p9_qid qid;
    unsigned depth;
    char path[P9_DEPTH][NAME_MAX + 1];
};

struct p9_fids {
    struct gh_fs_root root;
    struct p9_fid slots[P9_MAX_FIDS];
};

static inline struct p9_fid *p9_find(struct p9_fids *t, uint32_t id)
{
    for (unsigned i = 0; i < P9_MAX_FIDS; i++)
        if (t->slots[i].live && t->slots[i].id == id)
            return &t->slots[i];
    return NULL;
}

// Also destroys the table's owned resources. Never close the borrowed root.
static inline void p9_fids_reset(struct p9_fids *t)
{
    for (unsigned i = 0; i < P9_MAX_FIDS; i++) {
        struct p9_fid *f = &t->slots[i];
        if (f->live) {
            f->live = false;
            close(f->fd);
        }
    }
}

// Consume fd, checking a duplicate against its expected inode. Qid types
// and wire flags follow Linux include/net/9p/9p.h, independent of host ABI.
static inline int p9_identify(int fd, dev_t dev, const ino_t *expected, struct p9_qid *q)
{
    if (fd < 0)
        return -1;
    struct stat st;
    if (fstat(fd, &st) == 0 && gh_fs_allowed(&st, dev) == 0) {
        if (!expected || *expected == st.st_ino) {
            *q = (struct p9_qid){S_ISDIR(st.st_mode) ? 0x80 : 0, 0, st.st_ino};
            return fd;
        }
        errno = ESTALE;
    }
    int error = errno;
    close(fd);
    return gh_fs_fail(error);
}

// Rebuild from the export root, including for logical parent walks.
static inline int p9_resolve(const struct gh_fs_root *root, struct p9_fid *f)
{
    if (!f->depth)
        return p9_identify(fcntl(root->fd, F_DUPFD_CLOEXEC, 0), root->dev,
                           &root->ino, &f->qid);
    struct gh_fs_name names[P9_DEPTH];
    for (unsigned i = 0; i < f->depth; i++)
        names[i] = (struct gh_fs_name){f->path[i], strlen(f->path[i])};
    return p9_identify(gh_fs_walk(root, names, f->depth), root->dev, NULL, &f->qid);
}

static inline int p9_step(struct p9_fid *f, struct p9_string name)
{
    if (!f->qid.type)
        return gh_fs_fail(ENOTDIR);
    if (name.len == 2 && !memcmp(name.data, "..", 2)) {
        if (f->depth)
            f->depth--;
        return 0;
    }
    if (f->depth == P9_DEPTH || name.len > NAME_MAX)
        return gh_fs_fail(ENAMETOOLONG);
    if (!name.len || memchr(name.data, 0, name.len))
        return gh_fs_fail(EINVAL);
    memcpy(f->path[f->depth], name.data, name.len);
    f->path[f->depth++][name.len] = 0;
    return 0;
}

// Decoded request and distinct reply. Return host errno via -1. A short
// Rwalk reports the successful prefix but never installs the destination.
static inline int p9_fid_request(struct p9_fids *t, const struct p9_msg *m, struct p9_msg *r)
{
    *r = (struct p9_msg){.type = m->type + 1, .tag = m->tag};
    struct p9_fid *src = p9_find(t, m->fid);
    if (m->type != P9_TATTACH && !src)
        return gh_fs_fail(EBADF);
    if (m->type == P9_TCLUNK) {
        src->live = false;
        return close(src->fd);
    }
    if (m->type == P9_TLOPEN) {
        if (m->flags) // Only P9_DOTL_RDONLY
            return gh_fs_fail(EROFS);
        if (src->opened)
            return gh_fs_fail(EBUSY);
        src->opened = true;
        r->qid = src->qid;
        return 0;
    }
    bool walk = m->type == P9_TWALK;
    if (!walk && m->type != P9_TATTACH)
        return gh_fs_fail(EINVAL);
    if (!walk && (m->aname.len || m->afid != UINT32_MAX))
        return gh_fs_fail(EINVAL);
    if (walk && (src->opened || m->nw > P9_MAXWELEM))
        return gh_fs_fail(EINVAL);
    uint32_t id = walk ? m->newfid : m->fid;
    if (id == UINT32_MAX || p9_find(t, id))
        return gh_fs_fail(EINVAL);
    unsigned i = 0;
    while (i < P9_MAX_FIDS && t->slots[i].live)
        i++;
    if (i == P9_MAX_FIDS)
        return gh_fs_fail(EMFILE);
    struct p9_fid *f = &t->slots[i];
    f->depth = 0;
    if (walk) {
        f->depth = src->depth;
        memcpy(f->path, src->path, f->depth * sizeof(*f->path));
    }
    if (walk && !m->nw) {
        ino_t ino = src->qid.path;
        f->fd = p9_identify(fcntl(src->fd, F_DUPFD_CLOEXEC, 0), t->root.dev, &ino, &f->qid);
    } else {
        f->fd = p9_resolve(&t->root, f);
    }
    if (f->fd < 0)
        return -1;
    if (walk && f->qid.path != src->qid.path) {
        close(f->fd);
        return gh_fs_fail(ESTALE);
    }
    while (walk && r->nw < m->nw) {
        close(f->fd);
        if (p9_step(f, m->names[r->nw]) < 0 || (f->fd = p9_resolve(&t->root, f)) < 0)
            return r->nw ? 0 : -1;
        r->qids[r->nw++] = f->qid;
    }
    f->id = id;
    f->opened = false;
    f->live = true;
    r->qid = f->qid;
    return 0;
}

#endif
