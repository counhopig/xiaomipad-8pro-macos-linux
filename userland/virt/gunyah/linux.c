// SPDX-License-Identifier: BSD-2-Clause-Patent
// Single-vCPU optional hvc0 example. Sign with com.apple.security.hypervisor.
#include "../GuestTree.h"
#include "../../../drivers/soc/virt/Sm8750GunyahNamed.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>

int gh_open(uint32_t *), gh_stop(uint32_t), gh_close(uint32_t);
int gh_create(uint32_t, uint64_t, uint64_t);
int gh_start(uint32_t, const void *, size_t, uint64_t *);
int gh_run(uint32_t, uint32_t, struct Sm8750GunyahEvent *);

enum { unit = SM8750_GUNYAH_CHUNK, dt = 128 << 20, initrd = 256 << 20, ram = 512 << 20 };
static uint8_t parcel[2 * unit];
static uint32_t client;
static sigset_t signals;
static int hvc;
static int stopped, wakeup[2] = {-1, -1};

static off_t regular_size(int fd)
{
    struct stat st;
    return fd >= 0 && !fstat(fd, &st) && S_ISREG(st.st_mode) ? st.st_size : 0;
}

static int prepare(uint8_t *mem, off_t n)
{
    // dev 95acd47e examples/check.rs handoff: x0 = 0x88000000, x1..3 = 0, branch to 0x80000000.
    _Static_assert(GUEST_RAM == 0x80000000 && GUEST_RAM + dt == 0x88000000, "entry addresses");
    const uint32_t entry[] = {0xd2b10000, 0xaa1f03e1, 0xaa1f03e2, 0xaa1f03e3, 0xd2b00004, 0xd61f0080};
    memcpy(parcel, entry, sizeof entry);
    const struct named_boot boot = {0x40200000, GUEST_RAM + initrd, GUEST_RAM + initrd + n};
    return build_tree(&boot, parcel + unit, unit, sizeof parcel, 0, SM8750_GUNYAH_RAM_LABEL, 1, hvc, NULL) &&
           build_tree(&boot, mem + dt, unit, ram, 0, 0, 1, hvc,
                      hvc ? "earlycon=uart8250,mmio32,0x09000000 console=hvc0 rdinit=/init" :
                      "earlycon=uart8250,mmio32,0x09000000 keep_bootcon rdinit=/init");
}

// The waiter hangs up the pipe even if Stop must wait for a running vCPU.
static int transmit(const uint8_t *data, size_t bytes)
{
    struct pollfd fds[] = {{STDOUT_FILENO, POLLOUT, 0}, {wakeup[0], POLLIN, 0}};
    while (bytes) {
        ssize_t n = write(STDOUT_FILENO, data, bytes);
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (poll(fds, 2, -1) < 0 || fds[1].revents) return 0;
            continue;
        }
        if (n <= 0) return 0;
        data += n;
        bytes -= (size_t)n;
    }
    return 1;
}

#include "console.h"

static int run(void)
{
    struct Sm8750GunyahEvent e = {0};
    while (!gh_run(client, 0, &e)) {
        if (e.event == kSm8750GunyahEventNone) continue;
        if (e.event == kSm8750GunyahEventExit) return e.value == kSm8750GunyahExitOff;
        if (hvc && e.address >= GUEST_VIRTIO && e.address < GUEST_VIRTIO + 4096) {
            if (!access_console(&e)) break;
            continue;
        }
        if (e.address < GUEST_UART || e.address >= GUEST_UART + 32) break;
        if (e.event == kSm8750GunyahEventRead) {
            e.value = e.address == GUEST_UART + 20 ? 0x60 : 0;
        } else if (e.event == kSm8750GunyahEventWrite) {
            if (e.address == GUEST_UART && !transmit((const uint8_t *)&e.value, 1)) break;
            e.value = 0;
        } else break;
    }
    return 0;
}

// Stop must be callable while Run sleeps in the kernel.
static void *wait_stop(void *unused)
{
    (void)unused;
    int sig = 0, error = sigwait(&signals, &sig);
    close(wakeup[1]);
    stopped = !gh_stop(client) && !error && sig == SIGUSR1;
    return NULL;
}

