// SPDX-License-Identifier: BSD-2-Clause-Patent
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "../gunyah/p9_fid.h"
#include <assert.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>

#define NAME(s) {(const uint8_t *)(s), sizeof(s) - 1}
static struct p9_fids table;
static struct p9_msg reply;
static const struct p9_msg attach = {.type=P9_TATTACH, .afid=UINT32_MAX, .tag=42};

static int descriptors(void)
{
#ifdef __APPLE__
    DIR *d = opendir("/dev/fd");
#else
    DIR *d = opendir("/proc/self/fd");
#endif
    assert(d);
    int n = -1; // exclude the enumeration itself
    errno = 0;
    struct dirent *e;
    while ((e = readdir(d)))
        n += e->d_name[0] != '.';
    assert(!errno && !closedir(d));
    return n;
}

static void request(struct p9_msg m, int error, int delta)
{
    int before = descriptors();
    errno = 0;
    int rc = p9_fid_request(&table, &m, &reply);
    if (error)
        assert(rc == -1 && errno == error);
    else {
        assert(!rc && reply.type == m.type + 1 && reply.tag == m.tag);
        uint8_t buf[512];
        struct p9_msg decoded = {0};
        size_t n = p9_encode(buf, sizeof(buf), sizeof(buf), &reply);
        assert(n && p9_decode(buf, n, sizeof(buf), &decoded));
        assert(decoded.nw == reply.nw);
    }
    assert(descriptors() == before + delta);
    for (unsigned i = 0; i < P9_MAX_FIDS; i++) {
        struct p9_fid *f = &table.slots[i];
        if (f->live) {
            assert(p9_find(&table, f->id) == f);
            assert(fcntl(f->fd, F_GETFD) == FD_CLOEXEC);
        }
    }
}

static int owned(uint32_t id)
{
    struct p9_fid *f = p9_find(&table, id);
    assert(f && f->fd != table.root.fd);
    assert(fcntl(f->fd, F_GETFD) == FD_CLOEXEC);
    assert((fcntl(f->fd, F_GETFL) & O_ACCMODE) == O_RDONLY);
    return f->fd;
}

static void check_qid(struct p9_qid q, const char *path, unsigned type)
{
    struct stat st;
    assert(!stat(path, &st));
    assert(q.type == type && !q.version && q.path == st.st_ino);
}

static void lifecycle(void)
{
    struct p9_msg a = attach;
    a.afid = 0;
    request(a, EINVAL, 0);
    a = attach;
    a.aname = (struct p9_string)NAME("sub");
    request(a, EINVAL, 0);
    a = attach;
    a.fid = UINT32_MAX;
    request(a, EINVAL, 0);
    table.root.ino++;
    request(attach, ESTALE, 0);
    table.root.ino--;
    request(attach, 0, 1);
    check_qid(reply.qid, ".", 0x80);
    int root = owned(0);
    request(attach, EINVAL, 0);
    struct p9_msg w = {.type=P9_TWALK, .newfid=1, .nw=2,
                       .names={NAME("sub"), NAME("missing")}};
    request(w, 0, 0);
    assert(reply.nw == 1 && !p9_find(&table, 1));
    check_qid(reply.qids[0], "sub", 0x80);
    w.names[0] = (struct p9_string)NAME("absent");
    request(w, ENOENT, 0);
    w.names[0] = (struct p9_string)NAME("sub\0x");
    request(w, EINVAL, 0);
    w.names[0] = (struct p9_string)NAME("sub");
    w.names[1] = (struct p9_string)NAME("file");
    request(w, 0, 1);
    assert(reply.nw == 2 && owned(0) == root);
    check_qid(reply.qids[0], "sub", 0x80);
    check_qid(reply.qids[1], "sub/file", 0);
    int file = owned(1);
    w.nw = 0;
    request(w, EINVAL, 0);
    assert(owned(1) == file);
    w.newfid = 0;
    request(w, EINVAL, 0);
    w.newfid = UINT32_MAX;
    request(w, EINVAL, 0);
    w.newfid = 2;
    w.fid = 1;
    w.nw = 1;
    request(w, ENOTDIR, 0);
    w.nw = 0;
    request(w, 0, 1);
    assert(!reply.nw && owned(2) != file);
    struct p9_msg clunk = {.type=P9_TCLUNK, .fid=1};
    request(clunk, 0, -1);
    assert(fcntl(file, F_GETFD) == -1 && errno == EBADF);
    request(clunk, EBADF, 0);
    request(w, EBADF, 0);
    struct p9_msg open = {.type=P9_TLOPEN, .fid=1};
    request(open, EBADF, 0);
    open.fid = 2;
    const uint32_t flags[] = {O_WRONLY, O_RDWR, O_CREAT, O_TRUNC, O_APPEND,
                              1, 2, 0100, 01000, 02000, UINT32_MAX};
    for (unsigned i = 0; i < sizeof(flags)/sizeof(*flags); i++) {
        open.flags = flags[i];
        request(open, EROFS, 0);
        assert(!p9_find(&table, 2)->opened);
    }
    open.flags = 0;
    request(open, 0, 0);
    check_qid(reply.qid, "sub/file", 0);
    assert(p9_find(&table, 2)->opened);
    char c;
    assert(gh_fs_pread(owned(2), &c, 1, 1, 0) == 1 && c == 'x');
    request(open, EBUSY, 0);
    w.fid = 2;
    w.newfid = 1;
    request(w, EINVAL, 0);
    clunk.fid = 2;
    request(clunk, 0, -1);
}

