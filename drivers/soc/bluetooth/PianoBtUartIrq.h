// SPDX-License-Identifier: BSD-2-Clause-Patent
// Portable helpers for Sm8750Bluetooth's QUP2 SE6 GIC SPI 461 (INTID 493) RX interrupt wakeup
// (Linux sm8750.dtsi serial@898000, include/linux/soc/qcom/geni-se.h, drivers/tty/serial/qcom_geni_serial.c).
#pragma once
#include <stddef.h>
#include <stdint.h>
// Immortal per-SPI slot backing armcpu_spi_attach() (which has no detach API): lock and slot
// stay valid for the lifetime of the kernel so a late SPI after destroy() never dereferences
// a freed lock or torn-down owner object.
template <class LockT>
struct PianoBtIrqSlot {
  LockT *lock = nullptr;
  uintptr_t seVa = 0;
  uint32_t savedSIrqEn = 0;
  bool hasSavedSIrqEn = false;
  bool attached = false;
  volatile uint32_t destroyed = 0;
  volatile uint32_t irqCount = 0;
  void *owner = nullptr;

  template <class AllocFn>
  bool ensureLock(AllocFn alloc)
  {
    if (__atomic_load_n(&lock, __ATOMIC_ACQUIRE)) return true;
    LockT *lk = alloc();
    if (!lk) return false;
    __atomic_store_n(&lock, lk, __ATOMIC_RELEASE);
    return true;
  }

  template <class LockFn, class UnlockFn, class MaskFn, class KickFn>
  bool handleIrq(LockFn lockFn, UnlockFn unlockFn, MaskFn maskFn, KickFn kickFn)
  {
    LockT *lk = __atomic_load_n(&lock, __ATOMIC_ACQUIRE);
    if (!lk) return false;
    bool handled = false;
    lockFn(lk);
    if (!__atomic_load_n(&destroyed, __ATOMIC_ACQUIRE) && seVa != 0) {
      maskFn(seVa);
      __atomic_add_fetch(&irqCount, 1u, __ATOMIC_RELAXED);
      if (owner) kickFn(owner);
      handled = true;
    }
    unlockFn(lk);
    return handled;
  }

  template <class DisableSpiFn, class LockIrqFn, class UnlockIrqFn, class DisarmFn>
  void destroy(DisableSpiFn disableSpi, LockIrqFn lockIrq, UnlockIrqFn unlockIrq, DisarmFn disarmFn)
  {
    __atomic_store_n(&destroyed, 1u, __ATOMIC_SEQ_CST);
    disableSpi();
    LockT *lk = __atomic_load_n(&lock, __ATOMIC_ACQUIRE);
    if (!lk) return;
    const auto saved = lockIrq(lk);
    if (seVa != 0) {
      disarmFn(seVa, savedSIrqEn, hasSavedSIrqEn);
      seVa = 0;
      hasSavedSIrqEn = false;
    }
    owner = nullptr;
    unlockIrq(lk, saved);
  }
};

#ifdef KERNEL
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include "BtHw.h"
#include "GeniUart.h"
extern "C" IOReturn armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *);
extern "C" IOReturn armcpu_spi_set_enabled(uint32_t, bool);
#endif

namespace sm8750bt {

// Race-free wait generation gate (same assert_wait + generation recheck pattern as KeyboardUart.cpp).
struct PianoBtWakeGate {
  volatile uint32_t gen = 0;

  uint32_t load() const { return __atomic_load_n(&gen, __ATOMIC_SEQ_CST); }

  template <class WakeFn>
  void kick(WakeFn wake)
  {
    __atomic_add_fetch(&gen, 1u, __ATOMIC_SEQ_CST);
    wake();
  }

