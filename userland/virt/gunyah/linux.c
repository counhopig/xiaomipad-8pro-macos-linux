// SPDX-License-Identifier: BSD-2-Clause-Patent
// Optional SMP and hvc0 example. Sign with com.apple.security.hypervisor.
#include "../GuestTree.h"
#include "diagnostic.h"
#include "../../../drivers/soc/virt/Sm8750GunyahNamed.h"
#include <errno.h>
#include <stdatomic.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <pthread.h>
#include <signal.h>
#include <termios.h>
#include <sys/mman.h>
#include <unistd.h>
#include <time.h>
#ifdef __APPLE__
#include <stdlib.h>
#else
#include <sys/random.h>
#endif

int gh_open(uint32_t *), gh_stop(uint32_t), gh_close(uint32_t);
int gh_create(uint32_t, uint64_t, uint64_t);
int gh_start(uint32_t, const void *, size_t, uint64_t *);
int gh_run(uint32_t, uint32_t, struct Sm8750GunyahEvent *);

enum { unit = SM8750_GUNYAH_CHUNK, dt = 128 << 20, initrd = 256 << 20, archive_cap = 256 << 20 };
enum { min_mb = 512, max_mb = 2048 };
// Keep the default layout and cap the exclusive guest end at 4 GiB.
static uint64_t ram_bytes = (uint64_t)min_mb << 20;
static uint8_t parcel[2 * unit];
static uint32_t client;
static unsigned requested = 1;
static pthread_t waiter;
static atomic_int finished;
static sigset_t signals;
static int raw_console;
static int hvc, net_fd = -1;
static int termination_signal;
static int stopped, wakeup[2] = {-1, -1};

static int report(const char *step, unsigned long long code)
{
    static atomic_flag sent = ATOMIC_FLAG_INIT;
    if (atomic_flag_test_and_set(&sent)) return 1;
    char line[256];
    int n = snprintf(line, sizeof line, "gh-linux: %s (%#llx)\n", step, code);
    if (n > 0 && (size_t)n < sizeof line) diagnostic(line, (size_t)n);
    return 1;
}
static int check(const char *step, int rc) { return rc && report(step, (unsigned)rc); }
#define SYS(call) ((call) < 0 && report(#call, errno))
#define LOAD(fd, dst, len) (errno = 0, read(fd, dst, len) == (len) || !report("read " #fd, errno ? errno : EIO))
static off_t regular_size(int fd)
{
    struct stat st;
    return !SYS(fstat(fd, &st)) && S_ISREG(st.st_mode) ? st.st_size : 0;
}

