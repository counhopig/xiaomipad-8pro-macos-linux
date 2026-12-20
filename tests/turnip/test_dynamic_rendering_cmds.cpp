// SPDX-License-Identifier: MIT
// Drive tu_insert_dynamic_cmdbufs verbatim with injected allocation failures.
// Neither anti-leak workaround nor GPU submission is used: both explicit
// allocation counters and ASan/LSan enforce zero leaked bytes on every path.
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

enum VkResult {
   VK_SUCCESS = 0,
   VK_ERROR_OUT_OF_HOST_MEMORY = -1,
   VK_ERROR_OUT_OF_DEVICE_MEMORY = -2,
};
enum {
   VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT = 1,
   VK_SYSTEM_ALLOCATION_SCOPE_DEVICE = 2,
};
enum SuspendResume {
   SR_NONE = 0,
   SR_IN_CHAIN,
   SR_IN_PRE_CHAIN,
   SR_AFTER_PRE_CHAIN,
   SR_IN_CHAIN_AFTER_PRE_CHAIN,
};
struct VkOffset2D {
   int x, y;
};
struct VkCommandBufferBeginInfo {
   int sType, flags;
};
#define VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO 0
#define FALLTHROUGH [[fallthrough]]
#define TU_CALLX(dev, fn) fn

struct tu_cs {
   int dummy;
};
struct tu_cmd_buffer {
   struct {
      SuspendResume suspend_resume;
      int ccu_state;
   } state;
   struct {
      bool fdm_offset;
      VkOffset2D fdm_offsets[1];
   } pre_chain;
   tu_cs cs;
   int rp_trace, trace_renderpass_start;
};
struct tu_device {
   struct {
      int alloc;
   } vk;
   uint32_t dynamic_rendering_fence;
};

struct Track {
   unsigned dyn_allocs, dyn_frees, vk_allocs, synth_allocs, pending_entries;
   size_t dyn_live_bytes;
   int fail_get_at, fail_vk_alloc;
   tu_cmd_buffer synth_pool[4];
};
static Track tr;

struct util_dynarray {
   void *data = nullptr;
   unsigned size = 0;
   unsigned capacity = 0;
   void *mem_ctx = nullptr;
};
static void util_dynarray_append(util_dynarray *buf, tu_cmd_buffer *elem)
{
   assert(buf->mem_ctx == nullptr);
   unsigned needed = buf->size + unsigned(sizeof(elem));
   if (needed > buf->capacity) {
      unsigned cap = buf->capacity ? buf->capacity * 2 : 64u;
      if (cap < needed)
         cap = needed;
      void *p = realloc(buf->data, cap);
      assert(p);
      if (!buf->data) {
         ++tr.dyn_allocs;
         tr.dyn_live_bytes += cap;
      } else {
         tr.dyn_live_bytes += (cap - buf->capacity);
      }
      buf->data = p;
      buf->capacity = cap;
   }
   memcpy(static_cast<char *>(buf->data) + buf->size, &elem, sizeof(elem));
   buf->size += unsigned(sizeof(elem));
}
static void util_dynarray_fini(util_dynarray *buf)
{
   if (buf->data) {
      ++tr.dyn_frees;
      assert(tr.dyn_live_bytes >= buf->capacity);
      tr.dyn_live_bytes -= buf->capacity;
      free(buf->data);
      buf->data = nullptr;
      buf->size = 0;
      buf->capacity = 0;
   }
}
#define util_dynarray_num_elements(buf, type) ((buf)->size / sizeof(type))

static void *vk_alloc(int *, size_t size, size_t, int)
{
   ++tr.vk_allocs;
   if (tr.fail_vk_alloc)
      return nullptr;
   void *p = malloc(size);
   assert(p);
   return p;
}

static VkResult get_cmd_buffer(tu_device *dev, tu_cmd_buffer **out)
{
   int idx = int(tr.synth_allocs);
   if (tr.fail_get_at == idx)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   assert(idx < 4);
   tr.synth_pool[idx] = {};
   ++tr.synth_allocs;
   ++dev->dynamic_rendering_fence;
   ++tr.pending_entries;
   *out = &tr.synth_pool[idx];
   return VK_SUCCESS;
}

