// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: yzddmr6/onepluspad-2pro-macos 952414d4 (BSD-2-Clause-Patent).
// Virtual machines from XNU at EL1 through the stock Gunyah hypervisor and its resource manager (RM). The specification is the
// Gunyah stack of linux-sm8750 e870203, drivers/virt/gunyah. GunyahRm is the transport, GunyahMachine the life cycle; here are the
// service and its user client, which runs the vCPUs (gunyah_vcpu.c). User space builds the guest and its devices, userland/virt.
#include <IOKit/IOKitKeys.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>

#include "GunyahMachine.h"
// Type 1 adapts yzddmr6/onepluspad-2pro-macos a54d7fa5 (BSD-2-Clause-Patent).
#include "Sm8750GunyahNamed.h"

using namespace gunyah;

// ------------------------------------------------------------------------------------------------------------------- service
class Sm8750Gunyah final : public IOService {
  OSDeclareFinalStructors(Sm8750Gunyah);

 public:
  bool start(IOService *provider) override;
  IOReturn setPowerState(unsigned long state, IOService *device) override;
  IOReturn newUserClient(task_t task, void *security, UInt32 type, OSDictionary *properties, IOUserClient **handler) override;
};
OSDefineMetaClassAndFinalStructors(Sm8750Gunyah, IOService);

#if GUNYAH_POLL
extern "C" bool gunyahCanPoll();
#endif

class Sm8750GunyahClient final : public IOUserClient {
  OSDeclareFinalStructors(Sm8750GunyahClient);
  Machine machine;
  task_t owner;   // retained only for type 1
#if GUNYAH_POLL
  uint32_t pollUs[Machine::kVcpus];  // Exclusive to the current run() for this index.
#endif
  uint8_t answerBytes[Machine::kVcpus];
  IOReturn startImage(IOExternalMethodArguments *args);
  IOReturn namedMethod(uint32_t selector, IOExternalMethodArguments *args);
  IOReturn trapReject(void *, void *, void *, void *, void *, void *);
  IOReturn trapRun(void *, void *, void *, void *, void *, void *);
  IOReturn trapRing(void *, void *, void *, void *, void *, void *);
  IOLock *lock;       // the machine's life cycle
  uint32_t running;   // vCPUs inside run()
  bool stopping, down;

  IOReturn create(uint64_t bytes, uint64_t sharedOrAddress);
  IOReturn load(uint64_t offset, IOExternalMethodArguments *args);
  IOReturn begin(uint64_t dtbOffset, uint64_t dtbBytes, uint64_t *vcpus);
  IOReturn run(uint64_t index, uint64_t value, uint64_t *out);
  IOReturn ring(uint64_t label);
  IOReturn halt();

 public:
  bool initWithTask(task_t task, void *security, UInt32 type, OSDictionary *properties) override;
  IOExternalTrap *getTargetAndTrapForIndex(IOService **target, UInt32 index) override;
  void free() override;
  IOReturn clientClose() override;
  IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) override;
  IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override;
};
OSDefineMetaClassAndFinalStructors(Sm8750GunyahClient, IOUserClient);

bool Sm8750Gunyah::start(IOService *provider)
{
  if (!IOService::start(provider)) return false;
  IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
  OSObject *property = chosen ? chosen->copyProperty("gunyah-resource-manager") : nullptr;
  OSData *data = OSDynamicCast(OSData, property);
  const Registers id = hvc(kHypIdentify);
  const bool ok = (id.x[0] & kApiVersionMask) == kApiVersion && data &&
                  rm.start(static_cast<const uint8_t *>(data->getBytesNoCopy()), data->getLength());
  if (ok) keptShared = makeShared(SM8750_GUNYAH_SHARED);
  IOLog("Sm8750Gunyah: api 0x%llx, RM %s, VMID %u\n", id.x[0], ok ? "answers" : data ? "does not answer" : "not described", rm.self);
  OSSafeReleaseNULL(property);
  OSSafeReleaseNULL(chosen);
  if (!ok || sm8750power::join(this) != kIOReturnSuccess) return false;
  setProperty("HYP_IDENTIFY", id.x[0], 64);
  setProperty("RM-VMID", rm.self, 16);
  registerService();
  return true;
}

