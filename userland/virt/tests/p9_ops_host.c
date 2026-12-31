// SPDX-License-Identifier: BSD-2-Clause-Patent
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "../gunyah/p9_ops.h"
#include <assert.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>

#define NAME(s) {(const uint8_t *)(s), sizeof(s) - 1}
static struct p9_session session;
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

static uint8_t in[P9_MAX_FRAME + 1], out[P9_MAX_FRAME + 1];
static const struct p9_msg version = {
    .type=P9_TVERSION, .tag=UINT16_MAX, .msize=256, .version=NAME("9P2000.L")
};

static size_t encode(struct p9_msg m)
{
    size_t n = p9_encode(in, sizeof(in), P9_MAX_FRAME, &m);
    assert(n);
    return n;
}

static size_t exchange(size_t n, size_t cap, int delta)
{
    int before = descriptors();
    size_t limit = session.msize ? session.msize : P9_MAX_FRAME;
    if (cap < limit) limit = cap;
    memset(out, 0xcd, sizeof(out));
    size_t len = p9_dispatch(&session, in, n, out, cap);
    assert(descriptors() == before + delta);
    assert(len <= limit && out[limit] == 0xcd);
    reply = (struct p9_msg){0};
    if (len) {
        assert(p9_decode(out, len, limit, &reply));
        assert(reply.tag == (in[5] | in[6] << 8));
    }
    return len;
}

static void request(struct p9_msg m, int error, int delta)
{
    assert(exchange(encode(m), sizeof(out), delta));
    if (error) assert(reply.type == P9_RLERROR && reply.ecode == (unsigned)error);
    else assert(reply.type == m.type + 1);
}

static void malformed(void)
{
    size_t n = encode(attach);
    for (size_t i = 0; i < n; i++) assert(!exchange(i, sizeof(out), 0));
    assert(!exchange(n+1, sizeof(out), 0));
    in[0]--;
    assert(exchange(n-1, sizeof(out), 0) == 11 && reply.type == P9_RLERROR);
    in[0] = 1;
    in[1] = 1;
    assert(!exchange(257, sizeof(out), 0));
    in[1] = 0;
    in[2] = 1;
    assert(!exchange(sizeof(in), sizeof(out), 0));
    n = encode(attach);
    assert(!exchange(n, 10, 0));
    assert(exchange(n, 19, 0) == 11 && reply.ecode == 22);
    assert(!p9_find(&session.fids, 0));
    static const uint8_t writes[] = {14,16,18,20,26,32,70,72,74,76,118,122};
    for (size_t i = 0; i < sizeof(writes); i++) {
        n = encode((struct p9_msg){.type=P9_TCLUNK, .tag=511});
        in[4] = writes[i];
        // Fid 0 has never been attached in this session.
        unsigned error = writes[i] == P9_TREMOVE ? 9 : 30;
        assert(exchange(n, 11, 0) == 11 && reply.type == P9_RLERROR && reply.ecode == error);
    }
    in[4] = 250;
    assert(exchange(n, 11, 0) == 11 && reply.ecode == 95);
    request((struct p9_msg){.type=P9_RCLUNK}, 95, 0);
}

static void metadata(int fd, uint32_t fid)
{
    struct stat st;
    assert(!fstat(fd, &st));
    struct p9_msg m = {.type=P9_TGETATTR, .fid=fid, .mask=UINT64_MAX};
    request(m, 0, 0);
    assert(reply.mask == 0x7ff && reply.qid.path == st.st_ino);
    assert(reply.qid.type == (S_ISDIR(st.st_mode) ? 128 : 0));
    assert(reply.mode == st.st_mode && reply.size == (uint64_t)st.st_size);
    assert(reply.uid == st.st_uid && reply.gid == st.st_gid && reply.nlink == st.st_nlink);
    assert(reply.rdev == (uint64_t)st.st_rdev && reply.blocks == (uint64_t)st.st_blocks);
    assert(reply.blksize == (uint64_t)st.st_blksize);
    assert(reply.atime == (uint64_t)st.st_atime && reply.mtime == (uint64_t)st.st_mtime);
    assert(reply.ctime == (uint64_t)st.st_ctime);
#ifdef __APPLE__
    assert(reply.atime_ns == (uint64_t)st.st_atimespec.tv_nsec);
    assert(reply.mtime_ns == (uint64_t)st.st_mtimespec.tv_nsec);
    assert(reply.ctime_ns == (uint64_t)st.st_ctimespec.tv_nsec);
#else
    assert(reply.atime_ns == (uint64_t)st.st_atim.tv_nsec);
    assert(reply.mtime_ns == (uint64_t)st.st_mtim.tv_nsec);
    assert(reply.ctime_ns == (uint64_t)st.st_ctim.tv_nsec);
#endif
    m.mask = 0x80000002;
    request(m, 0, 0);
    assert(reply.mask == 2);
    assert(exchange(encode(m), 159, 0) == 11 && reply.ecode == 22);
}

