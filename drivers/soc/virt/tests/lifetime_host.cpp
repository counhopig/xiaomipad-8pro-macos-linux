// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the driver's actual buffer and teardown methods with synchronous RM and IOKit doubles.
#include <cassert>
#include <cstring>
#include "GunyahAbi.h"
#include "GunyahMemory.h"
#include "Sm8750GunyahClient.h"

namespace gunyah {
using IOReturn = int;
using IOOptionBits = unsigned;
constexpr int kIOReturnSuccess = 0, kIOReturnIOError = 1, kIOReturnIPCError = 2;
constexpr uint64_t max_mem = 1024;
constexpr int kIODirectionInOut = 1, kIOMemoryPhysicallyContiguous = 2, kIOMemoryMapperNone = 4, kIOMemoryKernelUserShared = 8;
constexpr int kernel_task = 0;
#define OSDeclareFinalStructors(name)
#define OSDefineMetaClassAndFinalStructors(name, base)
#define OSSafeReleaseNULL(p) do { if (p) (p)->release(); (p) = nullptr; } while (0)
#define IODelete(p, type, count) delete[] (p)
#define IOLog(...) ((void)0)

struct IOBufferMemoryDescriptor {
  unsigned refs = 1;
  virtual ~IOBufferMemoryDescriptor() = default;
  virtual void free() { delete this; }
  void retain() { ++refs; }
  void release() { if (!--refs) free(); }
  bool initWithPhysicalMask(int, unsigned, uint64_t, uint64_t, int) { return true; }
};
#include "shared.inc"

struct vm_page {};
static vm_page *vm_page_get_next(vm_page *) { return nullptr; }
static void vm_page_free_unlocked(vm_page *) { assert(false); }
static bool enabled[64], locked, paused;
static int idlePort, idle;
static void sm8750CpuQosQuiesce(int, int) { assert(locked); paused = true; }
static void sm8750CpuQosResume(int, int) { assert(locked); paused = false; }
static void armcpu_spi_set_enabled(unsigned id, bool on) { assert(locked && (!paused || !on)); enabled[id] = on; }
static void IOLockLock(int) { assert(!locked); locked = true; }
static void IOLockUnlock(int) { assert(locked); locked = false; }

struct Line {
  unsigned intid;
  bool used, stranded;
  unsigned generation = 0;
  void kick() { assert(locked && enabled[intid]); ++generation; }
};
struct Machine {
  Machine *next;
  uint16_t vmid;
  uint8_t status;
  unsigned vcpuCount, blockCount, resumeMask;
  struct { Line *line; } vcpus[1];
  struct Runs { MemEntry *list; } runs[2];
  vm_page **blocks;
  IOBufferMemoryDescriptor *guest, *shared;
  uint64_t guestBytes;
  uint32_t handles[2];
  Owner owner[2];
  uint8_t waitWhile(uint8_t);
  bool takeDown();
};
struct Rm {
  Line tx, rx, lines[6];
  bool asleep;
  void setAsleep(bool);
  Machine *machines;
  int state, stopResult, reclaimResult;
  unsigned calls, waits;
  int transact(unsigned op, const void *, size_t)
  {
    ++calls;
    if (op == kVmStop) return stopResult;
    assert(op == kMemReclaim);
    return reclaimResult;
  }
};
static Rm rm;
#include "sleep.inc"

static void resume()
{
  rm = {};
  rm.tx.intid = 1;
  rm.rx.intid = 2;
  Machine vm[6]{};
  for (unsigned i = 0; i < 6; ++i) {
    Line &line = rm.lines[i];
    line = {10 + i, i != 1, i == 2};
    vm[i].status = i == 3 ? kExited : i == 4 ? kReset : kRunning;
    vm[i].resumeMask = i == 5 ? 0 : 1;
    vm[i].vcpuCount = 1;
    vm[i].vcpus[0].line = &line;
    vm[i].next = rm.machines;
    rm.machines = &vm[i];
  }
  enabled[1] = enabled[2] = enabled[10] = true;
  rm.setAsleep(true);
  assert(paused && !enabled[1] && !enabled[2] && !enabled[10]);
  for (auto &line : rm.lines) assert(!line.generation);
  rm.setAsleep(false);
  assert(!paused && enabled[1] && enabled[2] && enabled[10] && !enabled[11] && !enabled[12]);
  assert(!rm.tx.generation && !rm.rx.generation);
  for (unsigned i = 1; i < 6; ++i) assert(!rm.lines[i].generation);
  // A changed generation breaks the old timer wait even if wake preceded assert_wait.
  assert(rm.lines[0].generation == 1);
  rm.setAsleep(false);
  assert(rm.lines[0].generation == 1);
  rm.setAsleep(true);
  vm[0].resumeMask = 0;  // halt drained run() while asleep
  rm.setAsleep(false);
  assert(rm.lines[0].generation == 1);
  rm.setAsleep(true);
  vm[1].next = nullptr;  // removed from the RM list before resume
  vm[0].resumeMask = 1;
  rm.setAsleep(false);
  assert(rm.lines[0].generation == 1);
  rm = {};
}
static int vmCall(unsigned, uint16_t) { ++rm.calls; return 0; }
uint8_t Machine::waitWhile(uint8_t previous)
{
  ++rm.waits;
  assert(!rm.stopResult);
  return status = previous == kRunning ? kExited : kReset;
}
#include "teardown.inc"

static void failedStop(int error)
{
  Machine m{};
  rm = {};
  rm.machines = &m;
  rm.stopResult = error;
  m.vmid = 7;
  m.status = kRunning;
  m.owner[0] = m.owner[1] = Owner::rm;
  Line line{50, true, false};
  m.vcpuCount = 1;
  m.vcpus[0].line = &line;
  m.guestBytes = reservedBytes = 256;
  assert(!m.takeDown());
  assert(!rm.machines && rm.calls == 1 && !rm.waits);
  assert(line.used && line.stranded && reservedBytes == 256);
  reservedBytes = 0; // reset the simulated host
}

static void retainedMapping(bool reclaimFails)
{
  Machine m{};
  rm = {};
  rm.machines = &m;
  rm.reclaimResult = reclaimFails ? kIOReturnIOError : kIOReturnSuccess;
  m.vmid = 7;
  m.status = kRunning;
  m.owner[1] = Owner::rm;
  m.shared = makeShared(128);
  assert(m.shared && reservedBytes == 128);
  auto *mapping = m.shared;
  mapping->retain();
  assert(m.takeDown() == !reclaimFails && rm.waits == 2);
  assert(reservedBytes == 128 && !reserveMemory(&reservedBytes, max_mem, 385, 0));
  mapping->release();
  if (reclaimFails) {
    assert(reservedBytes == 128 && !reserveMemory(&reservedBytes, max_mem, 385, 0));
    mapping->release(); // drop the quarantined reference only in the test
  }
  assert(!reservedBytes && reserveMemory(&reservedBytes, max_mem, 512, 0));
  reservedBytes = 0;
}
}  // namespace gunyah

int main()
{
  using namespace gunyah;
  resume();
  failedStop(kIOReturnIOError);  // send failed
  failedStop(kIOReturnIPCError); // no usable reply
  retainedMapping(false);
  retainedMapping(true);
}