IOReturn Sm8750Gunyah::setPowerState(unsigned long state, IOService *)
{
  rm.setAsleep(state == sm8750power::kOff);
  return kIOPMAckImplied;
}

IOReturn Sm8750Gunyah::newUserClient(task_t task, void *security, UInt32 type, OSDictionary *properties, IOUserClient **handler)
{
  if (type == kSm8750GunyahNamedClient) {
    if (!task || task == kernel_task || task != current_task()) return kIOReturnNotPrivileged;
    OSObject *value = IOUserClient::copyClientEntitlement(task, "com.apple.security.hypervisor");
    const bool allowed = value == kOSBooleanTrue;
    OSSafeReleaseNULL(value);
    if (!allowed) return kIOReturnNotPrivileged;
  } else {
    if (IOUserClient::clientHasPrivilege(security, kIOClientPrivilegeAdministrator) != kIOReturnSuccess) return kIOReturnNotPrivileged;
    if (type) return kIOReturnUnsupported;
  }
  Sm8750GunyahClient *client = new Sm8750GunyahClient();
  if (!client) return kIOReturnNoMemory;
  if (!client->initWithTask(task, security, type, properties) || !client->attach(this)) {
    client->release();
    return kIOReturnError;
  }
  if (!client->start(this)) {
    client->detach(this);
    client->release();
    return kIOReturnError;
  }
  *handler = client;
  return kIOReturnSuccess;
}

bool Sm8750GunyahClient::initWithTask(task_t task, void *security, UInt32 type, OSDictionary *properties)
{
  if (!IOUserClient::initWithTask(task, security, type, properties)) return false;
  // IOKit's own lock would keep IOServiceClose waiting for a vCPU that only the close wakes.
  setProperty(kIOUserClientDefaultLockingKey, kOSBooleanFalse);
  if (type == kSm8750GunyahNamedClient) {
    task_reference(task);
    owner = task;
  }
  lock = IOLockAlloc();
  return lock != nullptr;
}

void Sm8750GunyahClient::free()
{
  if (owner) task_deallocate(owner);
  if (lock) IOLockFree(lock);
  IOUserClient::free();
}

IOReturn Sm8750GunyahClient::create(uint64_t bytes, uint64_t sharedOrAddress)
{
  if (machine.guest || machine.named || down) return kIOReturnBusy;
  const IOReturn rc = owner ? machine.allocateRam(owner, sharedOrAddress, bytes) : machine.allocate(bytes, sharedOrAddress);
  if (rc != kIOReturnSuccess) machine.takeDown();
  return rc;
}

IOReturn Sm8750GunyahClient::load(uint64_t offset, IOExternalMethodArguments *args)
{
  if (!machine.guest || machine.vmid) return kIOReturnNotReady;
  const uint64_t total = machine.guest->getLength();
  IOMemoryDescriptor *from = args->structureInputDescriptor;
  const uint64_t bytes = from ? from->getLength() : args->structureInputSize;
  if (!bytes || offset > total || bytes > total - offset) return kIOReturnBadArgument;
  if (from && from->prepare(kIODirectionOut) != kIOReturnSuccess) return kIOReturnVMError;
  uint8_t *bounce = from ? IONewData(uint8_t, page_size) : nullptr;
  IOReturn rc = from && !bounce ? kIOReturnNoMemory : kIOReturnSuccess;
  for (uint64_t done = 0; rc == kIOReturnSuccess && done < bytes;) {
    const uint64_t n = from ? IOMin(bytes - done, uint64_t(page_size)) : bytes;
    const void *source = from ? bounce : args->structureInput;
    if ((from && from->readBytes(done, bounce, n) != n) || machine.guest->writeBytes(offset + done, source, n) != n) rc = kIOReturnVMError;
    done += n;
  }
  if (bounce) IODeleteData(bounce, uint8_t, page_size);
  if (from) from->complete(kIODirectionOut);
  return rc;
}

