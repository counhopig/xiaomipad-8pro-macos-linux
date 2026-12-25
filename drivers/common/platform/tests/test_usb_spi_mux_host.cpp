// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cstdio>
#include <stdint.h>
#include <Sm8750UsbSpiMux.h>

namespace {

int gFailures = 0;
#define CHECK(cond)                                                                         \
  do {                                                                                      \
    if (!(cond)) {                                                                          \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                  \
      ++gFailures;                                                                          \
    }                                                                                       \
  } while (0)

struct FakeHal {
  int attachCalls = 0;
  int attachRet = 0;
  bool gicdEnabled = false;
  int masks = 0, unmasks = 0, drains = 0;
  void (*onDrain)(void *) = nullptr;
  void *onDrainArg = nullptr;
  void (*onUnmask)(void *) = nullptr;
  void *onUnmaskArg = nullptr;

  void spinPause() {}

  int attachOnce(uint32_t *rb, uint64_t *rt)
  {
    ++attachCalls;
    if (attachRet != 0) return attachRet;
    if (rb) *rb = 0xa003u;
    if (rt) *rt = 0u;
    gicdEnabled = false;
    return 0;
  }
  void maskGicd() { gicdEnabled = false; ++masks; }
  void unmaskGicd()
  {
    gicdEnabled = true;
    ++unmasks;
    if (onUnmask) onUnmask(onUnmaskArg);
  }
  bool drainResult = true;
  bool drainIsr(volatile uint32_t *inIsr)
  {
    ++drains;
    if (onDrain) onDrain(onDrainArg);
    if (drainResult) CHECK(*inIsr == 0u);
    return drainResult && *inIsr == 0u;
  }
};

int gDevHits = 0, gHostHits = 0;
void devHandler(void *c) { gDevHits += *static_cast<int *>(c); }
void hostHandler(void *c) { gHostHits += *static_cast<int *>(c); }

}  // namespace