static int serve(uint8_t *mem, pthread_t waiter, int flags)
{
    struct region shared = {mem, GUEST_RAM, ram};
    console.shared = &shared;
    pthread_t reader;
    int started = 0, ok = 0;
    int connected = hvc && !pipe(kick);
    if (!hvc || connected) {
        if (!hvc || (!fcntl(kick[0], F_SETFL, O_NONBLOCK) &&
                     !fcntl(kick[1], F_SETFL, O_NONBLOCK) &&
                     !fcntl(STDIN_FILENO, F_SETFL, flags | O_NONBLOCK) &&
                     !pthread_create(&reader, NULL, receive, NULL))) {
            started = hvc;
            ok = run();
        }
    }
    pthread_kill(waiter, SIGUSR1);
    if (started && pthread_join(reader, NULL)) ok = 0;
    if (connected) {
        close(kick[0]);
        close(kick[1]);
        if (fcntl(STDIN_FILENO, F_SETFL, flags)) ok = 0;
    }
    return ok && !failed;
}

static int boot(int image, int archive)
{
    off_t bytes = regular_size(image), n = regular_size(archive);
    uint64_t header[8];
    if (bytes < 64 || bytes > dt || n <= 0 || n > ram - initrd || read(image, header, 64) != 64 ||
        memcmp(&header[7], "ARM\x64", 4) || header[1] || header[2] < (uint64_t)bytes ||
        header[2] > dt || (header[3] & 1)) return 1;
    sigemptyset(&signals);
    sigaddset(&signals, SIGINT);
    sigaddset(&signals, SIGTERM);
    sigaddset(&signals, SIGUSR1);
    if (pthread_sigmask(SIG_BLOCK, &signals, NULL) || signal(SIGPIPE, SIG_IGN) == SIG_ERR) return 1;
    void *hole = mmap(NULL, ram + unit, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (hole == MAP_FAILED || munmap(hole, ram + unit)) return 1;
    uintptr_t address = ((uintptr_t)hole + unit - 1) & ~(uintptr_t)(unit - 1);
    int rc = gh_open(&client);
    if (rc) {
        fprintf(stderr, "Need type 1 Gunyah driver and hypervisor entitlement (%#x)\n", (unsigned)rc);
        return 1;
    }
    int ok = 0;
    if (!gh_create(client, ram, address)) {
        uint64_t cpus = 0;
        pthread_t waiter;
        int flags = fcntl(STDOUT_FILENO, F_GETFL);
        int in = hvc ? fcntl(STDIN_FILENO, F_GETFL) : 0;
        uint8_t *mem = (uint8_t *)address;
        memcpy(mem, header, 64);
        if (flags >= 0 && in >= 0 && read(image, mem + 64, bytes - 64) == bytes - 64 &&
            read(archive, mem + initrd, n) == n && prepare(mem, n) &&
            !gh_start(client, parcel, sizeof parcel, &cpus) && cpus == 1 &&
            !pipe(wakeup) && !pthread_create(&waiter, NULL, wait_stop, NULL)) {
            if (!fcntl(STDOUT_FILENO, F_SETFL, flags | O_NONBLOCK))
                ok = serve(mem, waiter, in);
            else pthread_kill(waiter, SIGUSR1);
            if (fcntl(STDOUT_FILENO, F_SETFL, flags)) ok = 0;
            if (pthread_join(waiter, NULL) || !stopped) ok = 0;
        } else {
            if (wakeup[1] >= 0) close(wakeup[1]);
            gh_stop(client);
        }
        if (wakeup[0] >= 0) close(wakeup[0]);
        if (munmap((void *)address, ram)) ok = 0;
    }
    if (gh_close(client)) ok = 0;
    return !ok;
}

int main(int argc, char **argv)
{
    hvc = argc == 4 && !strcmp(argv[3], "--console");
    if (argc != 3 && !hvc) {
        fprintf(stderr, "Usage: %s Image initramfs [--console]\n", argv[0]);
        return 2;
    }
    int image = open(argv[1], O_RDONLY | O_NONBLOCK);
    if (image < 0) return 1;
    int archive = open(argv[2], O_RDONLY | O_NONBLOCK);
    int rc = boot(image, archive);
    if (archive >= 0) close(archive);
    close(image);
    return rc;
}
