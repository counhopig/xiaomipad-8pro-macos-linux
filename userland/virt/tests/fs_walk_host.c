// SPDX-License-Identifier: BSD-2-Clause-Patent
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

// Change a component deterministically between fstatat and openat.
static const char *swap_name;
static unsigned opens;
static int cross_device;

static int checked_fstatat(int parent, const char *name, struct stat *st, int flags)
{
    int result = fstatat(parent, name, st, flags);
    if (!result && cross_device)
        st->st_dev++;
    return result;
}

static int checked_openat(int parent, const char *name, int flags)
{
    assert((flags & O_ACCMODE) == O_RDONLY);
    assert(flags & O_CLOEXEC);
    opens++;
    if (swap_name && !strcmp(name, "data")) {
        if (!strcmp(swap_name, "link"))
            assert(renameat(parent, name, parent, "original") == 0);
        assert(renameat(parent, swap_name, parent, name) == 0);
        swap_name = NULL;
    }
    return openat(parent, name, flags);
}

#define fstatat checked_fstatat
#define openat checked_openat
#include "../gunyah/fs_walk.h"
#undef openat
#undef fstatat

#define NAME(s) {s, sizeof(s) - 1}
static const struct gh_fs_name path[] = {NAME("a"), NAME("b"), NAME("data")};
static const char contents[] = "abc\0def\xff";

static void create_file(const char *name, const char *data, size_t size)
{
    int fd = open(name, O_CREAT | O_EXCL | O_WRONLY, 0600);
    assert(fd >= 0);
    assert(write(fd, data, size) == (ssize_t)size);
    assert(close(fd) == 0);
}

static void rejected(const struct gh_fs_root *root, const struct gh_fs_name *names,
                     size_t count, int error)
{
    assert(gh_fs_walk(root, names, count) == -1);
    assert(errno == error);
}

static void read_file(const struct gh_fs_root *root)
{
    int fd = gh_fs_walk(root, path, 3);
    assert(fd >= 0);
    struct stat st;
    assert(fstat(fd, &st) == 0 && S_ISREG(st.st_mode));
    assert(st.st_size == sizeof(contents));
    assert((fcntl(fd, F_GETFL) & O_ACCMODE) == O_RDONLY);
    assert(fcntl(fd, F_GETFD) & FD_CLOEXEC);
    char buf[32];
    assert(gh_fs_pread(fd, buf, sizeof(buf), sizeof(buf), 0) == sizeof(contents));
    assert(!memcmp(buf, contents, sizeof(contents)));
    assert(gh_fs_pread(fd, buf, sizeof(buf), 4, 2) == 4);
    assert(!memcmp(buf, contents + 2, 4));
    assert(gh_fs_pread(fd, buf, sizeof(buf), 1, sizeof(contents)) == 0);
    assert(gh_fs_pread(fd, buf, 0, 0, 0) == 0);
    assert(gh_fs_pread(fd, buf, 2, 3, 0) == -1 && errno == EINVAL);
    assert(gh_fs_pread(fd, buf, sizeof(buf), 1, UINT64_MAX) == -1 && errno == EINVAL);
    assert(gh_fs_pread(fd, buf, sizeof(buf), 2, INT64_MAX) == -1 && errno == EINVAL);
    assert(lseek(fd, 0, SEEK_CUR) == 0);
    assert(close(fd) == 0);
}

static void invalid_names(const struct gh_fs_root *root)
{
    const struct gh_fs_name invalid[] = {
        NAME(""), NAME("."), NAME(".."), NAME("/sentinel"), NAME("a/b"),
        NAME("a\0b"), NAME("../sentinel"), NAME("a/"), NAME("b\\../x")
    };
    rejected(root, NULL, 0, EINVAL);
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); i++)
        rejected(root, &invalid[i], 1, EINVAL);
    const struct gh_fs_name escape[] = {NAME(".."), NAME("sentinel")};
    rejected(root, escape, 2, EINVAL);
    const struct gh_fs_name big = {"x", NAME_MAX + 1};
    rejected(root, &big, 1, ENAMETOOLONG);
    const struct gh_fs_name link[] = {NAME("jump"), NAME("sentinel")};
    rejected(root, link, 2, ELOOP);
    const struct gh_fs_name leaf[] = {NAME("a"), NAME("leaf")};
    rejected(root, leaf, 2, ELOOP);
    const struct gh_fs_name hard[] = {NAME("hard")};
    rejected(root, hard, 1, EACCES);
    const struct gh_fs_name fifo[] = {NAME("pipe")};
    const struct gh_fs_name socket_name[] = {NAME("sock")};
    unsigned before = opens;
    alarm(3);
    rejected(root, fifo, 1, EACCES);
    alarm(0);
    rejected(root, socket_name, 1, EACCES);
    assert(opens == before);
    const struct gh_fs_name file_parent[] = {NAME("a"), NAME("b"), NAME("data"), NAME("x")};
    rejected(root, file_parent, 4, ENOTDIR);
}