static int boot_seed(uint8_t *seed)
{
#ifdef __APPLE__
    arc4random_buf(seed, guest_seed_bytes);
#else
    for (size_t done = 0; done < guest_seed_bytes;) {
        ssize_t n = getrandom(seed + done, guest_seed_bytes - done, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return !report("getrandom", n ? errno : EIO);
        done += (size_t)n;
    }
#endif
    return 1;
}

static void finish(int ok);
static int transmit(const uint8_t *data, size_t bytes);
#include "console.h"
#include "blk.h"
#include "net.h"
#include "p9_dev.h"

static struct gh_fs_root share_root = {.fd = -1};
static struct p9_dev share;
static pthread_mutex_t share_lock = PTHREAD_MUTEX_INITIALIZER;

static void share_interrupt(struct device *d)
{
    (void)d;
    if (check("Ring", gh_ring(client, GUEST_BELL + guest_share_slot))) failed = 1;
}

static int access_share(struct Sm8750GunyahEvent *e)
{
    uint32_t at = e->address & 4095;
    bool read_config = at >= 0x100 && e->event == kSm8750GunyahEventRead;
    if (e->width != 4 && !(read_config && (e->width == 1 || e->width == 2))) return 0;
    if (!read_config && (at & 3)) return 0;
    // Synchronous filesystem calls never hold the console/block/net lock.
    pthread_mutex_lock(&share_lock);
    if (e->event == kSm8750GunyahEventRead) {
        e->value = virtio_read(&share.dev, at, e->width);
    } else if (e->event == kSm8750GunyahEventWrite) {
        virtio_write(&share.dev, at, (uint32_t)e->value);
        e->value = 0;
    } else failed = 1;
    pthread_mutex_unlock(&share_lock);
    return !failed;
}

static const struct block_route *block_routes(void)
{
    static struct gh_blk primary, seed, data;
    static const struct block_route routes[] = {
        {1, "piano-gh-linux", &primary},
        {guest_seed_slot, "piano-gh-seed", &seed},
        {guest_data_slot, "piano-gh-data", &data},
        {0}
    };
    return routes;
}

static int prepare_trees(uint8_t *out, off_t n, struct named_boot boot)
{
    // dev 95acd47e examples/check.rs handoff: x0 = 0x88000000, x1..3 = 0, branch to 0x80000000.
    _Static_assert(GUEST_RAM == 0x80000000 && GUEST_RAM + dt == 0x88000000, "entry addresses");
    const uint32_t entry[] = {0xd2b10000, 0xaa1f03e1, 0xaa1f03e2, 0xaa1f03e3, 0xd2b00004, 0xd61f0080};
    memcpy(parcel, entry, sizeof entry);
    boot.image = 0x40200000;
    boot.initrd = GUEST_RAM + initrd;
    boot.end = boot.initrd + (uint64_t)n;
    boot.slots = hvc | (net_fd >= 0) << 2;
    if (share_root.fd >= 0) boot.slots |= 1u << guest_share_slot;
    enum { slots = guest_data_slot + 1 };
    _Static_assert(slots <= 32, "slot mask width");
    for (const struct block_route *r = block_routes(); r->disk; ++r) {
        if (r->slot >= slots) return 0;
        if (r->disk->config.sectors) boot.slots |= 1u << r->slot;
    }
    return build_tree(&boot, parcel + unit, unit, sizeof parcel, 0, SM8750_GUNYAH_RAM_LABEL, requested, slots, NULL) &&
           build_tree(&boot, out, unit, ram_bytes, 0, 0, requested, slots,
                      hvc ? "earlycon=uart8250,mmio32,0x09000000 console=hvc0 rdinit=/init" :
                      "earlycon=uart8250,mmio32,0x09000000 keep_bootcon rdinit=/init");
}

static int prepare(uint8_t *mem, off_t n)
{
    struct timespec ts;
    uint8_t seed[guest_seed_bytes];
    char utc[guest_utc_digits + 1];
    if (SYS(clock_gettime(CLOCK_REALTIME, &ts))) return 0;
    if (ts.tv_sec < GUEST_UTC_MIN || ts.tv_sec > GUEST_UTC_MAX)
        return !report("host UTC", ERANGE);
    if (snprintf(utc, sizeof utc, "%lld", (long long)ts.tv_sec) != guest_utc_digits || !boot_seed(seed))
        return 0;
    struct named_boot boot = {.rng_seed = seed, .rng_seed_len = sizeof seed, .utc_seconds = utc};
    return prepare_trees(mem + dt, n, boot);
}

// The waiter hangs up the pipe even if Stop must wait for a running vCPU.
static int transmit(const uint8_t *data, size_t bytes)
{
    struct pollfd fds[] = {{STDOUT_FILENO, POLLOUT, 0}, {wakeup[0], POLLIN, 0}};
    while (bytes) {
        ssize_t n = write(STDOUT_FILENO, data, bytes);
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (SYS(poll(fds, 2, -1)) || fds[1].revents) return 0;
            continue;
        }
        if (n <= 0) return !report("stdout", n ? errno : EIO);
        data += n;
        bytes -= (size_t)n;
    }
    return 1;
}

