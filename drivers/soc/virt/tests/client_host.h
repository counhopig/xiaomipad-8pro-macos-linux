// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included by lifetime_host.cpp with its real named allocator, RM notifications and reclaim paths.
using UInt32 = uint32_t;
using user_addr_t = uintptr_t;
using OSDictionary = int;
using IOExternalMethodDispatch = int;
enum { kIOReturnNotPrivileged = 20, kIOReturnUnsupported, kIOReturnError, kIOReturnNotReady, kIOReturnBusy,
       kIOReturnDeviceError, kIOReturnNotFound, kIOClientPrivilegeAdministrator, kIOUserClientDefaultLockingKey,
       kIODirectionOut, THREAD_UNINT, page_size = 4096 };
constexpr uint64_t NSEC_PER_SEC = 1000000000;
#include "poll_host.h"
static void nanoseconds_to_absolutetime(uint64_t n, uint64_t *p) { *p = n; }
static void clock_absolutetime_interval_to_deadline(uint64_t n, uint64_t *p) { *p = n; }
static void sm8750CpuQosBegin(int, int) { assert(!qos); qos = true; }
static void sm8750CpuQosEnd(int, int) { assert(qos); qos = false; }
static uint64_t IOMin(uint64_t a, uint64_t b) { return a < b ? a : b; }
using IOLock = int;
static IOLock *IOLockAlloc() { return new int; }
static void IOLockFree(IOLock *p) { delete p; }
static void IOLockLock(IOLock *) { assert(!clientLocked && !locked); clientLocked = true; }
static void IOLockUnlock(IOLock *) { assert(clientLocked && !locked); clientLocked = false; }
static void IOLockWakeup(IOLock *, unsigned *, bool) { assert(clientLocked); }
// Simulate the last two sleeping runners draining after halt kicks both.
static void IOLockSleep(IOLock *, unsigned *running, int mode)
{
  assert(clientLocked && mode == THREAD_UNINT && *running == 3);
  assert(!rm.machines->resumeMask && rm.machines->vcpuCount == 2);
  for (unsigned i = 0; i < 2; ++i)
    assert(rm.lines[i].used && rm.lines[i].generation == 1);
  *running = 0;
}
static unsigned tasks;
static void task_reference(task_t t) { assert(t == 1); ++tasks; }
static void task_deallocate(task_t t) { assert(t == 1 && tasks); --tasks; }
struct OSObject { unsigned refs; void release() { assert(refs); --refs; } };
static OSObject yes, no, *kOSBooleanTrue = &yes, *kOSBooleanFalse = &no, *entitlement;
struct IOExternalMethodArguments {
  const uint64_t *scalarInput;
  uint64_t *scalarOutput;
  unsigned scalarInputCount, scalarOutputCount, structureInputSize, structureOutputSize;
  IOMemoryDescriptor *structureInputDescriptor, *structureOutputDescriptor;
  void *structureInput;
  unsigned asyncWakePort, asyncReferenceCount, structureVariableOutputData;
};
struct IOService {};
using IOTrap = int (IOService::*)(void *, void *, void *, void *, void *, void *);
struct IOExternalTrap { IOService *object; IOTrap func; };
struct IOUserClient : IOService {
  virtual ~IOUserClient() = default;
  virtual void free() {}
  virtual int clientClose() = 0;
  virtual int clientMemoryForType(UInt32, IOOptionBits *, IOMemoryDescriptor **) = 0;
  virtual int externalMethod(uint32_t, IOExternalMethodArguments *, IOExternalMethodDispatch * = nullptr,
                             OSObject * = nullptr, void * = nullptr) = 0;
  virtual IOExternalTrap *getTargetAndTrapForIndex(IOService **, UInt32) = 0;
  virtual bool initWithTask(task_t, void *, UInt32, OSDictionary *) { return true; }
  static int clientHasPrivilege(void *s, int) { return !s; }
  static OSObject *copyClientEntitlement(task_t t, const char *key)
  {
    assert(t == 1 && !strcmp(key, "com.apple.security.hypervisor"));
    if (entitlement) ++entitlement->refs;
    return entitlement;
  }
  void setProperty(int, OSObject *) {}
  bool attach(IOService *) { return true; }
  bool start(IOService *) { return true; }
  void detach(IOService *) {}
  void release() { free(); delete this; }
  void terminate() {}
};
struct Sm8750Gunyah : IOService {
  int newUserClient(task_t, void *, UInt32, OSDictionary *, IOUserClient **);
};
static Sm8750GunyahEvent event;
static bool failOut;
static int copyin(uintptr_t at, void *dst, size_t n)
{
  assert(n == sizeof event);
  if (at != uintptr_t(&event)) return 1;
  memcpy(dst, &event, n);
  return 0;
}
static int copyout(const void *src, uintptr_t at, size_t n)
{
  assert(at == uintptr_t(&event) && n == sizeof event);
  if (failOut) return 1;
  memcpy(&event, src, n);
  return 0;
}
struct Registers { uint64_t x[5]; };
static Registers result;
static bool kickOnRun, *stopOnRun;
static uint64_t answer;
static Registers hvc(uint64_t call, uint64_t cap, uint64_t value)
{
  if (call == kBellSend) { assert(cap == 88 && value == 1); return {}; }
  assert(call == kVcpuRun);
  if (cap == 100) assert(rm.machines->resumeMask == 3);
  else assert(cap == 99 && rm.machines->resumeMask == 1);
  answer = value;
  assert(qos && !locked && !clientLocked);
  if (stopOnRun) *stopOnRun = true;
  if (kickOnRun) { ++rm.lines[0].generation; kickOnRun = false; }
  return result;
}
int Machine::allocate(uint64_t, uint64_t) { assert(false); return 0; }
static bool failBoot;
int Machine::resources()
{
  if (failBoot) return kIOReturnDeviceError;
  enabled[11] = true;
  rm.lines[0] = {11, true, false};
  vcpus[vcpuCount++] = {99, &rm.lines[0]};
  bells[bellCount++] = {88, 42};
  return 0;
}
#include "boot.inc"
#include "client.inc"