static void replacements(const struct gh_fs_root *root)
{
    assert(rename("root/a/b", "away") == 0);
    rejected(root, path, 3, ENOENT);
    assert(symlink("../../away", "root/a/b") == 0);
    rejected(root, path, 3, ELOOP);
    assert(unlink("root/a/b") == 0);
    assert(rename("away", "root/a/b") == 0);

    // A symlink to the exact original inode defeats identity-only checks.
    assert(symlink("original", "root/a/b/link") == 0);
    swap_name = "link";
    rejected(root, path, 3, ELOOP);
    assert(!swap_name);
    assert(rename("root/a/b/original", "root/a/b/data") == 0);
    create_file("root/a/b/new", "different", 9);
    swap_name = "new";
    rejected(root, path, 3, ESTALE);
    assert(!swap_name);
    assert(mkfifo("root/a/b/fifo", 0600) == 0);
    swap_name = "fifo";
    alarm(3);
    rejected(root, path, 3, EACCES);
    alarm(0);
    assert(!swap_name);
    assert(unlink("root/a/b/data") == 0);
    create_file("root/a/b/data", contents, sizeof(contents));
}

static int open_count(void)
{
    int n = 0;
    for (int fd = 0; fd < 256; fd++)
        if (fcntl(fd, F_GETFD) >= 0)
            n++;
    return n;
}

int main(void)
{
    char temp[] = "fs-walk-XXXXXX";
    int cwd = open(".", O_RDONLY | O_DIRECTORY);
    assert(cwd >= 0 && mkdtemp(temp) && chdir(temp) == 0);
    int baseline = open_count();
    assert(mkdir("root", 0700) == 0 && mkdir("root/a", 0700) == 0);
    assert(mkdir("root/a/b", 0700) == 0);
    create_file("root/a/b/data", contents, sizeof(contents));
    create_file("sentinel", "outside", 7);
    assert(symlink("root", "alias") == 0);
    assert(symlink("..", "root/jump") == 0);
    assert(symlink("../../sentinel", "root/a/leaf") == 0);
    assert(link("sentinel", "root/hard") == 0);
    assert(mkfifo("root/pipe", 0600) == 0);
    int sock = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un addr = {.sun_family = AF_UNIX, .sun_path = "root/sock"};
    assert(sock >= 0 && bind(sock, (struct sockaddr *)&addr, sizeof(addr)) == 0);
    assert(close(sock) == 0);

    struct gh_fs_root root;
    assert(gh_fs_root_open(&root, AT_FDCWD, "alias") == -1);
    assert(gh_fs_root_open(&root, AT_FDCWD, "sentinel") == -1);
    assert(gh_fs_root_open(&root, AT_FDCWD, "root/a") == -1);
    assert(gh_fs_root_open(&root, AT_FDCWD, "root") >= 0);
    struct stat st;
    assert(stat("root", &st) == 0 && st.st_dev == root.dev && st.st_ino == root.ino);
    assert(fcntl(root.fd, F_GETFD) & FD_CLOEXEC);
    int dir = gh_fs_walk(&root, path, 2);
    assert(dir >= 0 && fstat(dir, &st) == 0 && S_ISDIR(st.st_mode));
    char buf[8];
    assert(gh_fs_pread(dir, buf, sizeof(buf), 1, 0) == -1 && errno == EACCES);
    assert(close(dir) == 0);
    struct gh_fs_root stale = root;
    stale.ino++;
    rejected(&stale, path, 3, ESTALE);
    cross_device = 1;
    rejected(&root, path, 3, EXDEV);
    cross_device = 0;
    st.st_mode = S_IFCHR;
    assert(gh_fs_allowed(&st, st.st_dev) == -1);
    st.st_mode = S_IFBLK;
    assert(gh_fs_allowed(&st, st.st_dev) == -1);

    invalid_names(&root);
    replacements(&root);
    assert(rename("root", "pinned") == 0);
    const struct gh_fs_name missing[] = {NAME("a"), NAME("b"), NAME("missing")};
    const struct gh_fs_name bad[] = {NAME("a"), NAME("b"), NAME("..")};
    for (int i = 0; i < 256; i++) {
        read_file(&root);
        rejected(&root, missing, 3, ENOENT);
        rejected(&root, bad, 3, EINVAL);
        assert(open_count() == baseline + 1);
    }
    assert(close(root.fd) == 0 && open_count() == baseline);
    int fd = open("sentinel", O_RDONLY);
    assert(fd >= 0 && read(fd, buf, sizeof(buf)) == 7 && !memcmp(buf, "outside", 7));
    assert(close(fd) == 0);
    const char *files[] = {"pinned/a/b/data", "pinned/a/leaf", "pinned/jump", "pinned/hard",
                           "pinned/pipe", "pinned/sock", "alias", "sentinel"};
    for (size_t i = 0; i < sizeof(files) / sizeof(*files); i++)
        assert(unlink(files[i]) == 0);
    assert(rmdir("pinned/a/b") == 0 && rmdir("pinned/a") == 0 && rmdir("pinned") == 0);
    assert(fchdir(cwd) == 0 && close(cwd) == 0 && rmdir(temp) == 0);
    return 0;
}