static void tu_cmd_buffer_begin(tu_cmd_buffer *, const VkCommandBufferBeginInfo *) {}
static int u_trace_end_iterator(int *) { return 0; }
static void tu_restore_suspended_pass(tu_cmd_buffer *, tu_cmd_buffer *) {}
static void tu_append_pre_post_chain(tu_cmd_buffer *, tu_cmd_buffer *) {}
static void tu_append_pre_chain(tu_cmd_buffer *, tu_cmd_buffer *) {}
static void tu_cmd_render(tu_cmd_buffer *, const VkOffset2D *) {}
#define global_iova(cmd, field) (0ull)
#define CP_MEM_WRITE 0
static void tu_cs_emit_pkt7(tu_cs *, int, int) {}
static void tu_cs_emit_qw(tu_cs *, uint64_t) {}
static void tu_cs_emit(tu_cs *, uint32_t) {}
static void *tu_cmd_buffer_to_handle(tu_cmd_buffer *p) { return p; }
static void tu_EndCommandBuffer(void *) {}

#include "dynrender_cmds.inc"

static bool run_case(const char *name, const SuspendResume *srs, uint32_t n,
                     int fail_get_at, int fail_vk_alloc, VkResult exp_rc,
                     bool exp_replaced, unsigned exp_allocs, unsigned exp_pending)
{
   tr = {};
   tr.fail_get_at = fail_get_at;
   tr.fail_vk_alloc = fail_vk_alloc;
   tu_device dev{};
   tu_cmd_buffer storage[16]{};
   tu_cmd_buffer *orig[16]{};
   for (uint32_t i = 0; i < n; ++i) {
      storage[i].state.suspend_resume = srs[i];
      orig[i] = &storage[i];
   }
   tu_cmd_buffer **ptr = orig;
   uint32_t count = n;
   VkResult rc = tu_insert_dynamic_cmdbufs(&dev, &ptr, &count);
   const bool replaced = (ptr != orig);
   bool ok = rc == exp_rc && replaced == exp_replaced &&
             tr.dyn_allocs == exp_allocs &&
             tr.dyn_allocs == tr.dyn_frees &&
             tr.dyn_live_bytes == 0 &&
             tr.pending_entries == exp_pending &&
             dev.dynamic_rendering_fence == exp_pending;
   if (exp_replaced) {
      ok &= count == 3 &&
            ptr[0] == &storage[0] &&
            ptr[1] == &tr.synth_pool[0] &&
            ptr[2] == &storage[1];
   } else {
      ok &= ptr == orig && count == n;
   }
   if (!ok) {
      fprintf(stderr,
              "FAIL %s rc=%d expected=%d replaced=%d out_count=%u "
              "dyn_alloc=%u dyn_free=%u live_bytes=%zu pending=%u fence=%u\n",
              name, int(rc), int(exp_rc), int(replaced), count,
              tr.dyn_allocs, tr.dyn_frees, tr.dyn_live_bytes,
              tr.pending_entries, dev.dynamic_rendering_fence);
   }
   if (replaced)
      free(ptr);
   return ok;
}

int main()
{
   const SuspendResume none[] = {SR_NONE};
   const SuspendResume one_chain[] = {SR_IN_CHAIN, SR_AFTER_PRE_CHAIN};
   const SuspendResume two_chains[] = {
      SR_IN_CHAIN, SR_IN_CHAIN_AFTER_PRE_CHAIN, SR_AFTER_PRE_CHAIN,
   };
   const SuspendResume ten_cmds[] = {
      SR_IN_CHAIN, SR_IN_PRE_CHAIN, SR_IN_PRE_CHAIN, SR_IN_PRE_CHAIN, SR_IN_PRE_CHAIN,
      SR_IN_PRE_CHAIN, SR_IN_PRE_CHAIN, SR_IN_PRE_CHAIN, SR_IN_PRE_CHAIN, SR_AFTER_PRE_CHAIN,
   };
   bool ok = true;
   ok &= run_case("no-dynamic", none, 1, -1, 0, VK_SUCCESS, false, 0, 0);
   ok &= run_case("success-one-chain", one_chain, 2, -1, 0, VK_SUCCESS, true, 1, 1);
   ok &= run_case("fail-get-first", one_chain, 2, 0, 0, VK_ERROR_OUT_OF_DEVICE_MEMORY, false, 1, 0);
   ok &= run_case("fail-get-second", two_chains, 3, 1, 0, VK_ERROR_OUT_OF_DEVICE_MEMORY, false, 1, 1);
   ok &= run_case("fail-vk-alloc-2", one_chain, 2, -1, 1, VK_ERROR_OUT_OF_HOST_MEMORY, false, 1, 1);
   ok &= run_case("fail-vk-alloc-10", ten_cmds, 10, -1, 1, VK_ERROR_OUT_OF_HOST_MEMORY, false, 1, 1);
   return ok ? 0 : 1;
}