IOReturn Sm8750GunyahClient::begin(uint64_t dtbOffset, uint64_t dtbBytes, uint64_t *vcpus)
{
  if (!machine.guest || machine.vmid) return kIOReturnNotReady;
  const IOReturn rc = machine.boot(dtbOffset, dtbBytes);
  *vcpus = machine.vcpuCount;
  if (rc != kIOReturnSuccess) {
    down = true;
    machine.takeDown();
  }
  return rc;
}

#if GUNYAH_POLL
// One window per trap. Keep the active QoS vote while polling, with no locks held.
// A changed generation includes Stop, VM exit and system wake. Recheck in run().
static bool pollWake(Line *line, uint32_t seen, uint64_t deadline, uint32_t &window)
{
  constexpr uint32_t limit = 200;
  if (!window) window = 10;
  uint64_t ticks;
  clock_interval_to_absolutetime_interval(window, kMicrosecondScale, &ticks);
  const uint64_t start = mach_absolute_time();
  for (unsigned i = 0; i < 8192; ++i) {
    if (!gunyahCanPoll()) return false;
    const uint64_t now = mach_absolute_time();
    if (deadline && now >= deadline) return true;
    if (now - start >= ticks) break;
    if (line->now() != seen) {
      window = window < limit / 2 ? window * 2 : limit;
      return true;
    }
  }
  window = window > 1 ? window / 2 : 1;
  return false;
}
#endif

