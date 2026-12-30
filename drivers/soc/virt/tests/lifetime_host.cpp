// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the driver's actual buffer and teardown methods with synchronous RM and IOKit doubles.
#include <cassert>
#include <cstring>
#include "GunyahAbi.h"
#include "GunyahMemory.h"
#include "Sm8750GunyahNamed.h"

namespace gunyah {
using IOReturn = int;
using IOOptionBits = unsigned;
constexpr int kIOReturnSuccess = 0, kIOReturnIOError = 1, kIOReturnIPCError = 2;
static uint64_t max_mem = 1024;
constexpr int kIODirectionInOut = 1, kIOMemoryPhysicallyContiguous = 2, kIOMemoryMapperNone = 4, kIOMemoryKernelUserShared = 8;
constexpr int kernel_task = 0;
#define OSDeclareFinalStructors(name)
#define OSDefineMetaClassAndFinalStructors(name, base)
#define OSSafeReleaseNULL(p) do { if (p) (p)->release(); (p) = nullptr; } while (0)
#define IODelete(p, type, count) delete[] (p)
#define IOLog(...) ((void)0)

constexpr uint64_t chunk = SM8750_GUNYAH_CHUNK;
constexpr int page_shift = 12, kIOMemoryIncoherentIOFlush = 1;
enum { kIOReturnBadArgument = 3, kIOReturnNoMemory, kIOReturnNoResources, kIOReturnAborted, kIOReturnVMError };
enum { KERN_SUCCESS, KERN_NO_SPACE, KERN_ABORTED };
constexpr int VM_FLAGS_FIXED = 0, VM_PROT_READ = 1, VM_PROT_WRITE = 2, MAP_MEM_NAMED_CREATE = 4, VM_INHERIT_NONE = 5;
constexpr int kernel_map = 0, IPC_PORT_NULL = 0, THREAD_CALL_PRIORITY_LOW = 1, THREAD_CALL_OPTIONS_ONCE = 2;
constexpr int kMillisecondScale = 1000000;
using task_t = int;
using ipc_port_t = unsigned;
using ppnum_t = unsigned;
using memory_object_size_t = uint64_t;
using mach_vm_offset_t = uint64_t;
using thread_call_param_t = void *;
using thread_call_t = void *;
using IOAddressRange = MemEntry;
#define IONew(t,n) new t[n]
#define IONewZero(t,n) new t[n]()
#define IONewData IONew
#define IODeleteData IODelete

static unsigned ports, released, attempts, checks, mappings, flushes;
static bool collision, pressure, abortRun, fragmented;
static void *pending;
static task_t caller = 1;
static task_t current_task() { return caller; }
static int get_task_map(task_t t) { return t; }
static int mach_make_memory_entry_64(int, uint64_t *, int, int flags, unsigned *port, int)
{
  assert(flags == (MAP_MEM_NAMED_CREATE | VM_PROT_READ | VM_PROT_WRITE));
  *port = ++ports;
  return 0;
}
static int mach_vm_wire_level_monitor(uint64_t pages)
{
  assert(pages && checks++ == attempts);
  return pressure;
}
static int mach_memory_entry_populate_contiguous(unsigned, uint64_t done, uint64_t block, unsigned *first)
{
  ++attempts;
  if (abortRun && done) return KERN_ABORTED;
  if (block > (fragmented ? 65536 : chunk / 2)) return KERN_NO_SPACE;
  *first = unsigned((done >> page_shift) * (fragmented ? 2 : 1));
  return 0;
}
static int mach_vm_map(int map, uint64_t *at, uint64_t, int, int flags, unsigned, int, bool copy, int prot, int max, int inherit)
{
  assert(map == current_task() && *at == chunk && flags == VM_FLAGS_FIXED);
  assert(!copy && prot == 3 && max == 3 && inherit == VM_INHERIT_NONE);
  if (collision) return 1;
  ++mappings;
  return 0;
}
static void mach_memory_entry_port_release(unsigned port) { assert(port); ++released; }
static bool gunyahEntryAlone(unsigned) { return mappings == 0; }
static void *thread_call_allocate_with_options(void (*)(void *, void *), void *p, int, int) { return p; }
static void thread_call_free(void *p) { assert(p && !pending); }
static void clock_interval_to_deadline(int, int, uint64_t *d) { *d = 1; }
static void thread_call_enter_delayed(void *p, uint64_t) { assert(!pending); pending = p; }

static bool shortRead;
static unsigned prepared, copied;
struct IOBufferMemoryDescriptor {
  int prepare(int) { ++prepared; return 0; }
  void complete(int) { assert(prepared); --prepared; }
  uint64_t readBytes(uint64_t, void *dst, uint64_t n)
  {
    memset(dst, 0xaa, n);
    return shortRead ? n - 1 : n;
  }
  uint64_t writeBytes(uint64_t offset, const void *src, uint64_t n)
  {
    assert(offset == copied && offset + n <= length && *static_cast<const uint8_t *>(src) == 0xaa);
    copied += n;
    return n;
  }
  uint64_t length = 0;
  static IOBufferMemoryDescriptor *withAddressRanges(MemEntry *list, unsigned count, unsigned, void *)
  {
    auto *p = new IOBufferMemoryDescriptor;
    for (unsigned i = 0; i < count; ++i) p->length += list[i].bytes;
    return p;
  }
  uint64_t getLength() const { return length; }
  int performOperation(int, uint64_t at, uint64_t bytes)
  {
    assert(bytes == chunk && at + bytes <= length);
    ++flushes;
    return 0;
  }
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

static bool clientLocked;
struct Line {
  unsigned intid;
  bool used, stranded;
  unsigned generation = 0;
  unsigned now() const { return generation; }
  bool wait(unsigned, uint64_t) { return false; }
  void kick() { assert((locked || clientLocked) && enabled[intid]); ++generation; }
};
using IOMemoryDescriptor = IOBufferMemoryDescriptor;
#include "machine.inc"
#include "named.inc"
struct Rm {
  Assembler assembler;
  uint32_t pending, error;
  uint16_t seq;
  bool replied, lost;
  uint8_t reply[kMaxReceived];
  size_t replyBytes;
  void received();
  void follow(Line *) {}
  Line tx, rx, lines[6];
  bool asleep;
  void setAsleep(bool);
  Machine *machines;
  int state, stopResult, reclaimResult;
  unsigned calls, waits;
  uint16_t self;
  int shareResult;
  int transact(unsigned op, const void *data, size_t bytes, uint32_t *handle = nullptr, size_t = 0)
  {
    ++calls;
    if (op == kVmAllocVmid) { *handle = 7; return 0; }
    if (op == kVmConfigImage) {
      auto *image = static_cast<const ConfigImage *>(data);
      assert(image->vmid == 7 && bytes == sizeof *image);
      return 0;
    }
    if (op == kMemLend || op == kMemShare) {
      uint32_t words[4];
      memcpy(words, data, sizeof words);
      assert(words[1] == (op == kMemShare ? 0x52414du : 0u));
      assert((words[3] >> 16) == (kAclR | kAclW | kAclX));
      *handle = 91;
      return shareResult;
    }
    if (op == kMemAppend) return kIOReturnIOError;
    if (op == kVmStop) {
      assert(bytes == sizeof(StopRequest));
      const auto &stop = *static_cast<const StopRequest *>(data);
      assert(stop.flags == kStopForce && stop.reason == 3);
      // Request reason 3 is not a guest RESET2 notification.
      assert(machines->vmid == stop.vmid && exitReason(machines->exitType) == ExitReason::failed);
      return stopResult;
    }
    assert(op == kMemReclaim);
    return reclaimResult;
  }
};
static Rm rm;
#include "give.inc"
#include "sleep.inc"
using event_t = uintptr_t;
static Machine *expected;
static uint16_t expectedType;
static uint8_t expectedStatus = kExited;
static unsigned wakes;
static void IOLockWakeup(int, bool *, bool) { assert(false); }
static void thread_wakeup(event_t event)
{
  if (clientLocked && rm.machines && rm.machines->status != kExited) return;
  assert(locked && event == (uintptr_t)&expected->status);
  assert(expected->status == expectedStatus && expected->exitType == expectedType);
  ++wakes;
}
#include "status.inc"
#include "received.inc"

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
  if (previous != kRunning) return status = kReset;
  // Complete a forced stop with an unrecognized RM exit type.
  expected = this;
  expectedType = 0xffff;
  rm.assembler.first = {kRpcApi, kTypeNotification, 0, kNotifyVmExited};
  rm.assembler.bytes = 5;
  memcpy(rm.assembler.payload, &vmid, sizeof vmid);
  memcpy(rm.assembler.payload + sizeof vmid, &expectedType, sizeof expectedType);
  rm.received();
  assert(status == kExited && exitReason(exitType) == ExitReason::failed);
  return status;
}
#include "teardown.inc"

static void duplicateExit(uint8_t finalStatus)
{
  rm = {};
  Machine m{};
  m.vmid = 7;
  m.status = kRunning;
  rm.machines = expected = &m;
  auto &a = rm.assembler;
  a.first = {kRpcApi, kTypeNotification, 0, kNotifyVmExited};
  a.bytes = 5;
  a.payload[0] = 7;
  expectedType = 0;  // A recorded unknown type is not an empty slot.
  const unsigned before = wakes;
  rm.received();
  assert(wakes == before + 1);
  if (finalStatus != kExited) {
    a.first.message = kNotifyVmStatus;
    a.payload[4] = expectedStatus = finalStatus;
    rm.received();
    assert(wakes == before + 2);
  }
  // Replay before the waiter reacquires rm.state.
  const unsigned notified = wakes;
  a.first.message = kNotifyVmExited;
  a.payload[2] = 2;
  rm.received();
  assert(m.status == finalStatus && m.exitType == expectedType && wakes == notified);
  expectedStatus = kExited;
  rm = {};
}

static void exits()
{
  duplicateExit(kExited);
  duplicateExit(kReset);
  duplicateExit(kResetFailed);
  rm = {};
  wakes = 0;
  Machine m{}, other{};
  m.vmid = 7;
  other.vmid = 8;
  other.status = kRunning;
  other.next = &m;
  rm.machines = &other;
  expected = &m;
  auto &a = rm.assembler;
  a.first = {kRpcApi, kTypeNotification, 0, kNotifyVmExited};
  a.payload[0] = 7;
  a.payload[2] = 1;
  m.status = kRunning;
  for (a.bytes = 0; a.bytes < 5; ++a.bytes) rm.received();
  a.payload[1] = 1;  // same low byte, different VMID
  rm.received();
  assert(!wakes && m.status == kRunning && !m.exitType);
  a.payload[1] = 0;
  const struct { uint16_t type; ExitReason reason; } cases[] = {
    {1, ExitReason::off}, {2, ExitReason::reset}, {3, ExitReason::reset},
    {0, ExitReason::failed}, {0x101, ExitReason::failed},
  };
  for (auto c : cases) {
    m.vmid = 7;
    m.status = kRunning;
    other.next = &m;
    expectedType = c.type;
    a.payload[2] = uint8_t(c.type);
    a.payload[3] = uint8_t(c.type >> 8);
    const unsigned before = wakes;
    rm.received();
    assert(wakes == before + 1 && other.status == kRunning && !other.exitType);
    assert(exitReason(m.exitType) == c.reason);
    assert(m.takeDown() && !m.exitType && !other.next);
  }
  rm = {};
}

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
static void namedMemory()
{
  Machine m{};
  max_mem = 128 * chunk;
  assert(m.allocateRam(2, chunk, chunk) == kIOReturnBadArgument);
  assert(m.allocateRam(1, chunk + 1, chunk) == kIOReturnBadArgument);
  assert(m.allocateRam(1, chunk, chunk - 1) == kIOReturnBadArgument);
  assert(m.takeDown() && !reservedBytes);
  pressure = true;
  assert(m.allocateRam(1, chunk, chunk) == kIOReturnNoResources);
  assert(m.takeDown() && !reservedBytes && released == ports);
  pressure = false;
  checks = attempts = 0;
  abortRun = true;
  assert(m.allocateRam(1, chunk, chunk) == kIOReturnAborted && attempts == 3);
  assert(m.takeDown() && !reservedBytes && released == ports && !mappings);
  abortRun = false;
  collision = true;
  assert(m.allocateRam(1, chunk, chunk) == kIOReturnVMError);
  assert(m.allocateImage(chunk) == kIOReturnBadArgument);
  assert(m.takeDown() && !reservedBytes && released == ports && !mappings);
  collision = false;

  assert(!m.allocateRam(1, chunk, 2 * chunk));
  assert(m.runs[1].count == 1 && m.runs[1].list[0].bytes == 2 * chunk);
  assert(m.allocateImage(63 * chunk) == kIOReturnNoResources);
  assert(!m.allocateImage(chunk));
  assert(!flushPages(m.named->pages) && !flushPages(m.guest) && flushes == 3);
  rm = {};
  m.vmid = 7;
  assert(!m.give(0) && !m.give(1) && rm.calls == 2);
  assert(m.takeDown() && pending && reservedBytes == 2 * chunk && released + 1 == ports);
  assert(!reserveMemory(&reservedBytes, max_mem, 63 * chunk, 0));
  void *timer = pending;
  pending = nullptr;
  releaseRam(timer, nullptr);
  assert(pending == timer && reservedBytes == 2 * chunk);
  mappings = 0;
  pending = nullptr;
  releaseRam(timer, nullptr);
  assert(!reservedBytes && released == ports);

  fragmented = true;
  for (int fault = 0; fault < 3; ++fault) {
    rm = {};
    assert(!m.allocateRam(1, chunk, 17 * chunk) && m.runs[1].count == 544);
    m.vmid = 7;
    mappings = 0;
    rm.shareResult = fault == 1 ? kIOReturnIPCError : 0;
    rm.reclaimResult = fault == 2 ? kIOReturnIOError : 0;
    assert(m.give(1) == (fault == 1 ? kIOReturnIPCError : kIOReturnIOError));
    assert(m.owner[1] == (fault == 1 ? Owner::unknown : Owner::rm));
    assert(m.takeDown() == (fault == 0));
    assert(rm.calls == (fault == 1 ? 2u : 4u));
    assert(reservedBytes == (fault ? 17 * chunk : 0) && released + !!fault == ports);
    reservedBytes = 0; // reset simulated quarantine
    released = ports;
  }
}
#include "client_host.h"
}  // namespace gunyah

int main()
{
  using namespace gunyah;
  resume();
  exits();
  failedStop(kIOReturnIOError);  // send failed
  failedStop(kIOReturnIPCError); // no usable reply
  retainedMapping(false);
  retainedMapping(true);
  namedMemory();
  clientTests();
}
