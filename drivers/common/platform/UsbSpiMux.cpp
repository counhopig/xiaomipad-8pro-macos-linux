// SPDX-License-Identifier: BSD-2-Clause-Patent
// Kernel implementation of Sm8750UsbSpiMux (shared GICv3 SPI 133 / INTID 165 router for Sm8750Dwc3 & Sm8750UsbHost).
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <stdint.h>
#include <Sm8750UsbSpiMux.h>

extern "C" IOReturn armcpu_spi_attach(uint32_t intid, bool edge, void (*handler)(void *), void *context,
                                      uint32_t *readback, uint64_t *router);
extern "C" uint64_t armcpu_spi_count(uint32_t intid);

namespace {

constexpr uint64_t kGicdBase = 0x16000000ull;
constexpr uint64_t kGicdBytes = 0x10000ull;
constexpr uint32_t kIntidDwc3 = 133u + 32u;   // SPI 133 -> INTID 165
constexpr uint32_t kGicdIsenablerOff = 0x100u + 4u * (kIntidDwc3 / 32u);
constexpr uint32_t kGicdIcenablerOff = 0x180u + 4u * (kIntidDwc3 / 32u);
constexpr uint32_t kGicdBit = 1u << (kIntidDwc3 % 32u);

volatile uintptr_t gGicdVa = 0;
sm8750usb::Spi133MuxState gMux;

inline void wr32(uintptr_t a, uint32_t v) { __asm__ volatile("str %w0, [%1]" ::"r"(v), "r"(a) : "memory"); }
inline void dsb() { __asm__ volatile("dsb sy" ::: "memory"); }

struct KernelMuxHal {
  static void muxIsr(void *);

  // Short 1 us backoff between CAS attempts on claimLock (matches Sm8750SmmuLock/A830 spin-wait cadence).
  void spinPause() { IODelay(1); }

  bool ensureGicd()
  {
    if (__atomic_load_n(&gGicdVa, __ATOMIC_ACQUIRE) != 0) return true;
    IODeviceMemory *m = IODeviceMemory::withRange(kGicdBase, kGicdBytes);
    IOMemoryMap *map = m ? m->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (m) m->release();
    if (!map) return false;
    // Permanent MMIO mapping for the lifetime of the kernel; intentionally retained.
    __atomic_store_n(&gGicdVa, uintptr_t(map->getVirtualAddress()), __ATOMIC_RELEASE);
    return true;
  }

  int attachOnce(uint32_t *rb, uint64_t *rt)
  {
    if (!ensureGicd()) return kIOReturnNoMemory;
    const IOReturn r = armcpu_spi_attach(kIntidDwc3, false, muxIsr, nullptr, rb, rt);
    if (r == kIOReturnSuccess) {
      // Start masked immediately until claim() installs the owner and decides whether to unmask.
      maskGicd();
      return 0;
    }
    return int(r);
  }

  void maskGicd()
  {
    const uintptr_t va = __atomic_load_n(&gGicdVa, __ATOMIC_ACQUIRE);
    if (!va) return;
    wr32(va + kGicdIcenablerOff, kGicdBit);
    dsb();
  }

  void unmaskGicd()
  {
    const uintptr_t va = __atomic_load_n(&gGicdVa, __ATOMIC_ACQUIRE);
    if (!va) return;
    wr32(va + kGicdIsenablerOff, kGicdBit);
    dsb();
  }

  bool drainIsr(volatile uint32_t *inIsr)
  {
    // Primary ISR is bounded to a single MMIO read/mask (sub-10 us); wait up to 10 ms (1000 x 10 us, cf. Sm8750Irq.h)
    // for any in-flight primaryIsr() on the boot CPU to finish before mutating ctx/handler.
    for (unsigned i = 0; i < 1000; ++i) {
      if (__atomic_load_n(inIsr, __ATOMIC_SEQ_CST) == 0u) return true;
      IODelay(10);
    }
    const bool drained = __atomic_load_n(inIsr, __ATOMIC_SEQ_CST) == 0u;
    if (!drained) IOLog("Sm8750UsbSpiMux: drainIsr timed out with inIsr=%u; keeping ctx and SPI 133 masked\n",
                        __atomic_load_n(inIsr, __ATOMIC_RELAXED));
    return drained;
  }
};

void KernelMuxHal::muxIsr(void *)
{
  KernelMuxHal h;
  gMux.primaryIsr(h);
}

}  // namespace

extern "C" {

int sm8750_usb_spi133_claim(uint32_t owner, void (*handler)(void *), void *ctx, int unmask_now,
                            uint32_t *readback, uint64_t *router)
{
  KernelMuxHal h;
  return gMux.claim(h, owner, handler, ctx, unmask_now != 0, readback, router);
}

void sm8750_usb_spi133_release(uint32_t owner)
{
  KernelMuxHal h;
  gMux.release(h, owner);
}

void sm8750_usb_spi133_mask(uint32_t owner)
{
  KernelMuxHal h;
  gMux.mask(h, owner);
}

void sm8750_usb_spi133_unmask(uint32_t owner)
{
  KernelMuxHal h;
  gMux.unmask(h, owner);
}

void sm8750_usb_spi133_trip(uint32_t owner)
{
  KernelMuxHal h;
  gMux.trip(h, owner);
}

int sm8750_usb_spi133_live(uint32_t owner)
{
  return gMux.liveFor(owner) ? 1 : 0;
}

uint64_t sm8750_usb_spi133_count(void)
{
  return gMux.isAttached() ? armcpu_spi_count(kIntidDwc3) : 0;
}

}  // extern "C"