  template <class ArmFn, class ReadyFn, class AssertFn, class UnlockFn, class BlockFn, class LockFn, class ClearFn, class DisarmFn>
  bool waitIfIdle(bool canSleep, uint32_t obs, bool rxPending, ArmFn arm, ReadyFn ready, AssertFn assertWait,
                  UnlockFn unlock, BlockFn block, LockFn lock, ClearFn clearWait, DisarmFn disarm)
  {
    if (!canSleep || rxPending || load() != obs) return false;
    if (!arm()) return false;
    bool slept = false;
    if (load() == obs && !ready() && assertWait()) {
      if (load() == obs && !ready()) {
        unlock();
        block();
        lock();
        slept = true;
      } else {
        clearWait();
      }
    }
    disarm();
    return slept;
  }
};

// SM8750 GENI UART S_IRQ_EN narrowing and W1C clearing (Linux include/linux/soc/qcom/geni-se.h, qcom_geni_serial.c).
struct PianoBtGeniIrqOps {
  static constexpr uint32_t kRegSIrqStatus = 0x640u, kRegSIrqEn = 0x644u, kRegSIrqClear = 0x648u,
                            kRegSIrqEnSet = 0x64cu, kRegSIrqEnClear = 0x650u,
                            kRegRxFifoStatus = 0x804u, kRegSeIrqEn = 0xe1cu;
  static constexpr uint32_t kBitRxIrqs = (1u << 26) | (1u << 27);
  static constexpr uint32_t kBitRxWords = (1u << 25) - 1u;
  static constexpr uint32_t kBitSeSIrqOut = 1u << 3;

  template <class Rd, class Wr>
  static void maskInIsr(Rd rd, Wr wr)
  {
    wr(kRegSeIrqEn, 0u);
    (void)rd(kRegSeIrqEn);
  }

  template <class Rd, class Wr>
  static void disarm(Rd rd, Wr wr, uint32_t &savedEn, bool &hasSaved)
  {
    maskInIsr(rd, wr);
    if (!hasSaved) return;
    const uint32_t cur = rd(kRegSIrqEn);
    if (const uint32_t d = cur & ~savedEn) wr(kRegSIrqEnClear, d);
    if (const uint32_t a = savedEn & ~cur) wr(kRegSIrqEnSet, a);
    hasSaved = false;
  }

  template <class Rd, class Wr>
  static bool arm(Rd rd, Wr wr, uint32_t &savedEn, bool &hasSaved)
  {
    if ((rd(kRegRxFifoStatus) & kBitRxWords) != 0u) return false;
    const uint32_t curEn = rd(kRegSIrqEn);
    if (!hasSaved) {
      savedEn = curEn;
      hasSaved = true;
    }
    if (const uint32_t d = curEn & ~kBitRxIrqs) wr(kRegSIrqEnClear, d);
    if (const uint32_t a = kBitRxIrqs & ~curEn) wr(kRegSIrqEnSet, a);
    if (const uint32_t st = rd(kRegSIrqStatus)) wr(kRegSIrqClear, st);
    if ((rd(kRegRxFifoStatus) & kBitRxWords) != 0u) {
      disarm(rd, wr, savedEn, hasSaved);
      return false;
    }
    wr(kRegSeIrqEn, kBitSeSIrqOut);
    (void)rd(kRegSeIrqEn);
    return true;
  }
};

// Immortal per-SPI slot backing armcpu_spi_attach() (which has no detach API): lock and slot
// stay valid for the lifetime of the kernel so a late SPI after destroy() never dereferences
// a freed lock or torn-down owner object.
template <class LockT>
struct PianoBtIrqSlot {
  LockT *lock = nullptr;
  uintptr_t seVa = 0;
  uint32_t savedSIrqEn = 0;
  bool hasSavedSIrqEn = false;
  bool attached = false;
  volatile uint32_t destroyed = 0;
  volatile uint32_t irqCount = 0;
  void *owner = nullptr;

  template <class AllocFn>
  bool ensureLock(AllocFn alloc)
  {
    if (__atomic_load_n(&lock, __ATOMIC_ACQUIRE)) return true;
    LockT *lk = alloc();
    if (!lk) return false;
    __atomic_store_n(&lock, lk, __ATOMIC_RELEASE);
    return true;
  }

