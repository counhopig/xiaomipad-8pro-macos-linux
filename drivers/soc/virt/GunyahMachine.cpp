// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: yzddmr6/onepluspad-2pro-macos 952414d4 (BSD-2-Clause-Patent).
#include "GunyahMachine.h"

#include "Sm8750GunyahNamed.h"
#include <mach/mach_vm.h>

extern "C" kern_return_t mach_memory_entry_populate_contiguous(ipc_port_t, memory_object_offset_t, vm_size_t, ppnum_t *);
extern "C" void mach_memory_entry_port_release(ipc_port_t);
extern "C" kern_return_t mach_vm_wire_level_monitor(int64_t);
extern "C" bool gunyahEntryAlone(ipc_port_t);

// osfmk/vm/cpm_internal.h and vm_page.h: contiguous wired pages that nothing maps, as a list.
extern "C" kern_return_t cpm_allocate(vm_size_t size, struct vm_page **list, ppnum_t max, ppnum_t mask, boolean_t wire, int flags);
extern "C" struct vm_page *vm_page_get_next(struct vm_page *page);
extern "C" ppnum_t vm_page_get_phys_page(struct vm_page *page);
extern "C" void vm_page_free_unlocked(struct vm_page *page);

namespace gunyah {

static IOReturn vmCall(uint32_t message, uint16_t vmid)
{
  const uint32_t request = vmid;
  return rm.transact(message, &request, sizeof request);
}

static uint64_t reservedBytes;   // by all machines

// The RM refused a shared region of about 1000 runs, and a tablet that has been in use may not have 4 MiB in one piece: the driver
// keeps one region from its start on. Another machine, or one that starts while a process still maps it, gets its own.
IOBufferMemoryDescriptor *keptShared;

// Mappings retain this descriptor beyond clientClose. The startup buffer also stays
// charged while cached and is reused without charging a second time.
class GunyahSharedBuffer final : public IOBufferMemoryDescriptor {
  OSDeclareFinalStructors(GunyahSharedBuffer);

