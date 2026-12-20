// SPDX-License-Identifier: MIT
// Drive the patched queue functions with failures at their allocation and backend boundaries.
// The kernel is never called. Sparse tests stop before recording a binding.
#include <cassert>
#include <cerrno>
#include <cinttypes>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <pthread.h>
#include <thread>

enum VkResult {
   VK_SUCCESS = 0,
   VK_ERROR_OUT_OF_HOST_MEMORY = -1,
   VK_ERROR_OUT_OF_DEVICE_MEMORY = -2,
   VK_ERROR_DEVICE_LOST = -4,
};
enum class Fault { none, insert, create, vis, control, backend };
enum class Batch { normal, replaced, empty, sparse };

struct Observation {
   Fault fault;
   Batch batch;
   void *submit, *replacement, *pending_dump;
   unsigned locks, unlocks, creates, finishes, lists, dumps, parts;
   unsigned vis, control, backend, entries, broadcasts, processed, flushed;
   bool early_cleanup;
};
static Observation seen;

struct vk_queue {};
struct vk_command_buffer {};
struct tu_sparse_vma {};
struct tu_bo { uint64_t iova, size; bool dump; char *name; void *map; };
struct tu_buffer { tu_sparse_vma vma; };
struct tu_image { tu_sparse_vma vma; };
struct tu_device_memory { tu_bo *bo; };
struct VkSparseMemoryBind { uint64_t resourceOffset, memoryOffset, size; };
struct VkSparseBufferMemoryBindInfo { unsigned bindCount; VkSparseMemoryBind *pBinds; };
using VkSparseImageMemoryBindInfo = VkSparseBufferMemoryBindInfo;
using VkSparseImageOpaqueMemoryBindInfo = VkSparseBufferMemoryBindInfo;
struct vk_queue_submit {
   unsigned buffer_bind_count, image_bind_count, image_opaque_bind_count;
   VkSparseBufferMemoryBindInfo *buffer_binds, *image_binds, *image_opaque_binds;
   unsigned perf_pass_index, command_buffer_count, wait_count, signal_count;
   vk_command_buffer **command_buffers;
   void *waits, *signals;
};
struct tu_cs_entry { tu_bo *bo; unsigned offset, size; };
struct tu_cs { tu_cs_entry *entries; unsigned entry_count; };
struct tu_device;
struct tu_queue { vk_queue vk; tu_device *device; int fence, msm_queue_id; };
struct tu_cmd_buffer { vk_command_buffer vk; tu_device *device; tu_cs cs; int trace; };
struct tu_u_trace_submission_data {
   tu_cmd_buffer *timestamp_copy_data;
   tu_queue *queue;
   unsigned submission_id, cmd_buffer_count, last_buffer_with_tracepoints;
   int fence, **trace_per_cmd_buffer;
};
struct fd_rd_output {};
struct Tune { tu_cs *on_submit(tu_cmd_buffer **, unsigned) { return nullptr; } };
struct Physical { struct { uint64_t chip_id; } dev_id; };
struct tu_device {
   pthread_mutex_t submit_mutex, bo_mutex;
   pthread_cond_t timeline_cond;
   unsigned submit_count, device_idx;
   struct { int alloc, current_frame; } vk;
   tu_cs_entry *perfcntrs_pass_cs_entries;
   Tune *autotune;
   fd_rd_output rd_output;
   Physical *physical_device;
   int trace_context;
};

#define MESA_TRACE_FUNC() ((void)0)
#define TU_DEBUG(tag) false
#define FD_RD_DUMP(tag) false
#define list_entry(ptr, type, field) reinterpret_cast<type *>(ptr)
#define VK_FROM_HANDLE(type, id, src) type *id = nullptr
#define UTIL_DYNARRAY_INIT {}
#define util_dynarray_foreach(arr, type, item) for (type *item = nullptr; false; )
#define mtx_lock(m) abort()
#define mtx_unlock(m) abort()
enum { VK_SYSTEM_ALLOCATION_SCOPE_DEVICE, RD_CHIP_ID, RD_CMD, RD_GPUADDR,
       RD_BUFFER_CONTENTS, RD_CMDSTREAM_ADDR };
