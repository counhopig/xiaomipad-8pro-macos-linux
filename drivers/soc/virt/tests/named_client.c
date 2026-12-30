// SPDX-License-Identifier: BSD-2-Clause-Patent
// Type 1 smoke client for Darwin. Sign with com.apple.security.hypervisor.
// Supply a one-vCPU boot parcel with a DTB in its final 2 MiB and a guest that powers off without devices.
#include <stddef.h>
#include "Sm8750GunyahNamed.h"

_Static_assert(sizeof(struct Sm8750GunyahEvent) == 32 && offsetof(struct Sm8750GunyahEvent, value) == 24, "event ABI");
_Static_assert(kSm8750GunyahNamedCreate == 0 && kSm8750GunyahNamedStart == 1 && kSm8750GunyahNamedStop == 2, "methods");
_Static_assert(kSm8750GunyahTrapRun == 0 && kSm8750GunyahTrapRing == 1 && kSm8750GunyahEventExit == 3, "traps");
_Static_assert(kSm8750GunyahLoad == 1 && kSm8750GunyahStart == 2 && kSm8750GunyahRun == 3 &&
               kSm8750GunyahRing == 4 && kSm8750GunyahStop == 5 && kSm8750GunyahMethods == 6, "legacy methods");

#ifdef __APPLE__
#include <IOKit/IOKitLib.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>

int main(int argc, char **argv)
{
    if (argc != 3) return 2;  // parcel file and RAM size in bytes
    uint64_t ram = strtoull(argv[2], NULL, 0), unit = SM8750_GUNYAH_CHUNK;
    if (!ram || ram % unit || ram > SIZE_MAX - unit) return 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f || fseek(f, 0, SEEK_END)) return 2;
    size_t n = ftell(f);
    if (n <= unit || n > (64u << 20)) return 2;
    rewind(f);
    void *parcel = malloc(n);
    if (!parcel || fread(parcel, 1, n, f) != n) return 2;
    fclose(f);
    io_service_t service = IOServiceGetMatchingService(0, IOServiceMatching(SM8750_GUNYAH_SERVICE));
    io_connect_t client;
    if (!service || IOServiceOpen(service, mach_task_self(), kSm8750GunyahNamedClient, &client)) return 1;
    IOObjectRelease(service);
    int result = 1;
    void *hole = mmap(NULL, ram + unit, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (hole == MAP_FAILED || munmap(hole, ram + unit)) goto close_client;
    uint64_t address = ((uintptr_t)hole + unit - 1) & ~(unit - 1);
    if (IOConnectCallScalarMethod(client, kSm8750GunyahNamedCreate, (uint64_t[]){ram, address}, 2, NULL, NULL)) goto close_client;
    uint32_t one = 1;
    uint64_t cpus;
    if (!IOConnectCallMethod(client, kSm8750GunyahNamedStart, (uint64_t[]){n - unit, unit}, 2,
                             parcel, n, &cpus, &one, NULL, NULL) && cpus == 1) {
        struct Sm8750GunyahEvent e = {0};
        while (!IOConnectTrap2(client, kSm8750GunyahTrapRun, 0, (uintptr_t)&e)) {
            if (e.event == kSm8750GunyahEventNone) continue;
            result = e.event != kSm8750GunyahEventExit || e.value != kSm8750GunyahExitOff;
            break;
        }
    }
    if (IOConnectCallScalarMethod(client, kSm8750GunyahNamedStop, NULL, 0, NULL, NULL)) result = 1;
    munmap((void *)address, ram);
close_client:
    free(parcel);
    IOServiceClose(client);
    return result;
}
#endif
