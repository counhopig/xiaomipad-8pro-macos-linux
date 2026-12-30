// SPDX-License-Identifier: BSD-2-Clause-Patent
#undef NDEBUG
#include <cassert>
#include <cstdint>
#include <initializer_list>

struct ArmCpu;
struct ml_processor_info_t {
    ArmCpu *cpu_id;
    uint32_t phys_id, log_id, cluster_id, cluster_type, powergate_latency;
};
using kern_return_t = int;
using perfmon_interrupt_handler_func = void (*)();
enum { KERN_SUCCESS, kIOCPUStateUnregistered, kIOCPUStateUninitalized, kIOCPUStateRunning };
enum Timing { synchronous, deferred, failed };
static unsigned armcpu_smp_step[2], armcpu_smp_fail[2];
static constexpr unsigned gDist = 0, gFrames = 0, gFramesSize = 0, kArmCpuIdleLatencyNs = 0;
static constexpr bool gRemoteGic = false;
static unsigned ml_get_cluster_number(unsigned) { return 0; }
static unsigned ml_get_boot_cluster_type() { return 0; }

struct ArmCpu {
    Timing timing;
    unsigned logicalId = 1, affinity = 1, number = 0;
    unsigned dist = 0, redistBase = 0, redistSize = 0;
    int machProcessor = 0, ipi_handler = 0, state = kIOCPUStateUnregistered;
    bool published = false;

    bool wakeRedistributor(bool) { return true; }
    void setCPUState(int value) { state = value; }
    void setCPUNumber(unsigned id) { number = id; }
    void registerService() { published = true; }
    bool finishSecondary();

    // Model the final publications in initCPU(true).
    void initCPU() {
        setCPUState(kIOCPUStateRunning);
        armcpu_smp_step[logicalId] = 7;
    }

    int ml_processor_register(ml_processor_info_t *info, int *, int *, perfmon_interrupt_handler_func *) {
        assert(info->cpu_id == this && info->log_id == logicalId);
        if (timing == synchronous) initCPU();
        return timing == failed ? -1 : KERN_SUCCESS;
    }
};

#include "finish-secondary.inc"

int main() {
    for (Timing timing : {synchronous, deferred, failed}) {
        ArmCpu cpu{timing};
        armcpu_smp_step[1] = 1;
        armcpu_smp_fail[1] = 0;
        assert(cpu.finishSecondary() == (timing != failed));
        if (timing == failed) {
            assert(!cpu.published && armcpu_smp_fail[1] == 4);
            assert(cpu.state == kIOCPUStateUninitalized && armcpu_smp_step[1] == 2);
            continue;
        }
        assert(cpu.published && cpu.number == 1 && !armcpu_smp_fail[1]);
        if (timing == deferred) {
            assert(cpu.state == kIOCPUStateUninitalized && armcpu_smp_step[1] == 2);
            cpu.initCPU();
        }
        assert(cpu.state == kIOCPUStateRunning && armcpu_smp_step[1] == 7);
    }
}