static int run(unsigned index)
{
    struct Sm8750GunyahEvent e = {0};
    while (!finished && !failed) {
        int rc = gh_run(client, index, &e);
        if (finished) return 0; // Stop may abort a peer's outstanding Run.
        if (check("Run", rc)) return 0;
        if (e.event == kSm8750GunyahEventNone) continue;
        if (e.event == kSm8750GunyahEventExit) return e.value == kSm8750GunyahExitOff || !report("RM exit", e.value);
        if (net_fd >= 0 && e.address >= NET_BASE && e.address < NET_BASE + 4096) {
            if (!access_net(&e)) break;
            continue;
        }
        if (share.dev.type && (e.address - GUEST_VIRTIO) / 4096 == guest_share_slot) {
            if (!access_share(&e)) break;
            continue;
        }
        struct gh_blk *blk = find_block(block_routes(), e.address);
        if (blk) {
            if (!access_block(blk, &e)) break;
            continue;
        }
        if (hvc && e.address >= GUEST_VIRTIO && e.address < GUEST_VIRTIO + 4096) {
            if (!access_console(&e)) break;
            continue;
        }
        if (e.address < GUEST_UART || e.address >= GUEST_UART + 32) break;
        if (e.event == kSm8750GunyahEventRead) {
            e.value = e.address == GUEST_UART + 20 ? 0x60 : 0;
        } else if (e.event == kSm8750GunyahEventWrite) {
            if (e.address == GUEST_UART) {
                pthread_mutex_lock(&lock);
                int ok = transmit((const uint8_t *)&e.value, 1);
                pthread_mutex_unlock(&lock);
                if (!ok) break;
            }
            e.value = 0;
        } else break;
    }
    if (!finished) report("MMIO event", e.event);
    return 0;
}

// Elect one result before waking Stop. A blocked peer may need the pipe
// hangup or a kernel kick before it can return from transmit or Run.
static void finish(int ok)
{
    int pending = 0;
    if (atomic_compare_exchange_strong(&finished, &pending, ok ? 1 : -1))
        pthread_kill(waiter, SIGUSR1);
}

static void *runner(void *arg)
{
    finish(run(*(unsigned *)arg));
    return NULL;
}

static int run_cpus(void)
{
    pthread_t threads[4];
    unsigned indices[4], count = 0;
    int ok = 1;
    while (count < requested && !finished) {
        indices[count] = count;
        if (check("pthread_create vCPU", pthread_create(&threads[count], NULL, runner, &indices[count]))) {
            ok = 0;
            finish(0);
            break;
        }
        ++count;
    }
    while (count)
        if (check("pthread_join vCPU", pthread_join(threads[--count], NULL))) ok = 0;
    return ok && finished == 1;
}

// Stop must be callable while Run sleeps in the kernel.
static void *wait_stop(void *unused)
{
    (void)unused;
    int sig = 0, error = sigwait(&signals, &sig);
    if (error || sig != SIGUSR1) finished = -1;
    close(wakeup[1]);
    stopped = !check("Stop", gh_stop(client)) && !check("sigwait", error);
    if (!error && sig != SIGUSR1) termination_signal = sig;
    return NULL;
}

static int serve(uint8_t *mem, int flags)
{
    struct region shared = {mem, GUEST_RAM, ram_bytes};
    if (share_root.fd >= 0) {
        if (SYS(p9_dev_init(&share, share_root, "host", &shared, share_interrupt))) {
            finish(0);
            return 0;
        }
        share_root.fd = -1; // Owned by the device until all vCPUs have joined.
    }
    console.shared = net.shared = &shared;
    for (const struct block_route *r = block_routes(); r->disk; ++r)
        if (r->disk->config.sectors) r->disk->dev.shared = &shared;
    pthread_t reader, receiver, watcher;
    struct sigaction previous;
    int watching = 0;
    int listening = 0;
    int started = 0, ok = 0;
    int ready = !raw_console || start_resize(&previous);
    int connected = hvc && ready && !SYS(pipe(kick));
    if (!hvc || connected) {
        if (!hvc || (!fcntl(kick[0], F_SETFL, O_NONBLOCK) &&
                     !fcntl(kick[1], F_SETFL, O_NONBLOCK) &&
                     !fcntl(STDIN_FILENO, F_SETFL, flags | O_NONBLOCK) &&
                     !check("pthread_create reader", pthread_create(&reader, NULL, receive, NULL)))) {
            started = hvc;
            if (net_fd >= 0)
                listening = !check("pthread_create net", pthread_create(&receiver, NULL, net_receive, NULL));
            if (raw_console)
                watching = !check("pthread_create WINCH", pthread_create(&watcher, NULL, watch_size, NULL));
            if ((!raw_console || watching) && (net_fd < 0 || listening)) ok = run_cpus();
        }
        else report("console fcntl", errno);
    }
    if (!ok) finish(0);
    if (watching) {
        // finished is set even if a full pipe coalesces the shutdown byte.
        while (write(resize_pipe[1], "q", 1) < 0 && errno == EINTR) {}
        if (check("pthread_join WINCH", pthread_join(watcher, NULL))) ok = 0;
    }
    if (resize_fd >= 0) {
        if (SYS(sigaction(SIGWINCH, &previous, NULL))) ok = 0;
        resize_fd = -1;
        close(resize_pipe[1]);
        close(resize_pipe[0]);
    }
    if (listening && check("pthread_join net", pthread_join(receiver, NULL))) ok = 0;
    if (started && check("pthread_join reader", pthread_join(reader, NULL))) ok = 0;
    if (connected) {
        close(kick[0]);
        close(kick[1]);
        if (!raw_console && SYS(fcntl(STDIN_FILENO, F_SETFL, flags))) ok = 0;
    }
    if (share.dev.type && SYS(p9_dev_close(&share))) ok = 0;
    return ok && !failed;
}

