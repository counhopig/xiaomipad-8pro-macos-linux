// SPDX-License-Identifier: BSD-2-Clause-Patent
// Link the real Rust binding to simulated IOKit endpoints.
#include <sys/mman.h>
#include <fcntl.h>
#include <errno.h>
static int unmaps;
static int track_unmap(void *addr, size_t len);
#define munmap track_unmap
#include <pthread.h>
static int spawn(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
#define pthread_create spawn
#include <signal.h>
static int notify_waiter(pthread_t, int);
#define pthread_kill notify_waiter
#include <unistd.h>
static ssize_t disk_pread(int, void *, size_t, off_t);
#define pread disk_pread
#define main launch
#include "../gunyah/linux.c"
#undef main
#undef pread
#undef pthread_kill
#undef pthread_create
#undef munmap
#include <assert.h>
#include <stdatomic.h>
#include <stdlib.h>

int gh_ring(uint32_t, uint32_t);
uint32_t mach_task_self_ = 71;
static const char *mode;
static int opens, releases, closes, creates, starts, runs, rings;
static atomic_int stops;
static uint8_t *mapping;
#define IS(name) (!strcmp(mode, name))

static int read_calls;
static ssize_t disk_pread(int fd, void *dst, size_t bytes, off_t offset)
{
    if (IS("blk-eio")) {
        errno = EIO;
        return -1;
    }
    if (IS("blk-eintr") || IS("blk-partial")) {
        size_t done = read_calls && IS("blk-partial") ? 128 : 0;
        assert(fd == disk && offset == (off_t)(512 + done) && bytes == 512 - done);
        if (++read_calls == 1) {
            if (IS("blk-eintr")) {
                errno = EINTR;
                return -1;
            }
            bytes = 128;
        }
    }
    return pread(fd, dst, bytes, offset);
}

static int notify_waiter(pthread_t waiter, int sig)
{
    if (IS("late-term") || IS("late-int") || IS("late-full")) {
        assert(sig == SIGUSR1 && runs == 4 && !atomic_load(&stops));
        assert(!kill(getpid(), IS("late-int") ? SIGINT : SIGTERM));
        while (!atomic_load(&stops)) sched_yield();
    }
    return pthread_kill(waiter, sig);
}

static int track_unmap(void *addr, size_t len)
{
    if (addr == mapping && len == ram) ++unmaps;
    return munmap(addr, len);
}

static int spawn(pthread_t *t, const pthread_attr_t *attr, void *(*func)(void *), void *arg)
{
    if (func == receive && IS("hvc-spawn")) return EAGAIN;
    return pthread_create(t, attr, func, arg);
}

static pthread_t sender;
static void *signal_console(void *unused)
{
    (void)unused;
    usleep(100000);
    assert(!atomic_load(&stops));
    assert(!kill(getpid(), IS("pipe-int") ? SIGINT : SIGTERM));
    return NULL;
}

void *IOServiceMatching(const char *name)
{
    assert(!strcmp(name, SM8750_GUNYAH_SERVICE));
    return &opens;
}

uint32_t IOServiceGetMatchingService(uint32_t port, void *dict)
{
    assert(!port && dict == &opens);
    return IS("absent") ? 0 : 123;
}

int IOServiceOpen(uint32_t service, uint32_t task, uint32_t kind, uint32_t *connection)
{
    assert(service == 123 && task == mach_task_self_ && kind == kSm8750GunyahNamedClient);
    *connection = 44;
    ++opens;
    return IS("denied");
}

int IOObjectRelease(uint32_t service)
{
    assert(service == 123);
    ++releases;
    return 0;
}

int IOServiceClose(uint32_t connection)
{
    assert(connection == 44 && (!mapping || atomic_load(&stops) == 1));
    assert(unmaps == !!mapping);
    ++closes;
    return IS("close");
}

int IOConnectCallScalarMethod(uint32_t connection, uint32_t selector, const uint64_t *in, uint32_t count,
                              uint64_t *out, uint32_t *n)
{
    assert(connection == 44 && !out && !n);
    if (selector == kSm8750GunyahNamedStop) {
        assert(!in && !count);
        atomic_fetch_add(&stops, 1);
        return IS("stop");
    }
    assert(selector == kSm8750GunyahNamedCreate && count == 2 && in[0] == ram && !(in[1] % unit));
    ++creates;
    if (IS("collision")) return (int)0xe00002bc;
    mapping = mmap((void *)in[1], ram, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED_NOREPLACE, -1, 0);
    assert(mapping == (void *)in[1]);
    return 0;
}

static void dump(const char *name, const uint8_t *p)
{
    FILE *f = fopen(name, "wb");
    assert(f && fwrite(p, 1, unit, f) == unit && !fclose(f));
}

int IOConnectCallMethod(uint32_t connection, uint32_t selector, const uint64_t *in, uint32_t count,
                        const uint8_t *p, size_t bytes, uint64_t *out, uint32_t *n, void *data, size_t *len)
{
    assert(connection == 44 && selector == kSm8750GunyahNamedStart && count == 2);
    assert(in[0] == unit && in[1] == unit && bytes == 2 * unit && !data && !len && *n == 1);
    assert(!memcmp(mapping + 56, "ARMd", 4) && !memcmp(mapping + initrd, "hello", 5));
    assert(!memcmp(p, "\x00\x00\xb1\xd2", 4) && !memcmp(p + 16, "\x04\x00\xb0\xd2\x80\x00\x1f\xd6", 8));
    if (IS("off") || IS("hvc-tx") || IS("blk-read") || IS("blk-both")) {
        dump("rm.dtb", p + unit);
        dump("linux.dtb", mapping + dt);
    }
    ++starts;
    *out = IS("cpus") ? 2 : 1;
    return IS("start");
}

static int feed[2];
static atomic_int bells;

static void reg_write(unsigned at, unsigned value)
{
    struct Sm8750GunyahEvent e = {kSm8750GunyahEventWrite, GUEST_VIRTIO + at, 4, value};
    assert(access_console(&e) && !e.value);
}

static void setup_queue(unsigned index)
{
    uint32_t base = (uint32_t)GUEST_RAM + 4096;
    reg_write(0x30, index);
    reg_write(0x38, 2);
    reg_write(0x80, base);
    reg_write(0x90, base + 64);
    reg_write(0xa0, base + 128);
    reg_write(0x44, 1);
    reg_write(0x24, 1);
    reg_write(0x20, 1);
    reg_write(0x70, 11);
    assert(!(console.status & VIRTIO_FEATURES_OK));
    reg_write(0x20, 3);
    reg_write(0x70, 15);
    assert(console.status == 15);
}

static int console_event(struct Sm8750GunyahEvent *e)
{
    uint8_t *p = mapping + 4096;
    int rx = IS("hvc-rx") || IS("hvc-rx-error");
    switch (++runs) {
    case 1:
        *e = (struct Sm8750GunyahEvent){IS("hvc-invalid") ? 99 : kSm8750GunyahEventRead,
                                      GUEST_VIRTIO + 8, IS("hvc-width") ? 2 : 4, 0};
        return 0;
    case 2:
        assert(e->value == VIRTIO_CONSOLE);
        if (IS("hvc-cancel")) {
            assert(write(feed[1], "X", 1) == 1);
            for (;;) {
                pthread_mutex_lock(&lock);
                int buffered = end > pos;
                pthread_mutex_unlock(&lock);
                if (buffered) break;
                sched_yield();
            }
            assert(!kill(getpid(), SIGINT));
        }
        if (IS("hvc-input-error") || IS("hvc-cancel")) {
            while (!atomic_load(&stops)) sched_yield();
            return 1;
        }
        memcpy(p, (uint64_t[]){IS("hvc-bounds") ? GUEST_RAM + ram - 1 : GUEST_RAM + 4352}, 8);
        memcpy(p + 8, (uint32_t[]){IS("hvc-empty") ? 0 : 2}, 4);
        p[12] = (rx || IS("hvc-direction")) ? 2 : 0;
        p[66] = 1;
        setup_queue(!rx);
        if (rx) {
            assert(write(feed[1], "ABCD", 4) == 4);
            while (!atomic_load(&bells)) sched_yield();
            if (IS("hvc-rx-error")) {
                while (!atomic_load(&stops)) sched_yield();
                return 1;
            }
            assert(!memcmp(p + 256, "AB", 2) && p[130] == 1 && p[136] == 2);
            reg_write(VIRTIO_INTERRUPT_ACK, 1);
            p[66] = 2;
        } else {
            memcpy(p + 256, "TX", 2);
            if (IS("hvc-pipe")) assert(!pthread_create(&sender, NULL, signal_console, NULL));
        }
        *e = (struct Sm8750GunyahEvent){kSm8750GunyahEventWrite, GUEST_VIRTIO + VIRTIO_NOTIFY, 4, !rx};
        return 0;
    case 3:
        assert(!e->value);
        if (rx) {
            assert(!memcmp(p + 256, "CD", 2) && p[130] == 2 && p[144] == 2);
            assert(atomic_load(&bells) == 2);
        } else if (IS("hvc-tx")) {
            assert(p[130] == 1 && !p[136] && console.pending == VIRTIO_INT_USED);
        } else {
            assert(!p[130] && console.pending == VIRTIO_INT_CONFIG && console.status & VIRTIO_NEEDS_RESET);
        }
        reg_write(0x70, 0);
        assert(!console.pending && !console.status && !console.queue[!rx].ready);
        *e = (struct Sm8750GunyahEvent){kSm8750GunyahEventExit, 0, 0, kSm8750GunyahExitOff};
        return 0;
    default: abort();
    }
}

static void disk_write(unsigned offset, uint32_t value)
{
    struct Sm8750GunyahEvent e = {kSm8750GunyahEventWrite, BLOCK_BASE + offset, 4, value};
    assert(access_block(&e) && !e.value);
}

static int disk_event(struct Sm8750GunyahEvent *e)
{
    const uint32_t base = GUEST_RAM + 4096;
    uint8_t *p = mapping + 4096;
    int id = IS("blk-id"), out = IS("blk-out");
    int retry = IS("blk-eintr") || IS("blk-partial");
    int success = IS("blk-read") || IS("blk-both") || retry;
    int error = IS("blk-range") || IS("blk-wrap") || IS("blk-cross") || IS("blk-unaligned") ||
                IS("blk-short") || IS("blk-eio");
    switch (++runs) {
    case 1:
        if (IS("blk-term") || IS("blk-int")) {
            assert(!kill(getpid(), IS("blk-term") ? SIGTERM : SIGINT));
            while (!atomic_load(&stops)) sched_yield();
            return 1;
        }
        assert((fcntl(disk, F_GETFL) & (O_NONBLOCK | O_ACCMODE)) == (O_NONBLOCK | O_RDONLY));
        assert(lseek(disk, 17, SEEK_SET) == 17);
        *e = (struct Sm8750GunyahEvent){kSm8750GunyahEventRead, BLOCK_BASE + 8, 4, 0};
        return 0;
    case 2:
        assert(e->value == 2 && virtio_read(&block, 4, 4) == 2);
        assert(virtio_read(&block, 0x10, 4) == 32);
        assert(virtio_read(&block, 0x100, 4) == 2 && !virtio_read(&block, 0x104, 4));
        disk_write(0x20, 32);
        disk_write(0x24, 1);
        disk_write(0x20, 3);
        disk_write(0x38, 4);
        disk_write(0x80, base);
        disk_write(0x90, base + 64);
        disk_write(0xa0, base + 128);
        disk_write(0x44, 1);
        disk_write(0x70, 15);
        assert(block.status == 15);
        // Header, two non-contiguous data buffers, status.
        struct desc { uint64_t at; uint32_t len; uint16_t flags, next; };
        struct desc chain[] = {
            {base + 256, 16, 1, 1}, {base + 512, id ? 8 : 128, out ? 1 : 3, 2},
            {base + 1024, id ? 12 : 384, out ? 1 : 3, 3}, {base + 300, 1, 2, 0}
        };
        if (IS("blk-bounds")) chain[2].at = GUEST_RAM + ram - 1;
        if (IS("blk-gpa")) chain[0].at = UINT64_MAX;
        if (IS("blk-loop")) chain[2].next = 1;
        if (IS("blk-status")) chain[3].flags = 0;
        if (IS("blk-direction")) chain[2].flags = 1;
        if (IS("blk-header")) chain[0].len = 15;
        if (IS("blk-large")) chain[2].len = 1 << 20;
        if (IS("blk-unaligned")) --chain[2].len;
        if (IS("blk-cross")) chain[2].len += 512;
        if (IS("blk-short")) assert(!truncate("short.img", 700));
        memcpy(p, chain, sizeof chain);
        p[66] = 1;
        p[256] = id ? 8 : out ? 1 : 0;
        uint64_t sector = IS("blk-wrap") ? UINT64_MAX : IS("blk-range") ? 2 : 1;
        memcpy(p + 264, &sector, 8);
        p[300] = 0xff;
        memset(p + 512, 0xcc, 1536);
        *e = (struct Sm8750GunyahEvent){kSm8750GunyahEventWrite, BLOCK_BASE + VIRTIO_NOTIFY, 4, 0};
        return 0;
    case 3:
        assert(!e->value && rings == 1 && lseek(disk, 0, SEEK_CUR) == 17);
        if (success || id || error || out) {
            assert(block.pending == VIRTIO_INT_USED && load(p + 130, 2) == 1);
            assert(load(p + 136, 4) == (error || out ? 1 : id ? 21 : 513));
            assert(p[300] == (error ? 1 : out ? 2 : 0));
        } else {
            assert(block.pending == VIRTIO_INT_CONFIG && block.status & VIRTIO_NEEDS_RESET);
            assert(p[300] == 0xff && !load(p + 130, 2));
        }
        uint8_t expected[1536];
        memset(expected, 0xcc, sizeof expected);
        if (success) {
            if (retry) assert(read_calls == 2);
            for (unsigned i = 0; i < 512; ++i) expected[i < 128 ? i : i + 384] = (uint8_t)i;
        } else if (id) {
            const char serial[20] = "piano-gh-linux";
            memcpy(expected, serial, 8);
            memcpy(expected + 512, serial + 8, 12);
        }
        assert(!memcmp(p + 512, expected, sizeof expected));
        disk_write(0x70, 0);
        assert(!block.pending && !block.status && !block.queue[0].ready);
        *e = (struct Sm8750GunyahEvent){kSm8750GunyahEventExit, 0, 0, kSm8750GunyahExitOff};
        return 0;
    default: abort();
    }
}

int IOConnectTrap2(uint32_t connection, uint32_t index, uintptr_t first, uintptr_t second)
{
    assert(connection == 44);
    if (index == kSm8750GunyahTrapRing) {
        if (disk >= 0) {
            assert(first == 11 && !second);
            ++rings;
            return 0;
        }
        if (hvc) {
            assert(first == 10 && !second);
            atomic_fetch_add(&bells, 1);
            return IS("hvc-ring") || IS("hvc-rx-error");
        }
        assert(first == UINT32_MAX && !second);
        ++rings;
        return 0;
    }
    assert(index == kSm8750GunyahTrapRun && !first && second);
    struct Sm8750GunyahEvent *e = (void *)second;
    if (disk >= 0) return disk_event(e);
    if (hvc) return console_event(e);
    switch (++runs) {
    case 1:
        assert(!e->value);
        assert(!gh_ring(connection, UINT32_MAX));
        if (IS("signal") || IS("interrupt")) {
            assert(!kill(getpid(), IS("signal") ? SIGTERM : SIGINT));
            while (!atomic_load(&stops)) sched_yield();
            *e = (struct Sm8750GunyahEvent){kSm8750GunyahEventExit, 0, 0, kSm8750GunyahExitFailed};
            return 0;
        }
        *e = (struct Sm8750GunyahEvent){kSm8750GunyahEventRead, GUEST_UART + 20, 4, 0};
        return IS("trap");
    case 2:
        assert(e->value == 0x60);
        e->event = kSm8750GunyahEventNone;
        e->value = 0x20;
        break;
    case 3:
        assert(e->value == 0x20);
        if (IS("pipe-int") || IS("pipe-term")) assert(!pthread_create(&sender, NULL, signal_console, NULL));
        *e = (struct Sm8750GunyahEvent){kSm8750GunyahEventWrite, IS("mmio") ? 0 : GUEST_UART, 4, 'Q'};
        break;
    case 4:
        assert(!e->value);
        *e = (struct Sm8750GunyahEvent){IS("unknown") ? 99 : kSm8750GunyahEventExit, 0, 0,
              IS("reset") ? kSm8750GunyahExitReset : kSm8750GunyahExitOff};
        break;
    default: abort();
    }
    return 0;
}

static int checked_launch(int argc, char **argv, int blocked)
{
    int saved = dup(STDERR_FILENO), diag[2];
    assert(saved >= 0 && !pipe(diag));
    // Exercise full and readerless stderr without masking teardown failures.
    if (IS("interrupt")) close(diag[0]);
    int full = IS("signal") || IS("late-full");
    if (full) {
        int flags = fcntl(diag[1], F_GETFL);
        assert(flags >= 0 && !fcntl(diag[1], F_SETFL, flags | O_NONBLOCK));
        while (write(diag[1], "x", 1) == 1) {}
        assert(errno == EAGAIN && !fcntl(diag[1], F_SETFL, flags));
    }
    assert(dup2(blocked ? STDOUT_FILENO : diag[1], STDERR_FILENO) == STDERR_FILENO);
    int rc = launch(argc, argv);
    assert(dup2(saved, STDERR_FILENO) == STDERR_FILENO);
    close(saved);
    assert(!(fcntl(diag[1], F_GETFL) & O_NONBLOCK));
    close(diag[1]);
    if (IS("interrupt")) return rc;
    char line[256] = {0};
    ssize_t n = read(diag[0], line, sizeof line - 1);
    close(diag[0]);
    if (!strncmp(mode, "late-", 5)) {
        assert(rc == 1 && atomic_load(&stops) == 1 && unmaps == 1 && closes == 1);
        if (!full) assert(!strcmp(line, IS("late-int") ? "gh-linux: termination signal (0x2)\n" :
                                                       "gh-linux: termination signal (0xf)\n"));
    }
    if (full) assert(n > 0 && line[0] == 'x');
    else if (!rc || blocked) assert(n == 0);
    else {
        assert(n > 0 && strstr(line, "gh-linux: ") == line);
        if (IS("bad") && !strcmp(argv[1], "missing")) assert(strstr(line, "open Image (0x2)"));
        if (IS("bad") && !strcmp(argv[2], "missing")) assert(strstr(line, "open initramfs (0x2)"));
        if (IS("bad") && !strcmp(argv[2], "initrd") && !strcmp(argv[1], "Image"))
            assert(strstr(line, "Image header or initramfs size (0x16)"));
        if (IS("absent")) assert(strstr(line, "Open") && strstr(line, "0xffffffff"));
        if (IS("denied")) assert(strstr(line, "Open") && strstr(line, "0x1"));
        if (IS("collision")) assert(strstr(line, "Create (0xe00002bc)"));
        if (IS("start")) assert(strstr(line, "Start (0x1)"));
        if (IS("cpus")) assert(strstr(line, "Start CPUs (0x2)"));
        if (IS("trap")) assert(strstr(line, "Run (0x1)"));
        if (IS("reset")) assert(strstr(line, "RM exit (0x2)"));
        if (IS("hvc-ring")) assert(strstr(line, "Ring (0x1)"));
        if (IS("stop")) assert(strstr(line, "Stop (0x1)"));
        if (IS("close")) assert(strstr(line, "Close (0x1)"));
    }
    return rc;
}

int main(int argc, char **argv)
{
    assert(argc == 4 || argc == 5);
    mode = argv[3];
    uint64_t cpus;
    assert(gh_start(44, parcel, unit, &cpus) && gh_start(44, parcel, (64u << 20) + 1, &cpus));
    int blocked = IS("hvc-pipe") || IS("pipe-int") || IS("pipe-term");
    int ends[2];
    if (blocked) {
        assert(!pipe(ends));
        int flags = fcntl(ends[1], F_GETFL);
        assert(flags >= 0 && !fcntl(ends[1], F_SETFL, flags | O_NONBLOCK));
        while (write(ends[1], "x", 1) == 1) {}
        assert(errno == EAGAIN && !fcntl(ends[1], F_SETFL, flags));
        assert(dup2(ends[1], STDOUT_FILENO) == STDOUT_FILENO);
    }
    if (!strncmp(mode, "blk-", 4)) {
        assert(argc == 5);
        char *args[] = {argv[0], argv[1], argv[2], "--disk", argv[4], "--console", NULL};
        int bad = IS("blk-bad");
        int cancelled = IS("blk-term") || IS("blk-int");
        assert(checked_launch(IS("blk-both") ? 6 : 5, args, 0) == (bad || cancelled));
        assert(opens == !bad && creates == !bad && starts == !bad);
        assert(closes == !bad && unmaps == !bad && atomic_load(&stops) == !bad);
        if (!bad) assert(runs == (cancelled ? 1 : 3) && fcntl(disk, F_GETFD) == -1 && errno == EBADF);
        return 0;
    }
    if (!strncmp(mode, "hvc-", 4)) {
        assert(!pipe(feed));
        int fd = IS("hvc-input-error") ? open(".", O_RDONLY) : feed[0];
        assert(dup2(fd, STDIN_FILENO) == STDIN_FILENO);
        if (IS("hvc-tx")) close(feed[1]);
        argv[3] = "--console";
        int ok = IS("hvc-tx") || IS("hvc-rx") || IS("hvc-bounds") || IS("hvc-empty") || IS("hvc-direction");
        assert(checked_launch(4, argv, blocked) == !ok);
        assert(!(fcntl(fd, F_GETFL) & O_NONBLOCK));
        assert(starts == 1 && closes == 1 && unmaps == 1 && atomic_load(&stops) == 1);
        if (IS("hvc-spawn")) assert(!runs);
        if (IS("hvc-pipe")) assert(!pthread_join(sender, NULL) && runs == 2);
        if (IS("hvc-ring")) assert(atomic_load(&bells) == 1 && runs == 2);
        return 0;
    }
    assert(checked_launch(3, argv, blocked) == !IS("off"));
    if (blocked) {
        assert(runs == 3 && !pthread_join(sender, NULL));
        assert(!(fcntl(ends[1], F_GETFL) & O_NONBLOCK));
        close(ends[0]);
        close(ends[1]);
    }
    assert(unmaps == !!mapping);
    if (IS("fifo") || IS("bad")) assert(!opens && !creates && !starts);
    assert(opens == (!IS("absent") && !IS("fifo") && !IS("bad")) && releases == opens && closes == (opens && !IS("denied")));
    assert(creates == closes && atomic_load(&stops) == (creates && !IS("collision")));
    assert(starts == (atomic_load(&stops)));
    assert(rings == (starts && !IS("start") && !IS("cpus")));
    if (mapping) {
        void *p = mmap(mapping, ram, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_FIXED_NOREPLACE, -1, 0);
        assert(p == mapping && !munmap(p, ram));
    }
    return 0;
}