 public:
  uint64_t charge = 0;
  void free() override
  {
    const uint64_t bytes = charge;
    IOBufferMemoryDescriptor::free();
    __atomic_sub_fetch(&reservedBytes, bytes, __ATOMIC_RELAXED);
  }
};
OSDefineMetaClassAndFinalStructors(GunyahSharedBuffer, IOBufferMemoryDescriptor);

IOBufferMemoryDescriptor *makeShared(uint64_t bytes)
{
  auto *buffer = new GunyahSharedBuffer;
  if (!buffer) return nullptr;
  if (reserveMemory(&reservedBytes, max_mem, 0, bytes)) {
    buffer->charge = bytes;
    const IOOptionBits options = IOOptionBits(kIODirectionInOut) | kIOMemoryPhysicallyContiguous |
                                 kIOMemoryMapperNone | kIOMemoryKernelUserShared;
    if (buffer->initWithPhysicalMask(kernel_task, options, bytes, SM8750_GUNYAH_CHUNK, 0)) return buffer;
  }
  buffer->release();
  return nullptr;
}

static IOBufferMemoryDescriptor *takeShared(uint64_t bytes)
{
  IOLockLock(rm.state);
  const bool kept = keptShared && keptShared->getRetainCount() == 1 && keptShared->getLength() == bytes;
  if (kept) keptShared->retain();
  IOLockUnlock(rm.state);
  if (kept) {
    bzero(keptShared->getBytesNoCopy(), bytes);
    return keptShared;
  }
  IOBufferMemoryDescriptor *own = makeShared(bytes);
  if (!own) IOLog("Sm8750Gunyah: no contiguous memory for the shared region\n");
  return own;
}

// Adapted from yzddmr6/onepluspad-2pro-macos a54d7fa5c46c27998badbf1126104b292f9e1877.
// A named entry owns its wired pages. Only RAM is ever mapped outside the driver.
struct NamedRam {
  ipc_port_t entry;
  uint64_t bytes;
  IOMemoryDescriptor *pages;
  thread_call_t timer;
};

// A client can close while a mapping (even a remap in another task) survives.
// The private send right is never published. Once it is the only object reference,
// no mapping can reappear. Poll at most once per second per closed machine.
static void releaseRam(thread_call_param_t context, thread_call_param_t)
{
  auto *ram = static_cast<NamedRam *>(context);
  if (ram->timer && !gunyahEntryAlone(ram->entry)) {
    uint64_t deadline;
    clock_interval_to_deadline(1000, kMillisecondScale, &deadline);
    thread_call_enter_delayed(ram->timer, deadline);
    return;
  }
  if (ram->timer) thread_call_free(ram->timer);
  if (ram->entry) mach_memory_entry_port_release(ram->entry);
  __atomic_sub_fetch(&reservedBytes, ram->bytes, __ATOMIC_RELAXED);
  IODelete(ram, NamedRam, 1);
}

static IOReturn populate(uint64_t bytes, uint64_t &charge, Runs &runs, ipc_port_t &entry, IOMemoryDescriptor *&pages)
{
  constexpr uint64_t smallest = 64 << 10;
  if (!bytes || bytes % SM8750_GUNYAH_CHUNK || bytes / smallest > UINT32_MAX) return kIOReturnBadArgument;
  if (!reserveMemory(&reservedBytes, max_mem, bytes, 0)) return kIOReturnNoResources;
  charge = bytes;
  memory_object_size_t made = bytes;
  if (!runs.make(bytes / smallest) ||
      mach_make_memory_entry_64(kernel_map, &made, 0, MAP_MEM_NAMED_CREATE | VM_PROT_READ | VM_PROT_WRITE, &entry,
                                IPC_PORT_NULL) != KERN_SUCCESS || made != bytes) return kIOReturnNoMemory;
  for (uint64_t block = SM8750_GUNYAH_CHUNK, done = 0; done < bytes;) {
    if (mach_vm_wire_level_monitor((bytes - done) >> page_shift) != KERN_SUCCESS) return kIOReturnNoResources;
    ppnum_t first;
    const auto kr = mach_memory_entry_populate_contiguous(entry, done, block, &first);
    if (kr == KERN_NO_SPACE && block > smallest) {
      block /= 2;
      continue;
    }
    if (kr != KERN_SUCCESS) return kr == KERN_ABORTED ? kIOReturnAborted : kIOReturnNoMemory;
    runs.add(uint64_t(first) << page_shift, block);
    done += block;
  }
  pages = IOMemoryDescriptor::withAddressRanges(reinterpret_cast<IOAddressRange *>(runs.list), runs.count,
                                                IOOptionBits(kIODirectionInOut) | kIOMemoryMapperNone, nullptr);
  return pages ? kIOReturnSuccess : kIOReturnNoMemory;
}

// As with allocate(), call takeDown on any failure. Never overwrite an owner's existing mapping.
IOReturn Machine::allocateRam(task_t task, uint64_t address, uint64_t bytes)
{
  if (!task || task != current_task() || task == kernel_task || !address || address % SM8750_GUNYAH_CHUNK ||
      address > UINT64_MAX - bytes || named || guestBytes) return kIOReturnBadArgument;
  named = IONewZero(NamedRam, 1);
  if (!named) return kIOReturnNoMemory;
  const auto rc = populate(bytes, named->bytes, runs[1], named->entry, named->pages);
  if (rc != kIOReturnSuccess) return rc;
  named->timer = thread_call_allocate_with_options(releaseRam, named, THREAD_CALL_PRIORITY_LOW, THREAD_CALL_OPTIONS_ONCE);
  if (!named->timer) return kIOReturnNoMemory;
  mach_vm_offset_t at = address;
  constexpr auto rw = VM_PROT_READ | VM_PROT_WRITE;
  if (mach_vm_map(get_task_map(task), &at, bytes, 0, VM_FLAGS_FIXED, named->entry, 0, false, rw, rw, VM_INHERIT_NONE)
      == KERN_SUCCESS) return kIOReturnSuccess;
  thread_call_free(named->timer);
  named->timer = nullptr;
  return kIOReturnVMError;
}

// The existing guest descriptor and DTB bounds now refer to the lent image only.
IOReturn Machine::allocateImage(uint64_t bytes)
{
  if (!named || !named->timer || guestBytes) return kIOReturnBadArgument;
  return populate(bytes, guestBytes, runs[0], imageEntry, guest);
}

IOReturn Machine::allocate(uint64_t bytes, uint64_t sharedBytes)
{
  const uint64_t chunk = SM8750_GUNYAH_CHUNK;
  if (named || !bytes || bytes % chunk || !sharedBytes || sharedBytes % chunk) return kIOReturnBadArgument;
  // The pages are wired without the system's limits: at most half of memory, for all machines together.
  if (!reserveMemory(&reservedBytes, max_mem, bytes, 0)) return kIOReturnNoResources;
  guestBytes = bytes;
  constexpr uint64_t kSmallest = 64 << 10;
  const IOOptionBits options = IOOptionBits(kIODirectionInOut) | kIOMemoryMapperNone;
  if (!runs[0].make(bytes / kSmallest) || !runs[1].make(1)) return kIOReturnNoMemory;
  blocks = IONewZero(struct vm_page *, runs[0].room);
  shared = takeShared(sharedBytes);
  if (!blocks || !shared) return kIOReturnNoMemory;
  runs[1].add(shared->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone), sharedBytes);
  // Contiguous blocks of the size the hypervisor maps with one stage 2 entry. Once those run out, smaller ones down to 64 KiB, the
  // sizes that GunyahVM d3b352e has Linux use (packaging/usr/lib/tmpfiles.d/gunyahvm-memory.conf): the RM maps every contiguous run
  // separately, from a fixed heap. The large ones come first, so they stay aligned in the guest too.
  // Not from IOBufferMemoryDescriptor, which maps them in the kernel: its range for that, 2.6 GiB, is the other drivers' as well.
  constexpr int kZero = 0x80;   // KMA_ZERO, osfmk/vm/vm_kern_xnu.h
  for (uint64_t size = chunk, done = 0; done < bytes;) {
    struct vm_page *block = nullptr;
    if (size > bytes - done || cpm_allocate(size, &block, 0, ppnum_t(size / page_size - 1), true, kZero) != KERN_SUCCESS) {
      if (size == kSmallest) {
        IOLog("Sm8750Gunyah: no contiguous memory after %llu of %llu MiB\n", done >> 20, bytes >> 20);
        return kIOReturnNoMemory;
      }
      size /= 2;
      continue;
    }
    blocks[blockCount++] = block;
    runs[0].add(uint64_t(vm_page_get_phys_page(block)) << page_shift, size);
    done += size;
  }
  static_assert(sizeof(MemEntry) == sizeof(IOAddressRange));
  guest = IOMemoryDescriptor::withAddressRanges(reinterpret_cast<IOAddressRange *>(runs[0].list), runs[0].count, options, nullptr);
  return guest ? kIOReturnSuccess : kIOReturnNoMemory;
}