  template <class LockFn, class UnlockFn, class MaskFn, class KickFn>
  bool handleIrq(LockFn lockFn, UnlockFn unlockFn, MaskFn maskFn, KickFn kickFn)
  {
    LockT *lk = __atomic_load_n(&lock, __ATOMIC_ACQUIRE);
    if (!lk) return false;
    bool handled = false;
    lockFn(lk);
    if (!__atomic_load_n(&destroyed, __ATOMIC_ACQUIRE) && seVa != 0) {
      maskFn(seVa);
      __atomic_add_fetch(&irqCount, 1u, __ATOMIC_RELAXED);
      if (owner) kickFn(owner);
      handled = true;
    }
    unlockFn(lk);
    return handled;
  }

  template <class DisableSpiFn, class LockIrqFn, class UnlockIrqFn, class DisarmFn>
  void destroy(DisableSpiFn disableSpi, LockIrqFn lockIrq, UnlockIrqFn unlockIrq, DisarmFn disarmFn)
  {
    __atomic_store_n(&destroyed, 1u, __ATOMIC_SEQ_CST);
    disableSpi();
    LockT *lk = __atomic_load_n(&lock, __ATOMIC_ACQUIRE);
    if (!lk) return;
    const auto saved = lockIrq(lk);
    if (seVa != 0) {
      disarmFn(seVa, savedSIrqEn, hasSavedSIrqEn);
      seVa = 0;
      hasSavedSIrqEn = false;
    }
    owner = nullptr;
    unlockIrq(lk, saved);
  }
};

#ifdef KERNEL
static_assert(PianoBtGeniIrqOps::kRegSIrqStatus == kSIrqStatus &&
              PianoBtGeniIrqOps::kRegSIrqEn == kSIrqEn &&
              PianoBtGeniIrqOps::kRegSIrqClear == kSIrqClear &&
              PianoBtGeniIrqOps::kRegRxFifoStatus == kRxFifoStatus &&
              PianoBtGeniIrqOps::kRegSeIrqEn == kSeIrqEn &&
              PianoBtGeniIrqOps::kBitRxIrqs == (kSRxFifoWatermark | kSRxFifoLast),
              "GENI IRQ register mismatch");

struct PianoBtUartIrq {
  using Slot = PianoBtIrqSlot<IOSimpleLock>;
  static Slot &slot()
  {
    static Slot s;
    return s;
  }

  IOLock *wakeLock = nullptr;
  void *wakeEvent = nullptr;
  bool attached = false;
  PianoBtWakeGate wake;

  static uint32_t mmioRd(uintptr_t a)
  {
    uint32_t v;
    __asm__ volatile("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory");
    return v;
  }
  static void mmioWr(uintptr_t a, uint32_t v)
  {
    __asm__ volatile("str %w0, [%1]\n dsb sy" : : "r"(v), "r"(a) : "memory");
  }

  bool init(IOLock *wl, void *we)
  {
    wakeLock = wl;
    wakeEvent = we;
    return slot().ensureLock([] { return IOSimpleLockAlloc(); });
  }

  void destroy()
  {
    Slot &s = slot();
    s.destroy(
        [] { (void)armcpu_spi_set_enabled(kSpiUart14 + 32u, false); },
        [](IOSimpleLock *lk) { return IOSimpleLockLockDisableInterrupt(lk); },
        [](IOSimpleLock *lk, IOInterruptState st) { IOSimpleLockUnlockEnableInterrupt(lk, st); },
        [](uintptr_t va, uint32_t &saved, bool &hasSaved) {
          PianoBtGeniIrqOps::disarm([&](uint32_t r) { return mmioRd(va + r); },
                                    [&](uint32_t r, uint32_t v) { mmioWr(va + r, v); },
                                    saved, hasSaved);
        });
    attached = false;
  }

  void kick()
  {
    wake.kick([&] {
      if (wakeEvent) thread_wakeup_prim(static_cast<event_t>(wakeEvent), FALSE, THREAD_AWAKENED);
    });
  }

  static void onIrq(void *ctx)
  {
    auto *s = static_cast<Slot *>(ctx);
    s->handleIrq(
        [](IOSimpleLock *lk) { IOSimpleLockLock(lk); },
        [](IOSimpleLock *lk) { IOSimpleLockUnlock(lk); },
        [](uintptr_t va) {
          PianoBtGeniIrqOps::maskInIsr([&](uint32_t r) { return mmioRd(va + r); },
                                       [&](uint32_t r, uint32_t v) { mmioWr(va + r, v); });
        },
        [](void *owner) { static_cast<PianoBtUartIrq *>(owner)->kick(); });
  }