int main()
{
  using namespace sm8750usb;
  Spi133MuxState mux;
  FakeHal h;
  int devArg = 1, hostArg = 10;
  uint32_t rb = 0;
  uint64_t rt = 99;

  // 1. Invalid arguments are rejected before attaching.
  CHECK(mux.claim(h, kSpiOwnerNone, devHandler, &devArg, true, &rb, &rt) == -22);
  CHECK(mux.claim(h, 99u, devHandler, &devArg, true, &rb, &rt) == -22);
  CHECK(mux.claim(h, kSpiOwnerDevice, nullptr, &devArg, true, &rb, &rt) == -22);
  CHECK(h.attachCalls == 0 && !mux.isAttached());

  // 2. Device claims first: attaches once and unmasks immediately.
  CHECK(mux.claim(h, kSpiOwnerDevice, devHandler, &devArg, true, &rb, &rt) == 0);
  CHECK(h.attachCalls == 1 && h.gicdEnabled && rb == 0xa003u && rt == 0u);
  CHECK(mux.liveFor(kSpiOwnerDevice) && !mux.liveFor(kSpiOwnerHost));

  // 3. Primary ISR dispatches to Device.
  mux.primaryIsr(h);
  CHECK(gDevHits == 1 && gHostHits == 0 && mux.dispatches == 1 && mux.orphans == 0);

  // 4. Foreign Host mask/unmask/release/trip/claim ignored or rejected while Device owns SPI 133.
  mux.mask(h, kSpiOwnerHost);
  CHECK(h.gicdEnabled);
  mux.release(h, kSpiOwnerHost);
  CHECK(mux.liveFor(kSpiOwnerDevice));
  mux.trip(h, kSpiOwnerHost);
  CHECK(mux.liveFor(kSpiOwnerDevice) && h.gicdEnabled);
  CHECK(mux.claim(h, kSpiOwnerHost, hostHandler, &hostArg, false, &rb, &rt) == -16);
  CHECK(mux.liveFor(kSpiOwnerDevice) && h.gicdEnabled);

  // 5. Device releases -> GICD masked, orphan ISR masks cleanly without crashing.
  mux.release(h, kSpiOwnerDevice);
  CHECK(!h.gicdEnabled && !mux.liveFor(kSpiOwnerDevice));
  h.gicdEnabled = true;  // simulate spurious level arrival during handoff
  mux.primaryIsr(h);
  CHECK(!h.gicdEnabled && mux.orphans == 1 && gDevHits == 1 && gHostHits == 0);

  // 6. Host claims -> reuses single armcpu_spi_attach slot, starts masked until unmask().
  CHECK(mux.claim(h, kSpiOwnerHost, hostHandler, &hostArg, false, &rb, &rt) == 0);
  CHECK(h.attachCalls == 1 && !h.gicdEnabled && mux.liveFor(kSpiOwnerHost));
  mux.unmask(h, kSpiOwnerHost);
  CHECK(h.gicdEnabled);
  mux.primaryIsr(h);
  CHECK(gHostHits == 10 && gDevHits == 1 && mux.dispatches == 2);
  mux.mask(h, kSpiOwnerHost);
  CHECK(!h.gicdEnabled);

  // 7. Concurrent release() during unmask() leaves GICD masked (lock-free re-check).
  {
    struct UnmaskRaceCtx { Spi133MuxState *m; FakeHal *hal; } rctx{&mux, &h};
    h.onUnmask = [](void *p) {
      auto *rc = static_cast<UnmaskRaceCtx *>(p);
      rc->hal->onUnmask = nullptr;
      rc->m->release(*rc->hal, kSpiOwnerHost);
    };
    h.onUnmaskArg = &rctx;
    mux.unmask(h, kSpiOwnerHost);
    h.onUnmask = nullptr;
    h.onUnmaskArg = nullptr;
    CHECK(!h.gicdEnabled && !mux.liveFor(kSpiOwnerHost));
  }

  // 8. Device re-claims after Host release (zero polling across repeated handoffs).
  CHECK(mux.claim(h, kSpiOwnerDevice, devHandler, &devArg, true, &rb, &rt) == 0);
  CHECK(h.attachCalls == 1 && h.gicdEnabled && mux.liveFor(kSpiOwnerDevice));
  mux.primaryIsr(h);
  CHECK(gDevHits == 2 && gHostHits == 10);

  // 9. release() preserves non-null ctx until drainIsr() completes (no fn(nullptr) race).
  {
    void *ctxObservedDuringDrain = nullptr;
    struct DrainCtx { Spi133MuxState *m; void **out; } dctx{&mux, &ctxObservedDuringDrain};
    h.onDrain = [](void *p) {
      auto *dc = static_cast<DrainCtx *>(p);
      *dc->out = __atomic_load_n(&dc->m->ctx, __ATOMIC_ACQUIRE);
    };
    h.onDrainArg = &dctx;
    mux.release(h, kSpiOwnerDevice);
    h.onDrain = nullptr;
    h.onDrainArg = nullptr;
    CHECK(ctxObservedDuringDrain == &devArg);
    CHECK(__atomic_load_n(&mux.ctx, __ATOMIC_ACQUIRE) == nullptr);
    CHECK(mux.claim(h, kSpiOwnerDevice, devHandler, &devArg, true, &rb, &rt) == 0);
  }

  // 10. Cross-claim ABA during unmask(): release(Device) + claim(Device, unmaskNow=false) must stay masked.
  {
    struct AbaCtx { Spi133MuxState *m; FakeHal *hal; int *arg; uint32_t *rb; uint64_t *rt; } actx{&mux, &h, &devArg, &rb, &rt};
    h.onUnmask = [](void *p) {
      auto *ac = static_cast<AbaCtx *>(p);
      ac->hal->onUnmask = nullptr;
      ac->m->release(*ac->hal, kSpiOwnerDevice);
      CHECK(ac->m->claim(*ac->hal, kSpiOwnerDevice, devHandler, ac->arg, false, ac->rb, ac->rt) == 0);
    };
    h.onUnmaskArg = &actx;
    mux.unmask(h, kSpiOwnerDevice);
    h.onUnmask = nullptr;
    h.onUnmaskArg = nullptr;
    CHECK(!h.gicdEnabled && mux.liveFor(kSpiOwnerDevice));
  }

  // 11. Timed-out drainIsr() fails closed without overwriting or nulling ctx.
  {
    int altArg = 42;
    h.drainResult = false;
    __atomic_store_n(&mux.inIsr, 1u, __ATOMIC_SEQ_CST);
    mux.release(h, kSpiOwnerDevice);
    CHECK(__atomic_load_n(&mux.ctx, __ATOMIC_ACQUIRE) == &devArg);
    CHECK(__atomic_load_n(&mux.handler, __ATOMIC_ACQUIRE) == nullptr);
    CHECK(__atomic_load_n(&mux.drainFailed, __ATOMIC_ACQUIRE) == 1u);
    CHECK(!h.gicdEnabled && !mux.liveFor(kSpiOwnerDevice));
    CHECK(mux.claim(h, kSpiOwnerHost, hostHandler, &altArg, true, &rb, &rt) == -16);
    CHECK(__atomic_load_n(&mux.ctx, __ATOMIC_ACQUIRE) == &devArg);
    CHECK(!h.gicdEnabled && !mux.liveFor(kSpiOwnerHost));
    // Once inIsr drains, claim succeeds again and clears drainFailed.
    __atomic_store_n(&mux.inIsr, 0u, __ATOMIC_SEQ_CST);
    h.drainResult = true;
    CHECK(mux.claim(h, kSpiOwnerDevice, devHandler, &devArg, true, &rb, &rt) == 0);
    CHECK(__atomic_load_n(&mux.drainFailed, __ATOMIC_ACQUIRE) == 0u);
  }

  // 12. Storm trip disables permanently and refuses unmask/reclaim.
  mux.trip(h, kSpiOwnerDevice);
  CHECK(!h.gicdEnabled && !mux.liveFor(kSpiOwnerDevice));
  mux.unmask(h, kSpiOwnerDevice);
  CHECK(!h.gicdEnabled);
  CHECK(mux.claim(h, kSpiOwnerHost, hostHandler, &hostArg, true, &rb, &rt) == -16);

  if (gFailures) {
    std::printf("test_usb_spi_mux_host: %d failure(s)\n", gFailures);
    return 1;
  }
  std::printf("test_usb_spi_mux_host: all 12 scenarios passed\n");
  return 0;
}
