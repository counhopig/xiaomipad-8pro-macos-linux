// SPDX-License-Identifier: BSD-2-Clause-Patent
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "../gunyah/p9_dev.h"
#include <assert.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>

#define NAME(s) {(const uint8_t *)(s), sizeof(s) - 1}
static struct p9_dev adapter;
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

enum { BASE = 4096, AVAIL = 160, USED = 192, A = 320, B = 384, X = 512, Y = 544, Z = 576 };
static _Alignas(8) uint8_t ram[Z + P9_MAX_FRAME];
static const struct region shared = {ram, BASE, sizeof ram};
static struct device *const dev = &adapter.dev;
static unsigned interrupts, seq;
static const struct p9_msg version = {
    .type=P9_TVERSION, .tag=UINT16_MAX, .msize=P9_MAX_FRAME, .version=NAME("9P2000.L")
};

static void interrupt(struct device *d)
{
    assert(d == dev);
    ++interrupts;
}

static void start(void)
{
    memset(ram, 0, sizeof ram);
    seq = interrupts = 0;
    assert(virtio_read(dev, 8, 4) == 9 && virtio_read(dev, 0x10, 4) == 1);
    assert(virtio_read(dev, 0x34, 4) == 256);
    virtio_write(dev, 0x30, 1);
    assert(!virtio_read(dev, 0x34, 4));
    virtio_write(dev, 0x30, 0);
    virtio_write(dev, 0x20, 1);
    virtio_write(dev, 0x14, 1);
    assert(virtio_read(dev, 0x10, 4) == 3);
    virtio_write(dev, 0x24, 1);
    virtio_write(dev, 0x20, 3);
    virtio_write(dev, 0x38, 8);
    virtio_write(dev, 0x80, BASE);
    virtio_write(dev, 0x90, BASE + AVAIL);
    virtio_write(dev, 0xa0, BASE + USED);
    virtio_write(dev, 0x44, 1);
    virtio_write(dev, 0x70, 15);
    assert(virtio_read(dev, 0x70, 4) == 15);
}

static void desc(unsigned i, unsigned at, uint32_t len, uint16_t flags, uint16_t next)
{
    uint64_t addr = BASE + at;
    uint8_t *d = ram + 16*i;
    memcpy(d, &addr, 8);
    memcpy(d+8, &len, 4);
    memcpy(d+12, &flags, 2);
    memcpy(d+14, &next, 2);
}

static void prepare(struct p9_msg m, unsigned cap)
{
    uint8_t buf[128];
    bool write_request = m.type == P9_TWRITE;
    if (write_request) m.type = P9_TREAD;
    size_t n = p9_encode(buf, sizeof buf, P9_MAX_FRAME, &m);
    assert(n > 3 && cap > 6);
    if (write_request) {
        // The read-only codec omits Twrite. Append one byte to the Tread fields.
        assert(n == 23 && m.count == 1);
        buf[4] = P9_TWRITE;
        buf[n++] = 'x';
        buf[0] = n;
    }
    memcpy(ram+A, buf, 3);
    memcpy(ram+B, buf+3, n-3);
    memset(ram+X, 0xcd, sizeof ram-X);
    desc(5, A, 3, 1, 1);
    desc(1, B, n-3, 1, 2);
    desc(2, X, 2, 3, 3);
    desc(3, Y, 4, 3, 4);
    desc(4, Z, cap-6, 2, 0);
    ram[AVAIL+4+2*(seq%8)] = 5;
    ram[AVAIL+2] = seq+1;
}

static unsigned exchange(struct p9_msg m, unsigned cap, int error)
{
    static uint8_t out[P9_MAX_FRAME];
    prepare(m, cap);
    virtio_write(dev, VIRTIO_NOTIFY, 0);
    assert(virtio_read(dev, VIRTIO_INTERRUPT_STATUS, 4) == VIRTIO_INT_USED);
    virtio_write(dev, VIRTIO_INTERRUPT_ACK, VIRTIO_INT_USED);
    const uint8_t *entry = ram + USED + 4 + 8*(seq%8);
    ++seq;
    assert(interrupts == seq && load(ram+USED+2, 2) == seq && load(entry, 4) == 5);
    unsigned len = load(entry+4, 4);
    assert(len >= 7 && len <= cap);
    memcpy(out, ram+X, 2);
    memcpy(out+2, ram+Y, 4);
    memcpy(out+6, ram+Z, len-6);
    assert(ram[X+2] == 0xcd && ram[Y+4] == 0xcd && ram[Z+len-6] == 0xcd);
    reply = (struct p9_msg){0};
    assert(p9_decode(out, len, P9_MAX_FRAME, &reply) && reply.tag == m.tag);
    if (error) assert(reply.type == P9_RLERROR && reply.ecode == (unsigned)error);
    else assert(reply.type == m.type+1);
    return len;
}