static void directory(int root)
{
    struct p9_msg m = {.type=P9_TREADDIR, .count=UINT32_MAX};
    request(m, 9, 0);
    request((struct p9_msg){.type=P9_TWALK, .newfid=2}, 0, 1);
    request((struct p9_msg){.type=P9_TLOPEN, .fid=2}, 0, 0);
    request((struct p9_msg){.type=P9_TLOPEN}, 0, 0);
    request((struct p9_msg){.type=P9_TREAD}, 21, 0);
    request(m, 0, 0);
    uint8_t page[245];
    assert(reply.count == sizeof(page) / 25 * 25);
    memcpy(page, reply.data, reply.count);
    m.count = 24;
    request(m, 0, 0);
    assert(!reply.count);
    m.count = 25;
    unsigned seen = 0;
    for (unsigned i = 0; i < 12; i++) {
        m.fid = i % 2 ? 2 : 0;
        m.offset = i;
        request(m, 0, 0);
        assert(reply.count == 25);
        if (i < 9) assert(!memcmp(page + 25*i, reply.data, 25));
        struct p9_cursor c = {reply.data, NULL, reply.count};
        struct p9_qid q;
        struct p9_string name;
        uint64_t next;
        uint8_t type;
        assert(p9_qid(&c, &q) && p9_u64(&c, &next) && next == i+1);
        assert(p9_u8(&c, &type) && p9_str(&c, &name) && !c.left && name.len == 1);
        char path[] = {(char)*name.data, 0};
        assert(*path >= 'a' && *path <= 'l');
        struct stat st;
        assert(!fstatat(root, path, &st, AT_SYMLINK_NOFOLLOW));
        assert(q.path == st.st_ino && !q.version);
        assert(type == (*path == 'a' ? 8 : 4) && q.type == (*path == 'a' ? 0 : 128));
        seen |= 1u << (*path - 'a');
    }
    assert(seen == 4095);
    m.offset = 12;
    request(m, 0, 0);
    assert(!reply.count);
    m.offset = UINT64_MAX;
    request(m, 0, 0);
    assert(!reply.count);
    struct statvfs v;
    assert(!p9_statfs(root, &v, &reply) && (v.f_flag & ST_RDONLY));
    request((struct p9_msg){.type=P9_TSTATFS}, 0, 0);
    assert(reply.fs_type == 0x01021997 && reply.bsize == v.f_frsize);
    assert(reply.blocks == v.f_blocks && reply.fsid == v.f_fsid && reply.namelen == v.f_namemax);
    assert(reply.files == v.f_files && reply.ffree <= v.f_files);
    assert(reply.bavail <= reply.bfree && reply.bfree <= reply.blocks);
}

static void remove_readonly(const uint8_t *data)
{
    struct p9_msg walk = {.type=P9_TWALK, .newfid=17, .nw=1, .names={NAME("a")}};
    struct p9_msg open_file = {.type=P9_TLOPEN, .fid=17};
    request(attach, 0, 1);
    request(walk, 0, 1);
    request(open_file, 0, 0);
    size_t n = encode((struct p9_msg){.type=P9_TCLUNK, .fid=17, .tag=42});
    in[4] = P9_TREMOVE;
    in[0] = n - 1;
    assert(exchange(n-1, 11, 0) == 11 && reply.ecode == 30);
    in[0] = n + 1;
    assert(exchange(n+1, 11, 0) == 11 && reply.ecode == 30);
    in[0] = n;
    assert(!exchange(n, 10, 0));
    assert(p9_find(&session.fids, 17));
    assert(exchange(n, 11, -1) == 11 && reply.type == P9_RLERROR && reply.ecode == 30);
    assert(!p9_find(&session.fids, 17));
    assert(exchange(n, 11, 0) == 11 && reply.type == P9_RLERROR && reply.ecode == 9);
    assert(p9_find(&session.fids, 0) && !p9_find(&session.fids, 17));
    struct p9_msg reuse = attach;
    reuse.fid = 17;
    request(reuse, 0, 1);
    n = encode((struct p9_msg){.type=P9_TCLUNK, .fid=17, .tag=42});
    assert(exchange(n, 11, -1) == 7 && reply.type == P9_RCLUNK);
    in[4] = P9_TREMOVE;
    assert(exchange(n, 11, 0) == 11 && reply.type == P9_RLERROR && reply.ecode == 9);

    // Walk from the surviving root and read the original file again.
    request(walk, 0, 1);
    request(open_file, 0, 0);
    request((struct p9_msg){.type=P9_TREAD, .fid=17, .count=245}, 0, 0);
    assert(reply.count == 245 && !memcmp(reply.data, data, 245));
    request((struct p9_msg){.type=P9_TREAD, .fid=17, .offset=245, .count=245}, 0, 0);
    assert(reply.count == 55 && !memcmp(reply.data, data+245, 55));
    request(version, 0, -2);
}