IOReturn Machine::give(unsigned which)
{
  const MemEntry *const list = runs[which].list;
  const uint32_t count = runs[which].count;
  const uint16_t host = rm.self;
  uint8_t *request = IONewData(uint8_t, kMaxRequest);
  if (!request) return kIOReturnNoMemory;
  uint32_t n = count < kMaxMemEntries ? count : kMaxMemEntries;
  const uint32_t label = named ? SM8750_GUNYAH_RAM_LABEL : SM8750_GUNYAH_SHARED_LABEL;   // RAM or legacy SHM1
  size_t bytes = encodeMemory(request, which ? label : 0, vmid, which && !named ? kAclR | kAclW : kAclR | kAclW | kAclX,
                              which ? &host : nullptr, list, n, n != count);
  IOReturn rc = rm.transact(which ? kMemShare : kMemLend, request, bytes, &handles[which], sizeof handles[which]);
  owner[which] = afterLend(rc == kIOReturnSuccess, rc == kIOReturnIPCError);
  while (rc == kIOReturnSuccess && n < count) {
    const uint32_t more = count - n < kMaxMemEntries ? count - n : kMaxMemEntries;
    bytes = encodeAppend(request, handles[which], list + n, more, n + more == count);
    rc = rm.transact(kMemAppend, request, bytes);
    n += more;
  }
  IODeleteData(request, uint8_t, kMaxRequest);
  return rc;
}