static void malformed(void)
{
    for (int i = 0; i < 13; ++i) {
        start();
        prepare(version, 128);
        adapter.request[0] = 0xaa;
        switch (i) {
        case 0: desc(5, A, 0, 1, 1); break;
        case 1: desc(3, Y, 0, 3, 4); break;
        case 2: desc(5, A, 3, 3, 1); break;
        case 3: desc(3, Y, 4, 1, 4); break;
        case 4: desc(1, B, 18, 0, 0); break;
        case 5: desc(1, B, P9_MAX_FRAME, 1, 2); break;
        case 6: desc(4, Z, P9_MAX_FRAME, 2, 0); break;
        case 7: desc(4, Z, 4, 2, 0); break; // 10 bytes cannot hold Rlerror
        case 8: desc(1, sizeof ram-17, 18, 1, 2); break;
        case 9: desc(4, sizeof ram-1, 2, 2, 0); break;
        case 10: desc(1, B, 18, 1, 5); break;
        case 11: ram[A]++; break;
        case 12: // Valid frame split by an intervening IN descriptor.
            desc(5, A, 3, 1, 2);
            desc(2, X, 2, 3, 1);
            desc(1, B, 18, 1, 3);
            break;
        }
        virtio_write(dev, VIRTIO_NOTIFY, 0);
        assert(dev->status & VIRTIO_NEEDS_RESET);
        if (i != 7 && i != 11) assert(adapter.request[0] == 0xaa);
        assert(!adapter.session.msize && ram[X] == 0xcd && ram[Y] == 0xcd && ram[Z] == 0xcd);
        assert(dev->pending == VIRTIO_INT_CONFIG && interrupts == 1);
        prepare(version, 128);
        virtio_write(dev, VIRTIO_NOTIFY, 0);
        assert(!adapter.session.msize && !load(ram+USED+2, 2) && ram[X] == 0xcd);
        virtio_write(dev, 0x70, 0);
    }
}

// Keep the reader open. A blocking diagnostic must fail under the watchdog.
static void check_diagnostic(bool bad_ring, bool full)
{
    int pipefd[2], saved = dup(STDERR_FILENO);
    assert(saved >= 0 && !pipe(pipefd));
    int flags = fcntl(pipefd[1], F_GETFL);
    assert(flags >= 0 && !(flags & O_NONBLOCK));
    if (full) {
        char pad[4096] = {0};
        assert(!fcntl(pipefd[1], F_SETFL, flags | O_NONBLOCK));
        while (write(pipefd[1], pad, sizeof pad) > 0) {}
        while (write(pipefd[1], pad, 1) > 0) {}
        assert(errno == EAGAIN && !fcntl(pipefd[1], F_SETFL, flags));
    }
    start();
    prepare(version, 128);
    if (bad_ring) ram[AVAIL+4] = 8; // Head outside the queue.
    else ram[A]++; // Invalid frame length in a valid chain.
    assert(dup2(pipefd[1], STDERR_FILENO) == STDERR_FILENO);
    alarm(2);
    virtio_write(dev, VIRTIO_NOTIFY, 0);
    int after = fcntl(STDERR_FILENO, F_GETFL);
    assert(dup2(saved, STDERR_FILENO) == STDERR_FILENO);
    alarm(0);
    assert(after == flags && !close(saved) && !close(pipefd[1]));
    assert((dev->status & VIRTIO_NEEDS_RESET) && dev->pending == VIRTIO_INT_CONFIG);
    assert(interrupts == 1 && !load(ram+USED+2, 2));
    if (!full) {
        char line[192] = {0};
        assert(read(pipefd[0], line, sizeof line - 1) > 0);
        assert(strstr(line, bad_ring ? "descriptor index" : "invalid chain or frame"));
    }
    assert(!close(pipefd[0]));
    virtio_write(dev, 0x70, 0);
}

