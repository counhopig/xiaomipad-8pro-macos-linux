// SPDX-License-Identifier: MIT
// Host ABI contract test for Sm8750Gpu NativeAdreno ABI v2 and Metal V2 nmv2_transport.h.
//
// Compile twice and link together:
//   1. Kernel/Turnip ABI TU (default): includes drivers/soc/gpu/Sm8750Gpu/abi/NativeAdrenoABI.h
//      (which wraps ../adreno830/NativeAdrenoABI.h) and defines main().
//   2. Metal V2 transport TU (-DABI_CONTRACT_TRANSPORT_TU): includes nmv2_transport.h.
// Both TUs static_assert exact sizeof, alignof, offsetof, and constants at compile time, and
// main() verifies at runtime that the two independent definitions match field-for-field.

#include <cstddef>
#include <cstdint>

struct AbiLayoutSnapshot {
  uint32_t abi_version;
  uint32_t max_buffers;
  uint32_t max_queues;
  uint32_t metadata_bytes;
  uint32_t fence_flag_lost;
  uint32_t fence_flag_polling;
  uint32_t fence_flag_recovering;

  struct Record {
    const char *name;
    size_t size;
    size_t align;
    size_t off0;
    size_t off1;
    size_t off2;
    size_t off3;
    size_t off4;
    size_t off5;
    size_t off6;
    size_t off7;
    size_t off8;
    size_t off9;
    size_t off10;
    size_t off11;
  };

  static constexpr size_t kRecordCount = 21;
  Record records[kRecordCount];
};

extern const AbiLayoutSnapshot kTransportAbiLayout;