IOReturn Machine::resources()
{
  // The count first, to know how much of the reply there is to copy.
  struct __attribute__((packed)) List {
    uint32_t count;
    HypResource entry[kVcpus + kBells];
  } list;
  bzero(&list, sizeof list);
  uint32_t request = vmid;
  IOReturn rc = rm.transact(kVmGetHypResources, &request, sizeof request, &list.count, sizeof list.count);
  if (rc != kIOReturnSuccess) return rc;
  const uint32_t count = list.count;
  if (count > kVcpus + kBells) return kIOReturnOverrun;
  rc = rm.transact(kVmGetHypResources, &request, sizeof request, &list, sizeof list.count + list.count * sizeof(HypResource));
  if (rc != kIOReturnSuccess) return rc;
  if (list.count != count) return kIOReturnOverrun;
  for (uint32_t i = 0; i < count; ++i) {
    const HypResource &r = list.entry[i];
    if (r.type == kVcpu && vcpuCount < kVcpus) {
      Line *line = rm.line(r.virq);
      if (!line) return kIOReturnNoInterrupt;
      IOLockLock(rm.state);   // a notification walks them
      vcpus[vcpuCount++] = {r.cap, line};
      IOLockUnlock(rm.state);
    } else if (r.type == kBellTx && bellCount < kBells) {
      bells[bellCount++] = {r.cap, r.label};
    }
  }
  return vcpuCount ? kIOReturnSuccess : kIOReturnNoResources;
}

static IOReturn flushPages(IOMemoryDescriptor *pages)
{
  // The guest starts with its MMU off: neither its reads nor its writes may meet lines this side left in the caches, the zeroes of
  // the allocation included. In pieces: from the size of the L2 cache on, IOKit flushes by set and way, which leaves the other CPUs'
  // caches alone, and it stops at 4 GiB.
  for (uint64_t at = 0; at < pages->getLength(); at += SM8750_GUNYAH_CHUNK) {
    const IOReturn flushed = pages->performOperation(kIOMemoryIncoherentIOFlush, at, SM8750_GUNYAH_CHUNK);
    if (flushed != kIOReturnSuccess) return flushed;
  }
  return kIOReturnSuccess;
}

IOReturn Machine::boot(uint64_t dtbOffset, uint64_t dtbBytes)
{
  if (!dtbBytes || dtbOffset > guestBytes || dtbBytes > guestBytes - dtbOffset) return kIOReturnBadArgument;
  if (!guest) return kIOReturnNotReady;
  IOReturn rc = named ? flushPages(named->pages) : kIOReturnSuccess;
  if (rc == kIOReturnSuccess) rc = flushPages(guest);
  if (rc != kIOReturnSuccess) return rc;
  if (named) asm volatile("dsb ish\n ic ialluis\n dsb ish\n isb" ::: "memory");
  const uint32_t any = 0;
  uint32_t id = 0;
  rc = rm.transact(kVmAllocVmid, &any, sizeof any, &id, sizeof id);
  if (rc != kIOReturnSuccess) return rc;
  vmid = uint16_t(id);
  IOLockLock(rm.state);
  next = rm.machines;
  rm.machines = this;
  status = kLoad;
  IOLockUnlock(rm.state);

  rc = give(0);
  if (rc == kIOReturnSuccess) rc = give(1);
  if (rc != kIOReturnSuccess) return rc;
  const ConfigImage image = {vmid, 0, handles[0], 0, 0, dtbOffset, dtbBytes};
  rc = rm.transact(kVmConfigImage, &image, sizeof image);
  if (rc != kIOReturnSuccess) return rc;
  rc = vmCall(kVmInit, vmid);
  setStatus(rc == kIOReturnSuccess ? kVmReady : kInitFailed);
  if (rc == kIOReturnSuccess) rc = resources();
  if (rc != kIOReturnSuccess) return rc;
  setStatus(kRunning);   // before the request: its first notifications may overtake the reply
  rc = vmCall(kVmStart, vmid);
  if (rc != kIOReturnSuccess) setStatus(kVmReady);
  return rc;
}