static void tu_submit_add_bind(...) { abort(); }
static void tu_bind_sparse_image(...) { abort(); }
static void tu_dbg_log_gmem_load_store_skips(...) { abort(); }
static bool fd_rd_output_begin(...) { abort(); }
static VkResult tu_queue_wait_fence(...) { abort(); }
static void mesa_loge(...) { abort(); }
static void fd_rd_output_write_section(...) { abort(); }
static void fd_rd_output_end(...) { abort(); }
static VkResult tu_bo_map(...) { abort(); }
static void check_entries(...) {}
static void tu_debug_bos_print_stats(...) {}

struct util_dynarray { bool dump; void *data; };
static void util_dynarray_fini(util_dynarray *a)
{
   if (a->dump) {
      assert(a->data == seen.pending_dump);
      ++seen.dumps;
      free(a->data);
      seen.pending_dump = nullptr;
   } else {
      ++seen.parts;
   }
}

static void *vk_zalloc(int *, size_t size, unsigned, int)
{
   ++seen.creates;
   if (seen.fault == Fault::create)
      return nullptr;
   seen.submit = calloc(1, size);
   assert(seen.submit);
   return seen.submit;
}

static void vk_free(int *, void *ptr)
{
   seen.early_cleanup |= seen.unlocks != 1;
   assert(ptr);
   if (ptr == seen.replacement)
      ++seen.lists;
   else {
      assert(ptr == seen.submit);
      ++seen.finishes;
   }
   free(ptr);
}

static VkResult tu_insert_dynamic_cmdbufs(tu_device *, tu_cmd_buffer ***cmds, unsigned *count)
{
   if (seen.fault == Fault::insert)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   if (seen.batch == Batch::replaced) {
      assert(*count == 1);
      seen.replacement = malloc(sizeof(**cmds));
      assert(seen.replacement);
      auto **copy = static_cast<tu_cmd_buffer **>(seen.replacement);
      copy[0] = (*cmds)[0];
      *cmds = copy;
   }
   return VK_SUCCESS;
}

static VkResult resolve_vis_stream_patchpoints(tu_queue *, void *, util_dynarray *dump,
                                               tu_cmd_buffer **, unsigned count)
{
   // A previous visibility entry can already own debug storage when a later one fails.
   ++seen.vis;
   dump->dump = true;
   if (count) {
      seen.pending_dump = dump->data = malloc(sizeof(tu_cs_entry));
      assert(dump->data);
   }
   return seen.fault == Fault::vis ? VK_ERROR_OUT_OF_DEVICE_MEMORY : VK_SUCCESS;
}

static VkResult resolve_cb_control_patchpoints(...)
{
   ++seen.control;
   return seen.fault == Fault::control ? VK_ERROR_OUT_OF_HOST_MEMORY : VK_SUCCESS;
}

static void submit_add_entries(tu_device *, void *, util_dynarray *, tu_cs_entry *, unsigned n)
{
   seen.entries += n;
}

static VkResult tu_queue_submit(tu_queue *, void *submit, void *, unsigned, void *, unsigned,
                                tu_u_trace_submission_data *)
{
   assert(submit == seen.submit && seen.locks == 1 && !seen.unlocks);
   ++seen.backend;
   return seen.fault == Fault::backend ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
}

static bool u_trace_should_process(...) { return true; }
static bool u_trace_has_points(...) { return true; }
static void tu_u_trace_submission_data_create(tu_device *, tu_cmd_buffer **cmds, unsigned count,
                                              tu_u_trace_submission_data **out)
{
   static int *trace;
   static tu_u_trace_submission_data data;
   assert(count == 1);
   trace = &cmds[0]->trace;
   data = {};
   data.cmd_buffer_count = count;
   data.trace_per_cmd_buffer = &trace;
   *out = &data;
}

static void u_trace_flush(int *trace, tu_u_trace_submission_data *data, int, bool last)
{
   assert(last && trace == data->trace_per_cmd_buffer[0]);
   assert(data->submission_id == data->queue->device->submit_count && !seen.unlocks);
   ++seen.flushed;
}

static void u_trace_context_process(int *, bool)
{
   assert(seen.unlocks == 1 && seen.broadcasts == 1);
   ++seen.processed;
}

static int broadcast(pthread_cond_t *cond)
{
   assert(seen.unlocks == 1);
   ++seen.broadcasts;
   return pthread_cond_broadcast(cond);
}

