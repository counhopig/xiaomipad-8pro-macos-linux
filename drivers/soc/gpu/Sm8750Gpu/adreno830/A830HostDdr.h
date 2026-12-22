/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef A830_HOST_DDR_H
#define A830_HOST_DDR_H
#include <stdint.h>

/* Single-point max-voter aggregation for host DDR bandwidth floor votes
 * (base / idle floor, DPU underrun protection floor, CPU load floor).
 * All methods are pure logic; Adreno830Start serializes access under HostVotes (g830.host_mutex). */
struct A830HostDdrVoter {
    uint32_t baseFloorKbps = 0;      /* active base/idle floor (e.g. idle_ddr_level=5 = 6,671,875 kBps) */
    uint32_t underrunFloorKbps = 0;  /* DPU underrun protection floor from A830Dcvs (0 = inactive) */
    uint32_t cpuFloorKbps = 0;       /* dynamic CPU load floor from Sm8750Thermal (0 = withdrawn) */

    uint32_t effective() const
    {
        uint32_t best = baseFloorKbps;
        if (underrunFloorKbps > best) best = underrunFloorKbps;
        if (cpuFloorKbps > best) best = cpuFloorKbps;
        return best;
    }

    void reset(uint32_t baseKbps)
    {
        baseFloorKbps = baseKbps;
        underrunFloorKbps = 0;
        cpuFloorKbps = 0;
    }
};

#ifdef ADRENO830_MACOS
#ifdef __cplusplus
extern "C" {
#endif
/* Update the CPU load floor (0 withdraws it). Serialized by HostVotes; returns kIOReturnNotReady before
 * S10 completes or while the system suspend gate is shut, kIOReturnIOError if RPMh rejects the vote (leaving
 * the previous source floor intact). Non-zero requests are clamped to the board's highest DDR table entry. */
int32_t adreno830_host_ddr_set_cpu_floor(uint32_t kbps);
uint32_t adreno830_host_ddr_cpu_floor(void);
void adreno830_host_ddr_sources(uint32_t *baseKbps, uint32_t *underrunKbps, uint32_t *cpuKbps, uint32_t *effectiveKbps);
#ifdef __cplusplus
}
#endif
#endif
#endif