  void mask(bool clearVa)
  {
    Slot &s = slot();
    IOSimpleLock *lk = __atomic_load_n(&s.lock, __ATOMIC_ACQUIRE);
    if (!lk) return;
    const IOInterruptState st = IOSimpleLockLockDisableInterrupt(lk);
    if (s.seVa) {
      PianoBtGeniIrqOps::disarm([&](uint32_t r) { return mmioRd(s.seVa + r); },
                                [&](uint32_t r, uint32_t v) { mmioWr(s.seVa + r, v); },
                                s.savedSIrqEn, s.hasSavedSIrqEn);
    }
    if (clearVa) {
      s.seVa = 0;
      s.hasSavedSIrqEn = false;
    }
    IOSimpleLockUnlockEnableInterrupt(lk, st);
  }

  IOReturn bindAndAttach(uintptr_t va, uint32_t &rb)
  {
    Slot &s = slot();
    IOSimpleLock *lk = __atomic_load_n(&s.lock, __ATOMIC_ACQUIRE);
    if (!lk) return kIOReturnNotReady;
    const IOInterruptState st = IOSimpleLockLockDisableInterrupt(lk);
    s.seVa = va;
    s.hasSavedSIrqEn = false;
    s.owner = this;
    __atomic_store_n(&s.destroyed, 0u, __ATOMIC_RELEASE);
    const bool alreadyAttached = s.attached;
    IOSimpleLockUnlockEnableInterrupt(lk, st);
    if (alreadyAttached) {
      (void)armcpu_spi_set_enabled(kSpiUart14 + 32u, true);
      attached = true;
      return kIOReturnSuccess;
    }
    uint64_t router = 0;
    const IOReturn rc = armcpu_spi_attach(kSpiUart14 + 32u, false, onIrq, &s, &rb, &router);
    if (rc == kIOReturnSuccess) {
      const IOInterruptState st2 = IOSimpleLockLockDisableInterrupt(lk);
      s.attached = true;
      IOSimpleLockUnlockEnableInterrupt(lk, st2);
      attached = true;
    }
    return rc;
  }

  bool sleepIfIdle(bool canSleep, uint32_t obs, bool rxPending)
  {
    Slot &s = slot();
    return wake.waitIfIdle(
        canSleep, obs, rxPending,
        [&]() -> bool {
          IOSimpleLock *lk = __atomic_load_n(&s.lock, __ATOMIC_ACQUIRE);
          if (!lk || !attached) return false;
          const IOInterruptState st = IOSimpleLockLockDisableInterrupt(lk);
          const bool ok = !__atomic_load_n(&s.destroyed, __ATOMIC_ACQUIRE) && s.seVa != 0 &&
                          PianoBtGeniIrqOps::arm([&](uint32_t r) { return mmioRd(s.seVa + r); },
                                                 [&](uint32_t r, uint32_t v) { mmioWr(s.seVa + r, v); },
                                                 s.savedSIrqEn, s.hasSavedSIrqEn);
          IOSimpleLockUnlockEnableInterrupt(lk, st);
          return ok;
        },
        [&] { return s.seVa && (mmioRd(s.seVa + kRxFifoStatus) & kRxWordsMask); },
        [&] { return assert_wait(static_cast<event_t>(wakeEvent), THREAD_UNINT) == THREAD_WAITING; },
        [&] { IOLockUnlock(wakeLock); },
        [&] { thread_block(THREAD_CONTINUE_NULL); },
        [&] { IOLockLock(wakeLock); },
        [&] { clear_wait(current_thread(), THREAD_AWAKENED); },
        [&] { mask(false); });
  }

  void publish(IOService *svc) const
  {
    const Slot &s = slot();
    svc->setProperty("sm8750-bt-irq-active", attached);
    svc->setProperty("sm8750-bt-irq-count", __atomic_load_n(&s.irqCount, __ATOMIC_RELAXED), 64);
  }
};
#endif

}  // namespace sm8750bt