static void clientTests()
{
  struct OSNumber : OSObject { unsigned value; } one{{}, 1};
  Sm8750Gunyah service;
  IOUserClient *client = nullptr;
  auto open = [&](unsigned type, void *admin = nullptr) {
    const int rc = service.newUserClient(1, admin, type, nullptr, &client);
    assert(!yes.refs && !no.refs && !one.refs);
    return rc;
  };
  auto close = [&] {
    assert(!client->clientClose());  // XNU clientDied calls this even without Stop
    client->release();
    assert(!tasks && !prepared && !locked && !clientLocked && !rm.machines);
  };
  auto trap = [&](unsigned index, uintptr_t arg, void *ptr = nullptr) {
    IOService *target = nullptr;
    auto *t = client->getTargetAndTrapForIndex(&target, index);
    if (!t) return int(KERN_SUCCESS);  // XNU keeps the successful filter result.
    return (target->*t->func)(reinterpret_cast<void *>(arg), ptr, nullptr, nullptr, nullptr, nullptr);
  };
  assert(open(1, &service) == kIOReturnNotPrivileged);
  entitlement = &no;
  assert(open(1) == kIOReturnNotPrivileged);
  entitlement = &one;
  assert(open(1, &service) == kIOReturnNotPrivileged);
  entitlement = &yes;
  assert(open(0) == kIOReturnNotPrivileged && open(2, &service) == kIOReturnUnsupported);
  caller = 2;
  assert(open(1) == kIOReturnNotPrivileged);
  caller = 1;
  rm = {};
  assert(!open(0, &service) && !tasks);
  IOExternalMethodArguments args{};
  IOService *target = nullptr;
  assert(!client->getTargetAndTrapForIndex(&target, 0));
  assert(trap(0, 0, &event) == KERN_SUCCESS);
  assert(client->externalMethod(2, &args) == kIOReturnBadArgument);
  assert(!client->externalMethod(5, &args));
  close();

  fragmented = false;
  for (int scenario = 0; scenario < 8; ++scenario) {
    rm = {};
    copied = 0;
    assert(!open(1) && tasks == 1);
    uint64_t in[] = {chunk, chunk}, cpus = 0;
    args = {};
    args.scalarInput = in;
    args.scalarInputCount = 2;
    auto call = [&](unsigned id) { return client->externalMethod(id, &args); };
    caller = 2;
    assert(call(0) == kIOReturnNotPrivileged);
    assert(trap(0, 0) == kIOReturnNotPrivileged && trap(1, 42) == kIOReturnNotPrivileged);
    assert(trap(2, 0) == kIOReturnNotPrivileged);
    caller = 1;
    assert(client->clientMemoryForType(0, nullptr, nullptr) == kIOReturnBadArgument);
    assert(call(3) == kIOReturnBadArgument && call(5) == kIOReturnBadArgument);
    args.asyncWakePort = 1;
    assert(call(0) == kIOReturnBadArgument);
    args.asyncWakePort = 0;
    collision = true;
    assert(call(0) == kIOReturnVMError && !reservedBytes && released == ports);
    collision = false;
    assert(!call(0) && call(0) == kIOReturnBusy && mappings == 1);
    assert(trap(0, 0, &event) == kIOReturnBadArgument);
    IOBufferMemoryDescriptor image;
    args.scalarOutput = &cpus;
    args.scalarOutputCount = 1;
    assert(call(1) == kIOReturnBadArgument && call(2) == kIOReturnBadArgument);
    args.structureInputDescriptor = &image;
    image.length = 65ull << 20;
    assert(call(1) == kIOReturnBadArgument);
    image.length = 2 * chunk;
    args.structureOutputDescriptor = &image;
    assert(call(1) == kIOReturnBadArgument);
    args.structureOutputDescriptor = nullptr;
    args.structureVariableOutputData = 1;
    assert(call(1) == kIOReturnBadArgument);
    args.structureVariableOutputData = 0;
    args.structureInputSize = 1;
    assert(call(1) == kIOReturnBadArgument);
    args.structureInputSize = 0;
    in[1] = UINT64_MAX;
    assert(call(1) == kIOReturnBadArgument && reservedBytes == chunk);
    in[1] = chunk;
    shortRead = scenario == 0;
    failBoot = scenario == 1;
    if (shortRead || failBoot) {
      assert(call(1) == (shortRead ? int(kIOReturnVMError) : kIOReturnDeviceError));
      assert(!prepared && reservedBytes == chunk && pending && !rm.machines);
    } else {
      assert(!call(1) && cpus == 1 && copied == image.length && !prepared && reservedBytes == 3 * chunk);
      assert(call(1) == kIOReturnNotReady && trap(2, 0) == kIOReturnUnsupported);
      assert(trap(1, 43) == kIOReturnNotFound && !trap(1, 42));
      assert(trap(1, 1ull << 32) == kIOReturnBadArgument && trap(1, 42, &event) == kIOReturnBadArgument);
      assert(trap(0, 1, &event) == kIOReturnBadArgument && trap(0, 0) == kIOReturnBadArgument);
      assert(trap(0, 0, reinterpret_cast<void *>(8)) == kIOReturnVMError);
      event = {};
      auto run = [&] { return trap(0, 0, &event); };
#include "poll_cases.inc"
      result = {{0, kMmioWrite, UINT64_MAX - 7, 8, 0}};
      assert(run() == kIOReturnDeviceError);
      result = {{0, kMmioRead, 32, 3, 0}};
      assert(run() == kIOReturnDeviceError);
      result = {{0, kMmioRead, 33, 4, 0}};
      assert(run() == kIOReturnDeviceError);
      result = {{0, kMmioRead, 32, 1, 99}};
      assert(!run() && event.event == kSm8750GunyahEventRead && !event.value && event.width == 1);
      event.value = 256;
      assert(run() == kIOReturnBadArgument);
      event.value = 42;
      result = {{kRetry}};
      assert(!run() && answer == 42 && !event.event && event.value == 42);
      result = {{0, kMmioWrite, 16, 2, 0x12345}};
      assert(!run() && event.event == kSm8750GunyahEventWrite && event.address == 16 && event.value == 0x2345);
      event.value = 0;
      result = {{0, kReady}};
      failOut = true;
      assert(run() == kIOReturnVMError);
      failOut = false;
      if (scenario == 7) {
        // Park CPU 0 inside Run. Only a distinct index may enter EL2.
        auto *c = static_cast<Sm8750GunyahClient *>(client);
        auto &m = *rm.machines;
        enabled[12] = true;
        rm.lines[1] = {12, true, false};
        m.vcpus[m.vcpuCount++] = {100, &rm.lines[1]};
        c->running = 1;
        m.resumeMask = 1;
        event = {};
        assert(run() == kIOReturnBadArgument);
        result = {{0, kReady}};
        assert(!trap(0, 1, &event) && !event.event);
        assert(c->running == 1 && m.resumeMask == 1);
        rm.lines[0].generation = 0;
        c->running = 3;
        m.resumeMask = 3;
        args = {};
        assert(!call(2) && !c->running && !m.vcpuCount);
        assert(!enabled[11] && !enabled[12]);
      } else if (scenario == 6) {
        // Stop published while EL2 returns an error. Close must find no live run.
        auto *c = static_cast<Sm8750GunyahClient *>(client);
        stopOnRun = &c->stopping;
        result = {{99}};
        tick = 0;
        unsigned beforeWait = waits;
        assert(!run() && event.event == kSm8750GunyahEventExit && !event.value);
        assert(!qos && !c->running && !rm.machines->resumeMask && waits == beforeWait);
        stopOnRun = nullptr;
      } else {
        expected = rm.machines;
        expectedType = uint16_t(scenario - 1);
        rm.assembler.first = {kRpcApi, kTypeNotification, 0, kNotifyVmExited};
        rm.assembler.bytes = 5;
        rm.assembler.payload[0] = 7;
        rm.assembler.payload[2] = uint8_t(expectedType);
        rm.received();
        assert(!run() && event.event == kSm8750GunyahEventExit && !event.width && !event.address);
        assert(event.value == (scenario == 2 ? 1u : scenario == 5 ? 0u : 2u));
        args = {};
        assert(!call(2) && !call(2) && !run() && event.value == kSm8750GunyahExitFailed);
      }
    }
    close();
    assert(pending && reservedBytes == chunk && released + 1 == ports);
    mappings = 0;
    void *timer = pending;
    pending = nullptr;
    releaseRam(timer, nullptr);
    assert(!reservedBytes && released == ports);
  }
}