#define pthread_mutex_lock(m) (++seen.locks, pthread_mutex_lock(m))
#define pthread_mutex_unlock(m) (++seen.unlocks, pthread_mutex_unlock(m))
#define pthread_cond_broadcast(c) broadcast(c)
#define tu_submit_create darwin_submit_create
#define tu_submit_finish darwin_submit_finish
#include <queue_submit.inc>
#undef pthread_mutex_lock
#undef pthread_mutex_unlock
#undef pthread_cond_broadcast

static bool run(Batch batch, Fault fault, VkResult expected)
{
   seen = {};
   seen.batch = batch;
   seen.fault = fault;
   tu_device dev{};
   Tune tune;
   dev.autotune = &tune;
   assert(!pthread_mutex_init(&dev.submit_mutex, nullptr));
   assert(!pthread_cond_init(&dev.timeline_cond, nullptr));
   tu_queue queue{};
   queue.device = &dev;
   tu_cs_entry entry{};
   tu_cmd_buffer cmd{{}, &dev, {&entry, 1}, 0};
   vk_command_buffer *buffer = &cmd.vk;
   vk_queue_submit sub{};
   const bool sparse = batch == Batch::sparse;
   const bool draw = batch == Batch::normal || batch == Batch::replaced;
   if (draw) {
      sub.command_buffers = &buffer;
      sub.command_buffer_count = 1;
   }
   VkResult result = sparse ? queue_submit_sparse(&queue.vk, &sub) : queue_submit(&queue.vk, &sub);
   int lock_result = -1;
   std::thread probe([&] {
      lock_result = pthread_mutex_trylock(&dev.submit_mutex);
      if (!lock_result)
         assert(!pthread_mutex_unlock(&dev.submit_mutex));
   });
   probe.join();
   assert(lock_result == 0 || lock_result == EBUSY);

   const bool success = expected == VK_SUCCESS;
   const bool made = fault != Fault::insert && fault != Fault::create;
   const bool called = success || fault == Fault::backend;
   const bool ok = result == expected && !lock_result && seen.locks == 1 && seen.unlocks == 1 &&
                   !seen.early_cleanup && seen.creates == (fault != Fault::insert) &&
                   seen.finishes == made && seen.parts == 2u * made &&
                   seen.lists == (batch == Batch::replaced && fault != Fault::insert) &&
                   seen.vis == (made && !sparse) && seen.dumps == seen.vis &&
                   seen.control == (made && !sparse && fault != Fault::vis) &&
                   seen.backend == called && seen.entries == (draw && called) &&
                   dev.submit_count == success && seen.broadcasts == success &&
                   seen.processed == (success && !sparse) && seen.flushed == (success && draw);
   if (!ok)
      fprintf(stderr, "batch=%d fault=%d result=%d expected=%d busy=%d unlock=%u "
              "backend=%u count=%u broadcast=%u finish=%u list=%u dump=%u\n",
              int(batch), int(fault), result, expected, !!lock_result, seen.unlocks, seen.backend,
              dev.submit_count, seen.broadcasts, seen.finishes, seen.lists, seen.dumps);
   free(seen.pending_dump);
   if (lock_result)
      assert(!pthread_mutex_unlock(&dev.submit_mutex));
   assert(!pthread_mutex_destroy(&dev.submit_mutex));
   assert(!pthread_cond_destroy(&dev.timeline_cond));
   return ok;
}

int main()
{
   bool ok = true;
   for (Batch batch : {Batch::normal, Batch::replaced, Batch::empty, Batch::sparse}) {
      ok &= run(batch, Fault::none, VK_SUCCESS);
      ok &= run(batch, Fault::create, VK_ERROR_OUT_OF_HOST_MEMORY);
      ok &= run(batch, Fault::backend, VK_ERROR_DEVICE_LOST);
      if (batch == Batch::normal || batch == Batch::replaced) {
         ok &= run(batch, Fault::insert, VK_ERROR_OUT_OF_HOST_MEMORY);
         ok &= run(batch, Fault::vis, VK_ERROR_OUT_OF_DEVICE_MEMORY);
         ok &= run(batch, Fault::control, VK_ERROR_OUT_OF_HOST_MEMORY);
      }
   }
   return ok ? 0 : 1;
}