IOReturn Sm8750GunyahClient::run(uint64_t index, uint64_t value, uint64_t *out)
{
  IOLockLock(lock);
  if (stopping || down || index >= machine.vcpuCount || (running & 1u << index)) {
    const bool over = stopping || down;
    IOLockUnlock(lock);
    out[0] = kSm8750GunyahEventExit;
    return over ? kIOReturnSuccess : kIOReturnBadArgument;
  }
  // Only a pending MMIO read accepts a nonzero answer. Retry preserves the pending width.
  if (owner && answerBytes[index] < 8 && (value >> (8 * answerBytes[index]))) {
    IOLockUnlock(lock);
    return kIOReturnBadArgument;
  }
  // Client lock before rm.state, as in halt(). Resume never takes the client lock.
  IOLockLock(rm.state);
  running |= 1u << index;
  machine.resumeMask = running;
  IOLockUnlock(rm.state);
  IOLockUnlock(lock);

  const Vcpu &vcpu = machine.vcpus[index];
  sm8750CpuQosBegin(idlePort, idle);
#if GUNYAH_POLL
  bool mayPoll = owner;
#endif
  uint64_t resume = value;
  IOReturn rc = kIOReturnSuccess;
  out[0] = kSm8750GunyahEventNone;
  for (;;) {
    // Taken before the hypercall: an interrupt that comes on its way out ends the wait below at once.
    const uint32_t seen = vcpu.line->now();
    if (__atomic_load_n(&stopping, __ATOMIC_ACQUIRE) || machine.status != kRunning) {
      out[0] = kSm8750GunyahEventExit;
      break;
    }
    const Registers r = hvc(kVcpuRun, vcpu.cap, resume);
    // Preempted, or waiting for another vCPU: the way out to user space lets the scheduler and signals have their turn.
    if (r.x[0] == kRetry) break;
    if (r.x[0] != kOk) {
      // The RM stops the vCPUs of an exiting machine before its notification arrives; Linux waits 500 ms for it.
      uint64_t deadline;
      clock_interval_to_deadline(500, kMillisecondScale, &deadline);
      sm8750CpuQosEnd(idlePort, idle);
      bool aborted = false;
      for (uint32_t last = seen; !aborted && machine.status == kRunning &&
           !__atomic_load_n(&stopping, __ATOMIC_ACQUIRE) && mach_absolute_time() < deadline; last = vcpu.line->now())
        aborted = !vcpu.line->wait(last, deadline);
      sm8750CpuQosBegin(idlePort, idle);
      if (__atomic_load_n(&stopping, __ATOMIC_ACQUIRE)) continue;
      if (aborted) break;
      if (machine.status == kRunning) {
        IOLog("Sm8750Gunyah: vCPU %llu: %lld\n", index, int64_t(r.x[0]));
        rc = kIOReturnDeviceError;
        break;
      }
      continue;
    }
    resume = 0;
    if (r.x[1] == kMmioRead || r.x[1] == kMmioWrite) {
      const uint64_t width = r.x[3];
      if (owner && (!width || width > 8 || (width & (width - 1)) || (r.x[2] & (width - 1)) ||
                    r.x[2] > UINT64_MAX - width)) {
        rc = kIOReturnDeviceError;
        break;
      }
      out[0] = r.x[1] == kMmioRead ? kSm8750GunyahEventRead : kSm8750GunyahEventWrite;
      out[1] = r.x[2];
      out[2] = r.x[3];
      out[3] = r.x[4];
      if (owner) out[3] = r.x[1] == kMmioRead ? 0 : out[3] & (UINT64_MAX >> (64 - 8 * width));
      break;
    }
    if (r.x[1] == kReady || r.x[1] == kBlocked) break;
    uint64_t deadline = 0;
    if (r.x[1] == kExpectsWakeupOrTimeout) {
      // In ticks of the system counter, which XNU's clock is not.
      uint64_t count, hz;
      asm volatile("isb\n mrs %0, cntvct_el0\n mrs %1, cntfrq_el0" : "=r"(count), "=r"(hz));
      if (r.x[4] <= count) continue;
      const uint64_t left = r.x[4] - count;
      uint64_t interval;
      nanoseconds_to_absolutetime(left / hz * NSEC_PER_SEC + left % hz * NSEC_PER_SEC / hz, &interval);
      clock_absolutetime_interval_to_deadline(interval, &deadline);
    } else if (r.x[1] != kExpectsWakeup && r.x[1] != kPoweredOff && r.x[1] != kSystemReset) {
      IOLog("Sm8750Gunyah: vCPU %llu: state %llu\n", index, r.x[1]);
      rc = kIOReturnUnsupported;
      break;
    }
    rm.follow(vcpu.line);
#if GUNYAH_POLL
    if (mayPoll && (r.x[1] == kExpectsWakeup || r.x[1] == kExpectsWakeupOrTimeout)) {
      mayPoll = false;
      if (pollWake(vcpu.line, seen, deadline, pollUs[index])) continue;
    }
#endif
    sm8750CpuQosEnd(idlePort, idle);
    const bool woken = vcpu.line->wait(seen, deadline);
    sm8750CpuQosBegin(idlePort, idle);
    if (!woken) break;   // a signal
  }
  sm8750CpuQosEnd(idlePort, idle);

  IOLockLock(lock);
  if (out[0] == kSm8750GunyahEventNone) out[3] = resume;
  IOLockLock(rm.state);
  if (owner) {
    if (out[0] == kSm8750GunyahEventExit) {
      const auto reason = exitReason(machine.exitType);
      out[3] = kSm8750GunyahExitFailed;
      if (!stopping && reason == ExitReason::off) out[3] = kSm8750GunyahExitOff;
      if (!stopping && reason == ExitReason::reset) out[3] = kSm8750GunyahExitReset;
    }
    if (out[0] == kSm8750GunyahEventRead) answerBytes[index] = uint8_t(out[2]);
    else if (out[0] != kSm8750GunyahEventNone || !resume) answerBytes[index] = 0;
  }
  running &= ~(1u << index);
  machine.resumeMask = stopping ? 0 : running;
  IOLockUnlock(rm.state);
  if (!running) IOLockWakeup(lock, &running, false);
  IOLockUnlock(lock);
  return rc;
}