static int foreground(void)
{
    struct stat in, out;
    return !fstat(STDIN_FILENO, &in) && !fstat(STDOUT_FILENO, &out) &&
           S_ISCHR(in.st_mode) && S_ISCHR(out.st_mode) && in.st_rdev == out.st_rdev &&
           tcgetpgrp(STDIN_FILENO) == getpgrp() && tcgetpgrp(STDOUT_FILENO) == getpgrp();
}

static int set_terminal(const struct termios *state)
{
    while (tcsetattr(STDIN_FILENO, TCSANOW, state))
        if (errno != EINTR) return !report("tcsetattr", errno);
    return 1;
}

static int enter_raw(struct termios *saved, int *restore)
{
    if (!foreground()) return !report("lost foreground terminal", ENOTTY);
    if (SYS(tcgetattr(STDIN_FILENO, saved))) return 0;
    *restore = 1; // tcsetattr can apply only part of the request.
    struct termios mode = *saved;
    cfmakeraw(&mode);
    mode.c_iflag &= ~(IXOFF | INPCK | IGNPAR);
    mode.c_cc[VMIN] = 1;
    mode.c_cc[VTIME] = 0;
    if (!set_terminal(&mode) || SYS(tcgetattr(STDIN_FILENO, &mode))) return 0;
    if ((mode.c_lflag & (ECHO | ICANON | ISIG | IEXTEN)) || (mode.c_oflag & OPOST) ||
        (mode.c_iflag & (IXON | IXOFF | ICRNL | INLCR | IGNCR | ISTRIP | PARMRK)) ||
        mode.c_cc[VMIN] != 1 || mode.c_cc[VTIME]) return !report("raw terminal", EIO);
    return 1;
}