int main(void)
{
    char dir[] = "share.XXXXXX";
    assert(mkdtemp(dir));
    int before = descriptors();
    struct gh_fs_root root;
    assert(gh_fs_root_open(&root, AT_FDCWD, dir) >= 0);
    int fd = openat(root.fd, "file", O_CREAT | O_EXCL | O_WRONLY, 0600);
    assert(fd >= 0 && write(fd, "abcdef", 6) == 6 && !close(fd));
    char tag[] = "0123456789abcdef0123456789abcdef";
    assert(p9_dev_init(&adapter, root, "", &shared, interrupt));
    assert(p9_dev_init(&adapter, root, "x\xff", &shared, interrupt));
    assert(p9_dev_init(&adapter, root, "0123456789abcdef0123456789abcdefx", &shared, interrupt));
    assert(!p9_dev_init(&adapter, root, tag, &shared, interrupt));
    tag[0] = '!';
    assert(virtio_read(dev, 0x100, 2) == 32 && dev->config_bytes == 34);
    assert(virtio_read(dev, 0x102, 1) == '0' && virtio_read(dev, 0x121, 1) == 'f');
    assert(!p9_dev_close(&adapter) && descriptors() == before);
    assert(gh_fs_root_open(&root, AT_FDCWD, dir) >= 0);
    assert(!p9_dev_init(&adapter, root, "host", &shared, interrupt));
    check_diagnostic(true, true);
    check_diagnostic(false, true);
    check_diagnostic(true, false);
    check_diagnostic(false, false);
    malformed();
    for (int cycle = 0; cycle < 2; ++cycle) {
        assert(virtio_read(dev, 0x100, 2) == 4 && dev->config_bytes == 6);
        assert(virtio_read(dev, 0x102, 4) == 0x74736f68 && !virtio_read(dev, 0x105, 2));
        start();
        assert(exchange(version, P9_MAX_FRAME, 0) == 21 && reply.msize == P9_MAX_FRAME);
        assert(exchange(attach, 19, 22) == 11 && descriptors() == before+1);
        assert(exchange(attach, 20, 0) == 20 && reply.qid.type == 128);
        struct p9_msg walk = {.type=P9_TWALK, .newfid=1, .nw=1, .names={NAME("file")}};
        exchange(walk, 128, 0);
        assert(reply.nw == 1 && !reply.qids[0].type);
        exchange((struct p9_msg){.type=P9_TLOPEN, .fid=1}, 128, 0);
        struct p9_msg read = {.type=P9_TREAD, .fid=1, .offset=1, .count=6};
        assert(exchange(read, 14, 0) == 14 && reply.count == 3 && !memcmp(reply.data, "bcd", 3));
        assert(exchange(read, 128, 0) == 16 && !memcmp(reply.data, "bcdef", 5));
        exchange((struct p9_msg){.type=P9_TLOPEN}, 128, 0);
        exchange((struct p9_msg){.type=P9_TREADDIR, .count=512}, 128, 0);
        assert(reply.count == 28 && !memcmp(reply.data+24, "file", 4));
        exchange((struct p9_msg){.type=P9_TWRITE, .fid=1, .count=1, .tag=99}, 11, 30);
        assert(exchange((struct p9_msg){.type=P9_TCLUNK, .fid=1}, 11, 0) == 7);
        exchange(read, 11, 9);
        struct p9_msg second = attach;
        second.fid = 7;
        exchange(second, 128, 0);
        assert(descriptors() == before+3);
        if (cycle) break;
        virtio_write(dev, 0x70, 0);
        assert(!dev->status && !adapter.session.msize && descriptors() == before+1);
        for (unsigned i = 0; i < P9_MAX_FIDS; ++i) assert(!adapter.session.fids.slots[i].live);
        assert(fcntl(root.fd, F_GETFD) >= 0);
    }
    assert(!p9_dev_close(&adapter) && descriptors() == before);
    assert(fcntl(root.fd, F_GETFD) < 0 && errno == EBADF);
    assert(!chdir(dir) && !unlink("file") && !chdir("..") && !rmdir(dir));
    return 0;
}