IOReturn Sm8750GunyahClient::ring(uint64_t label)
{
  for (unsigned i = 0; i < machine.bellCount; ++i)
    if (machine.bells[i].label == label) return hvc(kBellSend, machine.bells[i].cap, 1).x[0] == kOk ? kIOReturnSuccess : kIOReturnDeviceError;
  return kIOReturnNotFound;
}

IOReturn Sm8750GunyahClient::halt()
{
  IOLockLock(lock);
  IOLockLock(rm.state);
  __atomic_store_n(&stopping, true, __ATOMIC_RELEASE);
  machine.resumeMask = 0;
  IOLockUnlock(rm.state);
  for (unsigned i = 0; i < machine.vcpuCount; ++i) machine.vcpus[i].line->kick();
  while (running) IOLockSleep(lock, &running, THREAD_UNINT);
  const bool back = down || machine.takeDown();
  down = true;
  IOLockUnlock(lock);
  return back ? kIOReturnSuccess : kIOReturnError;
}

IOReturn Sm8750GunyahClient::clientClose()
{
  halt();
  terminate();
  return kIOReturnSuccess;
}

// A mapping holds the descriptor, so the pages outlive the machine for as long as a process still sees them.
IOReturn Sm8750GunyahClient::clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory)
{
  if (owner || type != kSm8750GunyahMemoryShared) return kIOReturnBadArgument;
  IOLockLock(lock);
  if (machine.shared) machine.shared->retain();
  *memory = machine.shared;
  IOLockUnlock(lock);
  *options = 0;
  return *memory ? kIOReturnSuccess : kIOReturnNotReady;
}

IOReturn Sm8750GunyahClient::startImage(IOExternalMethodArguments *args)
{
  if (!machine.named || machine.vmid) return kIOReturnNotReady;
  // Bound descriptor wiring as in a54d7fa5. Padding is not part of the supplied DTB range.
  const uint64_t bytes = args->structureInputDescriptor->getLength(), unit = SM8750_GUNYAH_CHUNK;
  const uint64_t offset = args->scalarInput[0], room = args->scalarInput[1];
  if (bytes > (64u << 20) || !room || offset > bytes || room > bytes - offset) return kIOReturnBadArgument;
  IOReturn rc = machine.allocateImage((bytes + unit - 1) & ~(unit - 1));
  if (rc == kIOReturnSuccess) rc = load(0, args);
  if (rc == kIOReturnSuccess) return begin(offset, room, args->scalarOutput);
  down = true;
  machine.takeDown();
  return rc;
}

// Type 1 has its own method table. Only Create has the same shape as its legacy namesake.
IOReturn Sm8750GunyahClient::namedMethod(uint32_t selector, IOExternalMethodArguments *args)
{
  if (current_task() != owner) return kIOReturnNotPrivileged;
  const bool start = selector == kSm8750GunyahNamedStart, stop = selector == kSm8750GunyahNamedStop;
  const auto *in = args->scalarInput;
  auto *image = args->structureInputDescriptor;
  if (selector > kSm8750GunyahNamedStop || args->asyncWakePort || args->asyncReferenceCount || args->structureVariableOutputData ||
      args->scalarInputCount != (stop ? 0u : 2u) || (!stop && !in) || args->scalarOutputCount != unsigned(start) ||
      (start && !args->scalarOutput) || args->structureInputSize || bool(image) != start ||
      args->structureOutputSize || args->structureOutputDescriptor) return kIOReturnBadArgument;
  if (stop) return halt();

  IOReturn rc = kIOReturnNotReady;
  IOLockLock(lock);
  if (!stopping && !down) rc = start ? startImage(args) : create(in[0], in[1]);
  IOLockUnlock(lock);
  return rc;
}