static void paths(void)
{
    char name[] = "sub";
    struct p9_msg w = {.type=P9_TWALK, .newfid=1, .nw=1, .names={NAME(name)}};
    request(w, 0, 1);
    name[0] = 'X';
    w.fid = 1;
    w.newfid = 2;
    w.names[0] = (struct p9_string)NAME("file");
    request(w, 0, 1);
    check_qid(reply.qids[0], "sub/file", 0);
    w.newfid = 3;
    w.names[0] = w.names[1] = (struct p9_string)NAME("..");
    w.nw = 2;
    request(w, 0, 1);
    check_qid(reply.qids[0], ".", 0x80);
    check_qid(reply.qids[1], ".", 0x80);
    assert(!rename("sub", "old") && !mkdir("sub", 0700));
    w.newfid = 4;
    request(w, ESTALE, 0);
    assert(!rmdir("sub") && !rename("old", "sub"));
    w.fid = 0;
    w.nw = P9_MAXWELEM + 1;
    request(w, EINVAL, 0);
    char path[67] = "";
    for (int i = 0; i < 33; i++) {
        strcat(path, "a/");
        assert(!mkdir(path, 0700));
    }
    for (unsigned i = 0; i < P9_MAXWELEM; i++)
        w.names[i] = (struct p9_string)NAME("a");
    w.nw = P9_MAXWELEM;
    request(w, 0, 1);
    w.fid = 4;
    w.newfid = 5;
    request(w, 0, 1);
    assert(reply.nw == 16);
    w.fid = 5;
    w.newfid = 6;
    w.nw = 1;
    request(w, ENAMETOOLONG, 0);
    for (int i = 33; i; i--) {
        assert(!rmdir(path));
        path[2*i-2] = 0;
    }
}

static void capacity(int baseline)
{
    struct p9_msg a = attach;
    for (unsigned i = 0; i < 256; i++) {
        a.fid = i;
        request(a, 0, 1);
        owned(i);
    }
    a.fid = 256;
    request(a, EMFILE, 0);
    struct p9_msg w = {.type=P9_TWALK, .newfid=256};
    request(w, EMFILE, 0);
    request((struct p9_msg){.type=P9_TCLUNK, .fid=80}, 0, -1);
    request(w, 0, 1);
    assert(descriptors() == baseline + 256);
    request((struct p9_msg){.type=P9_TLOPEN, .fid=256}, 0, 0);
    check_qid(reply.qid, ".", 0x80);
    p9_fids_reset(&table);
    assert(descriptors() == baseline);
    for (unsigned i = 0; i <= 256; i++)
        assert(!p9_find(&table, i));
    request(w, EBADF, 0);
    request(attach, 0, 1);
    p9_fids_reset(&table);
    p9_fids_reset(&table);
    assert(descriptors() == baseline);
}

int main(void)
{
    int before = descriptors();
    char dir[] = "fid.XXXXXX";
    assert(mkdtemp(dir));
    assert(gh_fs_root_open(&table.root, AT_FDCWD, dir) >= 0);
    assert(!chdir(dir) && !mkdir("sub", 0700));
    int fd = open("sub/file", O_CREAT | O_WRONLY | O_EXCL, 0600);
    assert(fd >= 0 && write(fd, "x", 1) == 1 && !close(fd));
    lifecycle();
    paths();
    p9_fids_reset(&table);
    assert(descriptors() == before + 1);
    capacity(before + 1);
    assert(!close(table.root.fd));
    assert(!unlink("sub/file") && !rmdir("sub") && !chdir("..") && !rmdir(dir));
    assert(descriptors() == before);
}