int main(void)
{
    int initial = descriptors();
    char tmp[] = "ops.XXXXXX";
    assert(mkdtemp(tmp) && !chdir(tmp) && !mkdir("root", 0700));
    int root = gh_fs_root_open(&session.fids.root, AT_FDCWD, "root");
    assert(root >= 0 && !symlinkat("..", root, "escape"));
    int fd = openat(root, "a", O_RDWR | O_CREAT | O_EXCL, 0600);
    uint8_t data[300];
    for (unsigned i = 0; i < sizeof(data); i++) data[i] = i;
    assert(fd >= 0 && write(fd, data, sizeof(data)) == sizeof(data));
    assert(!mkfifoat(root, "pipe", 0600));
    int outside = open("outside", O_CREAT | O_EXCL | O_RDWR, 0600);
    assert(outside >= 0 && !close(outside));
    assert(!linkat(AT_FDCWD, "outside", root, "other", 0));
    for (char path[] = "b"; *path <= 'l'; (*path)++) assert(!mkdirat(root, path, 0700));

    request(attach, 22, 0);
    struct p9_msg m = version;
    m.msize = 23;
    request(m, 22, 0);
    assert(!session.msize);
    m.msize = UINT32_MAX;
    request(m, 0, 0);
    assert(reply.msize == P9_MAX_FRAME && session.msize == P9_MAX_FRAME);
    m.version = (struct p9_string)NAME("9P2000");
    request(m, 0, 0);
    assert(!session.msize && reply.version.len == 7 && !memcmp(reply.version.data, "unknown", 7));
    request(version, 0, 0);
    assert(reply.msize == 256 && session.msize == 256);
    assert(reply.version.len == 8 && !memcmp(reply.version.data, "9P2000.L", 8));
    malformed();
    remove_readonly(data);
    request(attach, 0, 1);
    request((struct p9_msg){.type=P9_TFLUSH, .oldtag=42}, 0, 0);
    metadata(root, 0);
    m = (struct p9_msg){.type=P9_TWALK, .newfid=1, .nw=1, .names={NAME("escape")}};
    request(m, 40, 0);
    m.names[0] = (struct p9_string)NAME("../outside");
    request(m, 22, 0);
    m.names[0] = (struct p9_string)NAME("pipe");
    request(m, 13, 0);
    m.names[0] = (struct p9_string)NAME("other");
    request(m, 13, 0);
    m.names[0] = (struct p9_string)NAME("a");
    assert(exchange(encode(m), 21, 0) == 11 && reply.ecode == 22);
    request(m, 0, 1);
    assert(reply.nw == 1 && !reply.qids[0].type);
    metadata(fd, 1);
    struct p9_msg read = {.type=P9_TREAD, .fid=1, .count=UINT32_MAX, .offset=3};
    request(read, 9, 0);
    request((struct p9_msg){.type=P9_TLOPEN, .fid=1, .flags=1}, 30, 0);
    m = (struct p9_msg){.type=P9_TLOPEN, .fid=1};
    assert(exchange(encode(m), 23, 0) == 11 && reply.ecode == 22);
    request(m, 0, 0);
    request(read, 0, 0);
    assert(reply.count == 245 && !memcmp(reply.data, data+3, 245));
    assert(exchange(encode(read), 18, 0) == 18 && reply.count == 7);
    read.count = 2;
    request(read, 0, 0);
    assert(reply.count == 2 && !memcmp(reply.data, data+3, 2));
    read.offset = 299;
    request(read, 0, 0);
    assert(reply.count == 1 && *reply.data == data[299]);
    read.offset++;
    request(read, 0, 0);
    assert(!reply.count);
    read.offset = UINT64_MAX;
    request(read, 22, 0);
    request((struct p9_msg){.type=P9_TREADDIR, .fid=1}, 20, 0);
    directory(root);
    request((struct p9_msg){.type=P9_TCLUNK, .fid=1}, 0, -1);
    request(read, 9, 0);
    assert(exchange(encode(version), 20, 0) == 11 && reply.ecode == 22);
    request(version, 0, -2);
    request((struct p9_msg){.type=P9_TSTATFS}, 9, 0);
    p9_fids_reset(&session.fids);
    for (char path[] = "b"; *path <= 'l'; (*path)++) assert(!unlinkat(root, path, AT_REMOVEDIR));
    assert(!unlinkat(root, "escape", 0) && !unlinkat(root, "pipe", 0));
    assert(!unlinkat(root, "other", 0) && !unlinkat(root, "a", 0));
    assert(!unlink("outside"));
    assert(!close(fd) && !close(root) && !rmdir("root") && !chdir("..") && !rmdir(tmp));
    assert(descriptors() == initial);
}
