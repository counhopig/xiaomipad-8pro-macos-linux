// SPDX-License-Identifier: BSD-2-Clause-Patent
// Link the real Rust binding to simulated IOKit endpoints.
#include <sys/mman.h>
#include <fcntl.h>
#include <errno.h>
static int unmaps;
static int track_unmap(void *addr, size_t len);
#define munmap track_unmap
#define main launch
#include "../gunyah/linux.c"
#undef main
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

static int track_unmap(void *addr, size_t len)
{
    if (addr == mapping && len == ram) ++unmaps;
    return munmap(addr, len);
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
    if (IS("collision")) return 1;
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
    if (IS("off")) {
        dump("rm.dtb", p + unit);
        dump("linux.dtb", mapping + dt);
    }
    ++starts;
    *out = IS("cpus") ? 2 : 1;
    return IS("start");
}

int IOConnectTrap2(uint32_t connection, uint32_t index, uintptr_t first, uintptr_t second)
{
    assert(connection == 44);
    if (index == kSm8750GunyahTrapRing) {
        assert(first == UINT32_MAX && !second);
        ++rings;
        return 0;
    }
    assert(index == kSm8750GunyahTrapRun && !first && second);
    struct Sm8750GunyahEvent *e = (void *)second;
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

int main(int argc, char **argv)
{
    assert(argc == 4);
    mode = argv[3];
    uint64_t cpus;
    assert(gh_start(44, parcel, unit, &cpus) && gh_start(44, parcel, (64u << 20) + 1, &cpus));
    int blocked = IS("pipe-int") || IS("pipe-term");
    int ends[2];
    if (blocked) {
        assert(!pipe(ends));
        int flags = fcntl(ends[1], F_GETFL);
        assert(flags >= 0 && !fcntl(ends[1], F_SETFL, flags | O_NONBLOCK));
        while (write(ends[1], "x", 1) == 1) {}
        assert(errno == EAGAIN && !fcntl(ends[1], F_SETFL, flags));
        assert(dup2(ends[1], STDOUT_FILENO) == STDOUT_FILENO);
    }
    assert(launch(3, argv) == !IS("off"));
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
