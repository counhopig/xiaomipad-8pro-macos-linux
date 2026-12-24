// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan+UBSan tests for HostLifecycle.h and NativeUfs hostBringUp() rollback rules.

#include "HostLifecycle.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

unsigned gChecks = 0;

void check(bool ok, const char *expr, int line)
{
  ++gChecks;
  if (!ok) {
    std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
    std::exit(1);
  }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

enum class FailStage {
  None,
  GccMap,
  GccOff,
  HcMapNull,
  HcMapZeroVa,
  LockAlloc,
  DmaAlloc,
  StopQueue,
  SmmuMapNull,
  SmmuMapZeroVa,
  StartQueue,
  NopOut,
  PowerQuery,
  DeviceWake,
  LunReady,
};

struct FakeMap {
  uintptr_t va = 0;
  bool alive = false;
  int resets = 0;
  void reset()
  {
    if (alive) {
      ++resets;
      alive = false;
    }
    va = 0;
  }
  explicit operator bool() const { return alive; }
};

struct FakeBuf {
  uint32_t bytes = 0;
  bool alive = false;
  void release()
  {
    CHECK(alive);
    alive = false;
  }
};

struct FakeLock {
  int id = 0;
  bool alive = false;
};

struct SimEnv {
  FailStage fail = FailStage::None;
  bool quiesceOk = true;
  bool upgradeList = true;
  bool upgradeRegionB = true;
  bool deviceAsleep = false;

  FakeMap hcMap;
  FakeMap smmuMap;
  uintptr_t hc = 0;
  uintptr_t smmu = 0;
  uintptr_t cb = 0;

  FakeBuf *dma = nullptr;
  FakeBuf *listDma = nullptr;
  FakeBuf *regionB = nullptr;
  uint8_t *virt = nullptr;
  uint64_t phys = 0;
  uint32_t dmaBytes = 0;

  FakeLock *lock = nullptr;
  FakeLock *slotLock = nullptr;
  unsigned slots = 0;
  unsigned listMode = 0;
  uint64_t utrlPhys = 0;
  uint64_t dmaLimit = 0;

  bool ready = false;
  bool down = false;

  int nextLockId = 1;
  int liveBufs = 0;
  int liveMaps = 0;
  int liveLocks = 0;
  std::vector<std::string> events;
  std::vector<FakeBuf *> allocatedBufs;
  std::vector<FakeLock *> allocatedLocks;

  ~SimEnv()
  {
    for (FakeBuf *b : allocatedBufs) delete b;
    for (FakeLock *l : allocatedLocks) delete l;
  }

  FakeBuf *allocBuf(uint32_t bytes, const char *tag)
  {
    auto *b = new FakeBuf{bytes, true};
    allocatedBufs.push_back(b);
    ++liveBufs;
    events.push_back(std::string("alloc:") + tag);
    return b;
  }

  void releaseBuf(FakeBuf *&slot, const char *tag)
  {
    if (slot) {
      slot->release();
      slot = nullptr;
      --liveBufs;
      events.push_back(std::string("free:") + tag);
    }
  }

  FakeLock *allocLock()
  {
    auto *l = new FakeLock{nextLockId++, true};
    allocatedLocks.push_back(l);
    ++liveLocks;
    events.push_back("alloc:lock");
    return l;
  }

  void freeLock()
  {
    if (lock) {
      CHECK(lock->alive);
      lock->alive = false;
      lock = nullptr;
      --liveLocks;
      events.push_back("free:lock");
    }
  }

  void assertCleanZeroLeaks() const
  {
    CHECK(!ready);
    CHECK(!down);
    CHECK(!hcMap.alive && hc == 0);
    CHECK(!smmuMap.alive && smmu == 0 && cb == 0);
    CHECK(dma == nullptr && virt == nullptr && phys == 0 && dmaBytes == 0);
    CHECK(listDma == nullptr && regionB == nullptr);
    CHECK(lock == nullptr && slotLock == nullptr);
    CHECK(slots == 0 && listMode == 0 && utrlPhys == 0 && dmaLimit == 0);
    CHECK(liveBufs == 0);
    CHECK(liveMaps == 0);
    CHECK(liveLocks == 0);
  }

  bool bringUp(const char **why)
  {
    if (down) {
      *why = "transport down";
      return false;
    }
    if (ready) return true;

    ufs_lifecycle::State lc;
    auto rollback = [&]() {
      ready = false;
      struct RollbackOps {
        SimEnv &env;
        bool quiesceQueue()
        {
          env.events.push_back("quiesce");
          return env.quiesceOk;
        }
        void markTransportDown()
        {
          env.down = true;
          env.events.push_back("down");
        }
        void releaseRegionB() { env.releaseBuf(env.regionB, "regionB"); }
        void releaseListDma() { env.releaseBuf(env.listDma, "listDma"); }
        void releaseDma()
        {
          env.releaseBuf(env.dma, "dma");
          env.virt = nullptr;
          env.phys = 0;
          env.dmaBytes = 0;
        }
        void resetSlots()
        {
          env.slotLock = nullptr;
          env.slots = 0;
          env.listMode = 0;
          env.utrlPhys = 0;
          env.dmaLimit = 0;
          env.events.push_back("reset:slots");
        }
        void unmapSmmu()
        {
          if (env.smmuMap.alive) --env.liveMaps;
          env.smmuMap.reset();
          env.smmu = 0;
          env.cb = 0;
          env.events.push_back("unmap:smmu");
        }
        void unmapHc()
        {
          if (env.hcMap.alive) --env.liveMaps;
          env.hcMap.reset();
          env.hc = 0;
          env.events.push_back("unmap:hc");
        }
        void freeLock() { env.freeLock(); }
      } ops{*this};
      ufs_lifecycle::executeRollback(lc, ops);
      return false;
    };

    if (fail == FailStage::GccMap) {
      *why = "GCC map";
      return false;
    }
    if (fail == FailStage::GccOff) {
      *why = "UFS power/clocks off after the firmware; cold initialization required";
      return false;
    }

    if (fail == FailStage::HcMapNull) {
      hcMap.alive = false;
      hc = 0;
    } else if (fail == FailStage::HcMapZeroVa) {
      hcMap.alive = true;
      hcMap.va = 0;
      ++liveMaps;
      hc = 0;
    } else {
      hcMap.alive = true;
      hcMap.va = 0x1000;
      ++liveMaps;
      hc = hcMap.va;
    }
    lc.hcMapped = static_cast<bool>(hcMap);
    if (!hc) {
      *why = "controller map";
      return rollback();
    }

    const bool lockWasPresent = lock != nullptr;
    if (!lock && fail != FailStage::LockAlloc) lock = allocLock();
    lc.lockAllocated = !lockWasPresent && lock != nullptr;

    if (fail != FailStage::DmaAlloc) {
      dma = allocBuf(4096, "dma");
      virt = reinterpret_cast<uint8_t *>(0x2000);
      phys = 0x80000000ULL;
      dmaBytes = 4096;
      lc.dmaAllocated = true;
    }
    if (!virt || !lock) {
      *why = !lock ? "host lock" : "DMA address/contiguity";
      return rollback();
    }

    slotLock = lock;
    slots = 16;
    lc.slotsInitialized = true;

    if (fail == FailStage::StopQueue) {
      *why = "request list stop";
      return rollback();
    }

    if (fail == FailStage::SmmuMapNull) {
      smmuMap.alive = false;
    } else if (fail == FailStage::SmmuMapZeroVa) {
      smmuMap.alive = true;
      smmuMap.va = 0;
      ++liveMaps;
    } else {
      smmuMap.alive = true;
      smmuMap.va = 0x3000;
      ++liveMaps;
    }
    lc.smmuMapped = static_cast<bool>(smmuMap);
    if (!smmuMap) {
      *why = "SMMU map";
      return rollback();
    }
    smmu = smmuMap.va;
    if (!smmu) {
      *why = "SMMU map";
      return rollback();
    }
    cb = smmu + 0x10000;
    dmaLimit = 1ULL << 36;

    if (upgradeList) {
      listDma = allocBuf(4096, "listDma");
      utrlPhys = 0x80100000ULL;
      listMode = 1;
      if (upgradeRegionB) {
        regionB = allocBuf(8192, "regionB");
        slots = 32;
        listMode = 2;
      }
    }
    lc.listDmaAllocated = listDma != nullptr;
    lc.regionBAllocated = regionB != nullptr;

    lc.queueProgrammed = true;
    if (fail == FailStage::StartQueue) {
      *why = "request list ready";
      return rollback();
    }
    if (fail == FailStage::NopOut) {
      *why = "NOP OUT";
      return rollback();
    }
    if (fail == FailStage::PowerQuery) {
      *why = "power mode query";
      return rollback();
    }
    if (deviceAsleep && fail == FailStage::DeviceWake) {
      *why = "wake (START STOP UNIT)";
      return rollback();
    }
    if (fail == FailStage::LunReady) {
      *why = "LUN 0 not ready";
      return rollback();
    }

    ready = true;
    return true;
  }
};

void testPlanMatrix()
{
  // Empty state: nothing to do.
  {
    ufs_lifecycle::State s;
    auto p = ufs_lifecycle::planRollback(s, true);
    CHECK(!p.quiesceQueue && !p.releaseRegionB && !p.releaseListDma && !p.releaseDma);
    CHECK(!p.resetSlots && !p.unmapSmmu && !p.unmapHc && !p.freeLock);
    CHECK(!p.markTransportDown && !p.dmaRetained);
  }
  // Pre-queue failure: releases acquired resources without quiescing.
  {
    ufs_lifecycle::State s;
    s.hcMapped = s.lockAllocated = s.dmaAllocated = s.slotsInitialized = s.smmuMapped = true;
    s.listDmaAllocated = s.regionBAllocated = true;
    s.queueProgrammed = false;
    auto p = ufs_lifecycle::planRollback(s, false);
    CHECK(!p.quiesceQueue);
    CHECK(p.releaseRegionB && p.releaseListDma && p.releaseDma && p.resetSlots);
    CHECK(p.unmapSmmu && p.unmapHc && p.freeLock);
    CHECK(!p.markTransportDown && !p.dmaRetained);
  }
  // Post-queue failure with quiesce success: quiesces and releases everything.
  {
    ufs_lifecycle::State s;
    s.hcMapped = s.lockAllocated = s.dmaAllocated = s.slotsInitialized = s.smmuMapped = true;
    s.listDmaAllocated = s.regionBAllocated = s.queueProgrammed = true;
    auto p = ufs_lifecycle::planRollback(s, true);
    CHECK(p.quiesceQueue);
    CHECK(p.releaseRegionB && p.releaseListDma && p.releaseDma && p.resetSlots);
    CHECK(p.unmapSmmu && p.unmapHc && p.freeLock);
    CHECK(!p.markTransportDown && !p.dmaRetained);
  }
  // Post-queue failure with quiesce failure: retains DMA/mappings/lock, marks down.
  {
    ufs_lifecycle::State s;
    s.hcMapped = s.lockAllocated = s.dmaAllocated = s.slotsInitialized = s.smmuMapped = true;
    s.listDmaAllocated = s.regionBAllocated = s.queueProgrammed = true;
    auto p = ufs_lifecycle::planRollback(s, false);
    CHECK(p.quiesceQueue && p.markTransportDown && p.dmaRetained);
    CHECK(!p.releaseRegionB && !p.releaseListDma && !p.releaseDma && !p.resetSlots);
    CHECK(!p.unmapSmmu && !p.unmapHc && !p.freeLock);
  }
}

void testPreQueueFailuresAndRetry()
{
  const struct {
    FailStage stage;
    const char *why;
  } cases[] = {
    {FailStage::GccMap, "GCC map"},
    {FailStage::GccOff, "UFS power/clocks off after the firmware; cold initialization required"},
    {FailStage::HcMapNull, "controller map"},
    {FailStage::HcMapZeroVa, "controller map"},
    {FailStage::LockAlloc, "host lock"},
    {FailStage::DmaAlloc, "DMA address/contiguity"},
    {FailStage::StopQueue, "request list stop"},
    {FailStage::SmmuMapNull, "SMMU map"},
    {FailStage::SmmuMapZeroVa, "SMMU map"},
  };

  for (const auto &c : cases) {
    SimEnv env;
    env.fail = c.stage;
    const char *why = "";
    CHECK(!env.bringUp(&why));
    CHECK(std::strcmp(why, c.why) == 0);
    for (const auto &ev : env.events) CHECK(ev != "quiesce");
    env.assertCleanZeroLeaks();

    // Clean retry succeeds.
    env.fail = FailStage::None;
    CHECK(env.bringUp(&why));
    CHECK(env.ready && !env.down && env.slots == 32 && env.listMode == 2);
  }
}

void testPreexistingLockPreserved()
{
  SimEnv env;
  env.lock = env.allocLock();
  FakeLock *orig = env.lock;
  env.fail = FailStage::StopQueue;
  const char *why = "";
  CHECK(!env.bringUp(&why));
  CHECK(env.lock == orig && orig->alive);
  CHECK(env.slotLock == nullptr);
  CHECK(env.liveBufs == 0 && env.liveMaps == 0 && env.liveLocks == 1);
  // Clean up test-owned lock for ASan.
  env.freeLock();
  env.assertCleanZeroLeaks();
}

void testPostQueueFailuresQuiesceOk()
{
  const struct {
    FailStage stage;
    const char *why;
    bool asleep;
  } cases[] = {
    {FailStage::StartQueue, "request list ready", false},
    {FailStage::NopOut, "NOP OUT", false},
    {FailStage::PowerQuery, "power mode query", false},
    {FailStage::DeviceWake, "wake (START STOP UNIT)", true},
    {FailStage::LunReady, "LUN 0 not ready", false},
  };

  for (const auto &c : cases) {
    SimEnv env;
    env.fail = c.stage;
    env.quiesceOk = true;
    env.deviceAsleep = c.asleep;
    const char *why = "";
    CHECK(!env.bringUp(&why));
    CHECK(std::strcmp(why, c.why) == 0);
    env.assertCleanZeroLeaks();

    // Verify exact teardown ordering: quiesce -> regionB -> listDma -> dma -> reset:slots -> unmap:smmu -> unmap:hc -> free:lock.
    auto findEv = [&](const char *name) -> size_t {
      for (size_t i = 0; i < env.events.size(); ++i) {
        if (env.events[i] == name) return i;
      }
      CHECK(false);
      return 0;
    };
    const size_t iQuiesce = findEv("quiesce");
    const size_t iRegB = findEv("free:regionB");
    const size_t iList = findEv("free:listDma");
    const size_t iDma = findEv("free:dma");
    const size_t iSlots = findEv("reset:slots");
    const size_t iSmmu = findEv("unmap:smmu");
    const size_t iHc = findEv("unmap:hc");
    const size_t iLock = findEv("free:lock");
    CHECK(iQuiesce < iRegB && iRegB < iList && iList < iDma && iDma < iSlots &&
          iSlots < iSmmu && iSmmu < iHc && iHc < iLock);

    // Clean retry succeeds.
    env.fail = FailStage::None;
    CHECK(env.bringUp(&why));
    CHECK(env.ready && !env.down && env.slots == 32 && env.listMode == 2);
  }
}

void testPostQueueFailuresQuiesceFailsRetainsDma()
{
  const struct {
    FailStage stage;
    const char *why;
    bool asleep;
  } cases[] = {
    {FailStage::StartQueue, "request list ready", false},
    {FailStage::NopOut, "NOP OUT", false},
    {FailStage::PowerQuery, "power mode query", false},
    {FailStage::DeviceWake, "wake (START STOP UNIT)", true},
    {FailStage::LunReady, "LUN 0 not ready", false},
  };

  for (const auto &c : cases) {
    SimEnv env;
    env.fail = c.stage;
    env.quiesceOk = false;
    env.deviceAsleep = c.asleep;
    const char *why = "";
    CHECK(!env.bringUp(&why));
    CHECK(std::strcmp(why, c.why) == 0);
    CHECK(!env.ready && env.down);
    // All DMA buffers, mappings, and lock MUST remain retained when quiesce fails.
    CHECK(env.dma != nullptr && env.dma->alive);
    CHECK(env.listDma != nullptr && env.listDma->alive);
    CHECK(env.regionB != nullptr && env.regionB->alive);
    CHECK(env.hcMap.alive && env.smmuMap.alive);
    CHECK(env.lock != nullptr && env.lock->alive);
    CHECK(env.liveBufs == 3 && env.liveMaps == 2 && env.liveLocks == 1);
    for (const auto &ev : env.events) CHECK(ev.rfind("free:", 0) != 0 && ev.rfind("unmap:", 0) != 0);

    // Subsequent retry refuses immediately because transport is down.
    env.fail = FailStage::None;
    CHECK(!env.bringUp(&why));
    CHECK(std::strcmp(why, "transport down") == 0);
  }
}

void testPartialUpgradeRollback()
{
  SimEnv env;
  env.upgradeList = true;
  env.upgradeRegionB = false;
  env.fail = FailStage::NopOut;
  env.quiesceOk = true;
  const char *why = "";
  CHECK(!env.bringUp(&why));
  env.assertCleanZeroLeaks();
  for (const auto &ev : env.events) CHECK(ev != "free:regionB");
}

}  // namespace

int main()
{
  testPlanMatrix();
  testPreQueueFailuresAndRetry();
  testPreexistingLockPreserved();
  testPostQueueFailuresQuiesceOk();
  testPostQueueFailuresQuiesceFailsRetainsDma();
  testPartialUpgradeRollback();
  std::printf("PASS: %u ufs-host-lifecycle checks\n", gChecks);
  return 0;
}
