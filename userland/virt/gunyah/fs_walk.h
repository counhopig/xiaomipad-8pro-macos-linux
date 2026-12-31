// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef GUNYAH_FS_WALK_H
#define GUNYAH_FS_WALK_H

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

// Only export controlled trees. A host writer can move a held directory
// outside the tree or substitute a device before openat. Same-device
// aliases cannot be detected by comparing st_dev.
struct gh_fs_root {
    int fd;
    dev_t dev;
    ino_t ino;
};

struct gh_fs_name {
    const char *data;
    size_t len;
};

static inline int gh_fs_fail(int error)
{
    errno = error;
    return -1;
}

// The caller supplies a trusted parent and one host directory name.
static inline int gh_fs_root_open(struct gh_fs_root *root, int parent, const char *name)
{
    if (!*name || strchr(name, '/') || !strcmp(name, ".") || !strcmp(name, ".."))
        return gh_fs_fail(EINVAL);
    int fd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return -1;
    struct stat st;
    if (fstat(fd, &st) < 0) {
        int error = errno;
        close(fd);
        return gh_fs_fail(error);
    }
    *root = (struct gh_fs_root){fd, st.st_dev, st.st_ino};
    return fd;
}

static inline int gh_fs_allowed(const struct stat *st, dev_t dev)
{
    if (st->st_dev != dev)
        return gh_fs_fail(EXDEV);
    if (S_ISLNK(st->st_mode))
        return gh_fs_fail(ELOOP);
    if (!S_ISDIR(st->st_mode) && !(S_ISREG(st->st_mode) && st->st_nlink == 1))
        return gh_fs_fail(EACCES);
    return 0;
}

// Borrow root and names. The caller owns the returned fd. Rewalk from
// root for each lookup so a renamed subdirectory never becomes an anchor.
static inline int gh_fs_walk(const struct gh_fs_root *root,
                             const struct gh_fs_name *names, size_t count)
{
    if (!count)
        return gh_fs_fail(EINVAL);
    int cur = root->fd;
    struct stat st;
    if (fstat(cur, &st) < 0)
        return -1;
    if (st.st_dev != root->dev || st.st_ino != root->ino)
        return gh_fs_fail(ESTALE);
    int error = 0;
    for (size_t i = 0; i < count; i++) {
        const char *p = names[i].data;
        size_t len = names[i].len;
        char name[NAME_MAX + 1];
        if (!len || len > NAME_MAX || memchr(p, '/', len) || memchr(p, 0, len) ||
            (len == 1 && *p == '.') || (len == 2 && !memcmp(p, "..", 2))) {
            error = len > NAME_MAX ? ENAMETOOLONG : EINVAL;
            break;
        }
        memcpy(name, p, len);
        name[len] = 0;
        struct stat before;
        if (fstatat(cur, name, &before, AT_SYMLINK_NOFOLLOW) < 0 ||
            gh_fs_allowed(&before, root->dev) < 0) {
            error = errno;
            break;
        }
        int flags = O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC;
        if (i + 1 < count || S_ISDIR(before.st_mode))
            flags |= O_DIRECTORY;
        int next = openat(cur, name, flags);
        if (next < 0) {
            error = errno;
            break;
        }
        if (cur != root->fd)
            close(cur);
        cur = next;
        if (fstat(cur, &st) < 0 || gh_fs_allowed(&st, root->dev) < 0) {
            error = errno;
            break;
        }
        if (before.st_ino != st.st_ino) {
            error = ESTALE;
            break;
        }
    }
    if (!error)
        return cur;
    if (cur != root->fd)
        close(cur);
    return gh_fs_fail(error);
}

// Offset and count come from the guest. Capacity belongs to the caller.
// Darwin and 64-bit Linux use signed 64-bit file offsets.
static inline ssize_t gh_fs_pread(int fd, void *buf, size_t capacity,
                                  size_t count, uint64_t offset)
{
    if (count > capacity || count > SSIZE_MAX || offset > INT64_MAX - count)
        return gh_fs_fail(EINVAL);
    struct stat st;
    if (fstat(fd, &st) < 0)
        return -1;
    if (!S_ISREG(st.st_mode) || st.st_nlink != 1)
        return gh_fs_fail(EACCES);
    return pread(fd, buf, count, (off_t)offset);
}

#endif