static int boot(int image, int archive)
{
    // Even the smallest guest contains the entire archive. Both one-shot
    // reads fit in a signed 32-bit count, including on Darwin.
    _Static_assert(initrd + archive_cap <= ((uint64_t)min_mb << 20), "archive fits");
    _Static_assert(dt + unit <= initrd && archive_cap <= INT32_MAX, "boot layout");
    _Static_assert(((uint64_t)max_mb << 20) <= UINT64_MAX - GUEST_RAM, "guest end");
    off_t bytes = regular_size(image), n = regular_size(archive);
    uint64_t header[8];
    if (bytes < 64 || bytes > dt || n <= 0 || n > archive_cap || !LOAD(image, header, 64) ||
        memcmp(&header[7], "ARM\x64", 4) || header[1] || header[2] < (uint64_t)bytes ||
        header[2] > dt || (header[3] & 1)) return report("Image header or initramfs size", EINVAL);
    sigemptyset(&signals);
    sigaddset(&signals, SIGINT);
    sigaddset(&signals, SIGTERM);
    sigaddset(&signals, SIGUSR1);
    if (raw_console) {
        // Treat job control as shutdown. Never suspend with echo disabled.
        sigaddset(&signals, SIGHUP);
        sigaddset(&signals, SIGQUIT);
        sigaddset(&signals, SIGTSTP);
        sigaddset(&signals, SIGTTIN);
        sigaddset(&signals, SIGTTOU);
        sigaddset(&signals, SIGWINCH); // Block before spawning, then exclude from Stop.
    }
    if (check("pthread_sigmask signals", pthread_sigmask(SIG_BLOCK, &signals, NULL))) return 1;
    if (raw_console) sigdelset(&signals, SIGWINCH);
    if (ram_bytes > SIZE_MAX - unit) return report("RAM length", EOVERFLOW);
    size_t span = (size_t)ram_bytes + unit;
    void *hole = mmap(NULL, span, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (hole == MAP_FAILED || munmap(hole, span)) return report("map RAM", errno);
    // The aligned mapping must fit entirely inside the probed range.
    if ((uintptr_t)hole > UINTPTR_MAX - span) return report("RAM address", EOVERFLOW);
    uintptr_t address = ((uintptr_t)hole + (unit - 1)) & ~(uintptr_t)(unit - 1);
    int rc = gh_open(&client);
    if (rc) {
        report("Open type 1 Gunyah (hypervisor entitlement)", (unsigned)rc);
        return 1;
    }
    int ok = 0;
    rc = gh_create(client, ram_bytes, address);
    if (!check("Create", rc)) {
        uint64_t cpus = 0;
        int flags = fcntl(STDOUT_FILENO, F_GETFL);
        if (flags < 0) report("stdout F_GETFL", errno);
        int in = hvc ? fcntl(STDIN_FILENO, F_GETFL) : 0;
        uint8_t *mem = (uint8_t *)address;
        memcpy(mem, header, 64);
        if (flags >= 0 && (in >= 0 || !report("stdin F_GETFL", errno)) && LOAD(image, mem + 64, bytes - 64) &&
            LOAD(archive, mem + initrd, n) && (prepare(mem, n) || !report("build_tree", EINVAL)) &&
            !check("Start", gh_start(client, parcel, sizeof parcel, &cpus)) && (cpus == requested || !report("Start CPUs", cpus)) &&
            !SYS(pipe(wakeup)) && !check("pthread_create waiter", pthread_create(&waiter, NULL, wait_stop, NULL))) {
            struct termios saved;
            int restore = 0;
            int ready = !raw_console || enter_raw(&saved, &restore);
            if (ready && !SYS(fcntl(STDOUT_FILENO, F_SETFL, flags | O_NONBLOCK)))
                ok = serve(mem, in);
            else finish(0);
            if (check("pthread_join waiter", pthread_join(waiter, NULL)) || !stopped) ok = 0;
            else if (check("termination signal", termination_signal)) ok = 0;
            // Restore after all writers, including diagnostics on a shared fd.
            if (raw_console && SYS(fcntl(STDIN_FILENO, F_SETFL, in))) ok = 0;
            if (restore && !set_terminal(&saved)) ok = 0;
            if (SYS(fcntl(STDOUT_FILENO, F_SETFL, flags))) ok = 0;
        } else {
            if (wakeup[1] >= 0) close(wakeup[1]);
            gh_stop(client);
        }
        if (wakeup[0] >= 0) close(wakeup[0]);
        if (SYS(munmap((void *)address, ram_bytes))) ok = 0;
    } else if ((unsigned)rc == 0xe00002bd) { // kIOReturnNoMemory
        char line[160];
        int n = snprintf(line, sizeof line, "gh-linux: Could not back %u MiB of guest RAM. "
                         "Retry after host memory pressure falls or reduce --mem-mb.\n",
                         (unsigned)(ram_bytes >> 20));
        if (n > 0 && (size_t)n < sizeof line) diagnostic(line, (size_t)n);
    }
    if (check("Close", gh_close(client))) ok = 0;
    return !ok;
}

// Compare the actual open files, including hard links, before opening the VM.
static int attach_data(const char *path, int image, int archive)
{
    const struct block_route *routes = block_routes();
    int fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return report("open --data-disk", errno);
    struct stat data, other;
    int rc = 0;
    if (fstat(fd, &data)) rc = report("stat --data-disk", errno);
    else if (!S_ISREG(data.st_mode) || data.st_size <= 0 || data.st_size > (1LL << 40) ||
             data.st_size % SECTOR)
        rc = report("expected regular --data-disk file, 512-byte aligned, 512 B to 1 TiB", EINVAL);
    const int inputs[] = {image, archive,
                          routes[0].disk->config.sectors ? routes[0].disk->fd : -1,
                          routes[1].disk->config.sectors ? routes[1].disk->fd : -1};
    for (unsigned i = 0; !rc && i < sizeof inputs / sizeof inputs[0]; ++i) {
        if (inputs[i] < 0) continue;
        if (fstat(inputs[i], &other)) rc = report("stat --data-disk peer", errno);
        else if (data.st_dev == other.st_dev && data.st_ino == other.st_ino)
            rc = report("--data-disk aliases Image, initramfs, root or seed", EINVAL);
    }
    if (rc) close(fd);
    else attach_block(&routes[2], fd, data.st_size / SECTOR, true);
    return rc;
}

static int launch_image(int image, const char *path, const char *data)
{
    int archive = open(path, O_RDONLY | O_NONBLOCK);
    int rc = archive < 0 ? report("open initramfs", errno) : 0;
    if (!rc && data) rc = attach_data(data, image, archive);
    if (!rc) rc = boot(image, archive);
    if (archive >= 0) close(archive);
    return rc;
}

static int parse_memory(const char *value)
{
    _Static_assert(unit == (2 << 20), "even MiB must align to a Gunyah chunk");
    uint64_t mb = 0;
    for (; *value; ++value) {
        if (*value < '0' || *value > '9') return 0;
        unsigned digit = *value - '0';
        // Bound the next value before multiplying, even for very long input.
        if (mb > (max_mb - digit) / 10) return 0;
        mb = mb * 10 + digit;
    }
    if (mb < min_mb || (mb & 1)) return 0;
    ram_bytes = mb << 20;
    return 1;
}

static int attach_seed(const char *path)
{
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return report("open --seed-ro", errno);
    const struct block_route *routes = block_routes();
    struct stat root, seed;
    if (fstat(fd, &seed) || fstat(routes[0].disk->fd, &root)) {
        int error = errno;
        close(fd);
        return report("stat disk pair", error);
    }
    if (!S_ISREG(seed.st_mode) || seed.st_size <= 0 || seed.st_size > (1LL << 40) ||
        seed.st_size % SECTOR || (root.st_dev == seed.st_dev && root.st_ino == seed.st_ino)) {
        close(fd);
        return report("expected distinct regular --seed-ro file, 512-byte aligned, 512 B to 1 TiB", EINVAL);
    }
    attach_block(&routes[1], fd, seed.st_size / SECTOR, false);
    return 0;
}

static int launch_guest(int argc, char **argv)
{
    const char *path = NULL, *seed = NULL, *data = NULL, *directory = NULL;
    bool writable = false;
    if (argc >= 3 && !strcmp(argv[1], "--net-fd")) {
        if (!net_endpoint(argv[2])) return 2;
        argc -= 2;
        argv += 2;
    }
    int i = 3, seen_cpus = 0, seen_memory = 0;
    for (; i < argc; ++i) {
        if (!hvc && !strcmp(argv[i], "--console")) hvc = 1;
        else if (!hvc && !strcmp(argv[i], "--raw-console")) {
            raw_console = hvc = 1;
            if (!foreground()) return report("--raw-console needs one foreground terminal", ENOTTY);
        } else if (!strcmp(argv[i], "--mem-mb")) {
            if (seen_memory || ++i == argc || !parse_memory(argv[i])) {
                report("specify --mem-mb once with an even decimal value from 512 to 2048", EINVAL);
                return 2;
            }
            seen_memory = 1;
        } else if (!strcmp(argv[i], "--cpus")) {
            if (seen_cpus || ++i == argc ||
                (strcmp(argv[i], "1") && strcmp(argv[i], "2") && strcmp(argv[i], "4"))) {
                report("specify --cpus 1, 2 or 4 once", EINVAL);
                return 2;
            }
            seen_cpus = 1;
            requested = argv[i][0] - '0';
        } else if (net_fd < 0 && !strcmp(argv[i], "--net-fd") && i + 1 < argc) {
            if (!net_endpoint(argv[++i])) return 2;
        } else if (!strcmp(argv[i], "--share-ro")) {
            if (directory || ++i == argc || !*argv[i]) {
                report("specify --share-ro once with a host directory", EINVAL);
                return 2;
            }
            directory = argv[i];
        } else if (!data && i + 1 < argc && !strcmp(argv[i], "--data-disk") && *argv[i + 1]) {
            data = argv[++i];
        } else if (!seed && i + 1 < argc && !strcmp(argv[i], "--seed-ro")) {
            seed = argv[++i];
        } else if (i + 1 < argc && (!strcmp(argv[i], "--disk") || !strcmp(argv[i], "--disk-rw"))) {
            if (path) {
                report("specify only one of --disk and --disk-rw", EINVAL);
                return 2;
            }
            writable = !strcmp(argv[i], "--disk-rw");
            path = argv[++i];
        } else break;
    }
    if (i != argc || (seed && !writable)) {
        report("Usage: gh-linux [--net-fd N] Image initramfs [--mem-mb N] [--cpus 1|2|4] [--console|--raw-console] "
               "[--disk FILE | --disk-rw FILE [--seed-ro FILE]] [--data-disk FILE] [--share-ro DIR] (or --net-fd N last)",
               EINVAL);
        return 2;
    }
    if (path) {
        int fd = open(path, (writable ? O_RDWR : O_RDONLY) | O_NONBLOCK);
        if (fd < 0) return report(writable ? "open --disk-rw" : "open disk", errno);
        off_t size = regular_size(fd);
        if (size <= 0 || size > (1LL << 40) || size % SECTOR) {
            close(fd);
            return report(writable ? "expected regular --disk-rw file, 512-byte aligned, 512 B to 1 TiB" :
                                     "disk size", EINVAL);
        }
        attach_block(block_routes(), fd, size / SECTOR, writable);
    }
    int rc = seed ? attach_seed(seed) : 0;
    if (!rc && directory) {
        int fd = open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        struct stat st;
        if (fd < 0) rc = report("open --share-ro directory", errno);
        else if (fstat(fd, &st)) {
            rc = report("stat --share-ro directory", errno);
            close(fd);
        } else share_root = (struct gh_fs_root){fd, st.st_dev, st.st_ino};
    }
    if (!rc) {
        int image = open(argv[1], O_RDONLY | O_NONBLOCK);
        rc = image < 0 ? report("open Image", errno) : launch_image(image, argv[2], data);
        if (image >= 0) close(image);
    }
    if (share_root.fd >= 0) {
        if (SYS(close(share_root.fd))) rc = 1;
        share_root.fd = -1;
    }
    for (const struct block_route *r = block_routes(); r->disk; ++r)
        if (r->disk->config.sectors && close_block(r->disk)) rc = 1;
    return rc;
}

int main(int argc, char **argv)
{
    sigset_t mask;
    if (check("save signals", pthread_sigmask(SIG_BLOCK, NULL, &mask))) return 1;
    struct sigaction ignore = {.sa_handler = SIG_IGN}, previous;
    sigemptyset(&ignore.sa_mask);
    if (sigaction(SIGPIPE, &ignore, &previous)) return report("signal SIGPIPE", errno);
    int rc = launch_guest(argc, argv);
    if (raw_console && SYS(sigaction(SIGPIPE, &previous, NULL))) rc = 1;
    if (net_fd >= 0) close(net_fd);
    if (raw_console && check("restore signals", pthread_sigmask(SIG_SETMASK, &mask, NULL))) rc = 1;
    return rc;
}