IOReturn Sm8750GunyahClient::trapRun(void *cpu, void *event, void *a, void *b, void *c, void *d)
{
  if (!owner || current_task() != owner) return kIOReturnNotPrivileged;
  const user_addr_t at = user_addr_t(event);
  Sm8750GunyahEvent e;
  if (a || b || c || d || !at || at % alignof(Sm8750GunyahEvent) || at > UINT64_MAX - sizeof e ||
      uint64_t(cpu) >= Machine::kVcpus) return kIOReturnBadArgument;
  if (copyin(at, &e, sizeof e)) return kIOReturnVMError;
  uint64_t out[4] = {};
  const auto rc = run(uint64_t(cpu), e.value, out);
  if (rc != kIOReturnSuccess) return rc;
  e = {out[0], out[1], out[2], out[3]};
  return copyout(&e, at, sizeof e) ? kIOReturnVMError : kIOReturnSuccess;
}

IOReturn Sm8750GunyahClient::trapRing(void *label, void *a, void *b, void *c, void *d, void *e)
{
  if (!owner || current_task() != owner) return kIOReturnNotPrivileged;
  if (a || b || c || d || e || uint64_t(label) > UINT32_MAX) return kIOReturnBadArgument;
  IOLockLock(lock);
  const auto rc = stopping || down || machine.status != kRunning ? kIOReturnNotReady : ring(uint64_t(label));
  IOLockUnlock(lock);
  return rc;
}

IOReturn Sm8750GunyahClient::trapReject(void *, void *, void *, void *, void *, void *)
{
  return current_task() != owner ? kIOReturnNotPrivileged : kIOReturnUnsupported;
}

IOExternalTrap *Sm8750GunyahClient::getTargetAndTrapForIndex(IOService **target, UInt32 index)
{
  static IOExternalTrap traps[] = {{nullptr, static_cast<IOTrap>(&Sm8750GunyahClient::trapRun)},
                                   {nullptr, static_cast<IOTrap>(&Sm8750GunyahClient::trapRing)}};
  // XNU leaves the result at KERN_SUCCESS for a null trap. Only type 0 has no traps.
  static IOExternalTrap reject = {nullptr, static_cast<IOTrap>(&Sm8750GunyahClient::trapReject)};
  if (!owner) return nullptr;
  *target = this;
  if (current_task() != owner || index > kSm8750GunyahTrapRing) return &reject;
  return &traps[index];
}

IOReturn Sm8750GunyahClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *,
                                            void *)
{
  if (owner) return namedMethod(selector, args);
  static constexpr struct {
    uint8_t in, out;
    bool structure;
  } shape[kSm8750GunyahMethods] = {{2, 0, false}, {1, 0, true}, {2, 1, false}, {2, 4, false}, {1, 0, false}, {0, 0, false}};
  if (selector >= kSm8750GunyahMethods || args->scalarInputCount != shape[selector].in || args->scalarOutputCount != shape[selector].out ||
      (args->structureInputSize || args->structureInputDescriptor) != shape[selector].structure || args->structureOutputSize ||
      args->structureOutputDescriptor)
    return kIOReturnBadArgument;
  const uint64_t *in = args->scalarInput;
  uint64_t *out = args->scalarOutput;
  if (selector == kSm8750GunyahRun) return run(in[0], in[1], out);
  if (selector == kSm8750GunyahStop) return halt();
  // A device may finish its last request while the machine goes: its interrupt has nobody to go to.
  IOReturn rc = selector == kSm8750GunyahRing ? kIOReturnSuccess : kIOReturnNotReady;
  IOLockLock(lock);
  if (!stopping) {
    if (selector == kSm8750GunyahCreate) rc = create(in[0], in[1]);
    else if (selector == kSm8750GunyahLoad) rc = load(in[0], args);
    else if (selector == kSm8750GunyahStart) rc = begin(in[0], in[1], out);
    else rc = ring(in[0]);
  }
  IOLockUnlock(lock);
  return rc;
}

extern "C" int native_kext_start(void *, void *) { return 0; }
extern "C" int native_kext_stop(void *, void *) { return 0; }