#define CHECK_LAYOUT_HEADER(S, SIZE, ALIGN)                                                        \
  static_assert(sizeof(S) == (SIZE), #S " sizeof mismatch");                                       \
  static_assert(alignof(S) == (ALIGN), #S " alignof mismatch")

#define CHECK_OFFSET(S, FIELD, OFF)                                                                \
  static_assert(offsetof(S, FIELD) == (OFF), #S "::" #FIELD " offsetof mismatch")

#if defined(ABI_CONTRACT_TRANSPORT_TU)

#include "nmv2_transport.h"

static_assert(NativeAdrenoAbiVersion == 2, "transport ABI version");
static_assert(NativeAdrenoAbiMaxBuffers == 128, "transport max buffers");
static_assert(NativeAdrenoAbiMaxBoBytesShift == 28, "transport max BO shift");
static_assert(NativeAdrenoAbiMetadataBytes == 64, "transport metadata bytes");
static_assert(NativeAdrenoAbiMaxQueues == 8, "transport max queues");
static_assert(NMV2_ABI_SUBMIT_V1_BYTES == 416u, "transport v1 submit guard size");
static_assert(NMV2_TUNNEL_MAGIC_WORD == 0x4E544E4Cu, "transport NTNL magic");
static_assert(NMV2_FENCE_PAGE_MAGIC == 0x464E4331u, "transport FNC1 magic");
static_assert(NMV2_FENCE_PAGE_VERSION == 2u, "transport fence page version");

CHECK_LAYOUT_HEADER(NativeAdrenoAbiDisplayHold, 16, 8);
CHECK_OFFSET(NativeAdrenoAbiDisplayHold, ticket, 0);
CHECK_OFFSET(NativeAdrenoAbiDisplayHold, op, 8);
CHECK_OFFSET(NativeAdrenoAbiDisplayHold, reserved, 12);

CHECK_LAYOUT_HEADER(NativeAdrenoAbiDisplayHoldReply, 8, 8);
CHECK_OFFSET(NativeAdrenoAbiDisplayHoldReply, ticket, 0);

CHECK_LAYOUT_HEADER(nmv2_iova_range_t, 16, 8);
CHECK_OFFSET(nmv2_iova_range_t, start, 0);
CHECK_OFFSET(nmv2_iova_range_t, size, 8);

CHECK_LAYOUT_HEADER(nmv2_iova_allocator_t, 24 + 16 * NMV2_IOVA_MAX_RANGES, 8);
CHECK_OFFSET(nmv2_iova_allocator_t, va_start, 0);
CHECK_OFFSET(nmv2_iova_allocator_t, va_end, 8);
CHECK_OFFSET(nmv2_iova_allocator_t, free_ranges, 16);
CHECK_OFFSET(nmv2_iova_allocator_t, free_count, 16 + 16 * NMV2_IOVA_MAX_RANGES);

#else

#include "NativeAdrenoABI.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>

static_assert(NativeAdrenoAbiVersion == 2, "kernel ABI version");
static_assert(NativeAdrenoAbiMaxBuffers == 128, "kernel max buffers");
static_assert(NativeAdrenoAbiMaxBoBytesShift == 28, "kernel max BO shift");
static_assert(NativeAdrenoAbiMetadataBytes == 64, "kernel metadata bytes");
static_assert(NativeAdrenoAbiMaxQueues == 8, "kernel max queues");
static_assert(NativeAdrenoParamsOwnedCoherent == 2, "v1 compat flag from wrapper");
static_assert(NativeAdrenoMethodQuery == 1, "method Query");
static_assert(NativeAdrenoMethodBoAlloc == 2, "method BoAlloc");
static_assert(NativeAdrenoMethodBoMap == 3, "method BoMap");
static_assert(NativeAdrenoMethodBoFree == 4, "method BoFree");
static_assert(NativeAdrenoMethodSubmit == 5, "method Submit");
static_assert(NativeAdrenoMethodWaitFence == 6, "method WaitFence");
static_assert(NativeAdrenoMethodGetTimestamp == 7, "method GetTimestamp");
static_assert(NativeAdrenoMethodGetStatus == 8, "method GetStatus");
static_assert(NativeAdrenoMethodSetMetadata == 9, "method SetMetadata");
static_assert(NativeAdrenoMethodGetMetadata == 10, "method GetMetadata");
static_assert(NativeAdrenoMethodCreateQueue == 11, "method CreateQueue");
static_assert(NativeAdrenoMethodCloseQueue == 12, "method CloseQueue");
static_assert(NativeAdrenoMethodBoCpuMap == 13, "method BoCpuMap");
static_assert(NativeAdrenoMethodBoCpuUnmap == 14, "method BoCpuUnmap");
static_assert(NativeAdrenoMethodGetDeviceInfo == 15, "method GetDeviceInfo");
static_assert(NativeAdrenoMethodBoImport == 16, "method BoImport");
static_assert(NativeAdrenoFencePageType == 0x464Eu, "fence page selector");
static_assert(NativeAdrenoFencePageMagic == 0x464E4331u, "fence page magic");
static_assert(NativeAdrenoFencePageVersion == 2u, "fence page version");

#endif

// Shared exact layout assertions verified independently against BOTH headers.
CHECK_LAYOUT_HEADER(NativeAdrenoAbiParams, 24, 8);
CHECK_OFFSET(NativeAdrenoAbiParams, abi_version, 0);
CHECK_OFFSET(NativeAdrenoAbiParams, input_bits, 4);
CHECK_OFFSET(NativeAdrenoAbiParams, output_bits, 8);
CHECK_OFFSET(NativeAdrenoAbiParams, flags, 12);
CHECK_OFFSET(NativeAdrenoAbiParams, max_bo_bytes, 16);

CHECK_LAYOUT_HEADER(NativeAdrenoAbiBoAlloc, 16, 8);
CHECK_OFFSET(NativeAdrenoAbiBoAlloc, bytes, 0);
CHECK_OFFSET(NativeAdrenoAbiBoAlloc, align_log2, 8);
CHECK_OFFSET(NativeAdrenoAbiBoAlloc, contiguous, 12);

CHECK_LAYOUT_HEADER(NativeAdrenoAbiBoAllocReply, 8, 8);
CHECK_OFFSET(NativeAdrenoAbiBoAllocReply, handle, 0);

CHECK_LAYOUT_HEADER(NativeAdrenoAbiBoImport, 16, 8);
CHECK_OFFSET(NativeAdrenoAbiBoImport, address, 0);
CHECK_OFFSET(NativeAdrenoAbiBoImport, bytes, 8);

CHECK_LAYOUT_HEADER(NativeAdrenoAbiBoMap, 32, 8);
CHECK_OFFSET(NativeAdrenoAbiBoMap, handle, 0);
CHECK_OFFSET(NativeAdrenoAbiBoMap, iova, 8);
CHECK_OFFSET(NativeAdrenoAbiBoMap, permissions, 16);
CHECK_OFFSET(NativeAdrenoAbiBoMap, writeback, 20);
CHECK_OFFSET(NativeAdrenoAbiBoMap, shareability, 24);
CHECK_OFFSET(NativeAdrenoAbiBoMap, reserved, 28);

CHECK_LAYOUT_HEADER(NativeAdrenoAbiBoMapReply, 8, 8);
CHECK_OFFSET(NativeAdrenoAbiBoMapReply, iova, 0);

CHECK_LAYOUT_HEADER(NativeAdrenoAbiBoFree, 8, 8);
CHECK_OFFSET(NativeAdrenoAbiBoFree, handle, 0);

CHECK_LAYOUT_HEADER(NativeAdrenoAbiSubmitBuffer, 24, 8);
CHECK_OFFSET(NativeAdrenoAbiSubmitBuffer, handle, 0);
CHECK_OFFSET(NativeAdrenoAbiSubmitBuffer, iova, 8);
CHECK_OFFSET(NativeAdrenoAbiSubmitBuffer, bytes, 16);

CHECK_LAYOUT_HEADER(NativeAdrenoAbiSubmit, 3104, 8);
CHECK_OFFSET(NativeAdrenoAbiSubmit, buffer_count, 0);
CHECK_OFFSET(NativeAdrenoAbiSubmit, reserved, 4);
CHECK_OFFSET(NativeAdrenoAbiSubmit, queue, 8);
CHECK_OFFSET(NativeAdrenoAbiSubmit, wait_fence, 16);
CHECK_OFFSET(NativeAdrenoAbiSubmit, wait_timeout_ns, 24);
CHECK_OFFSET(NativeAdrenoAbiSubmit, buffers, 32);

CHECK_LAYOUT_HEADER(NativeAdrenoAbiMetadata, 80, 8);
CHECK_OFFSET(NativeAdrenoAbiMetadata, handle, 0);
CHECK_OFFSET(NativeAdrenoAbiMetadata, bytes, 8);
CHECK_OFFSET(NativeAdrenoAbiMetadata, reserved, 12);
CHECK_OFFSET(NativeAdrenoAbiMetadata, text, 16);

CHECK_LAYOUT_HEADER(NativeAdrenoAbiSubmitReply, 8, 8);
CHECK_OFFSET(NativeAdrenoAbiSubmitReply, fence, 0);

CHECK_LAYOUT_HEADER(NativeAdrenoAbiWaitFence, 16, 8);
CHECK_OFFSET(NativeAdrenoAbiWaitFence, fence, 0);
CHECK_OFFSET(NativeAdrenoAbiWaitFence, timeout_ns, 8);

CHECK_LAYOUT_HEADER(NativeAdrenoAbiTimestamp, 8, 8);
CHECK_OFFSET(NativeAdrenoAbiTimestamp, ticks, 0);

CHECK_LAYOUT_HEADER(NativeAdrenoAbiBoCpuMap, 8, 8);
CHECK_OFFSET(NativeAdrenoAbiBoCpuMap, handle, 0);

CHECK_LAYOUT_HEADER(NativeAdrenoAbiBoCpuMapReply, 16, 8);
CHECK_OFFSET(NativeAdrenoAbiBoCpuMapReply, token, 0);
CHECK_OFFSET(NativeAdrenoAbiBoCpuMapReply, reserved, 4);
CHECK_OFFSET(NativeAdrenoAbiBoCpuMapReply, bytes, 8);

CHECK_LAYOUT_HEADER(NativeAdrenoAbiBoCpuUnmap, 16, 8);
CHECK_OFFSET(NativeAdrenoAbiBoCpuUnmap, handle, 0);
CHECK_OFFSET(NativeAdrenoAbiBoCpuUnmap, token, 8);
CHECK_OFFSET(NativeAdrenoAbiBoCpuUnmap, reserved, 12);

CHECK_LAYOUT_HEADER(NativeAdrenoAbiQueue, 8, 8);
CHECK_OFFSET(NativeAdrenoAbiQueue, queue, 0);

CHECK_LAYOUT_HEADER(NativeAdrenoAbiQueueReply, 8, 8);
CHECK_OFFSET(NativeAdrenoAbiQueueReply, queue, 0);

CHECK_LAYOUT_HEADER(NativeAdrenoAbiStatus, 16, 8);
CHECK_OFFSET(NativeAdrenoAbiStatus, faults, 0);
CHECK_OFFSET(NativeAdrenoAbiStatus, suspends, 8);

CHECK_LAYOUT_HEADER(NativeAdrenoAbiDeviceInfo, 64, 8);
CHECK_OFFSET(NativeAdrenoAbiDeviceInfo, chip_id, 0);
CHECK_OFFSET(NativeAdrenoAbiDeviceInfo, gmem_bytes, 4);
CHECK_OFFSET(NativeAdrenoAbiDeviceInfo, gmem_base, 8);
CHECK_OFFSET(NativeAdrenoAbiDeviceInfo, uche_trap_base, 16);
CHECK_OFFSET(NativeAdrenoAbiDeviceInfo, va_start, 24);
CHECK_OFFSET(NativeAdrenoAbiDeviceInfo, va_size, 32);
CHECK_OFFSET(NativeAdrenoAbiDeviceInfo, highest_bank_bit, 40);
CHECK_OFFSET(NativeAdrenoAbiDeviceInfo, ubwc_swizzle, 44);
CHECK_OFFSET(NativeAdrenoAbiDeviceInfo, macrotile_mode, 48);
CHECK_OFFSET(NativeAdrenoAbiDeviceInfo, ubwc_version, 52);
CHECK_OFFSET(NativeAdrenoAbiDeviceInfo, flags, 56);
CHECK_OFFSET(NativeAdrenoAbiDeviceInfo, reserved, 60);

CHECK_LAYOUT_HEADER(NativeAdrenoAbiFencePage, 24, 4);
CHECK_OFFSET(NativeAdrenoAbiFencePage, magic, 0);
CHECK_OFFSET(NativeAdrenoAbiFencePage, version, 4);
CHECK_OFFSET(NativeAdrenoAbiFencePage, retired, 8);
CHECK_OFFSET(NativeAdrenoAbiFencePage, flags, 12);
CHECK_OFFSET(NativeAdrenoAbiFencePage, epoch, 16);
CHECK_OFFSET(NativeAdrenoAbiFencePage, reserved, 20);

static AbiLayoutSnapshot makeSnapshot()
{
  return {
    NativeAdrenoAbiVersion,
    NativeAdrenoAbiMaxBuffers,
    NativeAdrenoAbiMaxQueues,
    NativeAdrenoAbiMetadataBytes,
    NativeAdrenoFenceFlagLost,
    NativeAdrenoFenceFlagPolling,
    NativeAdrenoFenceFlagRecovering,
    {
      {"NativeAdrenoAbiParams", sizeof(NativeAdrenoAbiParams), alignof(NativeAdrenoAbiParams),
       offsetof(NativeAdrenoAbiParams, abi_version), offsetof(NativeAdrenoAbiParams, input_bits),
       offsetof(NativeAdrenoAbiParams, output_bits), offsetof(NativeAdrenoAbiParams, flags),
       offsetof(NativeAdrenoAbiParams, max_bo_bytes), 0, 0, 0, 0, 0, 0, 0},
      {"NativeAdrenoAbiBoAlloc", sizeof(NativeAdrenoAbiBoAlloc), alignof(NativeAdrenoAbiBoAlloc),
       offsetof(NativeAdrenoAbiBoAlloc, bytes), offsetof(NativeAdrenoAbiBoAlloc, align_log2),
       offsetof(NativeAdrenoAbiBoAlloc, contiguous), 0, 0, 0, 0, 0, 0, 0, 0, 0},
      {"NativeAdrenoAbiBoAllocReply", sizeof(NativeAdrenoAbiBoAllocReply), alignof(NativeAdrenoAbiBoAllocReply),
       offsetof(NativeAdrenoAbiBoAllocReply, handle), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
      {"NativeAdrenoAbiBoImport", sizeof(NativeAdrenoAbiBoImport), alignof(NativeAdrenoAbiBoImport),
       offsetof(NativeAdrenoAbiBoImport, address), offsetof(NativeAdrenoAbiBoImport, bytes),
       0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
      {"NativeAdrenoAbiBoMap", sizeof(NativeAdrenoAbiBoMap), alignof(NativeAdrenoAbiBoMap),
       offsetof(NativeAdrenoAbiBoMap, handle), offsetof(NativeAdrenoAbiBoMap, iova),
       offsetof(NativeAdrenoAbiBoMap, permissions), offsetof(NativeAdrenoAbiBoMap, writeback),
       offsetof(NativeAdrenoAbiBoMap, shareability), offsetof(NativeAdrenoAbiBoMap, reserved),
       0, 0, 0, 0, 0, 0},
      {"NativeAdrenoAbiBoMapReply", sizeof(NativeAdrenoAbiBoMapReply), alignof(NativeAdrenoAbiBoMapReply),
       offsetof(NativeAdrenoAbiBoMapReply, iova), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
      {"NativeAdrenoAbiBoFree", sizeof(NativeAdrenoAbiBoFree), alignof(NativeAdrenoAbiBoFree),
       offsetof(NativeAdrenoAbiBoFree, handle), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
      {"NativeAdrenoAbiSubmitBuffer", sizeof(NativeAdrenoAbiSubmitBuffer), alignof(NativeAdrenoAbiSubmitBuffer),
       offsetof(NativeAdrenoAbiSubmitBuffer, handle), offsetof(NativeAdrenoAbiSubmitBuffer, iova),
       offsetof(NativeAdrenoAbiSubmitBuffer, bytes), 0, 0, 0, 0, 0, 0, 0, 0, 0},
      {"NativeAdrenoAbiSubmit", sizeof(NativeAdrenoAbiSubmit), alignof(NativeAdrenoAbiSubmit),
       offsetof(NativeAdrenoAbiSubmit, buffer_count), offsetof(NativeAdrenoAbiSubmit, reserved),
       offsetof(NativeAdrenoAbiSubmit, queue), offsetof(NativeAdrenoAbiSubmit, wait_fence),
       offsetof(NativeAdrenoAbiSubmit, wait_timeout_ns), offsetof(NativeAdrenoAbiSubmit, buffers),
       0, 0, 0, 0, 0, 0},
      {"NativeAdrenoAbiMetadata", sizeof(NativeAdrenoAbiMetadata), alignof(NativeAdrenoAbiMetadata),
       offsetof(NativeAdrenoAbiMetadata, handle), offsetof(NativeAdrenoAbiMetadata, bytes),
       offsetof(NativeAdrenoAbiMetadata, reserved), offsetof(NativeAdrenoAbiMetadata, text),
       0, 0, 0, 0, 0, 0, 0, 0},
      {"NativeAdrenoAbiSubmitReply", sizeof(NativeAdrenoAbiSubmitReply), alignof(NativeAdrenoAbiSubmitReply),
       offsetof(NativeAdrenoAbiSubmitReply, fence), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
      {"NativeAdrenoAbiWaitFence", sizeof(NativeAdrenoAbiWaitFence), alignof(NativeAdrenoAbiWaitFence),
       offsetof(NativeAdrenoAbiWaitFence, fence), offsetof(NativeAdrenoAbiWaitFence, timeout_ns),
       0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
      {"NativeAdrenoAbiTimestamp", sizeof(NativeAdrenoAbiTimestamp), alignof(NativeAdrenoAbiTimestamp),
       offsetof(NativeAdrenoAbiTimestamp, ticks), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
      {"NativeAdrenoAbiBoCpuMap", sizeof(NativeAdrenoAbiBoCpuMap), alignof(NativeAdrenoAbiBoCpuMap),
       offsetof(NativeAdrenoAbiBoCpuMap, handle), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
      {"NativeAdrenoAbiBoCpuMapReply", sizeof(NativeAdrenoAbiBoCpuMapReply), alignof(NativeAdrenoAbiBoCpuMapReply),
       offsetof(NativeAdrenoAbiBoCpuMapReply, token), offsetof(NativeAdrenoAbiBoCpuMapReply, reserved),
       offsetof(NativeAdrenoAbiBoCpuMapReply, bytes), 0, 0, 0, 0, 0, 0, 0, 0, 0},
      {"NativeAdrenoAbiBoCpuUnmap", sizeof(NativeAdrenoAbiBoCpuUnmap), alignof(NativeAdrenoAbiBoCpuUnmap),
       offsetof(NativeAdrenoAbiBoCpuUnmap, handle), offsetof(NativeAdrenoAbiBoCpuUnmap, token),
       offsetof(NativeAdrenoAbiBoCpuUnmap, reserved), 0, 0, 0, 0, 0, 0, 0, 0, 0},
      {"NativeAdrenoAbiQueue", sizeof(NativeAdrenoAbiQueue), alignof(NativeAdrenoAbiQueue),
       offsetof(NativeAdrenoAbiQueue, queue), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
      {"NativeAdrenoAbiQueueReply", sizeof(NativeAdrenoAbiQueueReply), alignof(NativeAdrenoAbiQueueReply),
       offsetof(NativeAdrenoAbiQueueReply, queue), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
      {"NativeAdrenoAbiStatus", sizeof(NativeAdrenoAbiStatus), alignof(NativeAdrenoAbiStatus),
       offsetof(NativeAdrenoAbiStatus, faults), offsetof(NativeAdrenoAbiStatus, suspends),
       0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
      {"NativeAdrenoAbiDeviceInfo", sizeof(NativeAdrenoAbiDeviceInfo), alignof(NativeAdrenoAbiDeviceInfo),
       offsetof(NativeAdrenoAbiDeviceInfo, chip_id), offsetof(NativeAdrenoAbiDeviceInfo, gmem_bytes),
       offsetof(NativeAdrenoAbiDeviceInfo, gmem_base), offsetof(NativeAdrenoAbiDeviceInfo, uche_trap_base),
       offsetof(NativeAdrenoAbiDeviceInfo, va_start), offsetof(NativeAdrenoAbiDeviceInfo, va_size),
       offsetof(NativeAdrenoAbiDeviceInfo, highest_bank_bit), offsetof(NativeAdrenoAbiDeviceInfo, ubwc_swizzle),
       offsetof(NativeAdrenoAbiDeviceInfo, macrotile_mode), offsetof(NativeAdrenoAbiDeviceInfo, ubwc_version),
       offsetof(NativeAdrenoAbiDeviceInfo, flags), offsetof(NativeAdrenoAbiDeviceInfo, reserved)},
      {"NativeAdrenoAbiFencePage", sizeof(NativeAdrenoAbiFencePage), alignof(NativeAdrenoAbiFencePage),
       offsetof(NativeAdrenoAbiFencePage, magic), offsetof(NativeAdrenoAbiFencePage, version),
       offsetof(NativeAdrenoAbiFencePage, retired), offsetof(NativeAdrenoAbiFencePage, flags),
       offsetof(NativeAdrenoAbiFencePage, epoch), offsetof(NativeAdrenoAbiFencePage, reserved),
       0, 0, 0, 0, 0, 0},
    },
  };
}

#if defined(ABI_CONTRACT_TRANSPORT_TU)

const AbiLayoutSnapshot kTransportAbiLayout = makeSnapshot();

#else

static void checkEq(bool ok, const char *what, const char *name)
{
  if (!ok) {
    std::fprintf(stderr, "FAIL: %s mismatch for %s\n", what, name);
    std::exit(1);
  }
}

int main()
{
  const AbiLayoutSnapshot kernel = makeSnapshot();
  const AbiLayoutSnapshot &transport = kTransportAbiLayout;
  unsigned checks = 0;

  auto eq = [&](bool ok, const char *what, const char *name) {
    ++checks;
    checkEq(ok, what, name);
  };

  eq(kernel.abi_version == transport.abi_version, "abi_version", "constants");
  eq(kernel.max_buffers == transport.max_buffers, "max_buffers", "constants");
  eq(kernel.max_queues == transport.max_queues, "max_queues", "constants");
  eq(kernel.metadata_bytes == transport.metadata_bytes, "metadata_bytes", "constants");
  eq(kernel.fence_flag_lost == transport.fence_flag_lost, "fence_flag_lost", "constants");
  eq(kernel.fence_flag_polling == transport.fence_flag_polling, "fence_flag_polling", "constants");
  eq(kernel.fence_flag_recovering == transport.fence_flag_recovering, "fence_flag_recovering", "constants");

  for (size_t i = 0; i < AbiLayoutSnapshot::kRecordCount; ++i) {
    const auto &k = kernel.records[i];
    const auto &t = transport.records[i];
    eq(std::strcmp(k.name, t.name) == 0, "record name", k.name);
    eq(k.size == t.size, "sizeof", k.name);
    eq(k.align == t.align, "alignof", k.name);
    eq(k.off0 == t.off0 && k.off1 == t.off1 && k.off2 == t.off2 && k.off3 == t.off3 &&
           k.off4 == t.off4 && k.off5 == t.off5 && k.off6 == t.off6 && k.off7 == t.off7 &&
           k.off8 == t.off8 && k.off9 == t.off9 && k.off10 == t.off10 && k.off11 == t.off11,
       "offsetof", k.name);
  }

  std::printf("PASS: %u GPU/Metal V2 ABI contract checks (%zu structs)\n",
              checks, AbiLayoutSnapshot::kRecordCount);
  return 0;
}

#endif
