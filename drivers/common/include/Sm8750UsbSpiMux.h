// SPDX-License-Identifier: BSD-2-Clause-Patent
// Shared GICv3 SPI 133 (INTID 165, dwc_usb3) atomic interrupt router for dual-role USB on SM8750.
// ArmCpu's armcpu_spi_attach() allows one handler per INTID and has no detach. This mux attaches SPI 133 once
// in ARMPlatformStandIn and atomically routes it between Sm8750Dwc3 (Device mode) and Sm8750UsbHostNub (Host mode)
// across controller handoffs so both roles can run on hardware SPI 133 interrupts with zero polling.
#pragma once
#include <stdint.h>

#ifdef __cplusplus
namespace sm8750usb {

constexpr uint32_t kSpiOwnerNone = 0u;
constexpr uint32_t kSpiOwnerDevice = 1u;   // Sm8750Dwc3
constexpr uint32_t kSpiOwnerHost = 2u;     // Sm8750UsbHostNub

// Pure portable state machine for host unit testing and kernel implementation.
// Thread-context claim()/release() are serialized by claimLock; primaryIsr(), mask(), unmask(), and trip()
// are strictly lock-free. Dekker SEQ_CST ordering between handler=nullptr and inIsr ensures release()/claim()
// never overwrite or clear ctx while an in-flight primaryIsr() can still observe the previous handler.
// ownerState packs (generation << 32) | owner so unmask() rejects cross-claim ABA windows atomically.
struct Spi133MuxState {
  volatile uint32_t claimLock = 0u;
  volatile uint32_t attached = 0u;
  volatile uint32_t tripped = 0u;
  volatile uint32_t owner = kSpiOwnerNone;
  volatile uint32_t ownerGen = 0u;
  volatile uint64_t ownerState = kSpiOwnerNone;
  volatile uint32_t drainFailed = 0u;
  void (*volatile handler)(void *) = nullptr;
  void *volatile ctx = nullptr;
  volatile uint32_t inIsr = 0u;
  volatile uint64_t dispatches = 0u;
  volatile uint64_t orphans = 0u;
  uint32_t readback = 0u;
  uint64_t router = 0u;

  void setOwnerLocked(uint32_t who)
  {
    const uint32_t nextGen = __atomic_add_fetch(&ownerGen, 1u, __ATOMIC_SEQ_CST);
    __atomic_store_n(&ownerState, (uint64_t(nextGen) << 32) | uint64_t(who), __ATOMIC_SEQ_CST);
    __atomic_store_n(&owner, who, __ATOMIC_SEQ_CST);
  }

  template <class Hal>
  void lockThreads(Hal &h)
  {
    while (__atomic_exchange_n(&claimLock, 1u, __ATOMIC_ACQUIRE) != 0u) h.spinPause();
  }

  void unlockThreads()
  {
    __atomic_store_n(&claimLock, 0u, __ATOMIC_RELEASE);
  }

  template <class Hal>
  int claim(Hal &h, uint32_t who, void (*fn)(void *), void *c, bool unmaskNow, uint32_t *rbOut, uint64_t *rtOut)
  {
    if (who != kSpiOwnerDevice && who != kSpiOwnerHost) return -22;
    if (!fn) return -22;
    lockThreads(h);
    if (__atomic_load_n(&tripped, __ATOMIC_SEQ_CST) != 0u) {
      unlockThreads();
      return -16;
    }
    const uint32_t curOwner = __atomic_load_n(&owner, __ATOMIC_ACQUIRE);
    if (curOwner != kSpiOwnerNone && curOwner != who) {
      unlockThreads();
      return -16;
    }
    if (__atomic_load_n(&attached, __ATOMIC_ACQUIRE) == 0u) {
      const int rc = h.attachOnce(&readback, &router);
      if (rc != 0) {
        unlockThreads();
        return rc;
      }
      __atomic_store_n(&attached, 1u, __ATOMIC_RELEASE);
    }
    setOwnerLocked(kSpiOwnerNone);
    h.maskGicd();
    __atomic_store_n(&handler, static_cast<void (*)(void *)>(nullptr), __ATOMIC_SEQ_CST);
    if (!h.drainIsr(&inIsr)) {
      __atomic_store_n(&drainFailed, 1u, __ATOMIC_SEQ_CST);
      unlockThreads();
      return -16;
    }
    __atomic_store_n(&drainFailed, 0u, __ATOMIC_RELEASE);
    // All in-flight ISRs have drained; install ctx and owner before publishing handler so fn() never sees owner==None.
    __atomic_store_n(&ctx, c, __ATOMIC_RELEASE);
    setOwnerLocked(who);
    __atomic_store_n(&handler, fn, __ATOMIC_SEQ_CST);
    if (rbOut) *rbOut = readback;
    if (rtOut) *rtOut = router;
    if (unmaskNow && __atomic_load_n(&tripped, __ATOMIC_SEQ_CST) == 0u) {
      h.unmaskGicd();
      if (__atomic_load_n(&tripped, __ATOMIC_SEQ_CST) != 0u) h.maskGicd();
    }
    unlockThreads();
    return 0;
  }

