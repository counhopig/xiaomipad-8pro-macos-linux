// SPDX-License-Identifier: BSD-2-Clause-Patent
// Link the real Rust binding to simulated IOKit endpoints.
#include <sys/mman.h>
#include <fcntl.h>
#include <errno.h>
static int unmaps, probes;
static void *probe;
static size_t ram = 512u << 20;
static void *track_map(void *, size_t, int, int, int, off_t);
#define mmap track_map
static int track_unmap(void *addr, size_t len);
#define munmap track_unmap
#include <pthread.h>
static int spawn(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
static int join_thread(pthread_t, void **);
#define pthread_create spawn
#define pthread_join join_thread
#include <signal.h>
static int notify_waiter(pthread_t, int);
#define pthread_kill notify_waiter
#include <unistd.h>
static ssize_t disk_pread(int, void *, size_t, off_t);
static int large_calls, fail_write;
static ssize_t disk_pwrite(int, const void *, size_t, off_t);
static int disk_sync(int);
static int disk_open(const char *, int);
#define open disk_open
#define fsync disk_sync
#define pwrite disk_pwrite
#define pread disk_pread
#include <sys/socket.h>
static ssize_t test_send(int, const void *, size_t, int);
static ssize_t test_recv(int, void *, size_t, int);
#define send test_send
#define recv test_recv
#include <time.h>
#include <sys/random.h>
static int test_clock(clockid_t, struct timespec *);
static ssize_t test_random(void *, size_t, unsigned);
#define clock_gettime test_clock
#define getrandom test_random
#define main launch
#include "../gunyah/linux.c"
#undef main
#undef getrandom
#undef clock_gettime
#undef send
#undef recv
#undef pread
#undef pwrite
#undef fsync
#undef open
#undef pthread_kill
#undef pthread_create
#undef pthread_join
#undef munmap
#undef mmap
#include <assert.h>
#include <dirent.h>
#ifdef __APPLE__
#include <util.h>
#else
#include <pty.h>
#endif
#include <stdatomic.h>
#include <stdlib.h>

int gh_ring(uint32_t, uint32_t);
uint32_t mach_task_self_ = 71;
static const char *mode;
static int opens, releases, closes, creates, starts, runs, rings;
static atomic_int stops, steps[4];
static unsigned spawned, fail_cpu;
static int outstanding;
static uint8_t *mapping;
#define IS(name) (!strcmp(mode, name))

static int clocks, reads;
static int test_clock(clockid_t id, struct timespec *ts)
{
    assert(id == CLOCK_REALTIME);
    ++clocks;
    ts->tv_sec = IS("boot-negative") ? -1 : IS("boot-before") ? 1704067199 :
                 IS("boot-after") ? 4102444801LL : IS("chosen") ?
                 (clocks == 1 ? 1704067200 : 4102444800LL) : 1798711200;
    if (!IS("boot-clock")) return 0;
    errno = EIO;
    return -1;
}

static ssize_t test_random(void *p, size_t size, unsigned flags)
{
    int step = reads++ % 3;
    assert(!flags && size == (step == 2 ? 25 : 32));
    if (!step) {
        errno = EINTR;
        return -1;
    }
    if (step == 2 && IS("boot-error")) {
        errno = EIO;
        return -1;
    }
    if (step == 2 && IS("boot-zero")) return 0;
    size_t n = step == 1 ? 7 : size;
    for (size_t i = 0; i < n; ++i)
        ((uint8_t *)p)[i] = (uint8_t)((clocks - 1) * 32 + 32 - size + i);
    return (ssize_t)n;
}

static int opened[6], files;
static int write_calls, sync_calls;
static int disk_open(const char *path, int flags)
{
    if (IS("blk-rw-denied")) {
        assert((flags & O_ACCMODE) == O_RDWR);
        errno = EACCES;
        return -1;
    }
    // Force an impossible span after CLI validation, before boot probes RAM.
    if (IS("mem-length")) ram_bytes = SIZE_MAX;
    int fd = open(path, flags);
    assert(files < 6);
    opened[files++] = fd;
    return fd;
}

static int write_through(void)
{
    return IS("blk-rw-through") || IS("blk-rw-through-retry") || IS("blk-rw-through-error");
}

static int request_syncs(void)
{
    if (IS("blk-rw-flush-retry") || IS("blk-rw-through-retry")) return 2;
    return write_through() || IS("blk-rw-flush") || IS("blk-rw-flush-error");
}

static struct gh_blk *slot_disk(void)
{
    return block_routes()->disk;
}

static struct gh_blk *data_disk(void)
{
    return find_block(block_routes(), 0xa005000);
}

static int disk_sync(int fd)
{
    assert((fd == slot_disk()->fd && slot_disk()->writable) ||
           (data_disk() && fd == data_disk()->fd && data_disk()->writable));
    ++sync_calls;
    int retry = IS("blk-rw-flush-retry") || IS("blk-rw-through-retry");
    if (sync_calls == 1 && (retry || IS("blk-rw-flush-error") || IS("blk-rw-through-error") ||
                            IS("blk-rw-exit-error"))) {
        errno = retry ? EINTR : EIO;
        return -1;
    }
    return fsync(fd);
}

static int large_calls, fail_write;
static ssize_t disk_pwrite(int fd, const void *src, size_t bytes, off_t offset)
{
    if (IS("large-requests")) {
        if (++large_calls == 2 && fail_write) {
            assert(offset == 512 + (1 << 20) && bytes == (1 << 18));
            errno = EIO;
            return -1;
        }
        return pwrite(fd, src, bytes, offset);
    }
    if (data_disk()) {
        assert(fd == data_disk()->fd && bytes == 512 && offset == 512);
        ++write_calls;
        return pwrite(fd, src, bytes, offset);
    }
    size_t done = write_calls && IS("blk-rw-partial") ? 128 : 0;
    assert(fd == slot_disk()->fd && slot_disk()->writable && offset == (off_t)(512 + done) && bytes == 512 - done);
    if (!write_calls++) {
        if (IS("blk-rw-eintr") || IS("blk-rw-eio")) {
            errno = IS("blk-rw-eintr") ? EINTR : EIO;
            return -1;
        }
        if (IS("blk-rw-zero")) return 0;
        if (IS("blk-rw-partial")) bytes = 128;
    }
    return pwrite(fd, src, bytes, offset);
}

static int read_calls, preads, last_read_fd;
static ssize_t disk_pread(int fd, void *dst, size_t bytes, off_t offset)
{
    if (IS("large-requests")) ++large_calls;
    ++preads;
    last_read_fd = fd;
    if (IS("blk-eio")) {
        errno = EIO;
        return -1;
    }
    if (IS("blk-eintr") || IS("blk-partial")) {
        size_t done = read_calls && IS("blk-partial") ? 128 : 0;
        assert(fd == slot_disk()->fd && offset == (off_t)(512 + done) && bytes == 512 - done);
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

static void *track_map(void *addr, size_t len, int prot, int flags, int fd, off_t offset)
{
    assert(!probe && len == ram + unit && prot == PROT_NONE);
    if (IS("mem-map")) {
        errno = ENOMEM;
        return MAP_FAILED;
    }
    if (IS("mem-address")) probe = (void *)(UINTPTR_MAX - len + 1);
    else if (IS("mem-create")) probe = (void *)0x100004000ULL;
    else probe = mmap(addr, len, prot, flags, fd, offset);
    return probe;
}

static int track_unmap(void *addr, size_t len)
{
    if (addr == probe) {
        assert(len == ram + unit && !opens);
        ++probes;
        probe = NULL;
        if (IS("mem-address") || IS("mem-create")) return 0;
        if (IS("mem-unmap")) {
            assert(!munmap(addr, len));
            errno = EINVAL;
            return -1;
        }
    } else {
        assert(mapping && addr == mapping && len == ram);
        assert(!outstanding && stops == 1);
        ++unmaps;
    }
    return munmap(addr, len);
}

static int spawn(pthread_t *t, const pthread_attr_t *attr, void *(*func)(void *), void *arg)
{
    if (func == runner) {
        assert(spawned < 4 && *(unsigned *)arg == spawned);
        if (fail_cpu && spawned == fail_cpu) {
            for (unsigned i = 0; i < spawned; ++i)
                while (!steps[i]) sched_yield();
            return EAGAIN;
        }
        ++spawned;
    }
    if (func == net_receive && IS("net-spawn")) return EAGAIN;
    if (func == receive && IS("hvc-spawn")) return EAGAIN;
    int rc = pthread_create(t, attr, func, arg);
    if (!rc) ++outstanding;
    return rc;
}

static int join_thread(pthread_t thread, void **value)
{
    if (fail_cpu) assert(finished == -1);
    int rc = pthread_join(thread, value);
    if (!rc) --outstanding;
    // Report a failure on the first join after reaping the real thread.
    static int injected;
    if (IS("smp-four-join") && !injected++) return EINVAL;
    return rc;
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
    if (IS("mem-create")) assert(in[1] == 0x100200000ULL);
    ++creates;
    if (IS("mem-nomem")) return (int)0xe00002bd;
    if (IS("mem-noresources")) return (int)0xe00002be;
    if (IS("collision") || IS("mem-create")) return (int)0xe00002bc;
    mapping = mmap((void *)in[1], ram, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED_NOREPLACE, -1, 0);
    assert(mapping == (void *)in[1]);
    return 0;
}

static void dump(const char *name, const uint8_t *p)
{
    FILE *f = fopen(name, "wb");
    assert(f && fwrite(p, 1, unit, f) == unit && !fclose(f));
}

static unsigned expected_label;

static void check_data(void)
{
    struct gh_blk *disk = data_disk();
    assert(disk && disk->writable && disk->config.sectors == 2);
    assert((fcntl(disk->fd, F_GETFL) & O_ACCMODE) == O_RDWR && fcntl(disk->fd, F_GETFD) == FD_CLOEXEC);
    uint8_t header[16] = {8}, data[512], status = 0xff;
    struct buffer b[] = {{header, 16, false}, {data, 20, true}, {&status, 1, true}};
    const char id[20] = "piano-gh-data";
    assert(block_request(disk, b, 3) == 21 && !status && !memcmp(data, id, 20));
    disk->dev.accepted = BLK_FLUSH;
    header[0] = header[8] = 1;
    memset(data, 0x53, sizeof data);
    b[1] = (struct buffer){data, 512, false};
    assert(block_request(disk, b, 3) == 1 && !status && write_calls == 1 && !sync_calls);
    header[0] = 0;
    memset(data, 0, sizeof data);
    b[1].write = true;
    assert(block_request(disk, b, 3) == 513 && !status && last_read_fd == disk->fd);
    for (unsigned i = 0; i < sizeof data; ++i) assert(data[i] == 0x53);
    header[0] = 4;
    header[8] = 0;
    b[1] = b[2];
    assert(block_request(disk, b, 2) == 1 && !status && sync_calls == 1);
    expected_label = 15;
    disk->dev.interrupt(&disk->dev);
    assert(!expected_label);
}

static void check_seed(void)
{
    struct gh_blk *seed = find_block(block_routes(), 0xa003000);
    assert(seed && seed->fd == opened[1] && !seed->writable && seed->config.sectors == 2);
    assert((fcntl(seed->fd, F_GETFL) & (O_NONBLOCK | O_ACCMODE)) == (O_NONBLOCK | O_RDONLY));
    assert(fcntl(seed->fd, F_GETFD) == FD_CLOEXEC);
    assert(virtio_read(&seed->dev, 0x10, 4) == 38 && slot_disk()->writable);
    uint8_t header[16] = {8}, data[512], status = 0xff;
    struct buffer b[] = {{header, 16, false}, {data, 20, true}, {&status, 1, true}};
    const char ids[][20] = {"piano-gh-linux", "piano-gh-seed"};
    for (int i = 0; i < 2; ++i) {
        memset(data, 0xff, sizeof data);
        assert(block_request(i ? seed : slot_disk(), b, 3) == 21 && !status);
        assert(!memcmp(data, ids[i], 20));
    }
    header[0] = 1;
    b[1] = (struct buffer){data, 512, false};
    assert(block_request(seed, b, 3) == 1 && status == 2 && !write_calls);
    header[0] = 4;
    status = 0xff;
    b[1] = b[2];
    assert(block_request(seed, b, 2) == 1 && status == 2 && !sync_calls);
}

int IOConnectCallMethod(uint32_t connection, uint32_t selector, const uint64_t *in, uint32_t count,
                        const uint8_t *p, size_t bytes, uint64_t *out, uint32_t *n, void *data, size_t *len)
{
    assert(connection == 44 && selector == kSm8750GunyahNamedStart && count == 2);
    assert(in[0] == unit && in[1] == unit && bytes == 2 * unit && !data && !len && *n == 1);
    assert(!memcmp(mapping + 56, "ARMd", 4) && !memcmp(mapping + initrd, "hello", 5));
    assert(!memcmp(p, "\x00\x00\xb1\xd2", 4) && !memcmp(p + 16, "\x04\x00\xb0\xd2\x80\x00\x1f\xd6", 8));
    if (IS("seed-start") || IS("seed-run")) check_seed();
    if (IS("data-all") || IS("data-run")) check_data();
    if (IS("data-run") || IS("seed-start") || IS("seed-none") || net_fd >= 0 || IS("off") || IS("hvc-tx") || IS("blk-read") || IS("blk-both")) {
        dump("rm.dtb", p + unit);
        dump("linux.dtb", mapping + dt);
    }
    assert(clocks == 1 && reads == 3);
    ++starts;
    *out = IS("cpus") ? 2 : IS("smp-count") ? 1 :
           IS("smp-four-count") ? 3 : IS("smp-four-extra") ? 5 : requested;
    return IS("data-all") || IS("share-all") || IS("start") || IS("seed-start") || IS("seed-none");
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

#define BLOCK_BASE (GUEST_VIRTIO + 0x1000)
static void disk_write(unsigned offset, uint32_t value)
{
    struct Sm8750GunyahEvent e = {kSm8750GunyahEventWrite, BLOCK_BASE + offset, 4, value};
    assert(access_block(slot_disk(), &e) && !e.value);
}

static void block_bell(struct device *d)
{
    assert(d == &slot_disk()->dev);
    ++rings;
}

enum { max_segment = 4 << 20, payload = 8192, avail = 4096, used = 5120, header = 7500, status = 7520 };
struct block_desc { uint64_t at; uint32_t len; uint16_t flags, next; };
static _Alignas(16) uint8_t mem[payload + max_segment + 512];

static uint32_t dual_mmio(const struct block_route *routes, unsigned i, unsigned offset, int event, uint32_t value)
{
    uint64_t address = GUEST_VIRTIO + (i ? 0x3000 : 0x1000) + offset;
    struct Sm8750GunyahEvent e = {event, address, 4, value};
    struct gh_blk *disk = find_block(routes, address);
    assert(disk && access_block(disk, &e));
    return e.value;
}

static void check_block_routes(void)
{
    static struct gh_blk peer;
    const struct block_route routes[] = {*block_routes(), {3, "piano-gh-seed", &peer}, {0}};
    const char ids[][20] = {"piano-gh-linux", "piano-gh-seed"};
    struct region shared = {mem, 0, sizeof mem};
    memset(mem, 0, 8192);
    client = 44;
    assert(!find_block(routes, GUEST_VIRTIO + 0x3000));
#define READ_REG(i, at) dual_mmio(routes, i, at, kSm8750GunyahEventRead, 0)
#define WRITE_REG(i, at, v) assert(!dual_mmio(routes, i, at, kSm8750GunyahEventWrite, v))
    for (unsigned i = 0; i < 2; ++i) {
        FILE *file = tmpfile();
        assert(file);
        uint8_t sector[512];
        memset(sector, i ? 0x36 : 0xa7, sizeof sector);
        int fd = dup(fileno(file));
        assert(fd >= 0 && !fclose(file));
        assert(!ftruncate(fd, 512 * (2 + i)) && pwrite(fd, sector, 512, 0) == 512);
        attach_block(&routes[i], fd, 2 + i, !i);
        routes[i].disk->dev.shared = &shared;
        unsigned base = i * 4096;
        assert(READ_REG(i, 0x100) == 2 + i && READ_REG(i, 0x10) == (i ? 38 : 518));
        assert(READ_REG(i, 0x108) == max_segment && READ_REG(i, 0x10c) == 254);
        WRITE_REG(i, 0x20, i ? 38 : 518);
        WRITE_REG(i, 0x24, 1);
        WRITE_REG(i, 0x20, 3);
        WRITE_REG(i, 0x38, 4);
        WRITE_REG(i, 0x80, base);
        WRITE_REG(i, 0x90, base + 64);
        WRITE_REG(i, 0xa0, base + 128);
        WRITE_REG(i, 0x44, 1);
        WRITE_REG(i, 0x70, 15);
    }
    assert(!find_block(routes, NET_BASE) && !find_block(routes, GUEST_VIRTIO + 0x4000));
    assert(!find_block(routes, BLOCK_BASE + (1ull << 32)));
    for (unsigned id = 0; id < 2; ++id) {
        for (unsigned i = 0; i < 2; ++i) {
            unsigned base = i * 4096, len = id ? 20 : 512;
            uint8_t *p = mem + base;
            struct block_desc chain[] = {
                {base + 256, 16, 1, 1}, {base + 512, len, 3, 2}, {base + 300, 1, 2, 0}
            };
            memcpy(p, chain, sizeof chain);
            p[256] = id ? 8 : 0;
            p[300] = 0xff;
            p[66] = id + 1;
            expected_label = i ? 13 : 11;
            WRITE_REG(i, VIRTIO_NOTIFY, 0);
            assert(!expected_label && !p[300] && load(p + 130, 2) == id + 1);
            assert(load(p + 136 + id * 8, 4) == len + 1);
            if (id) assert(!memcmp(p + 512, ids[i], 20));
            else for (unsigned j = 0; j < len; ++j) assert(p[512 + j] == (i ? 0x36 : 0xa7));
            assert(READ_REG(i, VIRTIO_INTERRUPT_STATUS) == 1);
            if (!id) WRITE_REG(i, VIRTIO_INTERRUPT_ACK, 1);
        }
        assert(slot_disk()->data[0] == 0xa7 && peer.data[0] == 0x36);
    }
    WRITE_REG(0, 0x70, 0);
    assert(!READ_REG(0, 0x44) && !READ_REG(0, VIRTIO_INTERRUPT_STATUS));
    assert(READ_REG(1, 0x44) && READ_REG(1, 0x70) == 15 && READ_REG(1, VIRTIO_INTERRUPT_STATUS) == 1);
    assert(peer.dev.accepted == (VIRTIO_REQUIRED | 38) && peer.dev.queue[0].taken == 2);
    assert(!close_block(slot_disk()) && !find_block(routes, BLOCK_BASE));
    assert(READ_REG(1, 0x100) == 3 && !close_block(&peer));
#undef READ_REG
#undef WRITE_REG
}

static FILE *large_queue(void)
{
    struct gh_blk *disk = slot_disk();
    static struct region shared = {mem, 0, sizeof mem};
    FILE *file = tmpfile();
    assert(file);
    disk_write(0x70, 0);
    memset(mem, 0, sizeof mem);
    large_calls = fail_write = 0;
    attach_block(block_routes(), fileno(file), 2 + max_segment / 512, true);
    assert(!ftruncate(disk->fd, disk->config.sectors * 512));
    disk->dev.shared = &shared;
    disk->dev.interrupt = block_bell;
    rings = 0;
    disk_write(0x24, 1);
    disk_write(0x20, 3);
    disk_write(0x24, 0);
    disk_write(0x20, 518 | (1 << 28)); // indirect tables were never offered
    disk_write(0x70, 11);
    assert(!(disk->dev.status & VIRTIO_FEATURES_OK));
    disk_write(0x20, 518);
    disk_write(0x38, 256);
    disk_write(0x90, avail);
    disk_write(0xa0, used);
    disk_write(0x44, 1);
    disk_write(0x70, 15);
    assert(disk->dev.status == 15 && disk->dev.accepted == (VIRTIO_REQUIRED | 518));

    return file;
}

static void chunk_error(bool out, bool later)
{
    enum { chunk = 1 << 20, bytes = 2560 * 512 };
    FILE *file = large_queue();
    struct gh_blk *disk = slot_disk();
    struct block_desc chain[] = {
        {header, 16, 1, 1}, {payload, bytes, out ? 1 : 3, 2}, {status, 1, 2, 0}
    };
    memcpy(mem, chain, sizeof chain);
    mem[header] = out;
    mem[header + 8] = 1;
    mem[status] = 0xff;
    memset(mem + payload, 0xa5, bytes);
    fail_write = out;
    if (!out) {
        assert(pwrite(disk->fd, mem + payload, bytes, 512) == bytes);
        assert(!ftruncate(disk->fd, 512 + (later ? chunk : 0)));
        memset(mem + payload, 0xcc, bytes);
    }
    mem[avail + 2] = 1;
    disk_write(VIRTIO_NOTIFY, 0);
    assert(large_calls == (later ? 2 : 1));
    assert(disk->dev.status == 15 && disk->dev.pending == VIRTIO_INT_USED && rings == 1);
    assert(load(mem + used + 2, 2) == 1 && mem[status] == 1);
    assert(load(mem + used + 8, 4) == (out ? 1 : bytes + 1));
    if (!out)
        for (unsigned i = 0; i < bytes; ++i) assert(!mem[payload + i]);

    // Retry on the same queue after restoring the backing file.
    disk_write(VIRTIO_INTERRUPT_ACK, 1);
    assert(!ftruncate(disk->fd, disk->config.sectors * 512));
    fail_write = 0;
    mem[avail + 2] = 2;
    disk_write(VIRTIO_NOTIFY, 0);
    assert(disk->dev.status == 15 && disk->dev.pending == VIRTIO_INT_USED && rings == 2);
    assert(load(mem + used + 2, 2) == 2 && !mem[status]);
    assert(load(mem + used + 16, 4) == (out ? 1 : bytes + 1));
    assert(!fclose(file));
}

static void segment_limit(bool split)
{
    enum { bytes = max_segment + 512 };
    FILE *file = large_queue();
    struct gh_blk *disk = slot_disk();
    struct block_desc chain[] = {
        {header, 16, 1, 1}, {payload, split ? max_segment : bytes, 1, split ? 2 : 3},
        {payload + max_segment, 512, 1, 3}, {status, 1, 2, 0}
    };
    memcpy(mem, chain, sizeof chain);
    mem[header] = mem[header + 8] = mem[avail + 2] = 1;
    mem[status] = 0xff;
    memset(mem + payload, 0xa5, bytes);
    if (split) {
        disk_write(VIRTIO_NOTIFY, 0);
        assert(disk->dev.status == 15 && disk->dev.pending == VIRTIO_INT_USED && rings == 1);
        assert(load(mem + used + 2, 2) == 1 && load(mem + used + 8, 4) == 1 && !mem[status]);
        assert(pread(disk->fd, mem + payload, bytes, 512) == bytes);
        for (unsigned i = 0; i < bytes; ++i) assert(mem[payload + i] == 0xa5);
    } else {
        uint8_t before[4 + 256 * 8];
        memcpy(before, mem + used, sizeof before);
        int diag[2], saved = dup(STDERR_FILENO);
        assert(saved >= 0 && !pipe(diag) && dup2(diag[1], STDERR_FILENO) == STDERR_FILENO);
        disk_write(VIRTIO_NOTIFY, 0);
        assert(dup2(saved, STDERR_FILENO) == STDERR_FILENO);
        close(saved);
        close(diag[1]);
        char line[160] = {0};
        assert(read(diag[0], line, sizeof line - 1) > 0);
        close(diag[0]);
        assert(!strcmp(line, "gh-linux: virtio-blk segment size desc=3 total_bytes=4194816 type=0x1\n"));
        assert(disk->dev.status == (15 | VIRTIO_NEEDS_RESET) && disk->dev.pending == VIRTIO_INT_CONFIG && rings == 1);
        assert(!large_calls && mem[status] == 0xff && !memcmp(before, mem + used, sizeof before));
    }
    assert(!fclose(file));
}

static void large_requests(void)
{
    enum { max = max_segment };
    static uint8_t expected[max], actual[max];
    FILE *file = large_queue();
    struct gh_blk *disk = slot_disk();
    struct block_desc chain[256] = {0};
    const unsigned sizes[] = {2560 * 512, 2 << 20, max, max};
    uint16_t idx = UINT16_MAX - 3;
    disk->dev.queue[0].done = disk->dev.queue[0].taken = idx;
    memcpy(mem + used + 2, &idx, 2);
    for (unsigned request = 0; request < 320; ++request) {
        unsigned pair = request / 2;
        unsigned bytes = pair < 4 ? sizes[pair] : 0;
        unsigned segments = pair == 3 ? 254 : pair == 2 ? 1 : bytes ? 3 : 0;
        unsigned type = bytes ? !(request & 1) : request == 8 ? 4 : 99;
        if (type == 4) segments = 1; // zero-length FLUSH data
        mem[header] = type;
        mem[header + 8] = type != 4;
        mem[status] = 0xff;
        chain[0] = (struct block_desc){header, 16, 1, 1};
        unsigned pos = 0;
        for (unsigned i = 1; i <= segments; ++i) {
            unsigned len = i == segments ? bytes - pos : bytes / segments - 17;
            chain[i] = (struct block_desc){payload + pos, len, type ? 1 : 3, i + 1};
            pos += len;
        }
        chain[segments + 1] = (struct block_desc){status, 1, 2, 0};
        uint16_t head = bytes ? 0 : request % 200 + 4;
        if (head) {
            chain[head] = chain[0];
            chain[0].len = 0;
        }
        memcpy(mem, chain, sizeof chain);
        if (type == 1) {
            for (unsigned i = 0; i < bytes; ++i) expected[i] = (uint8_t)(i ^ (i >> 13) ^ (i >> 20) ^ pair);
            memcpy(mem + payload, expected, bytes);
        } else memset(mem + payload, 0, bytes);
        unsigned slot = idx % 256;
        memcpy(mem + avail + 4 + 2 * slot, &head, 2);
        memset(mem + used + 4 + 8 * slot, 0xff, 8);
        ++idx;
        memcpy(mem + avail + 2, &idx, 2);
        disk_write(VIRTIO_NOTIFY, 0);
        assert(disk->dev.status == 15 && disk->dev.pending == 1 && rings == (int)request + 1);
        assert(load(mem + used + 2, 2) == idx && load(mem + used + 4 + 8 * slot, 4) == head);
        assert(load(mem + used + 8 + 8 * slot, 4) == (type ? 1 : bytes + 1));
        assert(mem[status] == (type == 99 ? 2 : 0));
        if (type == 1) {
            assert(pread(disk->fd, actual, bytes, 512) == bytes);
            assert(!memcmp(actual, expected, bytes));
        } else if (!type) assert(!memcmp(mem + payload, expected, bytes));
        disk_write(VIRTIO_INTERRUPT_ACK, 1);
    }
    assert(!fclose(file));
}

// Give a read-only instance just the first sector of a writable two-sector file.
// An out-of-range read would succeed on the backing fd if the bound were shared.
static void check_block_instance(void)
{
    struct gh_blk *disk = slot_disk();
    static struct gh_blk ro;
    int fd = dup(disk->fd);
    assert(fd >= 0);
    const struct block_route route = {3, "piano-gh-seed", &ro};
    attach_block(&route, fd, 1, false);
    assert(virtio_read(&ro.dev, 0x100, 4) == 1 && virtio_read(&ro.dev, 0x10, 4) == 38);
    assert(virtio_read(&ro.dev, 0x108, 4) == max_segment && virtio_read(&ro.dev, 0x10c, 4) == 254);
    uint8_t header[16] = {0}, data[512], status = 0xff;
    struct buffer b[] = {{header, 16, false}, {data, 512, true}, {&status, 1, true}};
    memset(data, 0xcc, sizeof data);
    int before = preads;
    header[8] = 1;
    assert(block_request(&ro, b, 3) == 513 && status == 1 && preads == before);
    for (unsigned i = 0; i < sizeof data; ++i) assert(!data[i]);
    memset(data, 0xcc, sizeof data);
    header[8] = 0;
    assert(block_request(&ro, b, 3) == 513 && !status && preads == before + 1);
    for (unsigned i = 0; i < sizeof data; ++i) assert(!data[i]);
    assert(last_read_fd == fd && disk->data[0] == 0xa5);
    header[0] = 1;
    b[1].write = false;
    assert(block_request(&ro, b, 3) == 1 && status == 2);
    header[0] = 4;
    b[1] = b[2];
    status = 0xff;
    assert(block_request(&ro, b, 2) == 1 && status == 2);
    assert(!close_block(&ro) && fcntl(fd, F_GETFD) == -1 && errno == EBADF);
    assert(disk->dev.status == 15 && disk->dev.pending == VIRTIO_INT_USED && disk->dev.queue[0].ready);
}

static int disk_event(struct Sm8750GunyahEvent *e)
{
    struct gh_blk *disk = slot_disk();
    const uint32_t base = GUEST_RAM + 4096;
    uint8_t *p = mapping + 4096;
    int rw = !strncmp(mode, "blk-rw-", 7);
    int flush = !strncmp(mode, "blk-rw-flush", 12);
    int id = IS("blk-id") || IS("blk-rw-id");
    int out = IS("blk-out") || (rw && !flush && !id);
    int wrote = write_through() || IS("blk-rw-out") || IS("blk-rw-eintr") ||
                IS("blk-rw-partial") || IS("blk-rw-exit-error");
    int write_error = IS("blk-rw-eio") || IS("blk-rw-zero");
    int malformed = IS("blk-rw-direction") || IS("blk-rw-status");
    int retry = IS("blk-eintr") || IS("blk-partial");
    int success = IS("blk-read") || IS("blk-both") || retry;
    int range = IS("blk-range") || IS("blk-rw-range");
    int wrap = IS("blk-wrap") || IS("blk-rw-wrap");
    int cross = IS("blk-cross") || IS("blk-rw-cross");
    int unaligned = IS("blk-unaligned") || IS("blk-rw-unaligned");
    int error = IS("blk-large") || range || wrap || cross || unaligned || IS("blk-short") || IS("blk-eio") || write_error ||
                IS("blk-rw-empty") || IS("blk-rw-through-error") || IS("blk-rw-flush-error") ||
                IS("blk-rw-flush-data");
    unsigned second_bytes = IS("blk-large") ? 1 << 20 : 384 + (cross ? 512 : 0) - unaligned;
    switch (++runs) {
    case 1:
        if (IS("blk-term") || IS("blk-int") || IS("blk-rw-term") || IS("blk-rw-int")) {
            assert(!kill(getpid(), (IS("blk-term") || IS("blk-rw-term")) ? SIGTERM : SIGINT));
            while (!atomic_load(&stops)) sched_yield();
            return 1;
        }
        assert((fcntl(disk->fd, F_GETFL) & (O_NONBLOCK | O_ACCMODE)) == (O_NONBLOCK | (rw ? O_RDWR : O_RDONLY)));
        assert(lseek(disk->fd, 17, SEEK_SET) == 17);
        *e = (struct Sm8750GunyahEvent){kSm8750GunyahEventRead, BLOCK_BASE + 8, 4, 0};
        return 0;
    case 2:
        assert(e->value == 2 && virtio_read(&disk->dev, 4, 4) == 2);
        assert(virtio_read(&disk->dev, 0x10, 4) == (rw ? 518 : 38));
        assert(virtio_read(&disk->dev, 0x108, 4) == (4 << 20));
        assert(virtio_read(&disk->dev, 0x10c, 4) == 254 && !virtio_read(&disk->dev, 0x110, 4));
        assert(virtio_read(&disk->dev, 0x100, 4) == 2 && !virtio_read(&disk->dev, 0x104, 4));
        disk_write(0x20, write_through() ? 0 : rw ? 518 : 38);
        disk_write(0x24, 1);
        disk_write(0x20, 3);
        disk_write(0x38, 4);
        disk_write(0x80, base);
        disk_write(0x90, base + 64);
        disk_write(0xa0, base + 128);
        disk_write(0x44, 1);
        disk_write(0x70, 15);
        assert(disk->dev.status == 15);
        // Header, two non-contiguous data buffers, status.
        struct desc { uint64_t at; uint32_t len; uint16_t flags, next; };
        struct desc chain[] = {
            {base + 256, 16, 1, 1}, {base + 512, id ? 8 : 128, out ? 1 : 3, 2},
            {base + 1024, id ? 12 : second_bytes, out ? 1 : 3, 3}, {base + 300, 1, 2, 0}
        };
        if ((flush && !IS("blk-rw-flush-data")) || IS("blk-rw-empty")) chain[0].next = 3;
        if (IS("blk-rw-direction")) chain[2].flags = 3;
        if (IS("blk-rw-status")) chain[3].len = 2;
        if (IS("blk-bounds")) chain[2].at = GUEST_RAM + ram - 1;
        if (IS("blk-gpa")) chain[0].at = UINT64_MAX;
        if (IS("blk-loop")) chain[2].next = 1;
        if (IS("blk-status")) chain[3].flags = 0;
        if (IS("blk-direction")) chain[2].flags = 1;
        if (IS("blk-header")) chain[0].len = 15;
        if (IS("blk-short")) assert(!truncate("short.img", 700));
        memcpy(p, chain, sizeof chain);
        p[66] = 1;
        p[256] = flush ? 4 : id ? 8 : out ? 1 : 0;
        uint64_t sector = flush ? 0 : wrap ? UINT64_MAX : range ? 2 : 1;
        memcpy(p + 264, &sector, 8);
        p[300] = 0xff;
        memset(p + 512, 0xcc, 1536);
        if (second_bytes > 1024) memset(p + 1024, 0xcc, second_bytes);
        if (rw && out)
            for (unsigned i = 0; i < 512; ++i) p[i < 128 ? 512 + i : 896 + i] = (uint8_t)(i ^ 0xa5);
        *e = (struct Sm8750GunyahEvent){kSm8750GunyahEventWrite, BLOCK_BASE + VIRTIO_NOTIFY, 4, 0};
        return 0;
    case 3:
        assert(!e->value && rings == 1 && lseek(disk->fd, 0, SEEK_CUR) == 17);
        if (rw) {
            assert(write_calls == (IS("blk-rw-eintr") || IS("blk-rw-partial") ? 2 : wrote || write_error));
            assert(sync_calls == request_syncs());
            if (malformed) {
                assert(disk->dev.pending == VIRTIO_INT_CONFIG && disk->dev.status & VIRTIO_NEEDS_RESET);
                assert(p[300] == 0xff && !load(p + 130, 2));
            } else {
                assert(disk->dev.pending == VIRTIO_INT_USED && load(p + 130, 2) == 1 && load(p + 136, 4) == (id ? 21 : 1));
                assert(p[300] == (error ? 1 : 0));
            }
            if (wrote) {
                uint8_t header[16] = {0}, first[200], second[312], status = 0xff;
                header[8] = 1;
                struct buffer readback[] = {{header, 16, false}, {first, 200, true},
                                            {second, 312, true}, {&status, 1, true}};
                assert(block_request(disk, readback, 4) == 513 && status == 0);
                for (unsigned i = 0; i < 512; ++i)
                    assert((i < 200 ? first[i] : second[i - 200]) == (uint8_t)(i ^ 0xa5));
            }
        } else if (success || id || error || out) {
            assert(disk->dev.pending == VIRTIO_INT_USED && load(p + 130, 2) == 1);
            assert(load(p + 136, 4) == (out ? 1 : id ? 21 : 129 + second_bytes));
            assert(p[300] == (error ? 1 : out ? 2 : 0));
        } else {
            assert(disk->dev.pending == VIRTIO_INT_CONFIG && disk->dev.status & VIRTIO_NEEDS_RESET);
            assert(p[300] == 0xff && !load(p + 130, 2));
        }
        uint8_t expected[1536];
        memset(expected, 0xcc, sizeof expected);
        if (error && !rw) {
            memset(expected, 0, 128);
            memset(expected + 512, 0, second_bytes < 1024 ? second_bytes : 1024);
            for (unsigned i = 1024; i < second_bytes; ++i) assert(!p[1024 + i]);
        } else if (success) {
            if (retry) assert(read_calls == 2);
            for (unsigned i = 0; i < 512; ++i) expected[i < 128 ? i : i + 384] = (uint8_t)i;
        } else if (id) {
            const char serial[20] = "piano-gh-linux";
            memcpy(expected, serial, 8);
            memcpy(expected + 512, serial + 8, 12);
        }
        if (!rw || id) assert(!memcmp(p + 512, expected, sizeof expected));
        if (!rw) {
            assert(!write_calls && !sync_calls);
            if (range || wrap || cross || unaligned || out) assert(!preads);
            if (IS("blk-short")) assert(preads == 2);
        }
        if (IS("blk-rw-out")) check_block_instance();
        disk_write(0x70, 0);
        const struct queue *q = &disk->dev.queue[0];
        assert(!disk->dev.pending && !disk->dev.status && !q->ready);
        assert(!q->desc && !q->avail && !q->used && !q->entries && !q->taken && !q->done);
        assert(!disk->dev.accepted && !disk->dev.accepted_page);
        assert(disk->writable == rw && disk->config.sectors == 2 && disk->fd == opened[0]);
        assert(virtio_read(&disk->dev, 0x100, 4) == 2 && virtio_read(&disk->dev, 0x10, 4) == (rw ? 518 : 38));
        *e = (struct Sm8750GunyahEvent){kSm8750GunyahEventExit, 0, 0, kSm8750GunyahExitOff};
        return 0;
    default: abort();
    }
}

static int pair[2], sends;
static atomic_int net_bells, receives;
static struct timespec shutdown_start;
static ssize_t test_send(int fd, const void *buf, size_t size, int flags)
{
    assert(fd == net_fd && flags == MSG_DONTWAIT);
    if (IS("net-retry") && !sends++) {
        errno = EINTR;
        return -1;
    }
    return send(fd, buf, size, flags);
}

static ssize_t test_recv(int fd, void *buf, size_t size, int flags)
{
    assert(fd == net_fd && flags == MSG_DONTWAIT);
    if (++receives <= 2 && IS("net-retry")) {
        errno = receives == 1 ? EINTR : EAGAIN;
        return -1;
    }
    return recv(fd, buf, size, flags);
}

static void net_write(unsigned offset, uint32_t value)
{
    struct Sm8750GunyahEvent e = {kSm8750GunyahEventWrite, NET_BASE + offset, 4, value};
    assert(access_net(&e) && !e.value);
}

static uint64_t net_read(unsigned offset, unsigned width)
{
    struct Sm8750GunyahEvent e = {kSm8750GunyahEventRead, NET_BASE + offset, width, 0};
    assert(access_net(&e));
    return e.value;
}

static const uint8_t arp[] = {255, 255, 255, 255, 255, 255, 2, 0,  0, 0, 0, 3, 8, 6, 0, 1, 8, 0,  6, 4, 0,
                              1,   2,   0,   0,   0,   0,   3, 10, 0, 0, 2, 0, 0, 0, 0, 0, 0, 10, 0, 0, 1};

static int net_event(struct Sm8750GunyahEvent *e)
{
    uint8_t *p = mapping + 8192;
    const uint32_t base = GUEST_RAM + 8192;
    struct descriptor {
        uint64_t at;
        uint32_t len;
        uint16_t flags, next;
    };
    struct descriptor chain[] = {{base + 256, 5, 1, 1}, {base + 512, 20, 1, 2}, {base + 768, 29, 0, 0}};
    uint8_t packet[54] = {0}, wire[1600] = {0};
    memcpy(packet + 12, arp, sizeof arp);
    if (++runs == 1) {
        *e = (struct Sm8750GunyahEvent){kSm8750GunyahEventRead, NET_BASE + 8, 4, 0};
        return 0;
    }
    if (runs == 2) {
        assert(e->value == 1 && net_read(4, 4) == 2 && net_read(0x10, 4) == 0x10020);
        if (IS("net-shutdown")) {
            while (!receives) sched_yield();
            usleep(100000);
            assert(!clock_gettime(CLOCK_MONOTONIC, &shutdown_start));
            *e = (struct Sm8750GunyahEvent){kSm8750GunyahEventExit, 0, 0, kSm8750GunyahExitOff};
            return 0;
        }
        if (IS("net-term") || IS("net-int")) {
            assert(!kill(getpid(), IS("net-int") ? SIGINT : SIGTERM));
            while (!atomic_load(&stops)) sched_yield();
            return 1;
        }
        for (unsigned i = 0; i < 6; ++i) assert(net_read(0x100 + i, 1) == arp[6 + i]);
        assert(net_read(0x106, 2) == 1);
        net_write(0x14, 1);
        assert(net_read(0x10, 4) == 3);
        net_write(0x20, 0x10020);
        net_write(0x24, 1);
        net_write(0x20, 3);
        for (unsigned q = 0; q < 2; ++q) {
            net_write(0x30, q);
            net_write(0x38, 4);
            net_write(0x80, base + (1 - q) * 4096);
            net_write(0x90, base + (1 - q) * 4096 + 64);
            net_write(0xa0, base + (1 - q) * 4096 + 128);
            net_write(0x44, 1);
        }
        net_write(0x70, 15);
        assert(net_read(0x70, 4) == 15);
        if (IS("net-full")) {
            while (send(net_fd, arp, sizeof arp, MSG_DONTWAIT) >= 0) {
            }
            assert(errno == EAGAIN);
        }
        if (IS("net-peer")) assert(!close(pair[1]));
        if (IS("net-single")) chain[0] = (struct descriptor){base + 256, 54, 0, 0};
        if (IS("net-big")) chain[2].len = 1502;
        if (IS("net-short")) chain[0] = (struct descriptor){base + 256, 11, 0, 0};
        if (IS("net-direction")) chain[2].flags = 2;
        if (IS("net-bounds")) chain[2].at = GUEST_RAM + ram - 1;
        if (IS("net-offload")) packet[1] = 1;
        memcpy(p, chain, sizeof chain);
        memcpy(p + 256, packet, IS("net-single") ? 54 : 5);
        memcpy(p + 512, packet + 5, 20);
        memcpy(p + 768, packet + 25, 29);
        p[66] = 1;
        p[64] = IS("net-suppress");
        *e = (struct Sm8750GunyahEvent){kSm8750GunyahEventWrite, NET_BASE + VIRTIO_NOTIFY, 4, 1};
        return 0;
    }
    assert(runs == 3 && !e->value);
    int broken = IS("net-direction") || IS("net-bounds");
    assert(load(p + 130, 2) == !broken && !load(p + 136, 4));
    assert(net_bells == !IS("net-suppress"));
    assert(net.pending == (broken ? 2 : !IS("net-suppress")));
    if (!IS("net-full")) {
        ssize_t len = recv(pair[1], wire, sizeof wire, MSG_DONTWAIT);
        if (broken || IS("net-big") || IS("net-short") || IS("net-offload"))
            assert(len == -1 && errno == EAGAIN);
        else
            assert(len == sizeof arp && !memcmp(wire, arp, sizeof arp));
    }
    if (!broken) {
        net_write(VIRTIO_INTERRUPT_ACK, 1);
        // A frame without a posted RX buffer must leave the ring alone.
        pthread_mutex_lock(&lock);
        net_deliver(packet, sizeof packet);
        assert(!net.pending && !net.queue[0].taken && !net.queue[0].done);
        pthread_mutex_unlock(&lock);
        if (IS("net-all")) {
            virtio_raise(&console, VIRTIO_INT_USED);
            virtio_raise(&slot_disk()->dev, VIRTIO_INT_USED);
            assert(bells == 1 && rings == 1);
        }
        p += 4096;
        for (unsigned i = 0; i < 3; ++i) {
            chain[i].at += 4096;
            chain[i].flags |= 2;
        }
        if (IS("net-rx-short")) --chain[2].len;
        if (IS("net-rx-direction")) chain[2].flags = 0;
        pthread_mutex_lock(&lock);
        memcpy(p, chain, sizeof chain);
        memset(p + 256, 0xcc, 600);
        p[66] = 1;
        pthread_mutex_unlock(&lock);
        int before = net_bells;
        assert(send(pair[1], wire, sizeof wire, 0) == sizeof wire);
        assert(send(pair[1], wire, 13, 0) == 13);
        assert(send(pair[1], arp, sizeof arp, 0) == sizeof arp);
        while (net_bells == before) sched_yield();
        if (IS("net-ring")) {
            while (!atomic_load(&stops)) sched_yield();
            return 1;
        }
        uint8_t expected[600];
        memset(expected, 0xcc, sizeof expected);
        if (IS("net-rx-short") || IS("net-rx-direction")) {
            assert(net.pending == 2 && !load(p + 130, 2));
        } else {
            assert(net.pending == 1 && load(p + 130, 2) == 1 && load(p + 136, 4) == 54);
            packet[10] = 1;
            packet[1] = 0;
            memcpy(expected, packet, 5);
            memcpy(expected + 256, packet + 5, 20);
            memcpy(expected + 512, packet + 25, 29);
        }
        assert(!memcmp(p + 256, expected, sizeof expected));
        if (IS("net-retry")) assert(sends == 2 && receives == 5);
    }
    net_write(0x70, 0);
    assert(!net.pending && !net.status && !net.queue[0].ready && !net.queue[1].ready);
    *e = (struct Sm8750GunyahEvent){kSm8750GunyahEventExit, 0, 0, kSm8750GunyahExitOff};
    return 0;
}

// Rendezvous before each pair of MMIO traps. CPU 1 sleeps in Run until
// Stop, including when its peer exits successfully or raises a fatal error.
struct smp_desc {
    uint64_t at;
    uint32_t len;
    uint16_t flags, next;
};

static void smp_queue(void (*put)(unsigned, unsigned), unsigned offset, unsigned features)
{
    uint32_t base = GUEST_RAM + offset;
    put(0x20, features);
    put(0x24, 1);
    put(0x20, 3);
    put(0x38, 4);
    put(0x80, base);
    put(0x90, base + 64);
    put(0xa0, base + 128);
    put(0x44, 1);
    put(0x70, 15);
}

static void smp_setup(void)
{
    for (unsigned offset = 4096; offset <= 8192; offset += 4096) {
        struct smp_desc rx = {GUEST_RAM + offset + 256, 128, 2, 0};
        memcpy(mapping + offset, &rx, sizeof rx);
        mapping[offset + 66] = 1;
    }
    smp_queue(reg_write, 4096, 0);
    smp_queue(net_write, 8192, 0x10020);
    smp_queue(disk_write, 12288, BLK_FLUSH);
    assert(console.status == 15 && net.status == 15 && slot_disk()->dev.status == 15);
}

static void smp_block(unsigned request)
{
    // Reuse the chain only after checking the previous OUT, IN or FLUSH completion.
    uint8_t *p = mapping + 12288;
    if (request) {
        assert(rings == (int)request && slot_disk()->dev.pending == VIRTIO_INT_USED && !p[300]);
        assert(load(p + 130, 2) == request);
        assert(load(p + 136 + 8 * (request - 1), 4) == (request == 2 ? 513 : 1));
        if (request == 2)
            for (unsigned i = 0; i < 512; ++i) assert(p[512 + i] == (uint8_t)(i ^ 0xa5));
        disk_write(VIRTIO_INTERRUPT_ACK, VIRTIO_INT_USED);
    }
    if (request == 3) {
        assert(write_calls == 1 && sync_calls == 1);
        return;
    }
    const uint32_t base = GUEST_RAM + 12288;
    struct smp_desc chain[] = {{base + 256, 16, 1, request == 2 ? 2 : 1},
                               {base + 512, 512, request ? 3 : 1, 2}, {base + 300, 1, 2, 0}};
    memcpy(p, chain, sizeof chain);
    p[256] = request == 0 ? 1 : request == 1 ? 0 : 4;
    p[264] = request != 2;
    p[300] = 0xff;
    for (unsigned i = 0; i < 512; ++i) p[512 + i] = request ? 0 : (uint8_t)(i ^ 0xa5);
    p[66] = (uint8_t)(request + 1);
}

static bool smp_wait(atomic_int *counter, int target)
{
    for (int i = 0; i < 1000 && *counter < target; ++i) usleep(1000);
    return *counter >= target;
}

static int smp_event(unsigned cpu, struct Sm8750GunyahEvent *e)
{
    int step = ++steps[cpu];
    if (fail_cpu) {
        assert(smp_wait(&stops, 1));
        return 1;
    }
    // A reused counter could acquire the peer's *next* arrival, ordering the two traps.
    static atomic_int arrived[4][10];
    assert(step <= 9);
    arrived[cpu][step] = 1;
    for (unsigned i = 0; i < requested; ++i) assert(smp_wait(&arrived[i][step], 1));
    if (step == 1) {
        assert(!e->value);
        if (!cpu) smp_setup();
        *e = (struct Sm8750GunyahEvent){kSm8750GunyahEventNone, 0, 0, 41 + cpu};
    } else if (step == 2) {
        assert(e->value == 41 + cpu);
        if (!cpu) {
            assert(write(feed[1], "x", 1) == 1);
            assert(send(pair[1], arp, sizeof arp, 0) == sizeof arp);
        }
        *e = (struct Sm8750GunyahEvent){kSm8750GunyahEventWrite, GUEST_UART, 4, 'A' + cpu};
    } else if (step <= 5) {
        assert(e->value == (cpu != 1 && step > 3));
        if (cpu == 1) {
            smp_block((unsigned)step - 3);
            *e = (struct Sm8750GunyahEvent){kSm8750GunyahEventWrite, BLOCK_BASE + VIRTIO_NOTIFY, 4, 0};
        } else {
            // Read QueueReady on block, console and net while the queues are active.
            uint64_t base = cpu == 0 ? BLOCK_BASE : cpu == 2 ? GUEST_VIRTIO : NET_BASE;
            *e = (struct Sm8750GunyahEvent){kSm8750GunyahEventRead, base + 0x44, 4, 0};
        }
    } else if (step == 6) {
        assert(e->value == (cpu != 1));
        if (cpu == 1) smp_block(3);
        assert(smp_wait(&net_bells, 1));
        assert(smp_wait(&bells, 1));
        if (!cpu) {
            uint8_t *rx = mapping + 8192, *tty = mapping + 4096;
            assert(net_bells == 1 && load(rx + 130, 2) == 1 && load(rx + 136, 4) == 12 + sizeof arp);
            assert(rx[266] == 1 && !memcmp(rx + 268, arp, sizeof arp));
            assert(bells == 1 && load(tty + 130, 2) == 1 && load(tty + 136, 4) == 1 && tty[256] == 'x');
        }
        *e = (struct Sm8750GunyahEvent){kSm8750GunyahEventNone, 0, 0, 0};
    } else if (step == 7) {
        // No intervening synchronization between QueueReady and the peer's device reset.
        *e = cpu == 1 ? (struct Sm8750GunyahEvent){kSm8750GunyahEventWrite, BLOCK_BASE + 0x70, 4, 0}
                      : (struct Sm8750GunyahEvent){kSm8750GunyahEventRead, BLOCK_BASE + 0x44, 4, 2};
    } else if (step == 8) {
        assert(e->value <= 1);
        *e = (struct Sm8750GunyahEvent){kSm8750GunyahEventRead, BLOCK_BASE + 0x44, 4, 1};
    } else {
        assert(step == 9 && !e->value);
        if (!cpu) {
            if (IS("smp-off") || IS("smp-four") || IS("smp-four-join")) {
                *e = (struct Sm8750GunyahEvent){kSm8750GunyahEventExit, 0, 0, kSm8750GunyahExitOff};
                return 0;
            }
            if (IS("smp-error")) return 1;
            assert(!kill(getpid(), IS("smp-int") ? SIGINT : SIGTERM));
        }
        assert(smp_wait(&stops, 1));
        return 1;
    }
    return 0;
}

static int fd_count(void)
{
    DIR *dir = opendir("/proc/self/fd");
    assert(dir);
    int n = 0;
    while (readdir(dir)) ++n;
    assert(!closedir(dir));
    return n;
}

static int share_fault(void)
{
    return IS("share-ring") || IS("share-chain");
}

static int share_event(struct Sm8750GunyahEvent *e)
{
    static struct p9_msg requests[] = {
        {.type=P9_TVERSION, .tag=UINT16_MAX, .msize=P9_MAX_FRAME, .version={(const uint8_t *)"9P2000.L", 8}},
        {.type=P9_TATTACH, .afid=UINT32_MAX},
        {.type=P9_TWALK, .newfid=1, .nw=1, .names={{(const uint8_t *)"file", 4}}},
        {.type=P9_TLOPEN, .fid=1},
        {.type=P9_TREAD, .fid=1, .count=16},
        {.type=P9_TCLUNK, .fid=1}, // Change the opcode to Tremove on the wire.
        {.type=P9_TREAD, .fid=1, .count=16},
        {.type=P9_TWALK, .newfid=1, .nw=1, .names={{(const uint8_t *)"escape", 6}}},
        {.type=P9_TWALK, .newfid=1, .nw=1, .names={{(const uint8_t *)"file", 4}}},
        {.type=P9_TLOPEN, .fid=1}
    };
    static const unsigned errors[] = {0, 0, 0, 0, 0, EROFS, EBADF, ELOOP, 0, 0};
    static int before, cycle;
    static unsigned step, seq;
    const uint32_t base = GUEST_RAM + 4096;
    const uint32_t setup[][2] = {
        {0x20, 1}, {0x24, 1}, {0x20, 3}, {0x38, 2}, {0x80, base},
        {0x90, base+64}, {0xa0, base+128}, {0x44, 1}, {0x70, 15}
    };
    uint8_t *p = mapping + 4096;
    assert(++runs < 100);
    if (step < 5) {
        if (!step) {
            if (!cycle) before = fd_count();
            assert(fd_count() == before && !share.session.msize);
            for (unsigned i = 0; i < P9_MAX_FIDS; ++i) assert(!share.session.fids.slots[i].live);
            assert(fcntl(opened[0], F_GETFD) == FD_CLOEXEC);
            memset(p, 0, 512);
        } else assert(e->value == (step == 1 ? 4 : (unsigned)"host"[step-2]));
        *e = (struct Sm8750GunyahEvent){kSm8750GunyahEventRead, 0xa004100 + (step ? step+1 : 0), step ? 1 : 2, 0};
        ++step;
        return 0;
    }
    if (step == 5) assert(e->value == 't');
    *e = (struct Sm8750GunyahEvent){kSm8750GunyahEventWrite, 0xa004000, 4, 0};
    if (step-5 < sizeof setup / sizeof *setup) {
        e->address += setup[step-5][0];
        e->value = setup[step-5][1];
        ++step;
    } else if (share_fault() && share.dev.pending) {
        assert(!expected_label && share.dev.pending == VIRTIO_INT_CONFIG);
        assert(share.dev.status & VIRTIO_NEEDS_RESET);
        assert(!kill(getpid(), SIGTERM));
        while (!atomic_load(&stops)) sched_yield();
        e->event = kSm8750GunyahEventExit;
    } else if (share.dev.pending) {
        assert(!expected_label && share.dev.pending == VIRTIO_INT_USED);
        assert(load(p+130, 2) == seq+1);
        unsigned len = load(p+136+8*(seq%2), 4);
        struct p9_msg reply = {0};
        assert(len <= 128 && p9_decode(p+384, len, P9_MAX_FRAME, &reply));
        if (errors[seq]) assert(reply.type == P9_RLERROR && reply.ecode == errors[seq]);
        else assert(reply.type == requests[seq].type+1);
        if (seq == 4) assert(reply.count == 5 && !memcmp(reply.data, "hello", 5));
        ++seq;
        e->address += VIRTIO_INTERRUPT_ACK;
        e->value = VIRTIO_INT_USED;
    } else if (seq < sizeof requests / sizeof *requests) {
        unsigned n = p9_encode(p+256, 128, P9_MAX_FRAME, &requests[seq]);
        assert(n);
        if (seq == 5) p[260] = P9_TREMOVE;
        struct block_desc chain[] = {{base+256, n, 1, 1}, {base+384, 128, 2, 0}};
        if (share_fault()) assert(share.dev.bad_ring);
        if (IS("share-ring")) chain[0].next = 2; // Outside the two-entry queue.
        if (IS("share-chain")) chain[0].flags = 0; // No writable reply buffer.
        memcpy(p, chain, sizeof chain);
        p[66] = seq+1;
        expected_label = 14;
        e->address += VIRTIO_NOTIFY;
    } else {
        assert(fd_count() == before+2);
        if (cycle++) *e = (struct Sm8750GunyahEvent){kSm8750GunyahEventExit, 0, 0, kSm8750GunyahExitOff};
        else e->address += 0x70;
        step = seq = 0;
    }
    return 0;
}

int IOConnectTrap2(uint32_t connection, uint32_t index, uintptr_t first, uintptr_t second)
{
    assert(connection == 44);
    if (index == kSm8750GunyahTrapRing) {
        if (expected_label) {
            assert(first == expected_label && !second);
            expected_label = 0;
            return 0;
        }
        if (net_fd >= 0 && first == 12) {
            assert(!second);
            return ++net_bells == 2 && IS("net-ring");
        }
        if (slot_disk()->config.sectors && first == 11) {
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
    assert(index == kSm8750GunyahTrapRun && first < requested && second);
    struct Sm8750GunyahEvent *e = (void *)second;
    if (IS("mem-leading") || IS("mem-trailing")) {
        const struct region *r = console.shared;
        assert(r == slot_disk()->dev.shared && r == net.shared && r->bytes == ram);
        uint64_t end = GUEST_RAM + ram;
        assert(region_at(r, end - 1, 1) == mapping + ram - 1);
        assert(!region_at(r, end - 1, 2) && !region_at(r, end, 1));
        ++runs;
        *e = (struct Sm8750GunyahEvent){kSm8750GunyahEventExit, 0, 0, kSm8750GunyahExitOff};
        return 0;
    }
    if (IS("share-run") || share_fault()) return share_event(e);
    if (IS("seed-run") || IS("data-run")) {
        assert(++runs <= 2);
        if (runs == 1) {
            *e = (struct Sm8750GunyahEvent){kSm8750GunyahEventRead, IS("data-run") ? 0xa005010 : 0xa003010, 4, 0};
        } else {
            assert(e->value == (IS("data-run") ? 518 : 38));
            *e = (struct Sm8750GunyahEvent){kSm8750GunyahEventExit, 0, 0, kSm8750GunyahExitOff};
        }
        return 0;
    }
    if (requested > 1) return smp_event((unsigned)first, e);
    if (net_fd >= 0) return net_event(e);
    if (slot_disk()->config.sectors) return disk_event(e);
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
    int full = IS("signal") || IS("late-full") || share_fault();
    if (full) {
        int flags = fcntl(diag[1], F_GETFL);
        assert(flags >= 0 && !fcntl(diag[1], F_SETFL, flags | O_NONBLOCK));
        while (write(diag[1], "x", 1) == 1) {}
        assert(errno == EAGAIN && !fcntl(diag[1], F_SETFL, flags));
    }
    assert(dup2(blocked ? STDOUT_FILENO : diag[1], STDERR_FILENO) == STDERR_FILENO);
    char *explicit_one[15] = {0};
    if (getenv("GH_TEST_ONE_CPU") || getenv("GH_TEST_512")) {
        assert(argc <= 10);
        memcpy(explicit_one, argv, (size_t)argc * sizeof *argv);
        if (getenv("GH_TEST_ONE_CPU")) {
            explicit_one[argc++] = "--cpus";
            explicit_one[argc++] = "1";
        }
        if (getenv("GH_TEST_512")) {
            explicit_one[argc++] = "--mem-mb";
            explicit_one[argc++] = "512";
        }
        argv = explicit_one;
    }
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
    else if (IS("blk-header") || IS("blk-status") || IS("blk-rw-status") ||
             IS("blk-direction") || IS("blk-rw-direction")) {
        assert(strstr(line, "gh-linux: virtio-blk ") == line && strstr(line, "desc=4 total_bytes=512 type="));
        assert(strstr(line, IS("blk-header") ? "header" : strstr(mode, "status") ? "status" : "data direction"));
    } else if (IS("blk-loop") || IS("blk-gpa") || IS("blk-bounds")) {
        assert(strstr(line, "gh-linux: virtio-blk ") == line && strstr(line, " flags="));
        assert(strstr(line, IS("blk-loop") ? "descriptor loop" : "buffer address"));
    } else if (!rc || blocked) assert(n == 0);
    else {
        assert(n > 0 && strstr(line, "gh-linux: ") == line);
        if (!strncmp(mode, "boot-", 5)) {
            const char *expected = IS("boot-clock") ? "gh-linux: clock_gettime(CLOCK_REALTIME, &ts) (0x5)\n" :
                reads ? "gh-linux: getrandom (0x5)\n" : "gh-linux: host UTC (0x22)\n";
            assert(n == (ssize_t)strlen(expected) && !strcmp(line, expected));
        }
        if (!strncmp(mode, "share-", 6) && !IS("share-all") && !IS("share-image"))
            assert(strstr(line, "--share-ro"));
        if (IS("data-bad")) assert(strstr(line, "--data-disk"));
        if (IS("data-unaligned")) assert(strstr(line, "--data-disk file, 512-byte aligned"));
        if (IS("data-alias")) assert(strstr(line, "--data-disk aliases"));
        if (IS("bad") && !strcmp(argv[1], "missing")) assert(strstr(line, "open Image (0x2)"));
        if (IS("bad") && !strcmp(argv[2], "missing")) assert(strstr(line, "open initramfs (0x2)"));
        if (IS("bad") && !strcmp(argv[2], "initrd") && !strcmp(argv[1], "Image"))
            assert(strstr(line, "Image header or initramfs size (0x16)"));
        if (IS("blk-rw-denied")) assert(strstr(line, "open --disk-rw"));
        if (IS("blk-conflict") || IS("blk-rw-conflict")) assert(strstr(line, "only one"));
        if (IS("blk-rw-exit-error")) assert(strstr(line, "fsync disk"));
        if (IS("absent")) assert(strstr(line, "Open") && strstr(line, "0xffffffff"));
        if (IS("denied")) assert(strstr(line, "Open") && strstr(line, "0x1"));
        if (IS("collision")) assert(strstr(line, "Create (0xe00002bc)"));
        if (IS("start")) assert(strstr(line, "Start (0x1)"));
        if (IS("smp-count")) assert(strstr(line, "Start CPUs (0x1)"));
        if (IS("smp-four-count")) assert(strstr(line, "Start CPUs (0x3)"));
        if (IS("smp-four-extra")) assert(strstr(line, "Start CPUs (0x5)"));
        if (IS("smp-four-join")) assert(strstr(line, "pthread_join vCPU"));
        if (fail_cpu) assert(strstr(line, "pthread_create vCPU"));
        if (IS("smp-error")) assert(strstr(line, "Run (0x1)"));
        if (IS("mem-bad")) assert(strstr(line, "--mem-mb") && strstr(line, "512") && strstr(line, "2048"));
        if (IS("mem-length")) assert(strstr(line, "RAM length"));
        if (IS("mem-address")) assert(strstr(line, "RAM address"));
        if (IS("mem-map") || IS("mem-unmap")) assert(strstr(line, "map RAM"));
        if (IS("mem-create")) assert(strstr(line, "Create (0xe00002bc)"));
        if (IS("mem-nomem")) {
            char expected[256];
            snprintf(expected, sizeof expected, "gh-linux: Create (0xe00002bd)\n"
                     "gh-linux: Could not back %zu MiB of guest RAM. "
                     "Retry after host memory pressure falls or reduce --mem-mb.\n", ram >> 20);
            assert(!strcmp(line, expected));
        }
        if (IS("mem-noresources")) assert(!strcmp(line, "gh-linux: Create (0xe00002be)\n"));
        if (IS("mem-cap")) assert(strstr(line, "initramfs size"));
        if (IS("cpu-bad")) assert(strstr(line, "specify --cpus 1, 2 or 4 once"));
        if (IS("cpus")) assert(strstr(line, "Start CPUs (0x2)"));
        if (IS("trap")) assert(strstr(line, "Run (0x1)"));
        if (IS("reset")) assert(strstr(line, "RM exit (0x2)"));
        if (IS("hvc-ring")) assert(strstr(line, "Ring (0x1)"));
        if (IS("stop")) assert(strstr(line, "Stop (0x1)"));
        if (IS("close")) assert(strstr(line, "Close (0x1)"));
    }
    return rc;
}

static void chosen_tests(void)
{
    uint8_t *mem = calloc(1, dt + unit);
    assert(mem);
    if (IS("legacy")) {
        for (requested = 1; requested <= 2; ++requested) {
            for (unsigned mask = 0; mask < 8; ++mask) {
                hvc = mask & 1;
                slot_disk()->config.sectors = mask & 2 ? 2 : 0;
                net_fd = mask & 4 ? 5 : -1;
                memset(parcel, 0, sizeof parcel);
                memset(mem + dt, 0, unit);
                assert(prepare_trees(mem + dt, 5, (struct named_boot){0}));
                assert(fwrite(parcel + unit, unit, 1, stdout) == 1);
                assert(fwrite(mem + dt, unit, 1, stdout) == 1);
            }
        }
        free(mem);
        return;
    }
    assert(prepare_trees(mem + dt, 5, (struct named_boot){0}));
    dump("legacy.dtb", mem + dt);
    dump("legacy-rm.dtb", parcel + unit);
    assert(prepare(mem, 5));
    dump("first.dtb", mem + dt);
    dump("rm.dtb", parcel + unit);
    assert(prepare(mem, 5) && clocks == 2 && reads == 6);
    dump("second.dtb", mem + dt);
    dump("rm2.dtb", parcel + unit);

    uint8_t bytes[33] = {0};
    struct named_boot boot = {.rng_seed = bytes, .rng_seed_len = 32};
    assert(prepare_trees(mem + dt, 5, boot));
    dump("seed.dtb", mem + dt);
    assert(!build_tree(&boot, mem + dt, unit, ram_bytes, 0, 0, 1, 33, "test"));
    boot.rng_seed_len = 0;
    assert(!prepare_trees(mem + dt, 5, boot));
    boot.rng_seed_len = 31;
    assert(!prepare_trees(mem + dt, 5, boot));
    boot.rng_seed_len = 33;
    assert(!prepare_trees(mem + dt, 5, boot));
    boot.rng_seed = NULL;
    assert(!prepare_trees(mem + dt, 5, boot));
    boot.rng_seed_len = 0;
    boot.utc_seconds = "1798711200";
    assert(prepare_trees(mem + dt, 5, boot));
    dump("time.dtb", mem + dt);
    const char *bad[] = {"", "-1", "1704067199", "4102444801", "179871120", "17987112000",
                         "+798711200", "179871120/", "179871120:", "9999999999", "1798711200 "};
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; ++i) {
        boot.utc_seconds = bad[i];
        assert(!prepare_trees(mem + dt, 5, boot));
    }
    free(mem);
}

int main(int argc, char **argv)
{
    assert(argc == 4 || argc == 5);
    mode = argv[3];
    if (!strncmp(mode, "data-", 5)) {
        int before = fd_count(), all = IS("data-all"), sparse = IS("data-run");
        char number[32];
        if (all) {
            assert(!socketpair(AF_UNIX, SOCK_DGRAM, 0, pair));
            snprintf(number, sizeof number, "%d", pair[0]);
        }
        char *args[] = {argv[0], argv[1], argv[2], "--data-disk", argv[4], "--disk-rw", "rw.img",
                        "--seed-ro", "disk.img", "--share-ro", "export", "--console", "--net-fd", number, NULL};
        int count = all ? 14 : sparse ? 7 : 9;
        if (IS("data-twice")) args[5] = "--data-disk";
        if (IS("data-missing")) count = 4;
        int syntax = IS("data-twice") || IS("data-missing");
        assert(checked_launch(count, args, 0) == (syntax ? 2 : !sparse));
        if (all) close(pair[1]);
        assert(starts == (all || sparse) && creates == starts && stops == starts && closes == starts);
        assert(runs == 2 * sparse && !data_disk() && fd_count() == before);
        assert(sync_calls == (syntax ? 0 : starts ? 3 : 1));
        return 0;
    }
    if (!strncmp(mode, "share-", 6)) {
        int master = -1, slave = -1;
        if (share_fault()) {
            assert(setsid() > 0 && !openpty(&master, &slave, NULL, NULL, NULL));
            assert(!ioctl(slave, TIOCSCTTY, 0));
            assert(dup2(slave, 0) == 0 && dup2(slave, 1) == 1);
        }
        int before = fd_count();
        int all = IS("share-all"), run_share = IS("share-run") || share_fault();
        int syntax = IS("share-missing") || IS("share-empty") || IS("share-twice");
        char number[32];
        if (all) {
            assert(!socketpair(AF_UNIX, SOCK_DGRAM, 0, pair));
            snprintf(number, sizeof number, "%d", pair[0]);
        }
        char *args[] = {argv[0], argv[1], argv[2], "--share-ro", IS("share-empty") ? "" : argv[4],
                        "--disk-rw", "rw.img", "--seed-ro", "disk.img", "--console", "--net-fd", number, NULL};
        if (IS("share-twice")) args[5] = "--share-ro";
        int count = all ? 12 : IS("share-twice") ? 7 : IS("share-missing") ? 4 : 5;
        struct termios saved, restored;
        if (share_fault()) {
            assert(!tcgetattr(slave, &saved));
            args[count++] = "--raw-console";
        }
        assert(checked_launch(count, args, 0) == (syntax ? 2 : !IS("share-run")));
        if (share_fault()) {
            assert(termination_signal == SIGTERM && !outstanding && unmaps == 1);
            assert(!tcgetattr(slave, &restored));
            assert(saved.c_lflag == restored.c_lflag && saved.c_iflag == restored.c_iflag &&
                   saved.c_oflag == restored.c_oflag && saved.c_cflag == restored.c_cflag &&
                   !memcmp(saved.c_cc, restored.c_cc, sizeof saved.c_cc));
            assert(!(fcntl(slave, F_GETFL) & O_NONBLOCK));
        }
        if (all) close(pair[1]);
        assert(starts == (all || run_share) && stops == starts && closes == starts);
        assert((runs > 0) == run_share && fd_count() == before);
        assert(!share.dev.type && share_root.fd == -1);
        if (share_fault()) {
            assert(signal(SIGHUP, SIG_IGN) != SIG_ERR); // Closing the controlling PTY.
            close(slave);
            close(master);
        }
        for (unsigned i = 0; i < P9_MAX_FIDS; ++i) assert(!share.session.fids.slots[i].live);
        return 0;
    }
    if (!strncmp(mode, "seed-", 5)) {
        assert(argc == 5);
        int tree = IS("seed-start") || IS("seed-none");
        int syntax = IS("seed-ro") || IS("seed-only") || IS("seed-twice") || IS("seed-missing");
        char *args[] = {argv[0], argv[1], argv[2], IS("seed-ro") ? "--disk" : "--disk-rw", "rw.img",
                        "--cpus", tree ? argv[4] : "1", "--seed-ro", IS("seed-bad") ? argv[4] : "disk.img",
                        "--seed-ro", "disk.img", NULL};
        if (IS("seed-only")) args[3] = "--seed-ro";
        int count = IS("seed-only") ? 5 : IS("seed-none") ? 7 : IS("seed-missing") ? 8 : IS("seed-twice") ? 11 : 9;
        args[count] = NULL;
        assert(checked_launch(count, args, 0) == (syntax ? 2 : !IS("seed-run")));
        assert(starts == (tree || IS("seed-run")) && stops == starts && closes == starts && unmaps == starts);
        assert(runs == (IS("seed-run") ? 2 : 0));
        assert(files == (syntax ? 0 : IS("seed-bad") ? 2 : (IS("seed-none") || IS("seed-image")) ? 3 : 4));
        for (int i = 0; i < files; ++i)
            if (opened[i] >= 0) assert(fcntl(opened[i], F_GETFD) == -1 && errno == EBADF);
        for (const struct block_route *r = block_routes(); r->disk; ++r)
            assert(!r->disk->config.sectors && !r->disk->dev.shared && !r->disk->route);
        return 0;
    }
    if (IS("chosen") || IS("legacy")) {
        chosen_tests();
        return 0;
    }
    if (!strncmp(mode, "boot-", 5)) {
        assert(checked_launch(3, argv, 0) == 1);
        assert(clocks == 1 && reads == (IS("boot-error") || IS("boot-zero") ? 3 : 0));
        assert(!starts && !runs && stops == 1 && unmaps == 1 && closes == 1);
        return 0;
    }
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
    if (IS("mem-bad")) {
        char *args[] = {argv[0], argv[1], argv[2], "--mem-mb", argv[4], "--mem-mb", "1024", NULL};
        int duplicate = argc == 5 && !strcmp(argv[4], "512");
        assert(checked_launch(duplicate ? 7 : argc, args, 0) == 2);
        assert(!files && !opens && !creates);
        return 0;
    }
    if (!strncmp(mode, "mem-", 4)) {
        assert(argc == 5 && !socketpair(AF_UNIX, SOCK_DGRAM, 0, pair));
        ram = strtoull(argv[4], NULL, 10) << 20;
        char number[32];
        snprintf(number, sizeof number, "%d", pair[0]);
        char *leading[] = {argv[0], "--net-fd", number, argv[1], argv[2], "--mem-mb", argv[4],
                           "--disk", "disk.img", NULL};
        char *trailing[] = {argv[0], argv[1], argv[2], "--disk", "disk.img", "--mem-mb", argv[4],
                            "--net-fd", number, NULL};
        int ok = IS("mem-leading") || IS("mem-trailing");
        int create = ok || IS("mem-create") || IS("mem-nomem") || IS("mem-noresources");
        assert(checked_launch(9, IS("mem-trailing") ? trailing : leading, 0) == !ok);
        assert(!probe && probes == (create || IS("mem-address") || IS("mem-unmap")) && creates == create);
        assert(opens == create && releases == create && closes == create);
        assert(starts == ok && stops == ok && unmaps == ok && runs == ok);
        assert(files == 3 && fcntl(pair[0], F_GETFD) == -1 && errno == EBADF);
        for (int i = 0; i < files; ++i)
            assert(opened[i] >= 0 && fcntl(opened[i], F_GETFD) == -1 && errno == EBADF);
        close(pair[1]);
        return 0;
    }
    if (IS("cpu-bad")) {
        char *args[] = {argv[0], argv[1], argv[2], "--cpus", argv[4], "--cpus", "2", NULL};
        int duplicate = argc == 5 && (!strcmp(argv[4], "1") || !strcmp(argv[4], "4"));
        assert(checked_launch(duplicate ? 7 : argc, args, 0) == 2);
        assert(!opens && !creates);
        return 0;
    }
    if (!strncmp(mode, "smp-", 4)) {
        assert(GUEST_UART == 0x09000000 && GUEST_VIRTIO == 0x0a000000);
        int four = !strncmp(mode, "smp-four", 8);
        fail_cpu = IS("smp-spawn") ? 1 : IS("smp-four-spawn2") ? 2 : IS("smp-four-spawn3") ? 3 : 0;
        assert(!socketpair(AF_UNIX, SOCK_DGRAM, 0, pair));
        assert(!pipe(feed) && dup2(feed[0], STDIN_FILENO) == STDIN_FILENO);
        char number[32];
        snprintf(number, sizeof number, "%d", pair[0]);
        char *args[] = {argv[0], "--net-fd", number, argv[1], argv[2],
                        IS("smp-one") ? "--disk" : "--disk-rw", IS("smp-one") ? "disk.img" : "rw.img",
                        "--console", "--cpus", IS("smp-one") ? "1" : four ? "4" : "2", NULL};
        assert(checked_launch(10, args, 0) == !(IS("smp-off") || IS("smp-one") || IS("smp-four")));
        assert(creates == 1 && starts == 1 && stops == 1 && unmaps == 1 && closes == 1);
        assert(requested == (IS("smp-one") ? 1u : four ? 4u : 2u));
        int mismatch = IS("smp-count") || IS("smp-four-count") || IS("smp-four-extra");
        assert(spawned == (mismatch ? 0 : fail_cpu ? fail_cpu : requested));
        for (unsigned i = 0; i < 4; ++i)
            assert(steps[i] == (i >= spawned || IS("smp-one") ? 0 : fail_cpu ? 1 : 9));
        close(pair[1]);
        close(feed[0]);
        close(feed[1]);
        return 0;
    }
    if (!strncmp(mode, "net-", 4)) {
        int bad = IS("net-bad") || IS("net-pipe") || IS("net-stream") || IS("net-unconnected") || IS("net-closed") ||
                  IS("net-duplicate") || IS("net-missing");
        if (IS("net-pipe"))
            assert(!pipe(pair));
        else if (IS("net-unconnected")) {
            pair[0] = socket(AF_UNIX, SOCK_DGRAM, 0);
            pair[1] = -1;
        } else
            assert(!socketpair(AF_UNIX, IS("net-stream") ? SOCK_STREAM : SOCK_DGRAM, 0, pair));
        assert(pair[0] >= 3);
        if (IS("net-shutdown")) assert(!shutdown(pair[0], SHUT_RD));
        if (IS("net-closed")) {
            int fd = fcntl(pair[0], F_DUPFD, 100);
            assert(fd >= 100 && !close(fd));
            close(pair[0]);
            pair[0] = fd;
        }
        char number[32];
        snprintf(number, sizeof number, "%d", pair[0]);
        char *args[] = {argv[0],  argv[1],    argv[2],     "--net-fd", IS("net-bad") ? argv[4] : number,
                        "--disk", "disk.img", "--console", NULL};
        int count = IS("net-all") || IS("net-spawn") ? 8 : IS("net-disk") ? 7 : IS("net-missing") ? 4 : 5;
        if (IS("net-hvc")) {
            args[5] = "--console";
            count = 6;
        }
        if (IS("net-duplicate")) {
            args[5] = "--net-fd";
            args[6] = number;
            count = 7;
        }
        int error = IS("net-peer") || IS("net-ring") || IS("net-int") || IS("net-term") || IS("net-spawn");
        assert(checked_launch(count, args, 0) == (bad ? 2 : error));
        assert(opens == !bad && creates == !bad && starts == !bad);
        assert(closes == !bad && stops == !bad && unmaps == !bad);
        if (!bad) assert(net_fd == pair[0]);
        if (IS("net-peer")) assert(runs == 2 && net_bells == 1);
        if (IS("net-spawn")) assert(!runs);
        if (IS("net-shutdown")) {
            struct timespec end;
            assert(!clock_gettime(CLOCK_MONOTONIC, &end));
            long us = (end.tv_sec - shutdown_start.tv_sec) * 1000000 + (end.tv_nsec - shutdown_start.tv_nsec) / 1000;
            fprintf(stderr, "SHUT_RD recv attempts in 100 ms = %d, teardown = %ld us\n", receives, us);
            assert(us >= 0 && us < 500000);
            assert(receives > 0 && receives <= 10);
        }
        if (net_fd >= 0)
            assert(fcntl(pair[0], F_GETFD) == -1 && errno == EBADF);
        else if (!IS("net-closed"))
            close(pair[0]);
        if (pair[1] >= 0 && !IS("net-peer")) close(pair[1]);
        return 0;
    }
    if (!strncmp(mode, "blk-", 4)) {
        assert(argc == 5);
        int rw = !strncmp(mode, "blk-rw-", 7);
        int conflict = IS("blk-conflict") || IS("blk-rw-conflict");
        char *args[] = {argv[0], argv[1], argv[2], rw ? "--disk-rw" : "--disk", argv[4],
                        conflict ? (rw ? "--disk" : "--disk-rw") : "--console", argv[4], NULL};
        int bad = conflict || IS("blk-bad") || IS("blk-rw-bad") || IS("blk-rw-denied");
        int cancelled = IS("blk-term") || IS("blk-int") || IS("blk-rw-term") || IS("blk-rw-int");
        assert(checked_launch(conflict ? 7 : IS("blk-both") ? 6 : 5, args, 0) ==
               (conflict ? 2 : bad || cancelled || IS("blk-rw-exit-error")));
        assert(opens == !bad && creates == !bad && starts == !bad);
        assert(closes == !bad && unmaps == !bad && atomic_load(&stops) == !bad);
        if (rw && !bad)
            assert(sync_calls == request_syncs() + 1);
        else assert(!sync_calls);
        assert(!slot_disk()->config.sectors && !slot_disk()->writable && !slot_disk()->dev.shared && !slot_disk()->dev.config);
        if (!bad) assert(runs == (cancelled ? 1 : 3) && slot_disk()->fd == -1);
        if (files && opened[0] >= 0) assert(fcntl(opened[0], F_GETFD) == -1 && errno == EBADF);
        if (IS("blk-rw-out")) {
            mode = "large-requests";
            check_block_routes();
            chunk_error(false, false);
            chunk_error(false, true);
            chunk_error(true, true);
            segment_limit(false);
            segment_limit(true);
            large_requests();
        }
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