void Machine::setStatus(uint8_t value)
{
  status = value;
  thread_wakeup((event_t)(uintptr_t)&status);
  for (unsigned i = 0; i < vcpuCount; ++i) vcpus[i].line->kick();
}

uint8_t Machine::waitWhile(uint8_t value)
{
  IOLockLock(rm.state);
  while (status == value) IOLockSleep(rm.state, (void *)(uintptr_t)&status, THREAD_UNINT);
  value = status;
  IOLockUnlock(rm.state);
  return value;
}

// The order of _gunyah_vm_put. False: the RM did not give everything back, and what it may still own is kept wired for good.
bool Machine::takeDown()
{
  bool back = true;
  if (vmid) {
    if (status == kRunning) {
      const StopRequest stop = {vmid, kStopForce, 0, kStopReasonForce};
      // A failed send or refusal promises no exit notification. If exit did
      // not race the error, quarantine the running VM and its resources.
      if (rm.transact(kVmStop, &stop, sizeof stop) == kIOReturnSuccess) waitWhile(kRunning);
    }
    IOLockLock(rm.state);
    const bool stranded = status == kRunning;
    for (unsigned i = 0; i < vcpuCount; ++i) {
      armcpu_spi_set_enabled(vcpus[i].line->intid, false);
      vcpus[i].line->used = stranded;
      vcpus[i].line->stranded = stranded;
    }
    vcpuCount = 0;
    IOLockUnlock(rm.state);
    if (stranded) {
      back = false;
      owner[0] = owner[1] = Owner::unknown;
    }
    const uint8_t before = status;
    if (!stranded && (before == kExited || before == kVmReady || before == kInitFailed)) {
      if (vmCall(kVmReset, vmid) == kIOReturnSuccess)
        for (uint8_t now = before; now != kReset && now != kResetFailed;) now = waitWhile(now);
      else back = false;
    }
    for (unsigned i = 0; i < 2; ++i) {
      if (owner[i] == Owner::host) continue;
      // A lost lend reply supplies no valid handle. Keep the pages charged and wired.
      if (owner[i] == Owner::unknown) {
        back = false;
        continue;
      }
      struct __attribute__((packed)) {
        uint32_t handle, flags;
      } const reclaim = {handles[i], 0};
      owner[i] = afterReclaim(owner[i], rm.transact(kMemReclaim, &reclaim, sizeof reclaim) == kIOReturnSuccess);
      if (owner[i] != Owner::host) back = false;
    }
    if (!stranded && vmCall(kVmDeallocVmid, vmid) != kIOReturnSuccess) back = false;
    IOLockLock(rm.state);
    for (Machine **m = &rm.machines; *m; m = &(*m)->next)
      if (*m == this) {
        *m = next;
        break;
      }
    IOLockUnlock(rm.state);
    vmid = 0;
    status = kNoState;
  }
  OSSafeReleaseNULL(guest);
  if (imageEntry && owner[0] == Owner::host) mach_memory_entry_port_release(imageEntry);
  if (named) {
    OSSafeReleaseNULL(named->pages);
    if (owner[1] == Owner::host) releaseRam(named, nullptr);
    else {
      // Quarantine the send right and charge, without starting a timer.
      thread_call_free(named->timer);
      IODelete(named, NamedRam, 1);
    }
  }
  for (uint32_t i = 0; owner[0] == Owner::host && i < blockCount; ++i)
    for (struct vm_page *page = blocks[i], *after; page; page = after) {
      after = vm_page_get_next(page);
      vm_page_free_unlocked(page);
    }
  if (owner[1] == Owner::host) OSSafeReleaseNULL(shared);
  if (blocks) IODelete(blocks, struct vm_page *, runs[0].room);
  for (Runs &r : runs)
    if (r.list) IODelete(r.list, MemEntry, r.room);
  if (owner[0] == Owner::host) __atomic_sub_fetch(&reservedBytes, guestBytes, __ATOMIC_RELAXED);
  if (!back) IOLog("Sm8750Gunyah: the RM kept memory: guest %u, shared %u\n", unsigned(owner[0]), unsigned(owner[1]));
  bzero(this, sizeof *this);
  return back;
}

}  // namespace gunyah