  template <class Hal>
  void release(Hal &h, uint32_t who)
  {
    lockThreads(h);
    if (__atomic_load_n(&owner, __ATOMIC_ACQUIRE) != who) {
      unlockThreads();
      return;
    }
    setOwnerLocked(kSpiOwnerNone);
    h.maskGicd();
    __atomic_store_n(&handler, static_cast<void (*)(void *)>(nullptr), __ATOMIC_SEQ_CST);
    // Keep ctx valid until every in-flight primaryIsr() that observed the previous handler has returned.
    if (!h.drainIsr(&inIsr)) {
      __atomic_store_n(&drainFailed, 1u, __ATOMIC_SEQ_CST);
      unlockThreads();
      return;
    }
    __atomic_store_n(&drainFailed, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ctx, static_cast<void *>(nullptr), __ATOMIC_RELEASE);
    unlockThreads();
  }

  template <class Hal>
  void mask(Hal &h, uint32_t who)
  {
    if (__atomic_load_n(&owner, __ATOMIC_ACQUIRE) != who) return;
    h.maskGicd();
  }

  template <class Hal>
  void unmask(Hal &h, uint32_t who)
  {
    if (__atomic_load_n(&tripped, __ATOMIC_SEQ_CST) != 0u) return;
    const uint64_t snap = __atomic_load_n(&ownerState, __ATOMIC_SEQ_CST);
    if (uint32_t(snap) != who) return;
    h.unmaskGicd();
    // Lock-free generation+owner re-check closes both release() and release()+re-claim() ABA windows.
    if (__atomic_load_n(&ownerState, __ATOMIC_SEQ_CST) != snap ||
        __atomic_load_n(&tripped, __ATOMIC_SEQ_CST) != 0u) {
      h.maskGicd();
    }
  }

  template <class Hal>
  void trip(Hal &h, uint32_t who)
  {
    if (who != kSpiOwnerNone && __atomic_load_n(&owner, __ATOMIC_ACQUIRE) != who) return;
    __atomic_store_n(&tripped, 1u, __ATOMIC_SEQ_CST);
    h.maskGicd();
  }

  bool liveFor(uint32_t who) const
  {
    return __atomic_load_n(&attached, __ATOMIC_ACQUIRE) != 0u &&
           __atomic_load_n(&tripped, __ATOMIC_ACQUIRE) == 0u &&
           __atomic_load_n(&owner, __ATOMIC_ACQUIRE) == who;
  }

  bool isAttached() const
  {
    return __atomic_load_n(&attached, __ATOMIC_ACQUIRE) != 0u;
  }

  template <class Hal>
  void primaryIsr(Hal &h)
  {
    __atomic_fetch_add(&inIsr, 1u, __ATOMIC_SEQ_CST);
    void (*fn)(void *) = __atomic_load_n(&handler, __ATOMIC_SEQ_CST);
    if (fn && __atomic_load_n(&tripped, __ATOMIC_ACQUIRE) == 0u) {
      void *c = __atomic_load_n(&ctx, __ATOMIC_ACQUIRE);
      __atomic_fetch_add(&dispatches, 1u, __ATOMIC_RELAXED);
      fn(c);
    } else {
      // Orphan level-high SPI 133 during handoff window or after storm trip: mask immediately so EOI never storms.
      h.maskGicd();
      __atomic_fetch_add(&orphans, 1u, __ATOMIC_RELAXED);
    }
    __atomic_fetch_sub(&inIsr, 1u, __ATOMIC_SEQ_CST);
  }
};

}  // namespace sm8750usb

extern "C" {
#endif

int sm8750_usb_spi133_claim(uint32_t owner, void (*handler)(void *), void *ctx, int unmask_now,
                            uint32_t *readback, uint64_t *router);
void sm8750_usb_spi133_release(uint32_t owner);
void sm8750_usb_spi133_mask(uint32_t owner);
void sm8750_usb_spi133_unmask(uint32_t owner);
void sm8750_usb_spi133_trip(uint32_t owner);
int sm8750_usb_spi133_live(uint32_t owner);
uint64_t sm8750_usb_spi133_count(void);

#ifdef __cplusplus
}
#endif
