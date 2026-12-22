// SPDX-License-Identifier: BSD-2-Clause-Patent
// fix13 Stage 1 §2A/§2E: A830 FlexRender/GMEM planner host tests.
#include "pm4_a830/pm4_a830_cabi.h"
#include "pm4_a830/pm4_a830_regs_ext.h"
#include "pm4_a830/layout_a830.h"
#include "pm4_a830/descriptors_a830.h"
#include "native_metal/command_batch.h"
#include "nmv2_pm4_a830.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>
#include <vector>

#include "nmv2_device_caps.h"

namespace {

enum class ExpectMode { Gmem, Sysmem };

struct PassCase {
    const char *name;
    uint32_t width;
    uint32_t height;
    uint16_t colorFmt;
    uint32_t colorBpp;
    uint32_t sampleCount;
    uint16_t loadAction;
    bool hasDepth;
    uint32_t draws;
    bool hasPipeline;
    bool blend;
    bool fbFetch;
    ExpectMode expect;
};

template <typename T>
uint32_t append_payload(std::vector<uint8_t> &payload, const T &v) {
    while ((payload.size() & 7u) != 0u) payload.push_back(0u);
    const uint32_t off = static_cast<uint32_t>(payload.size());
    const uint8_t *p = reinterpret_cast<const uint8_t *>(&v);
    payload.insert(payload.end(), p, p + sizeof(T));
    return off;
}

struct BatchBuilder {
    std::vector<NmCommandRecord> cmds;
    std::vector<NmResourceDescriptor> resources;
    std::vector<uint8_t> payload;

    void add_resource(uint64_t va, uint64_t size, uint16_t fmt, uint32_t w, uint32_t h, uint32_t stride) {
        NmResourceDescriptor rd{};
        rd.token.id = static_cast<uint64_t>(resources.size() + 1u);
        rd.token.generation = 1u;
        rd.token.kind = NM_RES_TEXTURE_2D;
        rd.gpu_addr.va = va;
        rd.gpu_addr.address_space_generation = 1u;
        rd.gpu_addr.size_bytes = size;
        rd.gpu_addr.align_bytes = 4096u;
        rd.layout = NM_LAYOUT_LINEAR;
        rd.pixel_format = fmt;
        rd.width = w;
        rd.height = h;
        rd.stride_bytes = stride;
        resources.push_back(rd);
    }

    void add_cmd(uint16_t opcode, uint32_t pay_off, uint32_t pay_bytes,
                 uint64_t a0 = 0, uint64_t a1 = 0, uint64_t a2 = 0,
                 uint64_t a3 = 0, uint64_t a4 = 0) {
        NmCommandRecord c{};
        c.opcode = opcode;
        c.payload_offset = pay_off;
        c.payload_bytes = pay_bytes;
        c.inline_args[0] = a0;
        c.inline_args[1] = a1;
        c.inline_args[2] = a2;
        /* MAPS-B5③: NmCommandRecord carries inline_args[5]; indexed indirect draws
         * need all five (max_indices|draw_count<<32 and stride). */
        c.inline_args[3] = a3;
        c.inline_args[4] = a4;
        cmds.push_back(c);
    }

    std::vector<uint8_t> finalize() {
        const uint32_t header_size = sizeof(NmCommandBatchHeader);
        const uint32_t commands_off = (header_size + 7u) & ~7u;
        const uint32_t commands_bytes = static_cast<uint32_t>(cmds.size() * sizeof(NmCommandRecord));
        const uint32_t resources_off = (commands_off + commands_bytes + 7u) & ~7u;
        const uint32_t resources_bytes = static_cast<uint32_t>(resources.size() * sizeof(NmResourceDescriptor));
        const uint32_t payload_off = (resources_off + resources_bytes + 7u) & ~7u;
        const uint32_t total = (payload_off + static_cast<uint32_t>(payload.size()) + 3u) & ~3u;
        std::vector<uint8_t> out(total, 0u);
        NmCommandBatchHeader h{};
        h.magic = NM_COMMAND_BATCH_MAGIC;
        h.abi_major = NM_COMMAND_BATCH_ABI_MAJOR;
        h.abi_minor = NM_COMMAND_BATCH_ABI_MINOR;
        h.total_bytes = total;
        h.header_bytes = sizeof(NmCommandBatchHeader);
        h.backend_kind = NM_BACKEND_XNU_ADRENO;
        h.address_space_generation = 1u;
        h.batch_id = 1u;
        h.command_count = static_cast<uint32_t>(cmds.size());
        h.resource_count = static_cast<uint32_t>(resources.size());
        h.commands_offset = commands_off;
        h.commands_bytes = commands_bytes;
        h.resources_offset = resources_off;
        h.resources_bytes = resources_bytes;
        h.relocs_offset = resources_off + resources_bytes;
        h.relocs_bytes = 0u;
        h.fences_offset = h.relocs_offset;
        h.fences_bytes = 0u;
        h.payload_offset = payload_off;
        h.payload_bytes = static_cast<uint32_t>(payload.size());
        std::memcpy(out.data(), &h, sizeof(h));
        if (commands_bytes) std::memcpy(out.data() + commands_off, cmds.data(), commands_bytes);
        if (resources_bytes) std::memcpy(out.data() + resources_off, resources.data(), resources_bytes);
        if (!payload.empty()) std::memcpy(out.data() + payload_off, payload.data(), payload.size());
        h.checksum = nm_command_batch_compute_checksum(out.data(), out.size());
        std::memcpy(out.data(), &h, sizeof(h));
        return out;
    }
};

bool run_case(const PassCase &tc) {
    BatchBuilder bb;
    const uint32_t stride = (((tc.width + 15u) & ~15u) * tc.colorBpp);
    const uint64_t size = static_cast<uint64_t>(stride) * ((static_cast<uint64_t>(tc.height) + 3ULL) & ~3ULL);
    bb.add_resource(0x10000000ULL, size, tc.colorFmt, tc.width, tc.height, stride);

    NmRenderPassBeginPayload rp{};
    rp.color_count = 1u;
    rp.has_depth_stencil = tc.hasDepth ? 1u : 0u;
    rp.render_width = tc.width;
    rp.render_height = tc.height;
    rp.sample_count = tc.sampleCount ? tc.sampleCount : 1u;
    rp.render_mode = NM_RENDER_MODE_GMEM;
    rp.colors[0].va = 0x10000000ULL;
    rp.colors[0].size_bytes = size;
    rp.colors[0].width = tc.width;
    rp.colors[0].height = tc.height;
    rp.colors[0].stride_bytes = stride;
    rp.colors[0].pixel_format = tc.colorFmt;
    rp.colors[0].layout = NM_LAYOUT_LINEAR;
    rp.colors[0].load_action = tc.loadAction;
    rp.colors[0].store_action = NM_STORE_ACTION_STORE;
    rp.colors[0].sample_count = tc.sampleCount ? tc.sampleCount : 1u;

    if (tc.hasDepth) {
        const uint32_t dst = 12800u;
        const uint64_t dsize = static_cast<uint64_t>(dst) * ((tc.height + 3ULL) & ~3ULL);
        bb.add_resource(0x20000000ULL, dsize, NM_FMT_DEPTH32_FLOAT, tc.width, tc.height, dst);
        rp.depth_stencil.va = 0x20000000ULL;
        rp.depth_stencil.size_bytes = dsize;
        rp.depth_stencil.width = tc.width;
        rp.depth_stencil.height = tc.height;
        rp.depth_stencil.stride_bytes = dst;
        rp.depth_stencil.pixel_format = NM_FMT_DEPTH32_FLOAT;
        rp.depth_stencil.layout = NM_LAYOUT_LINEAR;
        rp.depth_stencil.load_action = NM_LOAD_ACTION_CLEAR;
        rp.depth_stencil.store_action = NM_STORE_ACTION_STORE;
        rp.depth_stencil.sample_count = 1u;
    }
    const uint32_t rp_off = append_payload(bb.payload, rp);
    bb.add_cmd(NM_CMD_BEGIN_PASS, rp_off, static_cast<uint32_t>(sizeof(rp)));

    if (tc.hasPipeline) {
        NmRenderPipelinePayload pl{};
        pl.vs_va = 0x100000ULL;
        pl.fs_va = 0x200000ULL;
        pl.vs_instrlen = 1u;
        pl.fs_instrlen = 1u;
        pl.vs_full_regs = 16u;
        pl.fs_full_regs = 16u;
        pl.vs_out_count = 1u;
        pl.color_write_mask = 0xFu;
        pl.blend_enable = tc.blend ? 1u : 0u;
        pl.mrt0_format = tc.colorFmt;
        pl.fs_flags = tc.fbFetch ? (1u << 8u) : 0u;
        pl.ps_output_regid = 0u;
        pl.sample_count = tc.sampleCount ? tc.sampleCount : 1u;
        const uint32_t pl_off = append_payload(bb.payload, pl);
        bb.add_cmd(NM_CMD_BIND_RENDER_PIPELINE, pl_off, static_cast<uint32_t>(sizeof(pl)));
    }
    for (uint32_t i = 0u; i < tc.draws; ++i) {
        bb.add_cmd(NM_CMD_DRAW_PRIMITIVES, 0u, 0u, NM_PRIM_TRIANGLE_LIST, (uint64_t)3ULL << 32u, 1ULL);
    }
    bb.add_cmd(NM_CMD_END_PASS, 0u, 0u);

    auto bytes = bb.finalize();
    nm_pm4_a830_reset_pass_emit_stats();
    NmPm4SegmentedResult res{};
    const NmEmitStatus rc = nm_pm4_a830_emit_batch_inprocess(bytes.data(), bytes.size(), 0u, nullptr, &res);
    NmPm4PassEmitStats stats{};
    nm_pm4_a830_get_pass_emit_stats(&stats);
    const bool ok = tc.expect == ExpectMode::Gmem
        ? (stats.gmem_emitted == 1ULL && stats.sysmem_emitted == 0ULL)
        : (stats.sysmem_emitted == 1ULL && stats.gmem_emitted == 0ULL);
    if (!ok) {
        std::fprintf(stderr, "[FAIL] %s: rc=%d gmem=%llu sysmem=%llu detail=%s\n",
                     tc.name, static_cast<int>(rc),
                     static_cast<unsigned long long>(stats.gmem_emitted),
                     static_cast<unsigned long long>(stats.sysmem_emitted),
                     nm_pm4_a830_last_error_detail() ? nm_pm4_a830_last_error_detail() : "");
    } else {
        std::printf("[PASS] %s: gmem=%llu sysmem=%llu (rc=%d)\n", tc.name,
                    static_cast<unsigned long long>(stats.gmem_emitted),
                    static_cast<unsigned long long>(stats.sysmem_emitted), static_cast<int>(rc));
    }
    nm_pm4_a830_result_free(&res);
    return ok;
}

} // namespace

/* fix14 R3 P0 (4 Carbon diff review): `validate_surface` must size a block-compressed surface by
 * BLOCK ROWS. A page-tight ASTC BO used to be rejected because the end offset multiplied the TEXEL
 * height instead of ceil(height / block_h) - a 4x..12x overshoot. */
static bool run_astc_surface_case(const char *name, uint32_t fmt,
                                  uint32_t w, uint32_t h,
                                  uint32_t stride, uint64_t boSize, bool expectOk) {
    nmv2_bo_t bo{};
    bo.handle = 1ULL;
    bo.iova = 0x20000000ULL;
    bo.size = boSize;
    nmv2_surface_desc_t surf{};
    surf.bo = &bo;
    surf.offset = 0ULL;
    surf.width = w;
    surf.height = h;
    surf.depth = 1u;
    surf.stride_bytes = stride;
    surf.format = (nmv2_pixel_format_t)fmt;
    surf.sample_count = 1u;
    surf.mip_levels = 1u;
    surf.array_layers = 1u;
    surf.tiled = 0u;
    uint32_t desc[NMV2_A830_TEX_DESC_DWORDS]{};
    const nmv2_status_t st = nmv2_pm4_pack_tex_desc_a830(&surf, desc);
    const bool ok = (st == NMV2_OK) == expectOk;
    std::printf("[%s] %s: pack rc=%d (%ux%u stride=%u bo=%llu expect_ok=%d)\n",
                ok ? "PASS" : "FAIL", name, (int)st, w, h, stride,
                (unsigned long long)boSize, (int)expectOk);
    return ok;
}

/* fix15a 变更1 host seams (declared in pm4_a830_cabi.h / nmv2_pm4_a830.h under NM_V2_HOST_TEST). */
extern "C" void nmv2_a830_test_reset_env_caches(void);
extern "C" int nmv2_a830_test_barrier_wfi_kept(void);
extern "C" int nmv2_a830_test_force_1x_ds_sysmem(void);
extern "C" int nmv2_a830_test_barrier_wfi_kept_from(const char *keep, const char *drop);
extern "C" int nmv2_a830_test_force_1x_ds_sysmem_from(const char *force);
extern "C" void nmv2_pm4_test_reset_env_caches(void);
extern "C" bool nmv2_pm4_test_post_blit_wfi_enabled(void);

static void set_or_unset(const char *name, const char *value) {
    if (value) setenv(name, value, 1);
    else unsetenv(name);
}

static void reset_switch_caches(void) {
    nmv2_a830_test_reset_env_caches();
    nmv2_pm4_test_reset_env_caches();
}

/* MAPS-B1..B5 helpers: type-4 packet scan. Authoritative layout per nmv2_pm4_type4_header()
 * (0x40000000 | count | parity<<7 | reg<<8 | parity<<27; count = hdr & 0x7F,
 * reg = (hdr >> 8) & 0x3FFFF, payload = count words after the header). */
static int find_type4_pkt(const uint32_t *words, uint32_t word_count, uint32_t reg,
                          uint32_t count, uint32_t *out) {
    for (uint32_t i = 0; i < word_count; ++i) {
        const uint32_t hdr = words[i];
        if (((hdr >> 28u) & 0xFu) != 4u) continue;
        if ((hdr & 0x7Fu) != count) continue;
        if (((hdr >> 8u) & 0x3FFFFu) != reg) continue;
        if (out) {
            for (uint32_t k = 0; k < count; ++k) out[k] = words[i + 1u + k];
        }
        return static_cast<int>(i);
    }
    return -1;
}

static uint32_t f2u(float f) {
    uint32_t u = 0u;
    std::memcpy(&u, &f, sizeof(u));
    return u;
}

/* fix15a 单测 1 (`bo_align_and_uav_wfi_defaults`, WFI half - the BO-align half lives in
 * rust/native-metal-v2-ffi/src/lib.rs::fix15a_bo_alloc_defaults_to_4kib_and_env_parity):
 * a pure UAV barrier keeps `CP_WAIT_FOR_IDLE` (and therefore `barrier_wfi_done`) by default, and
 * only `NM_V2_A830_BARRIER_DROP_WFI=1` omits it; KEEP always wins over DROP. */
static int run_case_uav_wfi_defaults() {
    int failures = 0;
    auto check = [&](const char *what, int got, int want) {
        if (got != want) {
            std::fprintf(stderr, "[FAIL] bo_align_and_uav_wfi_defaults: %s = %d (want %d)\n",
                         what, got, want);
            ++failures;
        }
    };
    check("table default(keep=NULL,drop=NULL)", nmv2_a830_test_barrier_wfi_kept_from(nullptr, nullptr), 1);
    check("table keep=1", nmv2_a830_test_barrier_wfi_kept_from("1", nullptr), 1);
    check("table drop=1", nmv2_a830_test_barrier_wfi_kept_from(nullptr, "1"), 0);
    check("table keep=1+drop=1 (KEEP wins)", nmv2_a830_test_barrier_wfi_kept_from("1", "1"), 1);
    check("table keep=0+drop=0", nmv2_a830_test_barrier_wfi_kept_from("0", "0"), 1);

    set_or_unset("NM_V2_A830_BARRIER_KEEP_WFI", nullptr);
    set_or_unset("NM_V2_A830_BARRIER_DROP_WFI", nullptr);
    reset_switch_caches();
    check("cached default", nmv2_a830_test_barrier_wfi_kept(), 1);
    set_or_unset("NM_V2_A830_BARRIER_DROP_WFI", "1");
    reset_switch_caches();
    check("cached DROP=1", nmv2_a830_test_barrier_wfi_kept(), 0);
    set_or_unset("NM_V2_A830_BARRIER_KEEP_WFI", "1");
    reset_switch_caches();
    check("cached KEEP=1 + DROP=1", nmv2_a830_test_barrier_wfi_kept(), 1);

    /* fix15a R2 [P1-1]: emission-level proof. A bare buffer-only UAV barrier
     * (src_stages = 0, dst_stages = 0, res_hints = NM_BUFFER bit 4) lands exactly in the
     * `pure_uche_sp` branch of pm4_a830_cabi.cpp (legacy_pure_buf form), which emits
     * EV_CACHE_CLEAN + EV_CACHE_INVALIDATE7 + CP_WAIT_MEM_WRITES and, only by default, the
     * `CP_WAIT_FOR_IDLE`. Assert the strict delta instead of the old `0/0` false positive. */
    auto wfis_with_env = [](const char *drop) -> int {
        set_or_unset("NM_V2_A830_BARRIER_KEEP_WFI", nullptr);
        set_or_unset("NM_V2_A830_BARRIER_DROP_WFI", drop);
        reset_switch_caches();
        BatchBuilder bb;
        bb.add_cmd(NM_CMD_BARRIER, 0u, 0u, 0ULL /*src_stages*/, 0ULL /*dst_stages*/,
                   4ULL /*res_hints: buffers*/);
        auto bytes = bb.finalize();
        nm_pm4_a830_reset_pass_emit_stats();
        NmPm4SegmentedResult res{};
        const NmEmitStatus rc = nm_pm4_a830_emit_batch_inprocess(bytes.data(), bytes.size(), 0u, nullptr, &res);
        int wfis = 0;
        int waitMemWrites = 0;
        NmPm4FlexStats fx{};
        nm_pm4_a830_get_flex_stats(&fx);
        if (rc == NM_EMIT_OK) {
            /* PM4 header decode per nmv2_pm4_type7_header()/type-4 layout: type-7 = 0x70000000 |
             * count | parity<<15 | opcode<<16 | parity<<23 (opcode 7 bits, count = payload dwords). */
            for (uint32_t i = 0u; i < res.word_count; ++i) {
                const uint32_t hdr = res.words[i];
                const uint32_t type = (hdr >> 28u) & 0xFu;
                if (type == 7u) {
                    const uint32_t opcode = (hdr >> 16u) & 0x7Fu;
                    const uint32_t payload = hdr & 0x3FFFu;
                    if (opcode == NMV2_CP_WAIT_FOR_IDLE) ++wfis;
                    if (opcode == NMV2_CP_WAIT_MEM_WRITES) ++waitMemWrites;
                    i += payload;
                } else if (type == 4u) {
                    i += ((hdr >> 23u) & 0x1Fu);   /* (dwords including header) - 1 */
                }
            }
        } else {
            std::fprintf(stderr, "[FAIL] bo_align_and_uav_wfi_defaults: barrier batch rc=%d detail=%s\n",
                         static_cast<int>(rc),
                         nm_pm4_a830_last_error_detail() ? nm_pm4_a830_last_error_detail() : "");
        }
        nm_pm4_a830_result_free(&res);
        /* The branch marker: exactly one CP_WAIT_MEM_WRITES and pure_uche_sp == 1 in both modes
         * proves we are inside `pure_uche_sp` and the telemetry counter matches 1:1. */
        if (waitMemWrites != 1 || fx.pure_uche_sp != 1ULL) {
            std::fprintf(stderr, "[FAIL] bo_align_and_uav_wfi_defaults: pure_uche_sp mismatch "
                                 "(CP_WAIT_MEM_WRITES=%d pure_uche_sp=%llu)\n",
                         waitMemWrites, static_cast<unsigned long long>(fx.pure_uche_sp));
            wfis = -1000;
        }
        return wfis;
    };
    const int wfiDefault = wfis_with_env(nullptr);
    const int wfiDrop = wfis_with_env("1");
    if (wfiDefault != wfiDrop + 1) {
        std::fprintf(stderr, "[FAIL] bo_align_and_uav_wfi_defaults: WFI default=%d, drop=%d "
                             "(want default == drop + 1)\n", wfiDefault, wfiDrop);
        ++failures;
    } else {
        std::printf("[PASS] bo_align_and_uav_wfi_defaults: pure_uche_sp WFI default=%d drop=%d "
                    "(env table green)\n", wfiDefault, wfiDrop);
    }
    set_or_unset("NM_V2_A830_BARRIER_KEEP_WFI", nullptr);
    set_or_unset("NM_V2_A830_BARRIER_DROP_WFI", nullptr);
    reset_switch_caches();
    return failures;
}

/* fix15a 单测 2 (`b3a_1x_ds_gmem_preserved_and_b2_no_per_blit_wfi`): a `1x` depth/stencil pass keeps
 * GMEM by default (no extra DDR DS BO). MAPS-B4: the edge-tile post-blit CCU clean+WFI is now
 * ALWAYS on (fix15a's default-off dropped it and blanked multi-tile GMEM passes); only an
 * explicit NM_V2_POST_BLIT_WFI=0 opts out. */
static int run_case_b3a_b2_defaults() {
    int failures = 0;
    /* MAPS-B4: the edge-tile post-blit CCU clean+WFI is ALWAYS on now (only NM_V2_POST_BLIT_WFI=0
     * opts out), the pure table stays green in both directions. */
    set_or_unset("NM_V2_POST_BLIT_WFI", nullptr);
    reset_switch_caches();
    if (!nmv2_pm4_test_post_blit_wfi_enabled()) {
        std::fprintf(stderr, "[FAIL] b3a_1x_ds_gmem_preserved_and_b2_no_per_blit_wfi: "
                             "post-blit WFI must default ON (MAPS-B4)\n");
        ++failures;
    }
    set_or_unset("NM_V2_POST_BLIT_WFI", "0");
    reset_switch_caches();
    if (nmv2_pm4_test_post_blit_wfi_enabled()) {
        std::fprintf(stderr, "[FAIL] b3a_1x_ds_gmem_preserved_and_b2_no_per_blit_wfi: "
                             "NM_V2_POST_BLIT_WFI=0 must be the explicit opt-out\n");
        ++failures;
    }
    set_or_unset("NM_V2_POST_BLIT_WFI", "1");
    reset_switch_caches();
    if (!nmv2_pm4_test_post_blit_wfi_enabled()) {
        std::fprintf(stderr, "[FAIL] b3a_1x_ds_gmem_preserved_and_b2_no_per_blit_wfi: "
                             "NM_V2_POST_BLIT_WFI=1 must keep the fence\n");
        ++failures;
    }
    set_or_unset("NM_V2_POST_BLIT_WFI", nullptr);
    reset_switch_caches();

    /* B3a: 1x persistent DS at 1280x720 (12 bins, 2 draws - no bin/replay cap) stays GMEM. */
    PassCase ds1x{"b3a_1x_ds_persist_default_gmem", 1280, 720, NM_FMT_BGRA8_UNORM, 4, 1,
                  NM_LOAD_ACTION_CLEAR, true, 2, false, false, false, ExpectMode::Gmem};
    if (!run_case(ds1x)) ++failures;
    if (nmv2_a830_test_force_1x_ds_sysmem() != 0) {
        std::fprintf(stderr, "[FAIL] b3a_1x_ds_gmem_preserved_and_b2_no_per_blit_wfi: "
                             "1x DS SYSMEM demotion must default OFF\n");
        ++failures;
    }
    /* Opt-in restores the fix14 rule (persistent 1x DS -> SYSMEM). */
    setenv("NM_V2_FORCE_1X_DS_SYSMEM", "1", 1);
    reset_switch_caches();
    if (nmv2_a830_test_force_1x_ds_sysmem() != 1) {
        std::fprintf(stderr, "[FAIL] b3a_1x_ds_gmem_preserved_and_b2_no_per_blit_wfi: "
                             "NM_V2_FORCE_1X_DS_SYSMEM=1 must arm the demotion\n");
        ++failures;
    }
    PassCase ds1xForced{"b3a_1x_ds_persist_forced_sysmem", 1280, 720, NM_FMT_BGRA8_UNORM, 4, 1,
                        NM_LOAD_ACTION_CLEAR, true, 2, false, false, false, ExpectMode::Sysmem};
    if (!run_case(ds1xForced)) ++failures;
    unsetenv("NM_V2_FORCE_1X_DS_SYSMEM");
    reset_switch_caches();
    if (nmv2_a830_test_force_1x_ds_sysmem_from(nullptr) != 0 ||
        nmv2_a830_test_force_1x_ds_sysmem_from("1") != 1 ||
        nmv2_a830_test_force_1x_ds_sysmem_from("0") != 0) {
        std::fprintf(stderr, "[FAIL] b3a_1x_ds_gmem_preserved_and_b2_no_per_blit_wfi: env table\n");
        ++failures;
    }
    if (failures == 0) {
        std::printf("[PASS] b3a_1x_ds_gmem_preserved_and_b2_no_per_blit_wfi: "
                    "1x DS stays GMEM by default, edge-tile post-blit WFI on by default (MAPS-B4)\n");
    }
    return failures;
}

/* fix15b §二/§三 unit 2 (`caps_remain_honest_apple_families_false`).
 *
 * fix15b Q2 adds a WindowServer-only Apple3 opt-in at the **ObjC** layer. That is allowed only as long as
 * the shared caps layer stays honest, so this pins it directly against `nmv2_caps_supports_family()`:
 * Apple1..9 (1001..1009) - including the 1003 value the ObjC gate may relax - and every unknown family
 * answer NO regardless of the Metal3 flag, the real Common/Mac families keep answering YES, and Metal3
 * strictly follows its flag. Nothing here grants a family, and `nmv2_device_caps.c` is unmodified. */
static int run_case_caps_honest_apple_families(void) {
    int fails = 0;

    bool apple_all_no = true;
    for (uint64_t fam = 1001; fam <= 1009; ++fam) {
        if (nmv2_caps_supports_family(fam, true) || nmv2_caps_supports_family(fam, false)) {
            apple_all_no = false;
        }
    }
    if (!apple_all_no) {
        std::printf("caps apple1..9 must stay unsupported\n");
        ++fails;
    }
    /* Unknown / out-of-range families are never promoted to supported. */
    if (nmv2_caps_supports_family(1010, true) || nmv2_caps_supports_family(0, true) ||
        nmv2_caps_supports_family(9001, true) || nmv2_caps_supports_family(0xFFFFFFFFull, true)) {
        std::printf("caps unknown family must be unsupported\n");
        ++fails;
    }
    /* The families Adreno really emulates keep answering YES. */
    if (!(nmv2_caps_supports_family(3001, true) && nmv2_caps_supports_family(3002, true) &&
          nmv2_caps_supports_family(3003, true) && nmv2_caps_supports_family(2001, true) &&
          nmv2_caps_supports_family(2002, true))) {
        std::printf("caps common/mac families must stay supported\n");
        ++fails;
    }
    /* Metal3 follows its own flag only. */
    if (!nmv2_caps_supports_family(5001, true) || nmv2_caps_supports_family(5001, false)) {
        std::printf("caps Metal3 family must follow enable_metal3\n");
        ++fails;
    }
    /* Report the staging gates the shipped build compiles with, without asserting a value the Stage C
     * merge is allowed to flip: the framebuffer-fetch bit is a Stage C macro gate, and Apple3 is refused
     * because of the missing TBDR/MSAA raster path, not because of this bit. */
    nmv2_caps_features_t feat{};
    nmv2_caps_get_features(&feat);
    std::printf("caps_remain_honest_apple_families_false: apple1_9_no=%d unknown_no=1 common_yes=1 "
                "metal3_follows_flag=1 fb_fetch_gate=%d programmable_blending_gate=%d\n",
                apple_all_no ? 1 : 0, feat.framebuffer_read ? 1 : 0, feat.programmable_blending ? 1 : 0);
    return fails;
}

/* fix16 R2 B1-NB2/B2-B2: decode the emitted PM4 stream. find_type4 returns the index of a
 * type-4 packet header writing `reg` with exactly `count` values (the values follow at
 * +1..+count); find_event7 checks for a CP_EVENT_WRITE7 packet carrying `event`. Both
 * rebuild the exact header words via the encoder's own header helpers, so parity bits
 * match by construction. */
static long find_type4(const uint32_t *words, uint32_t n, uint32_t reg, uint32_t count) {
    uint32_t hdr = 0;
    if (!nmv2_pm4_type4_header(reg, count, &hdr)) return -1;
    for (uint32_t i = 0; i + count < n; ++i) {
        if (words[i] == hdr) return static_cast<long>(i);
    }
    return -1;
}

static bool find_event7(const uint32_t *words, uint32_t n, enum nmv2_vgt_event_type ev) {
    uint32_t hdr = 0;
    if (!nmv2_pm4_type7_header(NMV2_CP_EVENT_WRITE7, 1u, &hdr)) return false;
    const uint32_t want = nmv2_a8xx_cp_event_write7(ev);
    for (uint32_t i = 0; i + 1 < n; ++i) {
        if (words[i] == hdr && words[i + 1] == want) return true;
    }
    return false;
}

/* fix16 Bug1: SRC1 dual-source blend factors (NmBlendFactor 15..18) must encode instead of
 * failing the whole batch. QQ (Electron/ANGLE) and MyGo Music died on every draw with
 * "emit_draw status=-1" because nmv2_contract.h lacked the values and the encoder's
 * map_blend_factor fell to its default. Regression: a sysmem pass whose PSO blends with
 * SRC1_COLOR / ONE_MINUS_SRC1_COLOR emits successfully. */
/* MAPS-B5①②③: dynamic GL clip state (NM_CMD_SET_DEPTH_BIAS APPLY_CLIP_MODE with the
 * [-1,+1] NDC flag -> GRAS_CL_CNTL.ZERO_GB_SCALE_Z=0, Z_CLAMP on; VP_XFORM_DISABLE -> clip/xform
 * disable bits + Z_CLAMP off), polygon-offset pass-through, and the previously broken indirect
 * draws (missing NM_CMD_DRAW_INDEXED_PRIMITIVES_INDIRECT case; non-indexed draw_count/stride now
 * honoured). Report §4④⑤. */
static int run_case_maps_b5_clip_and_indirect() {
    int failures = 0;
    auto check = [&](const char *what, long long got, long long want) {
        if (got != want) {
            std::fprintf(stderr, "[FAIL] maps_b5_clip_and_indirect: %s = %lld (want %lld)%s\n", what, got, want,
                     nm_pm4_a830_last_error_detail() ? nm_pm4_a830_last_error_detail() : "");
            ++failures;
        }
    };
    auto begin_sysmem_pass = [](BatchBuilder &bb) {
        const uint32_t stride = 64u * 4u;
        const uint64_t size = static_cast<uint64_t>(stride) * 64u;
        bb.add_resource(0x10000000ULL, size, NM_FMT_BGRA8_UNORM, 64u, 64u, stride);
        NmRenderPassBeginPayload rp{};
        rp.color_count = 1u;
        rp.render_width = 64u;
        rp.render_height = 64u;
        rp.sample_count = 1u;
        rp.render_mode = NM_RENDER_MODE_SYSMEM;
        rp.colors[0].va = 0x10000000ULL;
        rp.colors[0].size_bytes = size;
        rp.colors[0].width = 64u;
        rp.colors[0].height = 64u;
        rp.colors[0].stride_bytes = stride;
        rp.colors[0].pixel_format = NM_FMT_BGRA8_UNORM;
        rp.colors[0].layout = NM_LAYOUT_LINEAR;
        rp.colors[0].load_action = NM_LOAD_ACTION_LOAD;
        rp.colors[0].store_action = NM_STORE_ACTION_STORE;
        rp.colors[0].sample_count = 1u;
        const uint32_t rp_off = append_payload(bb.payload, rp);
        bb.add_cmd(NM_CMD_BEGIN_PASS, rp_off, static_cast<uint32_t>(sizeof(rp)));
        NmRenderPipelinePayload pl{};
        pl.vs_va = 0x100000ULL;
        pl.fs_va = 0x200000ULL;
        pl.vs_instrlen = 1u;
        pl.fs_instrlen = 1u;
        pl.vs_full_regs = 16u;
        pl.fs_full_regs = 16u;
        pl.vs_out_count = 1u;
        pl.color_write_mask = 0xFu;
        pl.mrt0_format = NM_FMT_BGRA8_UNORM;
        pl.ps_output_regid = 0u;
        pl.sample_count = 1u;
        const uint32_t pl_off = append_payload(bb.payload, pl);
        bb.add_cmd(NM_CMD_BIND_RENDER_PIPELINE, pl_off, static_cast<uint32_t>(sizeof(pl)));
    };

    /* ④a: APPLY_CLIP_MODE + DEPTH_CLIP_NEG1_TO_1 -> ZERO_GB_SCALE_Z(bit6)=0, Z_CLAMP(bit5)=1,
     * VP_CLIP_CODE_IGNORE(bit7)=1; polygon offset slope/bias pass through. */
    {
        BatchBuilder bb;
        begin_sysmem_pass(bb);
        const uint64_t a0 = f2u(0.5f) | (static_cast<uint64_t>(f2u(0.25f)) << 32u);
        bb.add_cmd(NM_CMD_SET_DEPTH_BIAS, 0u, 0u, a0, 0u,
                   NM_DEPTH_BIAS_FLAG_APPLY_CLIP_MODE | NM_DEPTH_BIAS_FLAG_DEPTH_CLIP_NEG1_TO_1);
        bb.add_cmd(NM_CMD_DRAW_PRIMITIVES, 0u, 0u, NM_PRIM_TRIANGLE_LIST, (uint64_t)3ULL << 32u, 1ULL);
        bb.add_cmd(NM_CMD_END_PASS, 0u, 0u);
        auto bytes = bb.finalize();
        NmPm4SegmentedResult res{};
        const NmEmitStatus rc = nm_pm4_a830_emit_batch_inprocess(bytes.data(), bytes.size(), 0u, nullptr, &res);
        check("neg1_to_1 batch rc", rc, NM_EMIT_OK);
        uint32_t regs[3] = {0u, 0u, 0u};
        const int ci = find_type4_pkt(res.words, res.word_count, NMV2_REG_A8XX_GRAS_CL_CNTL, 1u, regs);
        check("GRAS_CL_CNTL present", ci >= 0 ? 1 : 0, 1);
        if (ci >= 0) {
            check("CL_CNTL = Z_CLAMP|VP_CLIP_IGNORE (bit6 clear)", regs[0], (1u << 5) | (1u << 7));
        }
        const int pi = find_type4_pkt(res.words, res.word_count, NMV2_REG_A8XX_GRAS_SU_POLY_OFFSET_SCALE, 3u, regs);
        check("POLY_OFFSET pkt present", pi >= 0 ? 1 : 0, 1);
        if (pi >= 0) {
            check("slope passed through", regs[0], f2u(0.25f));
            check("bias passed through", regs[1], f2u(0.5f));
        }
        nm_pm4_a830_result_free(&res);
    }

    /* ④b: VP_XFORM_DISABLE -> CLIP_DISABLE|ZNEAR|ZFAR|xform|persp bits on, Z_CLAMP off,
     * znear/zfar clip disabled (a740 sysmem_3d.cpp:3585-3597). */
    {
        BatchBuilder bb;
        begin_sysmem_pass(bb);
        bb.add_cmd(NM_CMD_SET_DEPTH_BIAS, 0u, 0u, 0u, 0u,
                   NM_DEPTH_BIAS_FLAG_APPLY_CLIP_MODE | NM_DEPTH_BIAS_FLAG_VP_XFORM_DISABLE);
        bb.add_cmd(NM_CMD_DRAW_PRIMITIVES, 0u, 0u, NM_PRIM_TRIANGLE_LIST, (uint64_t)3ULL << 32u, 1ULL);
        bb.add_cmd(NM_CMD_END_PASS, 0u, 0u);
        auto bytes = bb.finalize();
        NmPm4SegmentedResult res{};
        const NmEmitStatus rc = nm_pm4_a830_emit_batch_inprocess(bytes.data(), bytes.size(), 0u, nullptr, &res);
        check("vpx batch rc", rc, NM_EMIT_OK);
        uint32_t regs[1] = {0u};
        const int ci = find_type4_pkt(res.words, res.word_count, NMV2_REG_A8XX_GRAS_CL_CNTL, 1u, regs);
        check("GRAS_CL_CNTL present (vpx)", ci >= 0 ? 1 : 0, 1);
        if (ci >= 0) {
            const uint32_t want = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 6) | (1u << 7) |
                                  (1u << 8) | (1u << 9);
            check("CL_CNTL vpx bits", regs[0], want);
        }
        nm_pm4_a830_result_free(&res);
    }

    /* ⑤: both indirect paths now emit (indexed-indirect used to die with "invalid inner cmd"). */
    {
        BatchBuilder bb;
        begin_sysmem_pass(bb);
        bb.add_cmd(NM_CMD_DRAW_PRIMITIVES_INDIRECT, 0u, 0u, 0x50020000ULL,
                   static_cast<uint64_t>(NM_PRIM_TRIANGLE_LIST) | (2ULL << 32u), 12ULL);
        bb.add_cmd(NM_CMD_DRAW_INDEXED_PRIMITIVES_INDIRECT, 0u, 0u, 0x50000000ULL, 0x50010000ULL,
                   static_cast<uint64_t>(NM_PRIM_TRIANGLE_LIST),
                   3ULL | (1ULL << 32u), 6ULL);
        bb.add_cmd(NM_CMD_END_PASS, 0u, 0u);
        auto bytes = bb.finalize();
        NmPm4SegmentedResult res{};
        const NmEmitStatus rc = nm_pm4_a830_emit_batch_inprocess(bytes.data(), bytes.size(), 0u, nullptr, &res);
        check("indirect batch rc", rc, NM_EMIT_OK);
        bool found_indxt = false;
        for (uint32_t i = 0; i < res.word_count; ++i) {
            const uint32_t hdr = res.words[i];
            if (((hdr >> 28u) & 0xFu) == 7u && ((hdr >> 16u) & 0x7Fu) == NMV2_CP_DRAW_INDX_INDIRECT) {
                found_indxt = true;
                break;
            }
        }
        check("CP_DRAW_INDX_INDIRECT emitted", found_indxt ? 1 : 0, 1);
        nm_pm4_a830_result_free(&res);
    }
    if (failures == 0) {
        std::printf("[PASS] maps_b5_clip_and_indirect: GL clip bits + polygon offset + indirect draws\n");
    }
    return failures;
}

/* MAPS-B2: SYSMEM 4x MSAA pass with a trailing resolve target must write the 4x source into
 * the 1x color_resolve IOVA (A2D BLIT_OP_SCALE). Before this the CAMetalLayer IOSurface address
 * appeared 0 times in the live batches — the screen kept its initial all-zero black. Asserts
 * TPL1_A2D_SRC samples=MSAA_FOUR + SAMPLES_AVERAGE and RB_A2D_DEST samples=MSAA_ONE (report §4②). */
static int run_case_maps_b2_sysmem_msaa_resolve() {
    int failures = 0;
    auto check = [&](const char *what, long long got, long long want) {
        if (got != want) {
            std::fprintf(stderr, "[FAIL] maps_b2_sysmem_msaa_resolve: %s = %lld (want %lld)%s\n", what, got, want,
                     nm_pm4_a830_last_error_detail() ? nm_pm4_a830_last_error_detail() : "");
            ++failures;
        }
    };
    BatchBuilder bb;
    const uint32_t stride = 64u * 4u;
    const uint64_t size = static_cast<uint64_t>(stride) * 64u;
    bb.add_resource(0x10000000ULL, size, NM_FMT_BGRA8_UNORM, 64u, 64u, stride);
    bb.add_resource(0x40000000ULL, size, NM_FMT_BGRA8_UNORM, 64u, 64u, stride);

    NmRenderPassBeginPayload rp{};
    rp.color_count = 1u;
    rp.render_width = 64u;
    rp.render_height = 64u;
    rp.sample_count = 4u;
    rp.render_mode = NM_RENDER_MODE_SYSMEM;
    rp.colors[0].va = 0x10000000ULL;
    rp.colors[0].size_bytes = size;
    rp.colors[0].width = 64u;
    rp.colors[0].height = 64u;
    rp.colors[0].stride_bytes = stride;
    rp.colors[0].pixel_format = NM_FMT_BGRA8_UNORM;
    rp.colors[0].layout = NM_LAYOUT_LINEAR;
    rp.colors[0].load_action = NM_LOAD_ACTION_LOAD;
    rp.colors[0].store_action = NM_STORE_ACTION_MULTISAMPLE_RESOLVE;
    rp.colors[0].sample_count = 4u;
    rp.colors[0].flags = NM_ATT_FLAG_HAS_RESOLVE_TARGET;
    const uint32_t rp_off = append_payload(bb.payload, rp);
    /* Trailing resolve-target attachment (zero ABI change): one desc per flagged color, right
     * after NmRenderPassBeginPayload (cabi reads payload_offset + sizeof(payload) + k*desc). */
    NmRenderPassAttachmentDesc rdesc{};
    rdesc.va = 0x40000000ULL;
    rdesc.size_bytes = size;
    rdesc.width = 64u;
    rdesc.height = 64u;
    rdesc.stride_bytes = stride;
    rdesc.pixel_format = NM_FMT_BGRA8_UNORM;
    rdesc.layout = NM_LAYOUT_LINEAR;
    rdesc.load_action = NM_LOAD_ACTION_DONT_CARE;
    rdesc.store_action = NM_STORE_ACTION_DONT_CARE;
    rdesc.sample_count = 1u;
    const uint32_t rv_off = append_payload(bb.payload, rdesc);
    check("resolve desc directly follows rp payload", rv_off, rp_off + sizeof(NmRenderPassBeginPayload));
    bb.add_cmd(NM_CMD_BEGIN_PASS, rp_off,
               static_cast<uint32_t>(sizeof(rp) + sizeof(rdesc)));

    NmRenderPipelinePayload pl{};
    pl.vs_va = 0x100000ULL;
    pl.fs_va = 0x200000ULL;
    pl.vs_instrlen = 1u;
    pl.fs_instrlen = 1u;
    pl.vs_full_regs = 16u;
    pl.fs_full_regs = 16u;
    pl.vs_out_count = 1u;
    pl.color_write_mask = 0xFu;
    pl.mrt0_format = NM_FMT_BGRA8_UNORM;
    pl.ps_output_regid = 0u;
    pl.sample_count = 4u;
    const uint32_t pl_off = append_payload(bb.payload, pl);
    bb.add_cmd(NM_CMD_BIND_RENDER_PIPELINE, pl_off, static_cast<uint32_t>(sizeof(pl)));

    bb.add_cmd(NM_CMD_DRAW_PRIMITIVES, 0u, 0u, NM_PRIM_TRIANGLE_LIST, (uint64_t)3ULL << 32u, 1ULL);
    bb.add_cmd(NM_CMD_END_PASS, 0u, 0u);

    auto bytes = bb.finalize();
    NmPm4SegmentedResult res{};
    const NmEmitStatus rc = nm_pm4_a830_emit_batch_inprocess(bytes.data(), bytes.size(), 0u, nullptr, &res);
    check("rc", rc, NM_EMIT_OK);
    uint32_t regs[5] = {0u, 0u, 0u, 0u, 0u};
    const int si = find_type4_pkt(res.words, res.word_count, NMV2_REG_A7XX_TPL1_A2D_SRC_TEXTURE_INFO, 5u, regs);
    check("TPL1_A2D_SRC_TEXTURE_INFO present", si >= 0 ? 1 : 0, 1);
    if (si >= 0) {
        check("src samples = MSAA_FOUR", (regs[0] >> 14u) & 0x3u, (uint32_t)NMV2_MSAA_FOUR);
        check("SAMPLES_AVERAGE bit set", (regs[0] >> 18u) & 0x1u, 1u);
        check("src va lo", regs[2], 0x10000000u);
    }
    const int di = find_type4_pkt(res.words, res.word_count, NMV2_REG_A6XX_RB_A2D_DEST_BUFFER_INFO, 4u, regs);
    check("RB_A2D_DEST_BUFFER_INFO present", di >= 0 ? 1 : 0, 1);
    if (di >= 0) {
        check("dest samples = MSAA_ONE", (regs[0] >> 14u) & 0x3u, 0u);
        check("dest va lo = resolve target", regs[1], 0x40000000u);
    }
    if (failures == 0) {
        std::printf("[PASS] maps_b2_sysmem_msaa_resolve: 4x source resolved into the 1x resolve IOVA\n");
    }
    nm_pm4_a830_result_free(&res);
    return failures;
}

/* type-7 scan helpers: first index of a direct type-7 packet with `op` in the header at or
 * after `from`, and first CP_EVENT_WRITE7 packet whose payload word == `ev` (the event
 * numbers ride in the payload, not the header opcode). */
static long find_type7_from(const uint32_t *words, uint32_t word_count, uint32_t op, long from) {
    for (long i = from > 0 ? from : 0; i < static_cast<long>(word_count); ++i) {
        const uint32_t hdr = words[i];
        if (((hdr >> 28u) & 0xFu) == 7u && ((hdr >> 16u) & 0x7Fu) == op) {
            return i;
        }
    }
    return -1;
}
static long find_type7_first(const uint32_t *words, uint32_t word_count, uint32_t op) {
    return find_type7_from(words, word_count, op, 0);
}
static long find_event7_first(const uint32_t *words, uint32_t word_count, uint32_t ev, long from) {
    for (long i = from > 0 ? from : 0; i + 1 < static_cast<long>(word_count); ++i) {
        const uint32_t hdr = words[i];
        if (((hdr >> 28u) & 0xFu) == 7u && ((hdr >> 16u) & 0x7Fu) == NMV2_CP_EVENT_WRITE7 &&
            words[i + 1] == ev) {
            return i;
        }
    }
    return -1;
}
static long find_event7_first(const uint32_t *words, uint32_t word_count, uint32_t ev) {
    return find_event7_first(words, word_count, ev, 0);
}

/* MT-B6: indirect-draw hardening. (a) The first indirect draw reserves segment room, then the
 * UCHE barrier (…WMW) followed by CP_WAIT_FOR_ME — PFP must not prefetch stale DRAM indirect
 * args before ME drains — and both precede the draw packets. (b) idx_type / index-VA / stride
 * alignment are validated. (c) draw_count > 1 budgets every draw (no GMEM tile overflow). */
static int run_case_maps_mt_b6_indirect_sync() {
    int failures = 0;
    auto check = [&](const char *what, long long got, long long want) {
        if (got != want) {
            std::fprintf(stderr, "[FAIL] maps_mt_b6_indirect_sync: %s = %lld (want %lld)%s\n", what, got, want,
                     nm_pm4_a830_last_error_detail() ? nm_pm4_a830_last_error_detail() : "");
            ++failures;
        }
    };
    auto begin_sysmem_pass = [](BatchBuilder &bb) {
        const uint32_t stride = 64u * 4u;
        const uint64_t size = static_cast<uint64_t>(stride) * 64u;
        bb.add_resource(0x10000000ULL, size, NM_FMT_BGRA8_UNORM, 64u, 64u, stride);
        NmRenderPassBeginPayload rp{};
        rp.color_count = 1u;
        rp.render_width = 64u;
        rp.render_height = 64u;
        rp.sample_count = 1u;
        rp.render_mode = NM_RENDER_MODE_SYSMEM;
        rp.colors[0].va = 0x10000000ULL;
        rp.colors[0].size_bytes = size;
        rp.colors[0].width = 64u;
        rp.colors[0].height = 64u;
        rp.colors[0].stride_bytes = stride;
        rp.colors[0].pixel_format = NM_FMT_BGRA8_UNORM;
        rp.colors[0].layout = NM_LAYOUT_LINEAR;
        rp.colors[0].load_action = NM_LOAD_ACTION_LOAD;
        rp.colors[0].store_action = NM_STORE_ACTION_STORE;
        rp.colors[0].sample_count = 1u;
        const uint32_t rp_off = append_payload(bb.payload, rp);
        bb.add_cmd(NM_CMD_BEGIN_PASS, rp_off, static_cast<uint32_t>(sizeof(rp)));
        NmRenderPipelinePayload pl{};
        pl.vs_va = 0x100000ULL;
        pl.fs_va = 0x200000ULL;
        pl.vs_instrlen = 1u;
        pl.fs_instrlen = 1u;
        pl.vs_full_regs = 16u;
        pl.fs_full_regs = 16u;
        pl.vs_out_count = 1u;
        pl.color_write_mask = 0xFu;
        pl.mrt0_format = NM_FMT_BGRA8_UNORM;
        pl.ps_output_regid = 0u;
        pl.sample_count = 1u;
        const uint32_t pl_off = append_payload(bb.payload, pl);
        bb.add_cmd(NM_CMD_BIND_RENDER_PIPELINE, pl_off, static_cast<uint32_t>(sizeof(pl)));
    };

    /* (a) barrier -> WAIT_FOR_ME -> draws ordering. */
    {
        BatchBuilder bb;
        begin_sysmem_pass(bb);
        bb.add_cmd(NM_CMD_DRAW_PRIMITIVES_INDIRECT, 0u, 0u, 0x50020000ULL,
                   static_cast<uint64_t>(NM_PRIM_TRIANGLE_LIST) | (1ULL << 32u), 12ULL);
        bb.add_cmd(NM_CMD_DRAW_INDEXED_PRIMITIVES_INDIRECT, 0u, 0u, 0x50000000ULL, 0x50010000ULL,
                   static_cast<uint64_t>(NM_PRIM_TRIANGLE_LIST),
                   3ULL | (1ULL << 32u), 4ULL);
        bb.add_cmd(NM_CMD_END_PASS, 0u, 0u);
        auto bytes = bb.finalize();
        NmPm4SegmentedResult res{};
        const NmEmitStatus rc = nm_pm4_a830_emit_batch_inprocess(bytes.data(), bytes.size(), 0u, nullptr, &res);
        check("indirect rc", rc, NM_EMIT_OK);
        const long i_wmw = find_type7_first(res.words, res.word_count, NMV2_CP_WAIT_MEM_WRITES);
        const long i_me = find_type7_first(res.words, res.word_count, NMV2_CP_WAIT_FOR_ME);
        const long i_draw = find_type7_first(res.words, res.word_count, NMV2_CP_DRAW_INDIRECT);
        const long i_idraw = find_type7_first(res.words, res.word_count, NMV2_CP_DRAW_INDX_INDIRECT);
        check("barrier WMW present", i_wmw >= 0 ? 1 : 0, 1);
        check("WAIT_FOR_ME after WMW", (i_me > i_wmw) ? 1 : 0, 1);
        check("CP_DRAW_INDIRECT after WAIT_FOR_ME", (i_draw > i_me) ? 1 : 0, 1);
        check("CP_DRAW_INDX_INDIRECT after WAIT_FOR_ME", (i_idraw > i_me) ? 1 : 0, 1);
        nm_pm4_a830_result_free(&res);
    }
    /* (b) alignment validation: uint32 index VA must be 4-aligned; multi-draw stride 4-aligned. */
    {
        BatchBuilder bb;
        begin_sysmem_pass(bb);
        bb.add_cmd(NM_CMD_DRAW_INDEXED_PRIMITIVES_INDIRECT, 0u, 0u, 0x50000001ULL, 0x50010000ULL,
                   static_cast<uint64_t>(NM_PRIM_TRIANGLE_LIST) | (1ULL << 32u),   /* idx_type=UINT32 */
                   3ULL | (1ULL << 32u), 4ULL);
        bb.add_cmd(NM_CMD_END_PASS, 0u, 0u);
        auto bytes = bb.finalize();
        NmPm4SegmentedResult res{};
        const NmEmitStatus rc = nm_pm4_a830_emit_batch_inprocess(bytes.data(), bytes.size(), 0u, nullptr, &res);
        check("misaligned uint32 idx_va refused", rc != NM_EMIT_OK ? 1 : 0, 1);
        nm_pm4_a830_result_free(&res);
    }
    {
        BatchBuilder bb;
        begin_sysmem_pass(bb);
        bb.add_cmd(NM_CMD_DRAW_INDEXED_PRIMITIVES_INDIRECT, 0u, 0u, 0x50000000ULL, 0x50010000ULL,
                   static_cast<uint64_t>(NM_PRIM_TRIANGLE_LIST),
                   3ULL | (2ULL << 32u),   /* draw_count=2 */
                   5ULL);                  /* stride not 4-aligned */
        bb.add_cmd(NM_CMD_END_PASS, 0u, 0u);
        auto bytes = bb.finalize();
        NmPm4SegmentedResult res{};
        const NmEmitStatus rc = nm_pm4_a830_emit_batch_inprocess(bytes.data(), bytes.size(), 0u, nullptr, &res);
        check("unaligned multi-draw stride refused", rc != NM_EMIT_OK ? 1 : 0, 1);
        nm_pm4_a830_result_free(&res);
    }
    /* (c) draw_count=100 budgets correctly (the scan counts every draw, not a flat 384 dw). */
    {
        BatchBuilder bb;
        begin_sysmem_pass(bb);
        bb.add_cmd(NM_CMD_DRAW_INDEXED_PRIMITIVES_INDIRECT, 0u, 0u, 0x50000000ULL, 0x50010000ULL,
                   static_cast<uint64_t>(NM_PRIM_TRIANGLE_LIST),
                   3ULL | (100ULL << 32u), 4ULL);
        bb.add_cmd(NM_CMD_END_PASS, 0u, 0u);
        auto bytes = bb.finalize();
        NmPm4SegmentedResult res{};
        const NmEmitStatus rc = nm_pm4_a830_emit_batch_inprocess(bytes.data(), bytes.size(), 0u, nullptr, &res);
        check("draw_count=100 indexed indirect emits", rc, NM_EMIT_OK);
        nm_pm4_a830_result_free(&res);
    }
    if (failures == 0) {
        std::printf("[PASS] maps_mt_b6_indirect_sync: WAIT_FOR_ME ordering + alignment + draw_count budget\n");
    }
    return failures;
}

/* MT-B5: dynamic clip state must not leak across GMEM multi-tile replays. The batch binds a
 * PSO, draws (default GRAS_CL_CNTL = Z_CLAMP|ZERO_GB|VP_CLIP_IGNORE = 0xE0), sets
 * DEPTH_CLIP_NEG1_TO_1 via SET_DEPTH_BIAS, then draws again (bit6 clear -> 0xA0). Tiles
 * 1..N-1 must re-derive state from the command stream, never inherit Tile (0,0)'s tail. */
static int run_case_maps_mt_b5_multitile_clip_isolation() {
    int failures = 0;
    auto check = [&](const char *what, long long got, long long want) {
        if (got != want) {
            std::fprintf(stderr, "[FAIL] maps_mt_b5_multitile_clip_isolation: %s = %lld (want %lld)%s\n", what, got, want,
                     nm_pm4_a830_last_error_detail() ? nm_pm4_a830_last_error_detail() : "");
            ++failures;
        }
    };
    BatchBuilder bb;
    const uint32_t stride = 3200u * 4u;
    const uint64_t size = static_cast<uint64_t>(stride) * 2136u;
    bb.add_resource(0x10000000ULL, size, NM_FMT_BGRA8_UNORM, 3200u, 2136u, stride);
    NmRenderPassBeginPayload rp{};
    rp.color_count = 1u;
    rp.render_width = 3200u;
    rp.render_height = 2136u;
    rp.sample_count = 1u;
    rp.render_mode = NM_RENDER_MODE_GMEM;
    rp.colors[0].va = 0x10000000ULL;
    rp.colors[0].size_bytes = size;
    rp.colors[0].width = 3200u;
    rp.colors[0].height = 2136u;
    rp.colors[0].stride_bytes = stride;
    rp.colors[0].pixel_format = NM_FMT_BGRA8_UNORM;
    rp.colors[0].layout = NM_LAYOUT_LINEAR;
    rp.colors[0].load_action = NM_LOAD_ACTION_CLEAR;
    rp.colors[0].store_action = NM_STORE_ACTION_STORE;
    rp.colors[0].sample_count = 1u;
    const uint32_t rp_off = append_payload(bb.payload, rp);
    bb.add_cmd(NM_CMD_BEGIN_PASS, rp_off, static_cast<uint32_t>(sizeof(rp)));
    NmRenderPipelinePayload pl{};
    pl.vs_va = 0x100000ULL;
    pl.fs_va = 0x200000ULL;
    pl.vs_instrlen = 1u;
    pl.fs_instrlen = 1u;
    pl.vs_full_regs = 16u;
    pl.fs_full_regs = 16u;
    pl.vs_out_count = 1u;
    pl.color_write_mask = 0xFu;
    pl.mrt0_format = NM_FMT_BGRA8_UNORM;
    pl.ps_output_regid = 0u;
    pl.sample_count = 1u;
    const uint32_t pl_off = append_payload(bb.payload, pl);
    bb.add_cmd(NM_CMD_BIND_RENDER_PIPELINE, pl_off, static_cast<uint32_t>(sizeof(pl)));

    bb.add_cmd(NM_CMD_DRAW_PRIMITIVES, 0u, 0u, NM_PRIM_TRIANGLE_LIST, (uint64_t)3ULL << 32u, 1ULL);
    bb.add_cmd(NM_CMD_SET_DEPTH_BIAS, 0u, 0u, 0u, 0u,
               NM_DEPTH_BIAS_FLAG_APPLY_CLIP_MODE | NM_DEPTH_BIAS_FLAG_DEPTH_CLIP_NEG1_TO_1);
    bb.add_cmd(NM_CMD_DRAW_PRIMITIVES, 0u, 0u, NM_PRIM_TRIANGLE_LIST, (uint64_t)3ULL << 32u, 1ULL);
    bb.add_cmd(NM_CMD_END_PASS, 0u, 0u);

    auto bytes = bb.finalize();
    nm_pm4_a830_reset_pass_emit_stats();
    NmPm4SegmentedResult res{};
    const NmEmitStatus rc = nm_pm4_a830_emit_batch_inprocess(bytes.data(), bytes.size(), 0u, nullptr, &res);
    NmPm4PassEmitStats stats{};
    nm_pm4_a830_get_pass_emit_stats(&stats);
    check("rc", rc, NM_EMIT_OK);
    check("multi-tile GMEM planned", stats.gmem_emitted >= 1ULL ? 1 : 0, 1);
    const uint32_t want_default = (1u << 5) | (1u << 6) | (1u << 7);   /* 0xE0 */
    const uint32_t want_neg1 = (1u << 5) | (1u << 7);                  /* 0xA0 */
    long first_cl = -1, first_neg = -1;
    int cnt_default = 0, cnt_neg1 = 0, polluted = 0;
    for (uint32_t i = 0; i < res.word_count; ++i) {
        const uint32_t hdr = res.words[i];
        if (((hdr >> 28u) & 0xFu) != 4u || (hdr & 0x7Fu) != 1u) continue;
        if (((hdr >> 8u) & 0x3FFFFu) != NMV2_REG_A8XX_GRAS_CL_CNTL) continue;
        const uint32_t v = res.words[i + 1];
        if (v == want_default) { ++cnt_default; if (first_cl < 0) first_cl = static_cast<long>(i); }
        else if (v == want_neg1) { ++cnt_neg1; if (first_neg < 0) first_neg = static_cast<long>(i); }
        else ++polluted;
    }
    check("no polluted CL_CNTL values", polluted, 0);
    /* Each tile replay contributes exactly one pre-bias (0xE0) and one post-bias (0xA0)
     * draw — a cross-tile dyn-clip leak would make the 0xA0 count run ahead. */
    check("per-tile draw pairs balanced (no cross-tile leak)", cnt_default, cnt_neg1);
    check("at least one balanced pair emitted", cnt_default >= 1 ? 1 : 0, 1);
    check("default precedes NEG1_TO_1", (first_cl >= 0 && first_neg >= 0 && first_cl < first_neg) ? 1 : 0, 1);
    if (failures == 0) {
        std::printf("[PASS] maps_mt_b5_multitile_clip_isolation: per-tile dyn-clip reset (0xE0 then 0xA0)\n");
    }
    nm_pm4_a830_result_free(&res);
    return failures;
}

/* MT-B3: mixed LOAD_CLEAR + LOAD_LOAD attachments. A SYSMEM 4x pass whose color[0] clears
 * but color[1] merely loads-and-stores must pre-clear WITHOUT touching color[1]: the old
 * `cdesc = *desc` copy kept color[1]'s STORE (and any resolve target), so the pre-clear
 * wrote uninitialized GMEM garbage into it. Observable: the GMEM store-back
 * (RB_RESOLVE_SYSTEM_BUFFER_INFO, word[1] = surface VA lo) must cover color[0] only. */
static int run_case_maps_mt_b3_mixed_attachments() {
    int failures = 0;
    auto check = [&](const char *what, long long got, long long want) {
        if (got != want) {
            std::fprintf(stderr, "[FAIL] maps_mt_b3_mixed_attachments: %s = %lld (want %lld)%s\n", what, got, want,
                     nm_pm4_a830_last_error_detail() ? nm_pm4_a830_last_error_detail() : "");
            ++failures;
        }
    };
    BatchBuilder bb;
    const uint32_t stride = 32u * 4u * 4u;   /* MSAA-linear row footprint */
    const uint64_t size = static_cast<uint64_t>(stride) * 32u;
    bb.add_resource(0x10000000ULL, size, NM_FMT_BGRA8_UNORM, 32u, 32u, stride);
    bb.add_resource(0x11000000ULL, size, NM_FMT_BGRA8_UNORM, 32u, 32u, stride);

    NmRenderPassBeginPayload rp{};
    rp.color_count = 2u;
    rp.render_width = 32u;
    rp.render_height = 32u;
    rp.sample_count = 4u;
    rp.render_mode = NM_RENDER_MODE_SYSMEM;
    rp.colors[0].va = 0x10000000ULL;
    rp.colors[0].size_bytes = size;
    rp.colors[0].width = 32u;
    rp.colors[0].height = 32u;
    rp.colors[0].stride_bytes = stride;
    rp.colors[0].pixel_format = NM_FMT_BGRA8_UNORM;
    rp.colors[0].layout = NM_LAYOUT_LINEAR;
    rp.colors[0].load_action = NM_LOAD_ACTION_CLEAR;
    rp.colors[0].store_action = NM_STORE_ACTION_STORE;
    rp.colors[0].sample_count = 4u;
    rp.colors[1].va = 0x11000000ULL;
    rp.colors[1].size_bytes = size;
    rp.colors[1].width = 32u;
    rp.colors[1].height = 32u;
    rp.colors[1].stride_bytes = stride;
    rp.colors[1].pixel_format = NM_FMT_BGRA8_UNORM;
    rp.colors[1].layout = NM_LAYOUT_LINEAR;
    rp.colors[1].load_action = NM_LOAD_ACTION_LOAD;
    rp.colors[1].store_action = NM_STORE_ACTION_STORE;
    rp.colors[1].sample_count = 4u;
    const uint32_t rp_off = append_payload(bb.payload, rp);
    bb.add_cmd(NM_CMD_BEGIN_PASS, rp_off, static_cast<uint32_t>(sizeof(rp)));

    NmRenderPipelinePayload pl{};
    pl.vs_va = 0x100000ULL;
    pl.fs_va = 0x200000ULL;
    pl.vs_instrlen = 1u;
    pl.fs_instrlen = 1u;
    pl.vs_full_regs = 16u;
    pl.fs_full_regs = 16u;
    pl.vs_out_count = 1u;
    pl.color_write_mask = 0x3u;
    pl.mrt0_format = NM_FMT_BGRA8_UNORM;
    pl.ps_output_regid = 0u;
    pl.sample_count = 4u;
    const uint32_t pl_off = append_payload(bb.payload, pl);
    bb.add_cmd(NM_CMD_BIND_RENDER_PIPELINE, pl_off, static_cast<uint32_t>(sizeof(pl)));

    bb.add_cmd(NM_CMD_DRAW_PRIMITIVES, 0u, 0u, NM_PRIM_TRIANGLE_LIST, (uint64_t)3ULL << 32u, 1ULL);
    bb.add_cmd(NM_CMD_END_PASS, 0u, 0u);

    auto bytes = bb.finalize();
    NmPm4SegmentedResult res{};
    const NmEmitStatus rc = nm_pm4_a830_emit_batch_inprocess(bytes.data(), bytes.size(), 0u, nullptr, &res);
    check("rc", rc, NM_EMIT_OK);
    bool saw_cleared = false;
    bool saw_untouched_clobbered = false;
    for (uint32_t i = 0; i < res.word_count; ++i) {
        const uint32_t hdr = res.words[i];
        if (((hdr >> 28u) & 0xFu) != 4u || (hdr & 0x7Fu) != 5u) continue;
        if (((hdr >> 8u) & 0x3FFFFu) != NMV2_REG_A6XX_RB_RESOLVE_SYSTEM_BUFFER_INFO) continue;
        const uint32_t va_lo = res.words[i + 2];   /* header + info word + va_lo */
        if (va_lo == 0x10000000u) saw_cleared = true;
        if (va_lo == 0x11000000u) saw_untouched_clobbered = true;
    }
    check("cleared color[0] stored back", saw_cleared ? 1 : 0, 1);
    check("loaded color[1] untouched by the pre-clear", saw_untouched_clobbered ? 1 : 0, 0);
    if (failures == 0) {
        std::printf("[PASS] maps_mt_b3_mixed_attachments: pre-clear sanitizes non-CLEAR attachments\n");
    }
    nm_pm4_a830_result_free(&res);
    return failures;
}

/* MT-B1/MT-B2: resolve-blit hardening. (a) Pre-sync must EV_CACHE_CLEAN *before*
 * EV_CACHE_INVALIDATE7 (UCHE iron law — no dirty-line discard) and post-sync must be the
 * full writeback (CCU clean + UCHE clean + WMW + WFI) so the IOSurface is DRAM/SLC-coherent
 * even under the default defer_end early return. (b) BGR10A2 (macOS EDR) sources map the
 * RB-only 0x37 _DEST format to the TPL1-readable 0x36. (c) The rect must fit both surfaces. */
static int run_case_maps_mt_b1b2_resolve_hardening() {
    int failures = 0;
    auto check = [&](const char *what, long long got, long long want) {
        if (got != want) {
            std::fprintf(stderr, "[FAIL] maps_mt_b1b2_resolve_hardening: %s = %lld (want %lld)%s\n", what, got, want,
                     nm_pm4_a830_last_error_detail() ? nm_pm4_a830_last_error_detail() : "");
            ++failures;
        }
    };
    auto build_resolve_batch = [&](uint16_t fmt, uint32_t rw, uint32_t rh,
                                   uint32_t sw, uint32_t sh) -> std::vector<uint8_t> {
        BatchBuilder bb;
        const uint32_t stride = 64u * 4u;
        const uint64_t size = static_cast<uint64_t>(stride) * 64u;
        bb.add_resource(0x10000000ULL, size, fmt, sw, sh, stride);
        bb.add_resource(0x40000000ULL, size, fmt, sw, sh, stride);
        NmRenderPassBeginPayload rp{};
        rp.color_count = 1u;
        rp.render_width = rw;
        rp.render_height = rh;
        rp.sample_count = 4u;
        rp.render_mode = NM_RENDER_MODE_SYSMEM;
        rp.colors[0].va = 0x10000000ULL;
        rp.colors[0].size_bytes = size;
        rp.colors[0].width = sw;
        rp.colors[0].height = sh;
        rp.colors[0].stride_bytes = stride;
        rp.colors[0].pixel_format = fmt;
        rp.colors[0].layout = NM_LAYOUT_LINEAR;
        rp.colors[0].load_action = NM_LOAD_ACTION_LOAD;
        rp.colors[0].store_action = NM_STORE_ACTION_MULTISAMPLE_RESOLVE;
        rp.colors[0].sample_count = 4u;
        rp.colors[0].flags = NM_ATT_FLAG_HAS_RESOLVE_TARGET;
        const uint32_t rp_off = append_payload(bb.payload, rp);
        NmRenderPassAttachmentDesc rdesc{};
        rdesc.va = 0x40000000ULL;
        rdesc.size_bytes = size;
        rdesc.width = sw;
        rdesc.height = sh;
        rdesc.stride_bytes = stride;
        rdesc.pixel_format = fmt;
        rdesc.layout = NM_LAYOUT_LINEAR;
        rdesc.sample_count = 1u;
        const uint32_t rv_off = append_payload(bb.payload, rdesc);
        check("resolve desc follows rp", rv_off, rp_off + sizeof(NmRenderPassBeginPayload));
        bb.add_cmd(NM_CMD_BEGIN_PASS, rp_off, static_cast<uint32_t>(sizeof(rp) + sizeof(rdesc)));
        NmRenderPipelinePayload pl{};
        pl.vs_va = 0x100000ULL;
        pl.fs_va = 0x200000ULL;
        pl.vs_instrlen = 1u;
        pl.fs_instrlen = 1u;
        pl.vs_full_regs = 16u;
        pl.fs_full_regs = 16u;
        pl.vs_out_count = 1u;
        pl.color_write_mask = 0xFu;
        pl.mrt0_format = fmt;
        pl.ps_output_regid = 0u;
        pl.sample_count = 4u;
        const uint32_t pl_off = append_payload(bb.payload, pl);
        bb.add_cmd(NM_CMD_BIND_RENDER_PIPELINE, pl_off, static_cast<uint32_t>(sizeof(pl)));
        bb.add_cmd(NM_CMD_DRAW_PRIMITIVES, 0u, 0u, NM_PRIM_TRIANGLE_LIST, (uint64_t)3ULL << 32u, 1ULL);
        bb.add_cmd(NM_CMD_END_PASS, 0u, 0u);
        return bb.finalize();
    };

    /* (a) sync ordering on the plain BGRA8 4x resolve. */
    {
        auto bytes = build_resolve_batch(NM_FMT_BGRA8_UNORM, 64u, 64u, 64u, 64u);
        NmPm4SegmentedResult res{};
        const NmEmitStatus rc = nm_pm4_a830_emit_batch_inprocess(bytes.data(), bytes.size(), 0u, nullptr, &res);
        check("sync-order rc", rc, NM_EMIT_OK);
        const long i_clean = find_event7_first(res.words, res.word_count, NMV2_EV_CACHE_CLEAN);
        const long i_inv = find_event7_first(res.words, res.word_count, NMV2_EV_CACHE_INVALIDATE7);
        const long i_resclean = find_event7_first(res.words, res.word_count, NMV2_EV_CCU_RESOLVE_CLEAN);
        check("pre-sync: CACHE_CLEAN before CACHE_INVALIDATE7",
              (i_clean >= 0 && i_inv >= 0 && i_clean < i_inv) ? 1 : 0, 1);
        check("pre-sync: RESOLVE_CLEAN after the invalidate",
              (i_inv >= 0 && i_resclean > i_inv) ? 1 : 0, 1);
        const long i_blit = find_type7_first(res.words, res.word_count, NMV2_CP_BLIT);
        const long i_uclean = (i_blit >= 0)
                                  ? find_event7_first(res.words, res.word_count, NMV2_EV_CCU_CLEAN_COLOR, i_blit + 1)
                                  : -1;
        const long i_cclean = (i_blit >= 0)
                                  ? find_event7_first(res.words, res.word_count, NMV2_EV_CACHE_CLEAN, i_blit + 1)
                                  : -1;
        const long i_wmw = (i_blit >= 0)
                               ? find_type7_from(res.words, res.word_count, NMV2_CP_WAIT_MEM_WRITES, i_blit + 1)
                               : -1;
        const long i_wfi = (i_wmw >= 0)
                               ? find_type7_from(res.words, res.word_count, NMV2_CP_WAIT_FOR_IDLE, i_wmw + 1)
                               : -1;
        check("post-sync: CCU clean after the blit", (i_uclean >= 0) ? 1 : 0, 1);
        check("post-sync: UCHE clean after CCU clean", (i_cclean > i_uclean) ? 1 : 0, 1);
        check("post-sync: WMW after UCHE clean", (i_wmw > i_cclean) ? 1 : 0, 1);
        check("post-sync: WFI after WMW", (i_wfi > i_wmw) ? 1 : 0, 1);
        nm_pm4_a830_result_free(&res);
    }
    /* (b) BGR10A2 EDR: TPL1 source must carry 0x36, never the RB-only 0x37. */
    {
        auto bytes = build_resolve_batch(NM_FMT_BGR10A2_UNORM, 64u, 64u, 64u, 64u);
        NmPm4SegmentedResult res{};
        const NmEmitStatus rc = nm_pm4_a830_emit_batch_inprocess(bytes.data(), bytes.size(), 0u, nullptr, &res);
        check("bgr10a2 rc", rc, NM_EMIT_OK);
        uint32_t regs[5] = {0u, 0u, 0u, 0u, 0u};
        const int si = find_type4_pkt(res.words, res.word_count, NMV2_REG_A7XX_TPL1_A2D_SRC_TEXTURE_INFO, 5u, regs);
        check("src tex info present", si >= 0 ? 1 : 0, 1);
        if (si >= 0) {
            check("src fmt = 0x36 UNORM (not 0x37 _DEST)", regs[0] & 0xFFu,
                  (uint32_t)NMV2_FMT6_10_10_10_2_UNORM);
        }
        nm_pm4_a830_result_free(&res);
    }
    /* (c) bounds: render rect larger than the surfaces is refused, 0-byte residual. */
    {
        auto bytes = build_resolve_batch(NM_FMT_BGRA8_UNORM, 65u, 64u, 64u, 64u);
        NmPm4SegmentedResult res{};
        const NmEmitStatus rc = nm_pm4_a830_emit_batch_inprocess(bytes.data(), bytes.size(), 0u, nullptr, &res);
        check("oversize rect refused", rc != NM_EMIT_OK ? 1 : 0, 1);
        nm_pm4_a830_result_free(&res);
    }
    if (failures == 0) {
        std::printf("[PASS] maps_mt_b1b2_resolve_hardening: UCHE clean-before-invalidate + 0x36 mapping + bounds\n");
    }
    return failures;
}

/* MAPS-B3: SYSMEM MSAA clear coverage. A 1x A2D clear of a 4x surface left 3/4 stale samples
 * (live forensics: depth 0.0f instead of 1.0f, stencil 0x00 instead of 0x80). The encoder now
 * pre-clears through GMEM (empty-body LOAD_CLEAR → STORE chunk loop, full sample coverage via
 * the hardware CCU resolve): 64x64 4x fits one bin; large widths are chunked into more bins. */
static int run_case_maps_b3_sysmem_msaa_clear() {
    int failures = 0;
    auto check = [&](const char *what, long long got, long long want) {
        if (got != want) {
            std::fprintf(stderr, "[FAIL] maps_b3_sysmem_msaa_clear: %s = %lld (want %lld)%s\n", what, got, want,
                     nm_pm4_a830_last_error_detail() ? nm_pm4_a830_last_error_detail() : "");
            ++failures;
        }
    };
    auto run_clear_case_msaa_stride = [&](uint32_t w, uint32_t h, uint32_t stride, uint64_t base) -> NmEmitStatus {
        BatchBuilder bb;
        const uint64_t size = static_cast<uint64_t>(stride) * h;
        bb.add_resource(base, size, NM_FMT_BGRA8_UNORM, w, h, stride);
        NmRenderPassBeginPayload rp{};
        rp.color_count = 1u;
        rp.render_width = w;
        rp.render_height = h;
        rp.sample_count = 4u;
        rp.render_mode = NM_RENDER_MODE_SYSMEM;
        rp.colors[0].va = base;
        rp.colors[0].size_bytes = size;
        rp.colors[0].width = w;
        rp.colors[0].height = h;
        rp.colors[0].stride_bytes = stride;
        rp.colors[0].pixel_format = NM_FMT_BGRA8_UNORM;
        rp.colors[0].layout = NM_LAYOUT_LINEAR;
        rp.colors[0].load_action = NM_LOAD_ACTION_CLEAR;
        rp.colors[0].store_action = NM_STORE_ACTION_DONT_CARE;
        rp.colors[0].sample_count = 4u;
        const uint32_t rp_off = append_payload(bb.payload, rp);
        bb.add_cmd(NM_CMD_BEGIN_PASS, rp_off, static_cast<uint32_t>(sizeof(rp)));
        bb.add_cmd(NM_CMD_END_PASS, 0u, 0u);
        auto bytes = bb.finalize();
        NmPm4SegmentedResult res{};
        const NmEmitStatus rc = nm_pm4_a830_emit_batch_inprocess(bytes.data(), bytes.size(), 0u, nullptr, &res);
        nm_pm4_a830_result_free(&res);
        return rc;
    };
    auto run_clear_case = [&](uint32_t w, uint32_t h, uint32_t stride, uint64_t base) -> NmEmitStatus {
        BatchBuilder bb;
        const uint64_t size = static_cast<uint64_t>(stride) * h;
        bb.add_resource(base, size, NM_FMT_BGRA8_UNORM, w, h, stride);
        NmRenderPassBeginPayload rp{};
        rp.color_count = 1u;
        rp.render_width = w;
        rp.render_height = h;
        rp.sample_count = 4u;
        rp.render_mode = NM_RENDER_MODE_SYSMEM;
        rp.colors[0].va = base;
        rp.colors[0].size_bytes = size;
        rp.colors[0].width = w;
        rp.colors[0].height = h;
        rp.colors[0].stride_bytes = stride;
        rp.colors[0].pixel_format = NM_FMT_BGRA8_UNORM;
        rp.colors[0].layout = NM_LAYOUT_LINEAR;
        rp.colors[0].load_action = NM_LOAD_ACTION_CLEAR;
        rp.colors[0].store_action = NM_STORE_ACTION_DONT_CARE;
        rp.colors[0].sample_count = 4u;
        const uint32_t rp_off = append_payload(bb.payload, rp);
        bb.add_cmd(NM_CMD_BEGIN_PASS, rp_off, static_cast<uint32_t>(sizeof(rp)));
        bb.add_cmd(NM_CMD_END_PASS, 0u, 0u);
        auto bytes = bb.finalize();
        NmPm4SegmentedResult res{};
        const NmEmitStatus rc = nm_pm4_a830_emit_batch_inprocess(bytes.data(), bytes.size(), 0u, nullptr, &res);
        nm_pm4_a830_result_free(&res);
        return rc;
    };
    check("64x64 4x CLEAR emits (GMEM pre-clear)", run_clear_case(64u, 64u, 64u * 4u, 0x10000000ULL), NM_EMIT_OK);
    /* MT-B4: the 8192-wide 4x pre-clear needs 256 + 86*224 = 19,488 dwords — over one IB1
     * segment — so the capacity guard refuses with 0 bytes emitted and the linear
     * width×samples fallback refuses too (32768 > 16384): an explicit error, never a
     * silent half-clear or an overflowed segment. */
    check("8192-wide 4x CLEAR refused (capacity + width limit)",
          run_clear_case(8192u, 8u, 8192u * 4u, 0x50000000ULL) != NM_EMIT_OK ? 1 : 0, 1);
    /* A mid-size linear 4x clear still emits: GMEM chunking when it fits, otherwise the
     * sanctioned linear width×samples A2D fallback (1600*4 = 6400 ≤ 16384). The resource
     * carries the MSAA-linear row footprint (width*spp*cpp, 64-aligned) as its stride. */
    check("1600x64 4x CLEAR emits (GMEM or linear fallback)",
          run_clear_case_msaa_stride(1600u, 64u, 1600u * 4u * 4u, 0x60000000ULL), NM_EMIT_OK);
    if (failures == 0) {
        std::printf("[PASS] maps_b3_sysmem_msaa_clear: GMEM pre-clear + capacity refusal + linear fallback\n");
    }
    return failures;
}

/* MAPS-B1: full front/back stencil word unpack. The live bug: zero-initialized faces
 * (FUNC_NEVER / zero masks / mirrored refs) killed every fragment of every stencil-bound
 * 3D pass (1,685/1,685 draws in the live forensics). Word layout per NativeAdrenoMetalV2.mm
 * nm_v2_pack_stencil_word ([2:0]=cmp, [6:4]=fail, [10:8]=zpass, [14:12]=zfail, [16]=valid);
 * CNTL packing per nmv2_a8xx_rb_stencil_cntl (func<<8, fail<<11, zpass<<14, zfail<<17,
 * func_b<<20, ...); REF/MASK per nmv2_a8xx_rb_stencil_ref/_mask (front | back<<8). */
static int run_case_maps_b1_stencil_unpack() {
    int failures = 0;
    auto check = [&](const char *what, long long got, long long want) {
        if (got != want) {
            std::fprintf(stderr, "[FAIL] maps_b1_stencil_unpack: %s = %lld (want %lld)%s\n", what, got, want,
                     nm_pm4_a830_last_error_detail() ? nm_pm4_a830_last_error_detail() : "");
            ++failures;
        }
    };
    BatchBuilder bb;
    const uint32_t stride = 64u * 4u;
    const uint64_t size = static_cast<uint64_t>(stride) * 64u;
    bb.add_resource(0x10000000ULL, size, NM_FMT_BGRA8_UNORM, 64u, 64u, stride);
    bb.add_resource(0x20000000ULL, size, NM_FMT_DEPTH32_FLOAT_STENCIL8, 64u, 64u, stride);

    NmRenderPassBeginPayload rp{};
    rp.color_count = 1u;
    rp.has_depth_stencil = 1u;
    rp.render_width = 64u;
    rp.render_height = 64u;
    rp.sample_count = 1u;
    rp.render_mode = NM_RENDER_MODE_SYSMEM;
    rp.colors[0].va = 0x10000000ULL;
    rp.colors[0].size_bytes = size;
    rp.colors[0].width = 64u;
    rp.colors[0].height = 64u;
    rp.colors[0].stride_bytes = stride;
    rp.colors[0].pixel_format = NM_FMT_BGRA8_UNORM;
    rp.colors[0].layout = NM_LAYOUT_LINEAR;
    rp.colors[0].load_action = NM_LOAD_ACTION_LOAD;
    rp.colors[0].store_action = NM_STORE_ACTION_STORE;
    rp.colors[0].sample_count = 1u;
    rp.depth_stencil.va = 0x20000000ULL;
    rp.depth_stencil.size_bytes = size;
    rp.depth_stencil.width = 64u;
    rp.depth_stencil.height = 64u;
    rp.depth_stencil.stride_bytes = stride;
    rp.depth_stencil.pixel_format = NM_FMT_DEPTH32_FLOAT_STENCIL8;
    rp.depth_stencil.layout = NM_LAYOUT_LINEAR;
    rp.depth_stencil.load_action = NM_LOAD_ACTION_LOAD;
    rp.depth_stencil.store_action = NM_STORE_ACTION_STORE;
    rp.depth_stencil.sample_count = 1u;
    /* Combined D32S8 attachment + the separate-stencil-plane view (the cabi's supported path
     * for stencil-bound passes; the plane shares the same BO). */
    rp.depth_stencil.flags = NM_ATT_FLAG_HAS_SEPARATE_STENCIL;
    const uint32_t rp_off = append_payload(bb.payload, rp);
    NmRenderPassAttachmentDesc sdesc{};
    sdesc.va = 0x20000000ULL;
    sdesc.size_bytes = size;
    sdesc.width = 64u;
    sdesc.height = 64u;
    sdesc.stride_bytes = 64u;
    sdesc.pixel_format = NM_FMT_STENCIL8;
    sdesc.layout = NM_LAYOUT_LINEAR;
    sdesc.load_action = NM_LOAD_ACTION_LOAD;
    sdesc.store_action = NM_STORE_ACTION_DONT_CARE;
    sdesc.sample_count = 1u;
    const uint32_t sd_off = append_payload(bb.payload, sdesc);
    check("stencil desc directly follows rp payload", sd_off, rp_off + sizeof(NmRenderPassBeginPayload));
    bb.add_cmd(NM_CMD_BEGIN_PASS, rp_off,
               static_cast<uint32_t>(sizeof(rp) + sizeof(sdesc)));

    NmDepthStencilPayload ds{};
    ds.depth_test_enable = 1u;
    ds.depth_write_enable = 1u;
    ds.depth_compare_func = NM_COMPARE_LESS;
    ds.stencil_enable = 1u;
    ds.stencil_front_word = (1u << 16u) | 7u;                 /* valid | ALWAYS */
    ds.stencil_back_word = (1u << 16u) | (3u << 8u) | 5u;     /* valid | zpass=3 | cmp=5 */
    ds.stencil_read_write_mask = 0xA355AAFFu;                 /* fR=FF bR=AA fW=55 bW=A3 */
    ds.stencil_ref = 0x2143u;                                 /* front=0x43 back=0x21 */
    const uint32_t ds_off = append_payload(bb.payload, ds);
    bb.add_cmd(NM_CMD_SET_DEPTH_STENCIL_STATE, ds_off, static_cast<uint32_t>(sizeof(ds)));

    NmRenderPipelinePayload pl{};
    pl.vs_va = 0x100000ULL;
    pl.fs_va = 0x200000ULL;
    pl.vs_instrlen = 1u;
    pl.fs_instrlen = 1u;
    pl.vs_full_regs = 16u;
    pl.fs_full_regs = 16u;
    pl.vs_out_count = 1u;
    pl.color_write_mask = 0xFu;
    pl.mrt0_format = NM_FMT_BGRA8_UNORM;
    pl.ps_output_regid = 0u;
    pl.sample_count = 1u;
    const uint32_t pl_off = append_payload(bb.payload, pl);
    bb.add_cmd(NM_CMD_BIND_RENDER_PIPELINE, pl_off, static_cast<uint32_t>(sizeof(pl)));

    bb.add_cmd(NM_CMD_DRAW_PRIMITIVES, 0u, 0u, NM_PRIM_TRIANGLE_LIST, (uint64_t)3ULL << 32u, 1ULL);
    bb.add_cmd(NM_CMD_END_PASS, 0u, 0u);

    auto bytes = bb.finalize();
    NmPm4SegmentedResult res{};
    const NmEmitStatus rc = nm_pm4_a830_emit_batch_inprocess(bytes.data(), bytes.size(), 0u, nullptr, &res);
    check("rc", rc, NM_EMIT_OK);
    uint32_t regs[3] = {0u, 0u, 0u};
    const int ci = find_type4_pkt(res.words, res.word_count, NMV2_REG_A6XX_RB_STENCIL_CNTL, 1u, regs);
    check("RB_STENCIL_CNTL present", ci >= 0 ? 1 : 0, 1);
    if (ci >= 0) {
        const uint32_t w = regs[0];
        check("stencil enable front", w & 0x1u, 1);
        check("stencil enable back", (w >> 1u) & 0x1u, 1);
        check("front func (was NEVER)", (w >> 8u) & 0x7u, 7);   /* ALWAYS from the packed word */
        check("back func", (w >> 20u) & 0x7u, 5);
        check("back zpass", (w >> 26u) & 0x7u, 3);
    }
    const int ri = find_type4_pkt(res.words, res.word_count, NMV2_REG_A6XX_RB_STENCIL_REF_CNTL, 3u, regs);
    check("RB_STENCIL_REF_CNTL present", ri >= 0 ? 1 : 0, 1);
    if (ri >= 0) {
        check("ref front|back<<8", regs[0], 0x2143u);
        check("read mask front|back", regs[1], 0xAAFFu);
        check("write mask front|back", regs[2], 0xA355u);
    }
    if (failures == 0) {
        std::printf("[PASS] maps_b1_stencil_unpack: front/back words + shifted refs/masks encoded\n");
    }
    nm_pm4_a830_result_free(&res);
    return failures;
}

static int run_case_src1_dual_src_blend() {
    int failures = 0;
    auto check = [&](const char *what, long long got, long long want) {
        if (got != want) {
            std::fprintf(stderr, "[FAIL] src1_dual_src_blend: %s = %lld (want %lld)%s\n", what, got, want,
                     nm_pm4_a830_last_error_detail() ? nm_pm4_a830_last_error_detail() : "");
            ++failures;
        }
    };
    BatchBuilder bb;
    const uint32_t stride = 3200u * 4u;
    const uint64_t size = static_cast<uint64_t>(stride) * 2136u;
    bb.add_resource(0x10000000ULL, size, NM_FMT_BGRA8_UNORM, 3200u, 2136u, stride);

    NmRenderPassBeginPayload rp{};
    rp.color_count = 1u;
    rp.render_width = 3200u;
    rp.render_height = 2136u;
    rp.sample_count = 1u;
    rp.render_mode = NM_RENDER_MODE_SYSMEM;
    rp.colors[0].va = 0x10000000ULL;
    rp.colors[0].size_bytes = size;
    rp.colors[0].width = 3200u;
    rp.colors[0].height = 2136u;
    rp.colors[0].stride_bytes = stride;
    rp.colors[0].pixel_format = NM_FMT_BGRA8_UNORM;
    rp.colors[0].layout = NM_LAYOUT_LINEAR;
    rp.colors[0].load_action = NM_LOAD_ACTION_LOAD;
    rp.colors[0].store_action = NM_STORE_ACTION_STORE;
    rp.colors[0].sample_count = 1u;
    const uint32_t rp_off = append_payload(bb.payload, rp);
    bb.add_cmd(NM_CMD_BEGIN_PASS, rp_off, static_cast<uint32_t>(sizeof(rp)));

    NmRenderPipelinePayload pl{};
    pl.vs_va = 0x100000ULL;
    pl.fs_va = 0x200000ULL;
    pl.vs_instrlen = 1u;
    pl.fs_instrlen = 1u;
    pl.vs_full_regs = 16u;
    pl.fs_full_regs = 16u;
    pl.vs_out_count = 1u;
    pl.color_write_mask = 0xFu;
    pl.blend_enable = 1u;
    pl.src_rgb_factor = NM_BLEND_SRC1_COLOR;
    pl.dst_rgb_factor = NM_BLEND_ONE_MINUS_SRC1_COLOR;
    pl.rgb_blend_op = NM_BLEND_OP_ADD;
    pl.src_alpha_factor = NM_BLEND_ONE;
    pl.dst_alpha_factor = NM_BLEND_ZERO;
    pl.alpha_blend_op = NM_BLEND_OP_ADD;
    pl.mrt0_format = NM_FMT_BGRA8_UNORM;
    pl.ps_output_regid = 0u;
    pl.sample_count = 1u;
    const uint32_t pl_off = append_payload(bb.payload, pl);
    bb.add_cmd(NM_CMD_BIND_RENDER_PIPELINE, pl_off, static_cast<uint32_t>(sizeof(pl)));

    bb.add_cmd(NM_CMD_DRAW_PRIMITIVES, 0u, 0u, NM_PRIM_TRIANGLE_LIST, (uint64_t)3ULL << 32u, 1ULL);
    bb.add_cmd(NM_CMD_END_PASS, 0u, 0u);

    auto bytes = bb.finalize();
    nm_pm4_a830_reset_pass_emit_stats();
    NmPm4SegmentedResult res{};
    const NmEmitStatus rc = nm_pm4_a830_emit_batch_inprocess(bytes.data(), bytes.size(), 0u, nullptr, &res);
    NmPm4PassEmitStats stats{};
    nm_pm4_a830_get_pass_emit_stats(&stats);
    check("rc", rc, NM_EMIT_OK);
    check("sysmem_emitted>=1", stats.sysmem_emitted >= 1ULL ? 1 : 0, 1);
    check("gmem_emitted==0", stats.gmem_emitted, 0);
    /* fix16 R2 B1-NB2: decode the stream — RB_MRT_BLEND_CONTROL(0) must carry
     * rgb_src = SRC1_COLOR (20) / rgb_dst = ONE_MINUS_SRC1_COLOR (21), and
     * RB_BLEND_CNTL must have dual_color_in_enable (bit 9) set. */
    const long bl = find_type4(res.words, res.word_count, NMV2_REG_A6XX_RB_MRT_CONTROL(0), 2);
    check("RB_MRT_BLEND_CONTROL(0) emitted", bl >= 0 ? 1 : 0, 1);
    if (bl >= 0) {
        const uint32_t v = res.words[bl + 2];   /* values[1] of the paired MRT packet */
        check("rgb_src == NMV2_FACTOR_SRC1_COLOR (20)", v & 0x1Fu, 20);
        check("rgb_dst == NMV2_FACTOR_ONE_MINUS_SRC1_COLOR (21)", (v >> 8) & 0x1Fu, 21);
    }
    const long cntl = find_type4(res.words, res.word_count, NMV2_REG_A6XX_RB_BLEND_CNTL, 1);
    check("RB_BLEND_CNTL emitted", cntl >= 0 ? 1 : 0, 1);
    if (cntl >= 0) {
        check("RB_BLEND_CNTL bit 9 (dual_color_in_enable)", (res.words[cntl + 1] >> 9) & 1u, 1);
    }
    if (failures == 0) {
        std::printf("[PASS] src1_dual_src_blend: sysmem=%llu rc=%d (SRC1_COLOR/ONE_MINUS_SRC1_COLOR encoded)\n",
                    static_cast<unsigned long long>(stats.sysmem_emitted), static_cast<int>(rc));
    }
    nm_pm4_a830_result_free(&res);
    return failures;
}

/* fix16 Bug1 item 3: a depth/stencil-only PSO (!draw.fs) right after a textured one must
 * emit. The encoder rejects !fs draws that still carry FS texture/sampler masks; the cabi
 * path value-initializes its draw desc (the masks have no writer in-tree), so the switch
 * is clean today — this pins the contract against a future writer leaving stale masks. */
static int run_case_depth_only_pso_switch() {
    int failures = 0;
    auto check = [&](const char *what, long long got, long long want) {
        if (got != want) {
            std::fprintf(stderr, "[FAIL] depth_only_pso_switch: %s = %lld (want %lld)%s\n", what, got, want,
                     nm_pm4_a830_last_error_detail() ? nm_pm4_a830_last_error_detail() : "");
            ++failures;
        }
    };
    BatchBuilder bb;
    const uint32_t stride = 640u * 4u;
    const uint64_t size = static_cast<uint64_t>(stride) * 480u;
    bb.add_resource(0x10000000ULL, size, NM_FMT_BGRA8_UNORM, 640u, 480u, stride);

    NmRenderPassBeginPayload rp{};
    rp.color_count = 1u;
    rp.render_width = 640u;
    rp.render_height = 480u;
    rp.sample_count = 1u;
    rp.render_mode = NM_RENDER_MODE_SYSMEM;
    rp.colors[0].va = 0x10000000ULL;
    rp.colors[0].size_bytes = size;
    rp.colors[0].width = 640u;
    rp.colors[0].height = 480u;
    rp.colors[0].stride_bytes = stride;
    rp.colors[0].pixel_format = NM_FMT_BGRA8_UNORM;
    rp.colors[0].layout = NM_LAYOUT_LINEAR;
    rp.colors[0].load_action = NM_LOAD_ACTION_CLEAR;
    rp.colors[0].store_action = NM_STORE_ACTION_STORE;
    rp.colors[0].sample_count = 1u;
    const uint32_t rp_off = append_payload(bb.payload, rp);
    bb.add_cmd(NM_CMD_BEGIN_PASS, rp_off, static_cast<uint32_t>(sizeof(rp)));

    auto bind_pso = [&](uint64_t fs_va) {
        NmRenderPipelinePayload pl{};
        pl.vs_va = 0x100000ULL;
        pl.fs_va = fs_va;                       /* 0 => depth/stencil-only PSO (!draw.fs) */
        pl.vs_instrlen = 1u;
        pl.fs_instrlen = 1u;
        pl.vs_full_regs = 16u;
        pl.fs_full_regs = 16u;
        pl.vs_out_count = 1u;
        pl.color_write_mask = 0xFu;
        pl.blend_enable = 0u;
        pl.mrt0_format = NM_FMT_BGRA8_UNORM;
        pl.ps_output_regid = 0u;
        pl.sample_count = 1u;
        const uint32_t pl_off = append_payload(bb.payload, pl);
        bb.add_cmd(NM_CMD_BIND_RENDER_PIPELINE, pl_off, static_cast<uint32_t>(sizeof(pl)));
    };

    bind_pso(0x200000ULL);                      /* textured PSO first */
    bb.add_cmd(NM_CMD_DRAW_PRIMITIVES, 0u, 0u, NM_PRIM_TRIANGLE_LIST, (uint64_t)3ULL << 32u, 1ULL);
    bind_pso(0ULL);                             /* then a depth-only PSO in the same pass */
    bb.add_cmd(NM_CMD_DRAW_PRIMITIVES, 0u, 0u, NM_PRIM_TRIANGLE_LIST, (uint64_t)3ULL << 32u, 1ULL);
    bb.add_cmd(NM_CMD_END_PASS, 0u, 0u);

    auto bytes = bb.finalize();
    nm_pm4_a830_reset_pass_emit_stats();
    NmPm4SegmentedResult res{};
    const NmEmitStatus rc = nm_pm4_a830_emit_batch_inprocess(bytes.data(), bytes.size(), 0u, nullptr, &res);
    NmPm4PassEmitStats stats{};
    nm_pm4_a830_get_pass_emit_stats(&stats);
    check("rc", rc, NM_EMIT_OK);
    check("sysmem_emitted>=1", stats.sysmem_emitted >= 1ULL ? 1 : 0, 1);
    if (failures == 0) {
        std::printf("[PASS] depth_only_pso_switch: textured->depth-only PSO switch clean (rc=%d)\n",
                    static_cast<int>(rc));
    }
    nm_pm4_a830_result_free(&res);
    return failures;
}

/* fix16 Bug2 + R2 B2-B2: WebKit.GPU's 5624-draw sysmem batch died with "emit_draw_idx
 * status=-11" (NMV2_ERR_CAPACITY) because the draw path had no per-draw split. 2000
 * indexed draws in one sysmem pass must complete across segments, and every segment must
 * be self-contained: render-pass flag, RT base re-programmed with a non-zero VA on
 * continuations, the outgoing segment's CCU clean before it closes, zero re-clears on
 * continuations, and complete BO refs (RT + VS + FS + IB) — the reviewer's B2-B2 list. */
static int run_case_large_sysmem_indexed_sequence() {
    int failures = 0;
    constexpr uint32_t kDraws = 2000u;
    auto fail = [&](const char *fmt, auto... args) {
        std::fprintf(stderr, "[FAIL] large_sysmem_indexed_sequence: ");
        std::fprintf(stderr, fmt, args...);
        std::fprintf(stderr, "\n");
        ++failures;
    };
    BatchBuilder bb;
    const uint32_t stride = 640u * 4u;
    const uint64_t size = static_cast<uint64_t>(stride) * 480u;
    /* token ids are 1-based in registration order: RT=1, VS=2, FS=3, IB=4, VB=5 */
    bb.add_resource(0x10000000ULL, size, NM_FMT_BGRA8_UNORM, 640u, 480u, stride);
    bb.add_resource(0x100000ULL, 4096u, NM_FMT_NONE, 0u, 0u, 0u);
    bb.add_resource(0x200000ULL, 4096u, NM_FMT_NONE, 0u, 0u, 0u);
    bb.add_resource(0x30000000ULL, 65536u, NM_FMT_NONE, 0u, 0u, 0u);
    bb.add_resource(0x40000000ULL, 65536u, NM_FMT_NONE, 0u, 0u, 0u);

    NmRenderPassBeginPayload rp{};
    rp.color_count = 1u;
    rp.render_width = 640u;
    rp.render_height = 480u;
    rp.sample_count = 1u;
    rp.render_mode = NM_RENDER_MODE_SYSMEM;
    rp.colors[0].va = 0x10000000ULL;
    rp.colors[0].size_bytes = size;
    rp.colors[0].width = 640u;
    rp.colors[0].height = 480u;
    rp.colors[0].stride_bytes = stride;
    rp.colors[0].pixel_format = NM_FMT_BGRA8_UNORM;
    rp.colors[0].layout = NM_LAYOUT_LINEAR;
    rp.colors[0].load_action = NM_LOAD_ACTION_CLEAR;
    rp.colors[0].store_action = NM_STORE_ACTION_STORE;
    rp.colors[0].sample_count = 1u;
    const uint32_t rp_off = append_payload(bb.payload, rp);
    bb.add_cmd(NM_CMD_BEGIN_PASS, rp_off, static_cast<uint32_t>(sizeof(rp)));
    bb.cmds.back().resource_start = 0u;   /* RT */
    bb.cmds.back().resource_count = 1u;

    NmRenderPipelinePayload pl{};
    pl.vs_va = 0x100000ULL;
    pl.fs_va = 0x200000ULL;
    pl.vs_instrlen = 1u;
    pl.fs_instrlen = 1u;
    pl.vs_full_regs = 16u;
    pl.fs_full_regs = 16u;
    pl.vs_out_count = 1u;
    pl.color_write_mask = 0xFu;
    pl.blend_enable = 0u;
    pl.mrt0_format = NM_FMT_BGRA8_UNORM;
    pl.ps_output_regid = 0u;
    pl.sample_count = 1u;
    const uint32_t pl_off = append_payload(bb.payload, pl);
    bb.add_cmd(NM_CMD_BIND_RENDER_PIPELINE, pl_off, static_cast<uint32_t>(sizeof(pl)));
    bb.cmds.back().resource_start = 1u;   /* VS + FS shader BOs */
    bb.cmds.back().resource_count = 2u;

    /* fix16 R3 (R2-B2 regression): per-draw VB + bindless rebinds. With the old
     * unbounded pass_state_cmds history these rebinds pushed reattach_bos past
     * kDefaultMaxBosPerIb (120) after ~60 state updates, so every later draw failed
     * the BO-budget check and degenerated into 1-draw-per-segment splits; the
     * active-slot tracking keeps re-attachment bounded (segment-count pin below). */
    NmVertexInputPayload vi{};
    vi.binding_count = 1u;
    vi.attr_count = 0u;
    vi.bindings[0].va = 0x40000000ULL;
    vi.bindings[0].size_bytes = 4096u;
    vi.bindings[0].stride = 64u;
    const uint32_t vi_off = append_payload(bb.payload, vi);
    for (uint32_t i = 0u; i < kDraws; ++i) {
        bb.add_cmd(NM_CMD_SET_GRAPHICS_BINDLESS, 0u, 0u, 0u, 0x41000000ULL);
        bb.cmds.back().resource_start = 4u;   /* VB BO backs the bindless slice */
        bb.cmds.back().resource_count = 1u;
        bb.add_cmd(NM_CMD_SET_VERTEX_BUFFERS, vi_off, static_cast<uint32_t>(sizeof(vi)));
        bb.cmds.back().resource_start = 4u;   /* VB */
        bb.cmds.back().resource_count = 1u;
        /* [0]=ib iova, [1]=prim | index_type<<32, [2]=index_count | instance_count<<32 */
        bb.add_cmd(NM_CMD_DRAW_INDEXED_PRIMITIVES, 0u, 0u, 0x30000000ULL,
                   static_cast<uint64_t>(NM_INDEX_TYPE_UINT16) << 32u | NM_PRIM_TRIANGLE_LIST,
                   3ULL | (1ULL << 32u));
        bb.cmds.back().resource_start = 3u;   /* index buffer */
        bb.cmds.back().resource_count = 1u;
    }
    bb.add_cmd(NM_CMD_END_PASS, 0u, 0u);

    auto bytes = bb.finalize();
    nm_pm4_a830_reset_pass_emit_stats();
    NmPm4SegmentedResult res{};
    const NmEmitStatus rc = nm_pm4_a830_emit_batch_inprocess(bytes.data(), bytes.size(), 0u, nullptr, &res);
    NmPm4PassEmitStats stats{};
    nm_pm4_a830_get_pass_emit_stats(&stats);
    if (rc != NM_EMIT_OK) {
        fail("rc=%d (want %d)%s", static_cast<int>(rc), static_cast<int>(NM_EMIT_OK),
             nm_pm4_a830_last_error_detail() ? nm_pm4_a830_last_error_detail() : "");
    } else if (res.segment_count < 2u) {
        fail("segment_count=%u (want >=2: the draw sequence must split, not overflow one segment)",
             res.segment_count);
    } else if (res.segment_count > 64u) {
        fail("segment_count=%u (want <=64, ~46 measured: per-draw VB/bindless rebinds must "
             "stay bounded — the R2-B2 unbounded-tracking regression degenerates to "
             "1-draw-per-segment, i.e. 2000+)", res.segment_count);
    } else if (stats.sysmem_emitted < 1ULL) {
        fail("sysmem_emitted=%llu (want >=1)", static_cast<unsigned long long>(stats.sysmem_emitted));
    } else {
        /* R2 B2-B2: every segment self-contained — pass flag, CCU clean on outgoing
         * segments, RT base VA + zero re-clears on continuations, complete BO refs. */
        const uint64_t want_ids[5] = {1u, 2u, 3u, 4u, 5u};   /* RT, VS, FS, IB, VB */
        for (uint32_t s = 0u; s < res.segment_count && res.segments; ++s) {
            const NmIbSegmentDesc &seg = res.segments[s];
            const uint32_t *words = res.words ? res.words + seg.word_offset : nullptr;
            const uint32_t n = seg.word_count;
            if (s >= 1u && !(seg.flags & NM_IB_SEG_CONTAINS_RENDER_PASS)) {
                fail("segment %u: NM_IB_SEG_CONTAINS_RENDER_PASS missing (flags=%#x)", s, seg.flags);
            }
            if (s >= 1u && s + 1u < res.segment_count &&
                (!words || !find_event7(words, n, NMV2_EV_CCU_CLEAN_COLOR))) {
                fail("segment %u: outgoing segment lacks the CCU_CLEAN_COLOR event before the split", s);
            }
            if (s >= 1u && words) {
                const long rt = find_type4(words, n, NMV2_REG_A6XX_RB_MRT_BUF_INFO(0), 6);
                if (rt < 0 || words[rt + 4] == 0u) {
                    fail("continuation segment %u: RB_MRT_BUF_INFO(0) missing or zero VA", s);
                }
            }
            if (s >= 2u && words &&
                find_type4(words, n, NMV2_REG_A6XX_RB_A2D_PIXEL_CNTL, 1) >= 0) {
                fail("continuation segment %u: contains a clear-path A2D write (must be LOAD-only)", s);
            }
            const bool pass_seg = (s >= 1u);   /* s=0: pre-split remnant, preamble refs only */
            if (pass_seg) {
                bool have[5] = {false, false, false, false, false};
                for (uint32_t b = 0u; b < seg.bo_ref_count; ++b) {
                    const uint64_t id = res.bo_refs[seg.bo_ref_start + b].id;
                    for (uint32_t k = 0u; k < 5u; ++k)
                        if (id == want_ids[k]) have[k] = true;
                }
                for (uint32_t k = 0u; k < 5u; ++k) {
                    if (!have[k]) fail("segment %u: bo_refs missing token id %llu", s,
                                       static_cast<unsigned long long>(want_ids[k]));
                }
            }
        }
    }
    if (failures == 0) {
        std::printf("[PASS] large_sysmem_indexed_sequence: %u draws across %u segments "
                    "(flags/CCU-clean/no-reclear/bo_refs verified per segment, rc=%d)\n",
                    kDraws, res.segment_count, static_cast<int>(rc));
    }
    nm_pm4_a830_result_free(&res);
    return failures;
}

static int run_case_tiled63_bgra8_swap_wzyx() {
    int failures = 0;
    NmA830Tiled63Layout t63{};
    if (nm_a830_compute_tiled63_layout(256u, 256u, NM_FMT_BGRA8_UNORM, 1u, 1u, &t63) != NM_EMIT_OK) {
        std::fprintf(stderr, "[FAIL] tiled63_bgra8_swap_wzyx: compute_tiled63_layout failed\n");
        return 1;
    }
    nmv2_bo_t bo{};
    bo.handle = 1ULL;
    bo.iova = 0x10000000ULL;
    bo.size = t63.total_bo_bytes;
    nmv2_surface_desc_t surf{};
    surf.bo = &bo;
    surf.width = 256u;
    surf.height = 256u;
    surf.depth = 1u;
    surf.stride_bytes = t63.pixel_pitch;
    surf.format = NMV2_FMT_BGRA8_UNORM;
    surf.sample_count = 1u;
    surf.mip_levels = 1u;
    surf.array_layers = 1u;
    uint32_t lin_dw[NMV2_A830_TEX_DESC_DWORDS]{};
    uint32_t t63_dw[NMV2_A830_TEX_DESC_DWORDS]{};
    surf.tiled = 0u;
    if (nmv2_pm4_pack_tex_desc_a830(&surf, lin_dw) != NMV2_OK) ++failures;
    surf.tiled = 1u;
    if (nmv2_pm4_pack_tex_desc_a830(&surf, t63_dw) != NMV2_OK) ++failures;
    const uint32_t lin_swap = (lin_dw[3] >> 8u) & 0x3u;
    const uint32_t t63_swap = (t63_dw[3] >> 8u) & 0x3u;
    const uint32_t t63_tile = t63_dw[4] & 0x3u;
    if (lin_swap != static_cast<uint32_t>(NMV2_SWAP_WXYZ) ||
        t63_swap != static_cast<uint32_t>(NMV2_SWAP_WZYX) ||
        t63_tile != static_cast<uint32_t>(NMV2_TILE6_3)) {
        std::fprintf(stderr,
                     "[FAIL] tiled63_bgra8_swap_wzyx: lin_swap=%u t63_swap=%u t63_tile=%u\n",
                     lin_swap, t63_swap, t63_tile);
        ++failures;
    } else {
        std::printf("[PASS] tiled63_bgra8_swap_wzyx: lin_swap=%u t63_swap=%u t63_tile=%u\n",
                    lin_swap, t63_swap, t63_tile);
    }
    NmA830TextureDescParams p{};
    p.gpu_va = bo.iova;
    p.width = 256u;
    p.height = 256u;
    p.depth_or_layers = 1u;
    p.mip_levels = 1u;
    p.sample_count = 1u;
    p.stride_bytes = t63.pixel_pitch;
    p.pixel_format = NM_FMT_BGRA8_UNORM;
    p.layout = NM_LAYOUT_TILED_6_3;
    p.tex_type = NM_A740_TEX_2D;
    uint32_t cabi_dw[16]{};
    if (nm_a830_pack_texture_descriptor_ex(&p, nullptr, 0.0f, cabi_dw) != NM_EMIT_OK ||
        ((cabi_dw[3] >> 8u) & 0x3u) != static_cast<uint32_t>(NMV2_SWAP_WZYX) ||
        (cabi_dw[4] & 0x3u) != static_cast<uint32_t>(NMV2_TILE6_3)) {
        std::fprintf(stderr, "[FAIL] tiled63_bgra8_swap_wzyx: cabi pack mismatch\n");
        ++failures;
    }
    return failures;
}

static int run_case_tiled63_color_hardening() {
    int failures = 0;
    auto check = [&](bool cond, const char *msg) {
        if (!cond) {
            std::fprintf(stderr, "[FAIL] tiled63_color_hardening: %s\n", msg);
            ++failures;
        }
    };

    /* 1. TPL1 descriptors (descriptors_a830.cpp): TILE_ALL=1 for all TILE6_3 (including narrow
     * width < 16 color), MIN_LINE_OFFSET=pitchalign_rel (Mesa fd6_view.cc:366),
     * MIN_ARRAY_SLIZE_OFFSET=1 only for 3D (Mesa fd6_view.cc:415-417). */
    auto check_cabi_desc = [&](uint32_t w, uint32_t h, uint32_t d, uint32_t mips,
                               uint16_t fmt, uint16_t layout, uint8_t tex_type,
                               uint32_t want_tile, uint32_t want_tile_all,
                               uint32_t want_swap, uint32_t want_min_slice,
                               bool expect_min_line_from_t63) {
        NmA830Tiled63Layout t63{};
        uint32_t stride = 0u;
        if (layout == NM_LAYOUT_TILED_6_3) {
            if (nm_a830_compute_tiled63_layout(w, h, fmt, 1u, mips, &t63) != NM_EMIT_OK) {
                check(false, "compute_tiled63_layout failed");
                return;
            }
            stride = t63.pixel_pitch;
        }
        NmA830TextureDescParams p{};
        p.gpu_va = 0x10000000ULL;
        p.width = w;
        p.height = h;
        p.depth_or_layers = d;
        p.mip_levels = mips;
        p.sample_count = 1u;
        p.stride_bytes = stride;
        p.pixel_format = fmt;
        p.layout = layout;
        p.tex_type = tex_type;
        uint32_t dw[16]{};
        if (nm_a830_pack_texture_descriptor_ex(&p, nullptr, 0.0f, dw) != NM_EMIT_OK) {
            check(false, "nm_a830_pack_texture_descriptor_ex failed");
            return;
        }
        const uint32_t got_tile = dw[4] & 0x3u;
        const uint32_t got_tile_all = (dw[4] >> 4u) & 0x1u;
        const uint32_t got_swap = (dw[3] >> 8u) & 0x3u;
        const uint32_t got_line_bits = dw[6] & 0xFFFFFFu;
        const uint32_t got_min_line = (dw[6] >> 24u) & 0xFu;
        const uint32_t got_min_slice = (dw[7] >> 24u) & 0xFu;
        check(got_tile == want_tile, "TEX_MEMOBJ_4.TILE_MODE mismatch");
        check(got_tile_all == want_tile_all, "TEX_MEMOBJ_4.TILE_ALL mismatch");
        check(got_swap == want_swap, "TEX_MEMOBJ_3.SWAP mismatch");
        check(got_min_slice == want_min_slice, "TEX_MEMOBJ_7.MIN_ARRAY_SLIZE_OFFSET mismatch");
        if (expect_min_line_from_t63) {
            check(got_line_bits == t63.pixel_pitch * 8u, "TEX_MEMOBJ_6.TEX_LINE_OFFSET mismatch");
            check(got_min_line == t63.pitchalign_rel, "TEX_MEMOBJ_6.MIN_LINE_OFFSET mismatch");
        }
    };

    /* Narrow color TILE6_3 (width < 16) — Dock blur / mip tail case. */
    check_cabi_desc(8u, 8u, 1u, 1u, NM_FMT_BGRA8_UNORM, NM_LAYOUT_TILED_6_3, NM_A740_TEX_2D,
                    NMV2_TILE6_3, 1u, NMV2_SWAP_WZYX, 0u, true);
    check_cabi_desc(256u, 256u, 1u, 1u, NM_FMT_RGBA16_FLOAT, NM_LAYOUT_TILED_6_3, NM_A740_TEX_2D,
                    NMV2_TILE6_3, 1u, NMV2_SWAP_WZYX, 0u, true);
    check_cabi_desc(64u, 40u, 1u, 1u, NM_FMT_RG8_UNORM, NM_LAYOUT_TILED_6_3, NM_A740_TEX_2D,
                    NMV2_TILE6_3, 1u, NMV2_SWAP_WZYX, 0u, true);
    /* 3D texture must keep MIN_ARRAY_SLIZE_OFFSET=1 (4096 >> 12). */
    check_cabi_desc(32u, 32u, 4u, 1u, NM_FMT_RGBA8_UNORM, NM_LAYOUT_TILED_6_3, NM_A740_TEX_3D,
                    NMV2_TILE6_3, 1u, NMV2_SWAP_WZYX, 1u, true);
    /* Linear 2D texture must keep TILE_ALL=0 and MIN_ARRAY_SLIZE_OFFSET=0. */
    check_cabi_desc(32u, 32u, 1u, 1u, NM_FMT_RGBA8_UNORM, NM_LAYOUT_LINEAR, NM_A740_TEX_2D,
                    NMV2_TILE6_LINEAR, 0u, NMV2_SWAP_WZYX, 0u, false);

    /* 2. nmv2_pm4_pack_tex_desc_a830: TILE_ALL=1 for 1-mip and multi-mip TILE6_3;
     * pins the documented fix14 §1B B3b divergence (MIN_LINE_OFFSET=0 on 1-mip,
     * pitchalign_rel on multi-mip). */
    {
        NmA830Tiled63Layout t63{};
        check(nm_a830_compute_tiled63_layout(8u, 8u, NM_FMT_BGRA8_UNORM, 1u, 1u, &t63) == NM_EMIT_OK,
              "narrow bgra8 layout");
        nmv2_bo_t bo{};
        bo.handle = 1ULL;
        bo.iova = 0x10000000ULL;
        bo.size = t63.total_bo_bytes;
        nmv2_surface_desc_t surf{};
        surf.bo = &bo;
        surf.width = 8u;
        surf.height = 8u;
        surf.depth = 1u;
        surf.stride_bytes = t63.pixel_pitch;
        surf.format = NMV2_FMT_BGRA8_UNORM;
        surf.sample_count = 1u;
        surf.mip_levels = 1u;
        surf.array_layers = 1u;
        surf.tiled = 1u;
        uint32_t dw[NMV2_A830_TEX_DESC_DWORDS]{};
        check(nmv2_pm4_pack_tex_desc_a830(&surf, dw) == NMV2_OK, "pack 1-mip narrow bgra8");
        check((dw[4] & 0x3u) == NMV2_TILE6_3, "nmv2 1-mip tile_mode");
        check(((dw[4] >> 4u) & 0x1u) == 1u, "nmv2 1-mip tile_all must be 1");
        check(((dw[3] >> 8u) & 0x3u) == NMV2_SWAP_WZYX, "nmv2 1-mip swap must be WZYX");
        check(((dw[6] >> 24u) & 0xFu) == 0u, "nmv2 1-mip min_line_offset pinned at 0");

        surf.width = 32u;
        surf.height = 32u;
        surf.mip_levels = 4u;
        check(nm_a830_compute_tiled63_layout(32u, 32u, NM_FMT_BGRA8_UNORM, 1u, 4u, &t63) == NM_EMIT_OK,
              "multi-mip bgra8 layout");
        surf.stride_bytes = t63.pixel_pitch;
        bo.size = t63.total_bo_bytes;
        check(nmv2_pm4_pack_tex_desc_a830(&surf, dw) == NMV2_OK, "pack multi-mip bgra8");
        check(((dw[4] >> 4u) & 0x1u) == 1u, "nmv2 multi-mip tile_all must be 1");
        check(((dw[6] >> 24u) & 0xFu) == t63.pitchalign_rel, "nmv2 multi-mip min_line_offset");
    }

    /* 3. RB_MRT_ARRAY_PITCH for 1x RG8 TILE6_3 uses h_align=32 (128x40 -> stride=256,
     * aligned h=64 -> 16384 B >> 6 = 256; wrong h_align=16 would give h=48 -> 192). */
    {
        NmA830Tiled63Layout t63{};
        check(nm_a830_compute_tiled63_layout(128u, 40u, NM_FMT_RG8_UNORM, 1u, 1u, &t63) == NM_EMIT_OK,
              "rg8 128x40 layout");
        check(t63.pixel_pitch == 256u && t63.pixel_height_aligned == 64u, "rg8 128x40 expected 256x64");
        std::vector<uint32_t> words(2048u, 0u);
        nmv2_bo_t ib_bo{1ULL, 0x20000000ULL, words.size() * 4ULL};
        nmv2_bo_t rt_bo{2ULL, 0x30000000ULL, t63.total_bo_bytes};
        nmv2_pm4_stream_t stream{};
        check(nmv2_pm4_init(&stream, words.data(), static_cast<uint32_t>(words.size()),
                            &ib_bo, ib_bo.iova) == NMV2_OK, "pm4_init rg8");
        nmv2_render_pass_desc_t rp{};
        rp.render_width = 128u;
        rp.render_height = 40u;
        rp.sample_count = 1u;
        rp.color_count = 1u;
        rp.color[0].surface.bo = &rt_bo;
        rp.color[0].surface.width = 128u;
        rp.color[0].surface.height = 40u;
        rp.color[0].surface.depth = 1u;
        rp.color[0].surface.stride_bytes = t63.pixel_pitch;
        rp.color[0].surface.format = NMV2_FMT_RG8_UNORM;
        rp.color[0].surface.sample_count = 1u;
        rp.color[0].surface.mip_levels = 1u;
        rp.color[0].surface.array_layers = 1u;
        rp.color[0].surface.tiled = 1u;
        rp.color[0].load_action = NMV2_LOAD_LOAD;
        rp.color[0].store_action = NMV2_STORE_STORE;
        nmv2_gmem_plan_t plan{};
        plan.valid = 1u;
        plan.use_gmem = 0u;
        check(nmv2_pm4_emit_render_pass_begin_planned(&stream, &rp, &plan) == NMV2_OK,
              "emit rg8 sysmem rp");
        uint32_t mrt[6]{};
        const int idx = find_type4_pkt(words.data(), stream.word_count,
                                       NMV2_REG_A6XX_RB_MRT_BUF_INFO(0), 6u, mrt);
        check(idx >= 0, "RB_MRT_BUF_INFO(0) emitted for rg8");
        if (idx >= 0) {
            check(mrt[2] == 256u, "RG8 128x40 RB_MRT_ARRAY_PITCH must be 256 (h_align=32)");
        }
    }

    /* 4 & 5. A2D SP_A2D_OUTPUT_INFO & RB_A2D_BLT_CNTL.COPY (bit 30). */
    auto run_a2d = [&](nmv2_pixel_format_t fmt, uint32_t src_tiled, uint32_t dst_tiled,
                       uint32_t *out_blt_cntl, uint32_t *out_sp_a2d) -> bool {
        NmA830Tiled63Layout t63{};
        const uint16_t nm_fmt =
            (fmt == NMV2_FMT_BGR10A2_UNORM) ? NM_FMT_BGR10A2_UNORM :
            (fmt == NMV2_FMT_RGBA16_FLOAT)  ? NM_FMT_RGBA16_FLOAT  :
            (fmt == NMV2_FMT_RG11B10_FLOAT) ? NM_FMT_RG11B10_FLOAT : NM_FMT_RGBA8_UNORM;
        if (nm_a830_compute_tiled63_layout(64u, 64u, nm_fmt, 1u, 1u, &t63) != NM_EMIT_OK) {
            return false;
        }
        std::vector<uint32_t> words(2048u, 0u);
        nmv2_bo_t ib_bo{1ULL, 0x20000000ULL, words.size() * 4ULL};
        nmv2_bo_t sbo{2ULL, 0x30000000ULL, t63.total_bo_bytes};
        nmv2_bo_t dbo{3ULL, 0x40000000ULL, t63.total_bo_bytes};
        nmv2_pm4_stream_t stream{};
        if (nmv2_pm4_init(&stream, words.data(), static_cast<uint32_t>(words.size()),
                          &ib_bo, ib_bo.iova) != NMV2_OK) {
            return false;
        }
        nmv2_surface_desc_t src{};
        src.bo = &sbo; src.width = 64u; src.height = 64u; src.depth = 1u;
        src.stride_bytes = t63.pixel_pitch; src.format = fmt;
        src.sample_count = 1u; src.mip_levels = 1u; src.array_layers = 1u;
        src.tiled = src_tiled;
        nmv2_surface_desc_t dst = src;
        dst.bo = &dbo; dst.tiled = dst_tiled;
        nmv2_rect_t r{0u, 0u, 64u, 64u};
        if (nmv2_pm4_emit_blit_2d_surfaces(&stream, &src, &r, &dst, &r, false) != NMV2_OK) {
            return false;
        }
        uint32_t b = 0u, s = 0u;
        if (find_type4_pkt(words.data(), stream.word_count,
                           NMV2_REG_A6XX_RB_A2D_BLT_CNTL, 1u, &b) < 0 ||
            find_type4_pkt(words.data(), stream.word_count,
                           NMV2_REG_A7XX_SP_A2D_OUTPUT_INFO, 1u, &s) < 0) {
            return false;
        }
        *out_blt_cntl = b;
        *out_sp_a2d = s;
        return true;
    };

    uint32_t blt = 0u, sp = 0u;
    check(run_a2d(NMV2_FMT_BGR10A2_UNORM, 1u, 1u, &blt, &sp), "a2d bgr10a2");
    check(((sp >> 3u) & 0xFFu) == NMV2_FMT6_16_16_16_16_FLOAT,
          "BGR10A2 SP_A2D_OUTPUT_INFO must encode FMT6_16_16_16_16_FLOAT");
    check((sp & 0x1u) == 0u, "BGR10A2 SP_A2D_OUTPUT_INFO HALF_PRECISION must be 0");

    check(run_a2d(NMV2_FMT_RGBA16_FLOAT, 1u, 1u, &blt, &sp), "a2d rgba16f");
    check(((sp >> 3u) & 0xFFu) == NMV2_FMT6_16_16_16_16_FLOAT && (sp & 0x1u) == 1u,
          "RGBA16F SP_A2D_OUTPUT_INFO must encode FMT6_16_16_16_16_FLOAT + HALF_PRECISION=1");

    check(run_a2d(NMV2_FMT_RG11B10_FLOAT, 1u, 1u, &blt, &sp), "a2d rg11b10f");
    check(((sp >> 3u) & 0xFFu) == NMV2_FMT6_11_11_10_FLOAT && (sp & 0x1u) == 1u,
          "RG11B10F SP_A2D_OUTPUT_INFO must encode FMT6_11_11_10_FLOAT + HALF_PRECISION=1");

    check(run_a2d(NMV2_FMT_RGBA8_UNORM, 1u, 0u, &blt, &sp), "a2d rgba8 tiled->linear");
    check(((blt >> 30u) & 0x1u) == 0u, "TILE6_3->LINEAR must clear RB_A2D_BLT_CNTL.COPY");

    check(run_a2d(NMV2_FMT_RGBA8_UNORM, 0u, 1u, &blt, &sp), "a2d rgba8 linear->tiled");
    check(((blt >> 30u) & 0x1u) == 0u, "LINEAR->TILE6_3 must clear RB_A2D_BLT_CNTL.COPY");

    check(run_a2d(NMV2_FMT_RGBA8_UNORM, 0u, 0u, &blt, &sp), "a2d rgba8 linear->linear");
    check(((blt >> 30u) & 0x1u) == 1u, "LINEAR->LINEAR same-format RGBA8 keeps COPY=1");

    if (failures == 0) {
        std::printf("[PASS] tiled63_color_hardening: TPL1 TILE_ALL/MIN_LINE_OFFSET/MIN_SLICE, "
                    "RG8 h_align=32, SP_A2D_OUTPUT_INFO, and A2D COPY verified\n");
    }
    return failures;
}

int main() {
    int astcFailures = 0;
    /* ASTC 4x4 @256x256: 64 blocks/row * 16B = 1024B pitch, 64 block rows -> exactly 64 KiB. */
    if (!run_astc_surface_case("astc_4x4_page_tight_256x256", NMV2_FMT_ASTC_4X4_LDR,
                               256u, 256u, 1024u, 64ULL * 1024ULL, true)) ++astcFailures;
    /* ASTC 8x8 @256x128: 32 blocks/row * 16B = 512B pitch, 16 block rows -> exactly 8 KiB. */
    if (!run_astc_surface_case("astc_8x8_page_tight_256x128", NMV2_FMT_ASTC_8X8_LDR,
                               256u, 128u, 512u, 8ULL * 1024ULL, true)) ++astcFailures;
    /* Sub-block-row pitch is still a genuine rejection. */
    if (!run_astc_surface_case("astc_4x4_pitch_too_small", NMV2_FMT_ASTC_4X4_LDR,
                               256u, 256u, 1008u, 64ULL * 1024ULL, false)) ++astcFailures;
    if (astcFailures != 0) {
        std::printf("pm4_a830_flex_test: astc failures=%d\n", astcFailures);
        return 1;
    }
    const PassCase cases[] = {
        {"flex_clear_2draws_3200x2136_bgra8", 3200, 2136, NM_FMT_BGRA8_UNORM, 4, 1,
         NM_LOAD_ACTION_CLEAR, false, 2, false, false, false, ExpectMode::Gmem},
        {"flex_clear_1draw_512x512_small_rt_gmem", 512, 512, NM_FMT_BGRA8_UNORM, 4, 1,
         NM_LOAD_ACTION_CLEAR, false, 1, false, false, false, ExpectMode::Gmem},
        {"flex_dontcare_2draws_512x512_small_rt_gmem", 512, 512, NM_FMT_BGRA8_UNORM, 4, 1,
         NM_LOAD_ACTION_DONT_CARE, false, 2, false, false, false, ExpectMode::Gmem},
        {"flex_dontcare_1draw_512x512_small_rt_sysmem", 512, 512, NM_FMT_BGRA8_UNORM, 4, 1,
         NM_LOAD_ACTION_DONT_CARE, false, 1, false, false, false, ExpectMode::Sysmem},
        {"flex_load_2blend_1024x512_offscreen_gmem", 1024, 512, NM_FMT_BGRA8_UNORM, 4, 1,
         NM_LOAD_ACTION_LOAD, false, 2, true, true, false, ExpectMode::Gmem},
        {"flex_load_4opaque_512x512_small_rt_gmem", 512, 512, NM_FMT_BGRA8_UNORM, 4, 1,
         NM_LOAD_ACTION_LOAD, false, 4, false, false, false, ExpectMode::Gmem},
        {"flex_load_3blend_3200x2136_gmem", 3200, 2136, NM_FMT_BGRA8_UNORM, 4, 1,
         NM_LOAD_ACTION_LOAD, false, 3, true, true, false, ExpectMode::Sysmem}, /* W3 opt B1 */
        {"flex_load_fbfetch_1draw_3200x2136", 3200, 2136, NM_FMT_BGRA8_UNORM, 4, 1,
         NM_LOAD_ACTION_LOAD, false, 1, true, false, true, ExpectMode::Sysmem}, /* W3 Turbo */
        {"flex_load_5blend_3200x2136", 3200, 2136, NM_FMT_BGRA8_UNORM, 4, 1,
         NM_LOAD_ACTION_LOAD, false, 5, true, true, false, ExpectMode::Sysmem}, /* W3 opt B1 */
        {"flex_load_1opaque_3200x2136", 3200, 2136, NM_FMT_BGRA8_UNORM, 4, 1,
         NM_LOAD_ACTION_LOAD, false, 1, false, false, false, ExpectMode::Sysmem},
        {"flex_replay_cap_20bins_x200_ds", 3200, 2136, NM_FMT_BGRA8_UNORM, 4, 1,
         NM_LOAD_ACTION_CLEAR, true, 200, false, false, false, ExpectMode::Sysmem},
        {"flex_msaa4_rgba16f_30bins", 3200, 2136, NM_FMT_RGBA16_FLOAT, 8, 4,
         NM_LOAD_ACTION_CLEAR, false, 1, false, false, false, ExpectMode::Gmem},
    };
    int failures = 0;
    for (const auto &c : cases) {
        if (!run_case(c)) ++failures;
    }
    /* Unpadded 1x linear colour RT (305x150, stride=1280, size=1280*150 < 1280*152):
     * CLEAR+STORE stays in GMEM (exact-rect store_cp_blit on edge tiles), while
     * LOAD+STORE still demotes via by_16x4 because BLIT_EVENT_LOAD reads 16x4 blocks. */
    auto run_unpadded_linear_color = [&](const char *name, uint16_t loadAction,
                                         ExpectMode expect, uint64_t wantBy16x4) {
        BatchBuilder bb;
        const uint32_t w = 305u, h = 150u, stride = 1280u;
        const uint64_t exactSize = static_cast<uint64_t>(stride) * h;
        bb.add_resource(0x10000000ULL, exactSize, NM_FMT_BGRA8_UNORM, w, h, stride);
        NmRenderPassBeginPayload rp{};
        rp.color_count = 1u;
        rp.render_width = w;
        rp.render_height = h;
        rp.sample_count = 1u;
        rp.render_mode = NM_RENDER_MODE_GMEM;
        rp.colors[0].va = 0x10000000ULL;
        rp.colors[0].size_bytes = exactSize;
        rp.colors[0].width = w;
        rp.colors[0].height = h;
        rp.colors[0].stride_bytes = stride;
        rp.colors[0].pixel_format = NM_FMT_BGRA8_UNORM;
        rp.colors[0].layout = NM_LAYOUT_LINEAR;
        rp.colors[0].load_action = loadAction;
        rp.colors[0].store_action = NM_STORE_ACTION_STORE;
        rp.colors[0].sample_count = 1u;
        const uint32_t rp_off = append_payload(bb.payload, rp);
        bb.add_cmd(NM_CMD_BEGIN_PASS, rp_off, static_cast<uint32_t>(sizeof(rp)));
        NmRenderPipelinePayload pl{};
        pl.vs_va = 0x100000ULL;
        pl.fs_va = 0x200000ULL;
        pl.vs_instrlen = 1u;
        pl.fs_instrlen = 1u;
        pl.vs_full_regs = 16u;
        pl.fs_full_regs = 16u;
        pl.vs_out_count = 1u;
        pl.color_write_mask = 0xFu;
        pl.blend_enable = 1u;
        pl.mrt0_format = NM_FMT_BGRA8_UNORM;
        pl.ps_output_regid = 0u;
        pl.sample_count = 1u;
        const uint32_t pl_off = append_payload(bb.payload, pl);
        bb.add_cmd(NM_CMD_BIND_RENDER_PIPELINE, pl_off, static_cast<uint32_t>(sizeof(pl)));
        for (uint32_t i = 0u; i < 4u; ++i) {
            bb.add_cmd(NM_CMD_DRAW_PRIMITIVES, 0u, 0u, NM_PRIM_TRIANGLE_LIST, (uint64_t)3ULL << 32u, 1ULL);
        }
        bb.add_cmd(NM_CMD_END_PASS, 0u, 0u);
        auto bytes = bb.finalize();
        nm_pm4_a830_reset_pass_emit_stats();
        NmPm4SegmentedResult res{};
        const NmEmitStatus rc = nm_pm4_a830_emit_batch_inprocess(bytes.data(), bytes.size(), 0u, nullptr, &res);
        NmPm4PassEmitStats stats{};
        NmPm4FlexStats fx{};
        nm_pm4_a830_get_pass_emit_stats(&stats);
        nm_pm4_a830_get_flex_stats(&fx);
        const bool modeOk = (expect == ExpectMode::Gmem)
            ? (stats.gmem_emitted == 1ULL && stats.sysmem_emitted == 0ULL)
            : (stats.sysmem_emitted == 1ULL && stats.gmem_emitted == 0ULL);
        const bool ok = (rc == NM_EMIT_OK) && modeOk && (fx.by_16x4 == wantBy16x4);
        if (!ok) {
            std::fprintf(stderr, "[FAIL] %s: rc=%d gmem=%llu sysmem=%llu by_16x4=%llu (want %llu)\n",
                         name, static_cast<int>(rc),
                         static_cast<unsigned long long>(stats.gmem_emitted),
                         static_cast<unsigned long long>(stats.sysmem_emitted),
                         static_cast<unsigned long long>(fx.by_16x4),
                         static_cast<unsigned long long>(wantBy16x4));
            ++failures;
        } else {
            std::printf("[PASS] %s: gmem=%llu sysmem=%llu by_16x4=%llu (rc=%d)\n",
                        name,
                        static_cast<unsigned long long>(stats.gmem_emitted),
                        static_cast<unsigned long long>(stats.sysmem_emitted),
                        static_cast<unsigned long long>(fx.by_16x4),
                        static_cast<int>(rc));
        }
        nm_pm4_a830_result_free(&res);
    };
    run_unpadded_linear_color("unpadded_linear_clear_exact_store_gmem", NM_LOAD_ACTION_CLEAR, ExpectMode::Gmem, 0ULL);
    run_unpadded_linear_color("unpadded_linear_load_demotes_by_16x4", NM_LOAD_ACTION_LOAD, ExpectMode::Sysmem, 1ULL);
    failures += run_case_uav_wfi_defaults();
    failures += run_case_tiled63_bgra8_swap_wzyx();
    failures += run_case_tiled63_color_hardening();
    failures += run_case_b3a_b2_defaults();
    failures += run_case_caps_honest_apple_families();
    failures += run_case_src1_dual_src_blend();
    failures += run_case_depth_only_pso_switch();
    failures += run_case_large_sysmem_indexed_sequence();
    failures += run_case_maps_b1_stencil_unpack();
    failures += run_case_maps_b2_sysmem_msaa_resolve();
    failures += run_case_maps_b3_sysmem_msaa_clear();
    failures += run_case_maps_b5_clip_and_indirect();
    failures += run_case_maps_mt_b1b2_resolve_hardening();
    failures += run_case_maps_mt_b3_mixed_attachments();
    failures += run_case_maps_mt_b5_multitile_clip_isolation();
    failures += run_case_maps_mt_b6_indirect_sync();
    {
        auto count_reg_to_mem = [](const uint32_t *words, uint32_t n, uint32_t expected_reg,
                                   uint64_t base_va, uint32_t max_slots,
                                   uint32_t *out_bad_reg, uint32_t *out_bad_va) -> uint32_t {
            uint32_t hits = 0u;
            uint32_t i = 0u;
            while (i < n) {
                const uint32_t h = words[i];
                const uint32_t type = h >> 28u;
                if (type == 7u) {
                    const uint32_t op = (h >> 16u) & 0x7Fu;
                    const uint32_t cnt = h & 0x7FFFu;
                    if (op == PM4_A830_PKT_CP_REG_TO_MEM && cnt == 3u && i + 3u < n) {
                        const uint32_t w0 = words[i + 1u];
                        const uint32_t reg = w0 & 0x3FFFFu;
                        const bool is64 = (w0 & (1u << 30u)) != 0u;
                        const uint64_t va = static_cast<uint64_t>(words[i + 2u]) |
                                            (static_cast<uint64_t>(words[i + 3u]) << 32u);
                        if (!is64 || reg != expected_reg) {
                            if (out_bad_reg) *out_bad_reg = reg;
                        }
                        if (base_va != 0ULL) {
                            const bool aligned = ((va & 7ULL) == 0ULL);
                            const bool in_range = (va >= base_va) &&
                                                  (va < base_va + static_cast<uint64_t>(max_slots) * 8ULL);
                            if (!aligned || !in_range) {
                                if (out_bad_va) *out_bad_va = 1u;
                            }
                        }
                        ++hits;
                    }
                    i += 1u + cnt;
                } else if (type == 4u) {
                    const uint32_t cnt = h & 0x7Fu;
                    i += 1u + cnt;
                } else {
                    ++i;
                }
            }
            return hits;
        };

        /* Build a mixed batch: GMEM RP (192x64 CLEAR+draw) + barrier + SYSMEM RP (256x128 LOAD+draw) + BLIT_FILL + BLIT_CBUF. */
        BatchBuilder bb;
        const uint64_t gmem_va = 0x10000000ULL;
        const uint64_t sys_va  = 0x10200000ULL;
        const uint64_t buf_va  = 0x10400000ULL;
        const uint32_t g_stride = 192u * 4u;
        const uint32_t s_stride = 256u * 4u;
        bb.add_resource(gmem_va, static_cast<uint64_t>(g_stride) * 64ULL, NM_FMT_BGRA8_UNORM, 192u, 64u, g_stride);
        bb.add_resource(sys_va, static_cast<uint64_t>(s_stride) * 128ULL, NM_FMT_BGRA8_UNORM, 256u, 128u, s_stride);

        NmRenderPipelinePayload pso{};
        pso.vs_instrlen = 2u; pso.fs_instrlen = 5u;
        pso.vs_full_regs = 4u; pso.fs_full_regs = 6u; pso.fs_half_regs = 8u;
        pso.vs_va = 0x20000000ULL; pso.fs_va = 0x20001000ULL;
        pso.vs_out_count = 1u;
        pso.mrt0_format = NM_FMT_BGRA8_UNORM;
        pso.blend_enable = 1u;
        pso.color_write_mask = 0xFu;
        pso.ps_output_regid = 0u;
        pso.sample_count = 1u;
        const uint32_t pso_off = append_payload(bb.payload, pso);

        /* Pass 0: GMEM CLEAR+STORE with 1 blended draw */
        NmRenderPassBeginPayload rp0{};
        rp0.render_width = 192u; rp0.render_height = 64u; rp0.sample_count = 1u;
        rp0.color_count = 1u; rp0.render_mode = NM_RENDER_MODE_GMEM;
        rp0.colors[0].va = gmem_va; rp0.colors[0].size_bytes = static_cast<uint64_t>(g_stride) * 64ULL;
        rp0.colors[0].width = 192u; rp0.colors[0].height = 64u; rp0.colors[0].stride_bytes = g_stride;
        rp0.colors[0].pixel_format = NM_FMT_BGRA8_UNORM; rp0.colors[0].layout = NM_LAYOUT_LINEAR;
        rp0.colors[0].load_action = NM_LOAD_ACTION_CLEAR; rp0.colors[0].store_action = NM_STORE_ACTION_STORE;
        rp0.colors[0].sample_count = 1u;
        bb.add_cmd(NM_CMD_BEGIN_PASS, append_payload(bb.payload, rp0), sizeof(rp0));
        bb.add_cmd(NM_CMD_BIND_RENDER_PIPELINE, pso_off, sizeof(pso));
        bb.add_cmd(NM_CMD_DRAW_PRIMITIVES, 0u, 0u, NM_PRIM_TRIANGLE_LIST, (uint64_t)3ULL << 32u, 1ULL);
        bb.add_cmd(NM_CMD_END_PASS, 0u, 0u);

        /* Explicit barrier between passes (host -> graphics so it is emitted) */
        NmCommandRecord bar{};
        bar.opcode = NM_CMD_BARRIER;
        bar.flags = NM_CMD_FLAG_REQUIRES_CACHE_FLUSH | NM_CMD_FLAG_REQUIRES_CACHE_INVALIDATE;
        bar.inline_args[0] = static_cast<uint64_t>(NM_STAGE_HOST);
        bar.inline_args[1] = static_cast<uint64_t>(NM_STAGE_FRAGMENT);
        bb.cmds.push_back(bar);

        /* Pass 1: SYSMEM LOAD+STORE with 1 draw */
        NmRenderPassBeginPayload rp1{};
        rp1.render_width = 256u; rp1.render_height = 128u; rp1.sample_count = 1u;
        rp1.color_count = 1u; rp1.render_mode = NM_RENDER_MODE_SYSMEM;
        rp1.colors[0].va = sys_va; rp1.colors[0].size_bytes = static_cast<uint64_t>(s_stride) * 128ULL;
        rp1.colors[0].width = 256u; rp1.colors[0].height = 128u; rp1.colors[0].stride_bytes = s_stride;
        rp1.colors[0].pixel_format = NM_FMT_BGRA8_UNORM; rp1.colors[0].layout = NM_LAYOUT_LINEAR;
        rp1.colors[0].load_action = NM_LOAD_ACTION_LOAD; rp1.colors[0].store_action = NM_STORE_ACTION_STORE;
        rp1.colors[0].sample_count = 1u;
        bb.add_cmd(NM_CMD_BEGIN_PASS, append_payload(bb.payload, rp1), sizeof(rp1));
        bb.add_cmd(NM_CMD_BIND_RENDER_PIPELINE, pso_off, sizeof(pso));
        bb.add_cmd(NM_CMD_DRAW_PRIMITIVES, 0u, 0u, NM_PRIM_TRIANGLE_LIST, (uint64_t)3ULL << 32u, 1ULL);
        bb.add_cmd(NM_CMD_END_PASS, 0u, 0u);

        /* BLIT_FILL + BLIT_CBUF */
        bb.add_cmd(NM_CMD_BLIT_FILL_BUFFER, 0u, 0u, buf_va, 256ULL, 0x11223344ULL);
        bb.add_cmd(NM_CMD_BLIT_COPY_BUFFER, 0u, 0u, buf_va, buf_va + 256ULL, 128ULL);

        const auto bytes = bb.finalize();
        int pf = 0;

        /* 1. Unarmed: 0 CP_REG_TO_MEM packets and profile_take returns 0. */
        {
            NmPm4SegmentedResult res{};
            const NmEmitStatus rc = nm_pm4_a830_emit_batch_inprocess(bytes.data(), bytes.size(), 0u, nullptr, &res);
            uint32_t bad_reg = 0u, bad_va = 0u;
            const uint32_t r2m = count_reg_to_mem(res.words, res.word_count, 0x08E7u, 0ULL, 0u, &bad_reg, &bad_va);
            NmPm4PassProfileEntry entries[8]{};
            uint32_t tot = 99u, bs = 0u, be = 0u;
            const uint32_t n = nm_pm4_a830_profile_take(entries, 8u, &tot, &bs, &be);
            if (rc != NM_EMIT_OK || r2m != 0u || n != 0u || tot != 0u || bs != UINT32_MAX || be != UINT32_MAX) {
                std::fprintf(stderr, "[FAIL] a830_prof_unarmed: rc=%d r2m=%u n=%u tot=%u bs=%u be=%u\n",
                             static_cast<int>(rc), r2m, n, tot, bs, be);
                ++pf;
            }
            nm_pm4_a830_result_free(&res);
        }

        /* 2. Invalid arm args (unaligned VA, max_slots < 2) must stay unarmed. */
        {
            nm_pm4_a830_profile_arm(0x30000004ULL, 64u);
            NmPm4SegmentedResult res{};
            const NmEmitStatus rc = nm_pm4_a830_emit_batch_inprocess(bytes.data(), bytes.size(), 0u, nullptr, &res);
            const uint32_t r2m = count_reg_to_mem(res.words, res.word_count, 0x08E7u, 0ULL, 0u, nullptr, nullptr);
            if (rc != NM_EMIT_OK || r2m != 0u) {
                std::fprintf(stderr, "[FAIL] a830_prof_unaligned_guard: rc=%d r2m=%u\n", static_cast<int>(rc), r2m);
                ++pf;
            }
            nm_pm4_a830_result_free(&res);

            nm_pm4_a830_profile_arm(0x30000000ULL, 1u);
            NmPm4SegmentedResult res2{};
            const NmEmitStatus rc2 = nm_pm4_a830_emit_batch_inprocess(bytes.data(), bytes.size(), 0u, nullptr, &res2);
            const uint32_t r2m2 = count_reg_to_mem(res2.words, res2.word_count, 0x08E7u, 0ULL, 0u, nullptr, nullptr);
            if (rc2 != NM_EMIT_OK || r2m2 != 0u) {
                std::fprintf(stderr, "[FAIL] a830_prof_small_slots_guard: rc=%d r2m=%u\n", static_cast<int>(rc2), r2m2);
                ++pf;
            }
            nm_pm4_a830_result_free(&res2);
        }

        /* 3. Armed: emits 64-bit CP_REG_TO_MEM targeting A830 CP_ALWAYS_ON_COUNTER (0x08E7). */
        {
            constexpr uint64_t kTsVa = 0x30000000ULL;
            constexpr uint32_t kMaxSlots = 64u;
            nm_pm4_a830_profile_arm(kTsVa, kMaxSlots);
            NmPm4SegmentedResult res{};
            const NmEmitStatus rc = nm_pm4_a830_emit_batch_inprocess(bytes.data(), bytes.size(), 0u, nullptr, &res);
            uint32_t bad_reg = 0u, bad_va = 0u;
            const uint32_t r2m = count_reg_to_mem(res.words, res.word_count, 0x08E7u, kTsVa, kMaxSlots, &bad_reg, &bad_va);
            NmPm4PassProfileEntry entries[8]{};
            uint32_t tot = 0u, bs = UINT32_MAX, be = UINT32_MAX;
            const uint32_t n = nm_pm4_a830_profile_take(entries, 8u, &tot, &bs, &be);
            /* Expect 4 entries (GMEM RP, SYSMEM RP, BLIT_FILL, BLIT_CBUF) and 10 slots (batch start/end + 4*2). */
            const bool shape_ok = (rc == NM_EMIT_OK) && (bad_reg == 0u) && (bad_va == 0u) &&
                                  (r2m == 10u) && (tot == 10u) && (bs == 0u) && (be == 9u) && (n == 4u);
            bool entries_ok = shape_ok;
            if (shape_ok) {
                entries_ok = entries_ok &&
                    entries[0].kind == 1u && entries[0].width == 192u && entries[0].height == 64u &&
                    entries[0].draws == 1u && entries[0].mrt == 1u && entries[0].tiles >= 1u &&
                    entries[0].c0_fmt == NM_FMT_BGRA8_UNORM &&
                    (entries[0].flags & (1u << 9)) != 0u &&  /* c0_store */
                    (entries[0].flags & (1u << 11)) != 0u && /* blend */
                    (entries[0].fs_stats & 0x3Fu) == 6u &&
                    ((entries[0].fs_stats >> 6u) & 0x3Fu) == 8u &&
                    (entries[0].fs_stats & (1u << 13u)) != 0u && /* W64 */
                    ((entries[0].fs_stats >> 17u) & 0xFFu) == 5u &&
                    entries[0].ts_start_slot < entries[0].ts_end_slot &&
                    entries[1].kind == 2u && entries[1].width == 256u && entries[1].height == 128u &&
                    (entries[1].flags & (1u << 8)) != 0u &&  /* c0_load */
                    entries[1].ts_start_slot < entries[1].ts_end_slot &&
                    entries[2].kind == 4u && entries[2].c0_fmt == 20u && entries[2].width == 256u &&
                    entries[3].kind == 4u && entries[3].c0_fmt == 21u && entries[3].width == 128u;
            }
            if (!entries_ok) {
                std::fprintf(stderr, "[FAIL] a830_prof_armed: rc=%d bad_reg=0x%x bad_va=%u r2m=%u tot=%u bs=%u be=%u n=%u\n",
                             static_cast<int>(rc), bad_reg, bad_va, r2m, tot, bs, be, n);
                ++pf;
            }
            nm_pm4_a830_result_free(&res);

            /* Second take must return 0, and next unarmed emit must emit 0 CP_REG_TO_MEM. */
            const uint32_t n2 = nm_pm4_a830_profile_take(entries, 8u, &tot, &bs, &be);
            NmPm4SegmentedResult res_after{};
            const NmEmitStatus rc_after = nm_pm4_a830_emit_batch_inprocess(bytes.data(), bytes.size(), 0u, nullptr, &res_after);
            const uint32_t r2m_after = count_reg_to_mem(res_after.words, res_after.word_count, 0x08E7u, 0ULL, 0u, nullptr, nullptr);
            if (n2 != 0u || rc_after != NM_EMIT_OK || r2m_after != 0u) {
                std::fprintf(stderr, "[FAIL] a830_prof_disarm: n2=%u rc=%d r2m=%u\n",
                             n2, static_cast<int>(rc_after), r2m_after);
                ++pf;
            }
            nm_pm4_a830_result_free(&res_after);
        }

        /* 4. Compute IB-boundary: armed profiler must never split between flush_cs_pipeline_and_pending()
         *    (SP_CS_BASE write) and CP_EXEC_CS / CP_EXEC_CS_INDIRECT. */
        {
            BatchBuilder cbb;
            const uint64_t cs_va = 0x21000000ULL;
            const uint64_t buf_va2 = 0x10500000ULL;
            const uint64_t ind_va = 0x10600000ULL;
            cbb.add_resource(cs_va, 4096ULL, NM_FMT_R32_UINT, 1024u, 1u, 4096u);
            cbb.add_resource(buf_va2, 4096ULL, NM_FMT_R32_UINT, 1024u, 1u, 4096u);
            /* Bind compute pipeline */
            cbb.add_cmd(NM_CMD_BIND_COMPUTE_PIPELINE, 0u, 0u, cs_va, 4ULL, 4ULL, 0ULL, 1ULL);
            cbb.cmds.back().resource_start = 0u;
            cbb.cmds.back().resource_count = 1u;
            /* Direct dispatch: [0]=gx|gy<<32, [1]=gz, [2]=lx|ly<<32, [3]=lz, [4]=bl_va */
            cbb.add_cmd(NM_CMD_DISPATCH_COMPUTE, 0u, 0u,
                        (uint64_t)4u | ((uint64_t)2u << 32u),
                        1ULL,
                        (uint64_t)8u | ((uint64_t)8u << 32u),
                        1ULL,
                        0ULL);
            /* Pad with buffer fills to force an IB boundary right before indirect dispatch */
            for (uint32_t fi = 0u; fi < 16u; ++fi) {
                cbb.add_cmd(NM_CMD_BLIT_FILL_BUFFER, 0u, 0u, buf_va2, 64ULL, fi);
            }
            /* Indirect dispatch near tight max_dwords_per_ib */
            cbb.add_cmd(NM_CMD_DISPATCH_COMPUTE_INDIRECT, 0u, 0u,
                        ind_va,
                        (uint64_t)8u | ((uint64_t)8u << 32u),
                        1ULL, 0ULL, 0ULL);
            const auto cbytes = cbb.finalize();

            constexpr uint64_t kTsVa = 0x30000000ULL;
            constexpr uint32_t kMaxSlots = 128u;
            NmPm4EmitConfig cfg{};
            cfg.max_dwords_per_ib = 256u; /* tight boundary forces multi-segment splits */
            nm_pm4_a830_profile_arm(kTsVa, kMaxSlots);
            NmPm4SegmentedResult cres{};
            const NmEmitStatus crc = nm_pm4_a830_emit_batch_inprocess(cbytes.data(), cbytes.size(), 0u, &cfg, &cres);
            NmPm4PassProfileEntry centries[32]{};
            uint32_t ctot = 0u, cbs = UINT32_MAX, cbe = UINT32_MAX;
            const uint32_t cn = nm_pm4_a830_profile_take(centries, 32u, &ctot, &cbs, &cbe);
            bool saw_direct = false, saw_indirect = false, exec_has_state = true;
            for (uint32_t ei = 0u; ei < cn; ++ei) {
                if (centries[ei].kind == 3u && centries[ei].ts_start_slot < centries[ei].ts_end_slot) saw_direct = true;
                if (centries[ei].kind == 5u && centries[ei].ts_start_slot < centries[ei].ts_end_slot) saw_indirect = true;
            }
            for (uint32_t s = 0u; s < cres.segment_count; ++s) {
                const uint32_t *sw = cres.words + cres.segments[s].word_offset;
                const uint32_t sn = cres.segments[s].word_count;
                bool has_exec = false, has_cs_base = false;
                uint32_t i = 0u;
                while (i < sn) {
                    const uint32_t h = sw[i];
                    const uint32_t ty = h >> 28u;
                    if (ty == 7u) {
                        const uint32_t op = (h >> 16u) & 0x7Fu;
                        if (op == NMV2_CP_EXEC_CS || op == NMV2_CP_EXEC_CS_INDIRECT) has_exec = true;
                        i += 1u + (h & 0x7FFFu);
                    } else if (ty == 4u) {
                        const uint32_t base = (h >> 8u) & 0x3FFFFu;
                        const uint32_t cnt = h & 0x7Fu;
                        if (NMV2_REG_A6XX_SP_CS_BASE >= base && NMV2_REG_A6XX_SP_CS_BASE < base + cnt) {
                            has_cs_base = true;
                        }
                        i += 1u + cnt;
                    } else {
                        ++i;
                    }
                }
                if (has_exec && !has_cs_base) exec_has_state = false;
            }
            if (crc != NM_EMIT_OK || !saw_direct || !saw_indirect || !exec_has_state || cres.segment_count < 2u) {
                std::fprintf(stderr,
                             "[FAIL] a830_prof_compute_ib_boundary: rc=%d segs=%u dir=%d ind=%d state=%d cn=%u\n",
                             static_cast<int>(crc), cres.segment_count, saw_direct ? 1 : 0,
                             saw_indirect ? 1 : 0, exec_has_state ? 1 : 0, cn);
                ++pf;
            }
            nm_pm4_a830_result_free(&cres);
        }

        if (pf == 0) {
            std::printf("[PASS] a830_pass_profiler: 0x08E7 64-bit REG_TO_MEM, unarmed=0, disarm=ok, compute_ib_boundary=ok\n");
        }
        failures += pf;
    }
    /* W3: GMEM sync reduction & NMV2_A830_LEGACY_GMEM_SYNC=1 rollback verification. */
    {
        auto count_pkt7 = [](const uint32_t *words, uint32_t n, uint32_t op) -> uint32_t {
            uint32_t cnt_hits = 0u;
            uint32_t i = 0u;
            while (i < n) {
                const uint32_t h = words[i];
                const uint32_t type = h >> 28u;
                if (type == 7u) {
                    if (((h >> 16u) & 0x7Fu) == op) ++cnt_hits;
                    i += 1u + (h & 0x7FFFu);
                } else if (type == 4u) {
                    i += 1u + (h & 0x7Fu);
                } else {
                    ++i;
                }
            }
            return cnt_hits;
        };
        auto count_event = [](const uint32_t *words, uint32_t n, uint32_t ev) -> uint32_t {
            uint32_t hits = 0u;
            uint32_t i = 0u;
            while (i < n) {
                const uint32_t h = words[i];
                const uint32_t type = h >> 28u;
                if (type == 7u) {
                    const uint32_t op = (h >> 16u) & 0x7Fu;
                    const uint32_t cnt = h & 0x7FFFu;
                    if (op == NMV2_CP_EVENT_WRITE7 && cnt >= 1u && i + 1u < n &&
                        (words[i + 1u] & 0xFFu) == (ev & 0xFFu)) {
                        ++hits;
                    }
                    i += 1u + cnt;
                } else if (type == 4u) {
                    i += 1u + (h & 0x7Fu);
                } else {
                    ++i;
                }
            }
            return hits;
        };
        auto count_reg_writes = [](const uint32_t *words, uint32_t n, uint32_t reg) -> uint32_t {
            uint32_t hits = 0u;
            uint32_t i = 0u;
            while (i < n) {
                const uint32_t h = words[i];
                const uint32_t type = h >> 28u;
                if (type == 4u) {
                    const uint32_t base = (h >> 8u) & 0x3FFFFu;
                    const uint32_t cnt = h & 0x7Fu;
                    if (reg >= base && reg < base + cnt) ++hits;
                    i += 1u + cnt;
                } else if (type == 7u) {
                    i += 1u + (h & 0x7FFFu);
                } else {
                    ++i;
                }
            }
            return hits;
        };

        auto make_3gmem_batch = [&](bool barrier_between_0_and_1) -> std::vector<uint8_t> {
            BatchBuilder bb;
            const uint32_t w = 192u, h = 64u, stride = w * 4u;
            const uint64_t sz = static_cast<uint64_t>(stride) * h;
            for (uint32_t k = 0u; k < 3u; ++k) {
                bb.add_resource(0x10000000ULL + k * 0x100000ULL, sz, NM_FMT_BGRA8_UNORM, w, h, stride);
            }
            NmRenderPipelinePayload pso{};
            pso.vs_instrlen = 1u; pso.fs_instrlen = 1u;
            pso.vs_full_regs = 4u; pso.fs_full_regs = 4u;
            pso.vs_va = 0x20000000ULL; pso.fs_va = 0x20001000ULL;
            pso.vs_out_count = 1u; pso.mrt0_format = NM_FMT_BGRA8_UNORM;
            pso.color_write_mask = 0xFu; pso.ps_output_regid = 0u; pso.sample_count = 1u;
            const uint32_t pso_off = append_payload(bb.payload, pso);
            for (uint32_t k = 0u; k < 3u; ++k) {
                if (barrier_between_0_and_1 && k == 1u) {
                    NmCommandRecord bar{};
                    bar.opcode = NM_CMD_BARRIER;
                    bar.flags = NM_CMD_FLAG_REQUIRES_CACHE_FLUSH | NM_CMD_FLAG_REQUIRES_CACHE_INVALIDATE;
                    bar.inline_args[0] = static_cast<uint64_t>(NM_STAGE_COLOR_OUTPUT);
                    bar.inline_args[1] = static_cast<uint64_t>(NM_STAGE_FRAGMENT);
                    bar.inline_args[2] = 1ULL;
                    bb.cmds.push_back(bar);
                }
                NmRenderPassBeginPayload rp{};
                rp.render_width = w; rp.render_height = h; rp.sample_count = 1u;
                rp.color_count = 1u; rp.render_mode = NM_RENDER_MODE_GMEM;
                rp.colors[0].va = 0x10000000ULL + k * 0x100000ULL;
                rp.colors[0].size_bytes = sz;
                rp.colors[0].width = w; rp.colors[0].height = h; rp.colors[0].stride_bytes = stride;
                rp.colors[0].pixel_format = NM_FMT_BGRA8_UNORM; rp.colors[0].layout = NM_LAYOUT_LINEAR;
                rp.colors[0].load_action = NM_LOAD_ACTION_CLEAR; rp.colors[0].store_action = NM_STORE_ACTION_STORE;
                rp.colors[0].sample_count = 1u;
                bb.add_cmd(NM_CMD_BEGIN_PASS, append_payload(bb.payload, rp), sizeof(rp));
                bb.add_cmd(NM_CMD_BIND_RENDER_PIPELINE, pso_off, sizeof(pso));
                bb.add_cmd(NM_CMD_DRAW_PRIMITIVES, 0u, 0u, NM_PRIM_TRIANGLE_LIST, (uint64_t)3ULL << 32u, 1ULL);
                bb.add_cmd(NM_CMD_END_PASS, 0u, 0u);
            }
            return bb.finalize();
        };

        int wf = 0;
        if (nmv2_pm4_legacy_gmem_sync_from_env(nullptr) ||
            nmv2_pm4_legacy_gmem_sync_from_env("") ||
            nmv2_pm4_legacy_gmem_sync_from_env("0") ||
            !nmv2_pm4_legacy_gmem_sync_from_env("1")) {
            std::fprintf(stderr, "[FAIL] w3_gmem_sync_env_table\n");
            ++wf;
        }

        const auto b3 = make_3gmem_batch(false);
        const auto b3_bar = make_3gmem_batch(true);

        /* Fast path (default, env unset). */
        unsetenv("NMV2_A830_LEGACY_GMEM_SYNC");
        nmv2_pm4_test_reset_env_caches();
        NmPm4SegmentedResult fast_res{};
        const NmEmitStatus fast_rc = nm_pm4_a830_emit_batch_inprocess(b3.data(), b3.size(), 0u, nullptr, &fast_res);
        const uint32_t fast_inv7 = count_event(fast_res.words, fast_res.word_count, NMV2_EV_CACHE_INVALIDATE7);
        const uint32_t fast_wfi  = count_pkt7(fast_res.words, fast_res.word_count, NMV2_CP_WAIT_FOR_IDLE);
        const uint32_t fast_wmw  = count_pkt7(fast_res.words, fast_res.word_count, NMV2_CP_WAIT_MEM_WRITES);
        const uint32_t fast_ccu  = count_reg_writes(fast_res.words, fast_res.word_count, NMV2_REG_A8XX_RB_CCU_CACHE_CNTL);
        const uint32_t fast_th   = count_pkt7(fast_res.words, fast_res.word_count, NMV2_CP_THREAD_CONTROL);
        nm_pm4_a830_result_free(&fast_res);

        /* Fast path with RB->FS barrier between pass 0 and pass 1. */
        NmPm4SegmentedResult bar_res{};
        const NmEmitStatus bar_rc = nm_pm4_a830_emit_batch_inprocess(b3_bar.data(), b3_bar.size(), 0u, nullptr, &bar_res);
        const uint32_t bar_inv7 = count_event(bar_res.words, bar_res.word_count, NMV2_EV_CACHE_INVALIDATE7);
        const uint32_t bar_ccu  = count_reg_writes(bar_res.words, bar_res.word_count, NMV2_REG_A8XX_RB_CCU_CACHE_CNTL);
        nm_pm4_a830_result_free(&bar_res);

        /* Legacy rollback path (NMV2_A830_LEGACY_GMEM_SYNC=1). */
        setenv("NMV2_A830_LEGACY_GMEM_SYNC", "1", 1);
        nmv2_pm4_test_reset_env_caches();
        NmPm4SegmentedResult leg_res{};
        const NmEmitStatus leg_rc = nm_pm4_a830_emit_batch_inprocess(b3.data(), b3.size(), 0u, nullptr, &leg_res);
        const uint32_t leg_inv7 = count_event(leg_res.words, leg_res.word_count, NMV2_EV_CACHE_INVALIDATE7);
        const uint32_t leg_wfi  = count_pkt7(leg_res.words, leg_res.word_count, NMV2_CP_WAIT_FOR_IDLE);
        const uint32_t leg_wmw  = count_pkt7(leg_res.words, leg_res.word_count, NMV2_CP_WAIT_MEM_WRITES);
        const uint32_t leg_ccu  = count_reg_writes(leg_res.words, leg_res.word_count, NMV2_REG_A8XX_RB_CCU_CACHE_CNTL);
        const uint32_t leg_th   = count_pkt7(leg_res.words, leg_res.word_count, NMV2_CP_THREAD_CONTROL);
        nm_pm4_a830_result_free(&leg_res);

        /* A2D clear fast vs legacy: drops RESOLVE_CLEAN, opposite CCU clean, and WMW. */
        auto emit_color_clear = [&](uint32_t *out_res_cl, uint32_t *out_d_cl,
                                    uint32_t *out_c_cl, uint32_t *out_wmw, uint32_t *out_inv7) -> bool {
            std::vector<uint32_t> words(512u, 0u);
            nmv2_bo_t ib_bo{1ULL, 0x20000000ULL, words.size() * 4ULL};
            nmv2_bo_t rt_bo{2ULL, 0x30000000ULL, 64u * 64u * 4u};
            nmv2_pm4_stream_t s{};
            if (nmv2_pm4_init(&s, words.data(), static_cast<uint32_t>(words.size()), &ib_bo, ib_bo.iova) != NMV2_OK) {
                return false;
            }
            nmv2_surface_desc_t surf{};
            surf.bo = &rt_bo; surf.width = 64u; surf.height = 64u; surf.stride_bytes = 256u;
            surf.format = NMV2_FMT_BGRA8_UNORM; surf.sample_count = 1u;
            nmv2_rect_t r{0u, 0u, 64u, 64u};
            float cc[4] = {0.0f, 0.0f, 0.0f, 1.0f};
            if (nmv2_pm4_emit_clear_2d(&s, &surf, &r, cc) != NMV2_OK) return false;
            *out_res_cl = count_event(words.data(), s.word_count, NMV2_EV_CCU_RESOLVE_CLEAN);
            *out_d_cl   = count_event(words.data(), s.word_count, NMV2_EV_CCU_CLEAN_DEPTH);
            *out_c_cl   = count_event(words.data(), s.word_count, NMV2_EV_CCU_CLEAN_COLOR);
            *out_wmw    = count_pkt7(words.data(), s.word_count, NMV2_CP_WAIT_MEM_WRITES);
            *out_inv7   = count_event(words.data(), s.word_count, NMV2_EV_CACHE_INVALIDATE7);
            return true;
        };
        uint32_t lr = 0, ld = 0, lc = 0, lw = 0, li = 0;
        const bool cl_leg_ok = emit_color_clear(&lr, &ld, &lc, &lw, &li);
        unsetenv("NMV2_A830_LEGACY_GMEM_SYNC");
        nmv2_pm4_test_reset_env_caches();
        uint32_t fr = 0, fd = 0, fc = 0, fw = 0, fi = 0;
        const bool cl_fast_ok = emit_color_clear(&fr, &fd, &fc, &fw, &fi);

        const bool gmem_ok =
            (fast_rc == NM_EMIT_OK) && (leg_rc == NM_EMIT_OK) && (bar_rc == NM_EMIT_OK) &&
            (fast_inv7 == 1u) && (leg_inv7 == 3u) &&
            (fast_wfi < leg_wfi) && (fast_wmw < leg_wmw) &&
            (fast_ccu < leg_ccu) && (fast_th < leg_th) &&
            (bar_inv7 == 2u) && (bar_ccu == fast_ccu);
        const bool clear_ok =
            cl_leg_ok && cl_fast_ok &&
            (lr == 1u && ld == 1u && lw == 1u) &&
            (fr == 0u && fd == 0u && fc == 1u && fw == 0u && fi == 1u);
        if (!gmem_ok || !clear_ok) {
            std::fprintf(stderr,
                "[FAIL] w3_gmem_sync: fast(inv7=%u wfi=%u wmw=%u ccu=%u th=%u) "
                "bar(inv7=%u ccu=%u) leg(inv7=%u wfi=%u wmw=%u ccu=%u th=%u) "
                "clr_fast(r=%u d=%u c=%u w=%u i=%u) clr_leg(r=%u d=%u c=%u w=%u i=%u)\n",
                fast_inv7, fast_wfi, fast_wmw, fast_ccu, fast_th,
                bar_inv7, bar_ccu,
                leg_inv7, leg_wfi, leg_wmw, leg_ccu, leg_th,
                fr, fd, fc, fw, fi, lr, ld, lc, lw, li);
            ++wf;
        } else {
            std::printf("[PASS] w3_gmem_sync: inv7 %u->%u wfi %u->%u wmw %u->%u ccu %u->%u th %u->%u "
                        "(bar inv7=%u ccu=%u, clear -3 sync ops)\n",
                        leg_inv7, fast_inv7, leg_wfi, fast_wfi, leg_wmw, fast_wmw,
                        leg_ccu, fast_ccu, leg_th, fast_th, bar_inv7, bar_ccu);
        }

        /* W3 review regressions:
         * 1. Exact dword count of nmv2_pm4_emit_gmem_region_exit fits within 64-dword reserve.
         * 2. HOST/full-CCU barrier, SIGNAL_FENCE, and PRESENT_SCANOUT after a deferred GMEM pass
         *    must fully restore all GMEM binning/mode registers (not just CCU/VPC) without
         *    duplicating CACHE_INVALIDATE7. */
        {
            std::vector<uint32_t> ew(128u, 0u);
            nmv2_bo_t ebo{1ULL, 0x20000000ULL, ew.size() * 4ULL};
            nmv2_pm4_stream_t es{};
            bool exit_sz_ok =
                (nmv2_pm4_init(&es, ew.data(), static_cast<uint32_t>(ew.size()), &ebo, ebo.iova) == NMV2_OK) &&
                (nmv2_pm4_emit_gmem_region_exit(&es, true) == NMV2_OK) &&
                (es.word_count == 57u) && (es.word_count <= 64u);
            uint32_t dw_uche = es.word_count;
            uint32_t dw_nouche = 0u;
            if (exit_sz_ok) {
                nmv2_pm4_stream_t es2{};
                exit_sz_ok =
                    (nmv2_pm4_init(&es2, ew.data(), static_cast<uint32_t>(ew.size()), &ebo, ebo.iova) == NMV2_OK) &&
                    (nmv2_pm4_emit_gmem_region_exit(&es2, false) == NMV2_OK) &&
                    (es2.word_count == 52u) && (es2.word_count <= 64u);
                dw_nouche = es2.word_count;
            }
            if (!exit_sz_ok) {
                std::fprintf(stderr, "[FAIL] w3_gmem_exit_size: dw_uche=%u dw_nouche=%u (want 57/52 <= 64)\n",
                             dw_uche, dw_nouche);
                ++wf;
            }

            auto make_gmem_then_cmd = [&](uint32_t tail_op) -> std::vector<uint8_t> {
                BatchBuilder bb;
                const uint32_t w = 192u, h = 64u, stride = w * 4u;
                const uint64_t sz = static_cast<uint64_t>(stride) * h;
                bb.add_resource(0x10000000ULL, sz, NM_FMT_BGRA8_UNORM, w, h, stride);
                NmRenderPipelinePayload pso{};
                pso.vs_instrlen = 1u; pso.fs_instrlen = 1u;
                pso.vs_full_regs = 4u; pso.fs_full_regs = 4u;
                pso.vs_va = 0x20000000ULL; pso.fs_va = 0x20001000ULL;
                pso.vs_out_count = 1u; pso.mrt0_format = NM_FMT_BGRA8_UNORM;
                pso.color_write_mask = 0xFu; pso.ps_output_regid = 0u; pso.sample_count = 1u;
                const uint32_t pso_off = append_payload(bb.payload, pso);
                NmRenderPassBeginPayload rp{};
                rp.render_width = w; rp.render_height = h; rp.sample_count = 1u;
                rp.color_count = 1u; rp.render_mode = NM_RENDER_MODE_GMEM;
                rp.colors[0].va = 0x10000000ULL; rp.colors[0].size_bytes = sz;
                rp.colors[0].width = w; rp.colors[0].height = h; rp.colors[0].stride_bytes = stride;
                rp.colors[0].pixel_format = NM_FMT_BGRA8_UNORM; rp.colors[0].layout = NM_LAYOUT_LINEAR;
                rp.colors[0].load_action = NM_LOAD_ACTION_CLEAR; rp.colors[0].store_action = NM_STORE_ACTION_STORE;
                rp.colors[0].sample_count = 1u;
                bb.add_cmd(NM_CMD_BEGIN_PASS, append_payload(bb.payload, rp), sizeof(rp));
                bb.add_cmd(NM_CMD_BIND_RENDER_PIPELINE, pso_off, sizeof(pso));
                bb.add_cmd(NM_CMD_DRAW_PRIMITIVES, 0u, 0u, NM_PRIM_TRIANGLE_LIST, (uint64_t)3ULL << 32u, 1ULL);
                bb.add_cmd(NM_CMD_END_PASS, 0u, 0u);
                NmCommandRecord tail{};
                tail.opcode = tail_op;
                if (tail_op == NM_CMD_BARRIER) {
                    tail.flags = NM_CMD_FLAG_REQUIRES_CACHE_FLUSH | NM_CMD_FLAG_REQUIRES_CACHE_INVALIDATE;
                    tail.inline_args[0] = static_cast<uint64_t>(NM_STAGE_COLOR_OUTPUT);
                    tail.inline_args[1] = static_cast<uint64_t>(NM_STAGE_HOST);
                    tail.inline_args[2] = 1ULL | 16ULL;
                }
                bb.cmds.push_back(tail);
                return bb.finalize();
            };

            const uint32_t tail_ops[3] = {
                NM_CMD_BARRIER, NM_CMD_SIGNAL_FENCE, NM_CMD_PRESENT_SCANOUT
            };
            const char *tail_names[3] = { "host_barrier", "signal_fence", "present_scanout" };
            for (int ti = 0; ti < 3; ++ti) {
                const auto tb = make_gmem_then_cmd(tail_ops[ti]);
                NmPm4SegmentedResult tres{};
                const NmEmitStatus trc =
                    nm_pm4_a830_emit_batch_inprocess(tb.data(), tb.size(), 0u, nullptr, &tres);
                const uint32_t vis_ovr = count_pkt7(tres.words, tres.word_count, NMV2_CP_SET_VISIBILITY_OVERRIDE);
                const uint32_t vsc_bin = count_reg_writes(tres.words, tres.word_count, NMV2_REG_A8XX_VSC_BIN_SIZE);
                const uint32_t rb_buf  = count_reg_writes(tres.words, tres.word_count, NMV2_REG_A7XX_RB_BUFFER_CNTL);
                const uint32_t rb_clr  = count_reg_writes(tres.words, tres.word_count, NMV2_REG_A7XX_RB_CLEAR_TARGET);
                const uint32_t inv7    = count_event(tres.words, tres.word_count, NMV2_EV_CACHE_INVALIDATE7);
                const bool ok = (trc == NM_EMIT_OK) &&
                    (vis_ovr >= 2u) && (vsc_bin >= 2u) && (rb_buf >= 2u) && (rb_clr >= 2u) &&
                    (inv7 == 1u);
                if (!ok) {
                    std::fprintf(stderr,
                        "[FAIL] w3_gmem_exit_%s: rc=%d vis_ovr=%u vsc_bin=%u rb_buf=%u rb_clr=%u inv7=%u\n",
                        tail_names[ti], static_cast<int>(trc), vis_ovr, vsc_bin, rb_buf, rb_clr, inv7);
                    ++wf;
                }
                nm_pm4_a830_result_free(&tres);
            }
            if (wf == 0) {
                std::printf("[PASS] w3_gmem_exit_full_reset: size=%u/%u<=64, "
                            "host_barrier/signal_fence/present_scanout reset all binning regs with 1x inv7\n",
                            dw_uche, dw_nouche);
            }
        }
        failures += wf;
    }
    /* W3 opt A/B1: pure LOAD+STORE scissor active_bin crop + large LOAD+STORE SYSMEM routing + sc=WxH profiler tag. */
    {
        auto count_marker = [](const uint32_t *words, uint32_t n, uint32_t marker) -> uint32_t {
            uint32_t hits = 0u;
            uint32_t i = 0u;
            while (i < n) {
                const uint32_t h = words[i];
                const uint32_t ty = h >> 28u;
                if (ty == 7u) {
                    const uint32_t op = (h >> 16u) & 0x7Fu;
                    const uint32_t cnt = h & 0x7FFFu;
                    if (op == NMV2_CP_SET_MARKER && cnt >= 1u && i + 1u < n &&
                        (words[i + 1u] & 0x7Fu) == (marker & 0x7Fu)) {
                        ++hits;
                    }
                    i += 1u + cnt;
                } else if (ty == 4u) {
                    i += 1u + (h & 0x7Fu);
                } else {
                    ++i;
                }
            }
            return hits;
        };
        auto run_ws_case = [&](uint16_t load_act, bool fb_fetch, bool blend, uint32_t draws,
                               bool set_vp, uint32_t sc_x, uint32_t sc_y, uint32_t sc_w, uint32_t sc_h,
                               uint32_t *out_tiles_emitted, uint64_t *out_gmem, uint64_t *out_sysmem,
                               NmPm4PassProfileEntry *out_prof) -> bool {
            BatchBuilder bb;
            const uint32_t w = 3200u, h = 2136u, stride = w * 4u;
            const uint64_t sz = static_cast<uint64_t>(stride) * h;
            bb.add_resource(0x10000000ULL, sz, NM_FMT_BGRA8_UNORM, w, h, stride);
            NmRenderPassBeginPayload rp{};
            rp.render_width = w; rp.render_height = h; rp.sample_count = 1u;
            rp.color_count = 1u; rp.render_mode = NM_RENDER_MODE_GMEM;
            rp.colors[0].va = 0x10000000ULL; rp.colors[0].size_bytes = sz;
            rp.colors[0].width = w; rp.colors[0].height = h; rp.colors[0].stride_bytes = stride;
            rp.colors[0].pixel_format = NM_FMT_BGRA8_UNORM; rp.colors[0].layout = NM_LAYOUT_LINEAR;
            rp.colors[0].load_action = load_act; rp.colors[0].store_action = NM_STORE_ACTION_STORE;
            rp.colors[0].sample_count = 1u;
            bb.add_cmd(NM_CMD_BEGIN_PASS, append_payload(bb.payload, rp), sizeof(rp));
            NmRenderPipelinePayload pl{};
            pl.vs_va = 0x20000000ULL; pl.fs_va = 0x20001000ULL;
            pl.vs_instrlen = 1u; pl.fs_instrlen = 2u;
            pl.vs_full_regs = 4u; pl.fs_full_regs = 8u;
            pl.vs_out_count = 1u; pl.mrt0_format = NM_FMT_BGRA8_UNORM;
            pl.blend_enable = blend ? 1u : 0u;
            pl.fs_flags = fb_fetch ? (1u << 8u) : 0u;
            pl.color_write_mask = 0xFu; pl.ps_output_regid = 0u; pl.sample_count = 1u;
            bb.add_cmd(NM_CMD_BIND_RENDER_PIPELINE, append_payload(bb.payload, pl), sizeof(pl));
            if (set_vp) {
                NmViewportScissorPayload vp{};
                vp.origin_x = 0.0f; vp.origin_y = 0.0f;
                vp.width = static_cast<float>(w); vp.height = static_cast<float>(h);
                vp.znear = 0.0f; vp.zfar = 1.0f;
                vp.scissor_x = sc_x; vp.scissor_y = sc_y; vp.scissor_w = sc_w; vp.scissor_h = sc_h;
                vp.viewport_count = 1u;
                bb.add_cmd(NM_CMD_SET_VIEWPORT_SCISSOR, append_payload(bb.payload, vp), sizeof(vp));
            }
            for (uint32_t d = 0u; d < draws; ++d) {
                bb.add_cmd(NM_CMD_DRAW_PRIMITIVES, 0u, 0u, NM_PRIM_TRIANGLE_LIST, (uint64_t)3ULL << 32u, 1ULL);
            }
            bb.add_cmd(NM_CMD_END_PASS, 0u, 0u);
            const auto bytes = bb.finalize();
            nm_pm4_a830_reset_pass_emit_stats();
            if (out_prof) nm_pm4_a830_profile_arm(0x30000000ULL, 64u);
            NmPm4SegmentedResult res{};
            const NmEmitStatus rc = nm_pm4_a830_emit_batch_inprocess(bytes.data(), bytes.size(), 0u, nullptr, &res);
            NmPm4PassEmitStats st{};
            nm_pm4_a830_get_pass_emit_stats(&st);
            if (out_prof) {
                uint32_t tot = 0u, bs = 0u, be = 0u;
                (void)nm_pm4_a830_profile_take(out_prof, 1u, &tot, &bs, &be);
            }
            *out_tiles_emitted = count_marker(res.words, res.word_count, NMV2_RM6_BIN_RENDER_START);
            *out_gmem = st.gmem_emitted;
            *out_sysmem = st.sysmem_emitted;
            nm_pm4_a830_result_free(&res);
            return rc == NM_EMIT_OK;
        };

        int sf = 0;
        unsetenv("NMV2_A830_DISABLE_SCISSOR_CROP");
        unsetenv("NMV2_A830_ALLOW_LARGE_SYSMEM_FB_FETCH");
        nmv2_a830_test_reset_env_caches();

        uint32_t tiles = 0u; uint64_t gm = 0u, sy = 0u;
        NmPm4PassProfileEntry pe{};
        /* 1. Pure LOAD+STORE 78x78 scissor -> 1 tile (not 20) + profiler sc=78x78 */
        const bool c1 = run_ws_case(NM_LOAD_ACTION_LOAD, true, true, 4u, true, 100u, 100u, 78u, 78u, &tiles, &gm, &sy, &pe) &&
                        gm == 1ULL && tiles == 1u && pe.tiles == 1u &&
                        (pe.flags & (1u << 13)) != 0u && pe.sc_w == 78u && pe.sc_h == 78u;
        /* 2. Cross-tile scissor (straddles x=960) -> 2 tiles */
        const bool c2 = run_ws_case(NM_LOAD_ACTION_LOAD, true, true, 4u, true, 950u, 100u, 40u, 40u, &tiles, &gm, &sy, nullptr) &&
                        gm == 1ULL && tiles == 2u;
        /* 3. LOAD_CLEAR with 78x78 scissor -> NOT cropped (20 tiles) */
        const bool c3 = run_ws_case(NM_LOAD_ACTION_CLEAR, true, true, 4u, true, 100u, 100u, 78u, 78u, &tiles, &gm, &sy, nullptr) &&
                        gm == 1ULL && tiles == 20u;
        /* 4. DONT_CARE+STORE with 78x78 scissor -> NOT cropped (20 tiles) */
        const bool c4 = run_ws_case(NM_LOAD_ACTION_DONT_CARE, true, true, 4u, true, 100u, 100u, 78u, 78u, &tiles, &gm, &sy, nullptr) &&
                        gm == 1ULL && tiles == 20u;
        /* 5. No explicit viewport/scissor -> NOT cropped (20 tiles when kept in GMEM;
         * default Turbo routes large full-screen fb_fetch to SYSMEM). */
        const bool c5_sys = run_ws_case(NM_LOAD_ACTION_LOAD, true, true, 4u, false, 0u, 0u, 0u, 0u, &tiles, &gm, &sy, nullptr) &&
                            sy == 1ULL && gm == 0ULL;
        setenv("NMV2_A830_FB_FETCH_FORCE_GMEM", "1", 1);
        nmv2_a830_test_reset_env_caches();
        const bool c5_gmem = run_ws_case(NM_LOAD_ACTION_LOAD, true, true, 4u, false, 0u, 0u, 0u, 0u, &tiles, &gm, &sy, nullptr) &&
                             gm == 1ULL && tiles == 20u;
        const bool c5 = c5_sys && c5_gmem;
        unsetenv("NMV2_A830_FB_FETCH_FORCE_GMEM");
        nmv2_a830_test_reset_env_caches();
        /* 6. Off-screen scissor -> 0 active tiles (0 BIN_RENDER_START) */
        const bool c6 = run_ws_case(NM_LOAD_ACTION_LOAD, true, true, 4u, true, 4000u, 100u, 50u, 50u, &tiles, &gm, &sy, nullptr) &&
                        gm == 1ULL && tiles == 0u;
        /* 7. Large !fb_fetch LOAD+STORE draws=12 full-screen -> SYSMEM (opt B1) */
        const bool c7 = run_ws_case(NM_LOAD_ACTION_LOAD, false, true, 12u, true, 0u, 0u, 3200u, 2136u, &tiles, &gm, &sy, nullptr) &&
                        sy == 1ULL && gm == 0ULL;
        /* 8. Large fb_fetch LOAD+STORE draws=12 full-screen -> default SYSMEM (W3 Turbo) */
        const bool c8 = run_ws_case(NM_LOAD_ACTION_LOAD, true, true, 12u, true, 0u, 0u, 3200u, 2136u, &tiles, &gm, &sy, nullptr) &&
                        sy == 1ULL && gm == 0ULL;
        /* 9. NMV2_A830_DISABLE_SCISSOR_CROP=1 restores 20 tiles on 78x78 scissor (when kept in GMEM) */
        setenv("NMV2_A830_DISABLE_SCISSOR_CROP", "1", 1);
        setenv("NMV2_A830_FB_FETCH_FORCE_GMEM", "1", 1);
        nmv2_a830_test_reset_env_caches();
        nmv2_pm4_test_reset_env_caches();
        const bool c9 = run_ws_case(NM_LOAD_ACTION_LOAD, true, true, 4u, true, 100u, 100u, 78u, 78u, &tiles, &gm, &sy, nullptr) &&
                        gm == 1ULL && tiles == 20u;
        /* 10. NMV2_A830_FB_FETCH_FORCE_GMEM=1 rolls back large fb_fetch draws=12 to GMEM (20 tiles) */
        unsetenv("NMV2_A830_DISABLE_SCISSOR_CROP");
        setenv("NMV2_A830_FB_FETCH_FORCE_GMEM", "1", 1);
        nmv2_a830_test_reset_env_caches();
        nmv2_pm4_test_reset_env_caches();
        const bool c10 = run_ws_case(NM_LOAD_ACTION_LOAD, true, true, 12u, true, 0u, 0u, 3200u, 2136u, &tiles, &gm, &sy, nullptr) &&
                         gm == 1ULL && tiles == 20u;
        /* 11. NMV2_A830_ALLOW_LARGE_SYSMEM_FB_FETCH=0 also rolls back to GMEM (20 tiles) */
        unsetenv("NMV2_A830_FB_FETCH_FORCE_GMEM");
        setenv("NMV2_A830_ALLOW_LARGE_SYSMEM_FB_FETCH", "0", 1);
        nmv2_a830_test_reset_env_caches();
        const bool c11 = run_ws_case(NM_LOAD_ACTION_LOAD, true, true, 12u, true, 0u, 0u, 3200u, 2136u, &tiles, &gm, &sy, nullptr) &&
                         gm == 1ULL && tiles == 20u;
        unsetenv("NMV2_A830_ALLOW_LARGE_SYSMEM_FB_FETCH");
        nmv2_a830_test_reset_env_caches();
        nmv2_pm4_test_reset_env_caches();

        /* 12. Verify gmem_tile_clipped_rect shrinks LOAD/STORE inside tile 0 to 16x4-aligned
         * sub-rect (96,100)..(191,179) while keeping RB_WINDOW_OFFSET=(0,0) bin-aligned,
         * and verify NMV2_BARRIER_FB_FETCH emits CCU_FLUSH_COLOR -> CACHE_CLEAN ->
         * CACHE_INVALIDATE7 -> WMW -> WFI in exact order. */
        bool c12 = false;
        bool c13 = false;
        {
            BatchBuilder bb;
            const uint32_t w = 3200u, h = 2136u, stride = w * 4u;
            const uint64_t sz = static_cast<uint64_t>(stride) * h;
            bb.add_resource(0x10000000ULL, sz, NM_FMT_BGRA8_UNORM, w, h, stride);
            NmRenderPassBeginPayload rp{};
            rp.render_width = w; rp.render_height = h; rp.sample_count = 1u;
            rp.color_count = 1u; rp.render_mode = NM_RENDER_MODE_GMEM;
            rp.colors[0].va = 0x10000000ULL; rp.colors[0].size_bytes = sz;
            rp.colors[0].width = w; rp.colors[0].height = h; rp.colors[0].stride_bytes = stride;
            rp.colors[0].pixel_format = NM_FMT_BGRA8_UNORM; rp.colors[0].layout = NM_LAYOUT_LINEAR;
            rp.colors[0].load_action = NM_LOAD_ACTION_LOAD; rp.colors[0].store_action = NM_STORE_ACTION_STORE;
            rp.colors[0].sample_count = 1u;
            bb.add_cmd(NM_CMD_BEGIN_PASS, append_payload(bb.payload, rp), sizeof(rp));
            NmRenderPipelinePayload pl{};
            pl.vs_va = 0x20000000ULL; pl.fs_va = 0x20001000ULL;
            pl.vs_instrlen = 1u; pl.fs_instrlen = 2u;
            pl.vs_full_regs = 4u; pl.fs_full_regs = 8u;
            pl.vs_out_count = 1u; pl.mrt0_format = NM_FMT_BGRA8_UNORM;
            pl.blend_enable = 1u;
            pl.fs_flags = (1u << 8u);
            pl.color_write_mask = 0xFu; pl.ps_output_regid = 0u; pl.sample_count = 1u;
            bb.add_cmd(NM_CMD_BIND_RENDER_PIPELINE, append_payload(bb.payload, pl), sizeof(pl));
            NmViewportScissorPayload vp{};
            vp.origin_x = 0.0f; vp.origin_y = 0.0f;
            vp.width = static_cast<float>(w); vp.height = static_cast<float>(h);
            vp.znear = 0.0f; vp.zfar = 1.0f;
            vp.scissor_x = 100u; vp.scissor_y = 100u; vp.scissor_w = 78u; vp.scissor_h = 78u;
            vp.viewport_count = 1u;
            bb.add_cmd(NM_CMD_SET_VIEWPORT_SCISSOR, append_payload(bb.payload, vp), sizeof(vp));
            bb.add_cmd(NM_CMD_DRAW_PRIMITIVES, 0u, 0u, NM_PRIM_TRIANGLE_LIST, (uint64_t)3ULL << 32u, 1ULL);
            bb.add_cmd(NM_CMD_END_PASS, 0u, 0u);
            const auto bytes = bb.finalize();
            NmPm4SegmentedResult res{};
            if (nm_pm4_a830_emit_batch_inprocess(bytes.data(), bytes.size(), 0u, nullptr, &res) == NM_EMIT_OK) {
                uint32_t res_cntl[3]{};
                uint32_t win_off = 0xFFFFFFFFu;
                const int ri = find_type4_pkt(res.words, res.word_count, NMV2_REG_A6XX_RB_RESOLVE_CNTL_0, 3u, res_cntl);
                const int wi = find_type4_pkt(res.words, res.word_count, NMV2_REG_A6XX_RB_WINDOW_OFFSET, 1u, &win_off);
                const uint32_t want_tl = nmv2_a8xx_pack_xy14(96u, 100u);
                const uint32_t want_br = nmv2_a8xx_pack_xy14(191u, 179u);
                c12 = (ri >= 0 && res_cntl[1] == want_tl && res_cntl[2] == want_br && wi >= 0 && win_off == 0u);

                /* Scan for exact CCU_FLUSH_COLOR -> CACHE_CLEAN -> CACHE_INVALIDATE7 -> WMW -> WFI sequence. */
                uint32_t i = 0u;
                int state = 0;
                while (i < res.word_count) {
                    const uint32_t hw = res.words[i];
                    const uint32_t ty = hw >> 28u;
                    if (ty == 7u) {
                        const uint32_t op = (hw >> 16u) & 0x7Fu;
                        const uint32_t cnt = hw & 0x7FFFu;
                        const uint32_t ev = (op == NMV2_CP_EVENT_WRITE7 && cnt >= 1u && i + 1u < res.word_count)
                                                ? (res.words[i + 1u] & 0xFFu) : 0u;
                        if (ev == NMV2_EV_CCU_FLUSH_COLOR) state = 1;
                        else if (state == 1 && ev == NMV2_EV_CACHE_CLEAN) state = 2;
                        else if (state == 2 && ev == NMV2_EV_CACHE_INVALIDATE7) state = 3;
                        else if (state == 3 && op == NMV2_CP_WAIT_MEM_WRITES) state = 4;
                        else if (state == 4 && op == NMV2_CP_WAIT_FOR_IDLE) { c13 = true; break; }
                        else if (state > 0) state = 0;
                        i += 1u + cnt;
                    } else if (ty == 4u) {
                        i += 1u + (hw & 0x7Fu);
                    } else {
                        ++i;
                    }
                }
            }
            nm_pm4_a830_result_free(&res);
        }

        if (!(c1 && c2 && c3 && c4 && c5 && c6 && c7 && c8 && c9 && c10 && c11 && c12 && c13)) {
            std::fprintf(stderr,
                "[FAIL] w3_scissor_gmem: c1=%d c2=%d c3=%d c4=%d c5=%d c6=%d c7=%d c8=%d c9=%d c10=%d c11=%d c12=%d c13=%d\n",
                c1, c2, c3, c4, c5, c6, c7, c8, c9, c10, c11, c12, c13);
            ++sf;
        } else {
            std::printf("[PASS] w3_scissor_gmem: 78x78->1tile(96x80 subrect,wx=0), cross->2tiles, offscreen->0, "
                        "CLEAR/DONT_CARE/novp/disable=20tiles, large fb_fetch->sysmem(rollback ok), fb_fetch clean-before-inv ok\n");
        }
        failures += sf;
    }

    /* W4B: EmitContext buffer reuse (borrowed & non-borrowed), overlapping ResVaIndex (>16),
     * and stack/heap constant packet equivalence. */
    {
        int wf = 0;
        auto build_overlap_batch = [&](uint32_t extra_res, bool scanout_first, bool include_cs_consts) {
            BatchBuilder bb;
            const uint32_t w = 256u, h = 256u, stride = 1024u;
            const uint64_t sz = static_cast<uint64_t>(stride) * h;
            const uint64_t rt_va = 0x50000000ULL;
            auto add_res_flags = [&](uint64_t va, uint64_t sz_r, uint16_t layout,
                                     uint32_t cap_flags, uint32_t coh) {
                bb.add_resource(va, sz_r, NM_FMT_BGRA8_UNORM, w, h, stride);
                auto &rd = bb.resources.back();
                rd.layout = layout;
                rd.visibility.capability_flags = cap_flags;
                rd.visibility.coherency_mode = coh;
            };
            if (scanout_first) {
                /* Earlier overlapping resource with SCANOUT flag must win (first-match parity). */
                add_res_flags(rt_va, sz * 2ULL, NM_LAYOUT_TILED_6_3,
                              NM_VIS_SCANOUT_COMPATIBLE, NM_COHERENCY_HOST_IMPORT_EXPLICIT_MAINT);
                add_res_flags(rt_va, sz, NM_LAYOUT_TILED_6_3, 0u, 0u);
            } else {
                /* Earlier overlapping private resource must win over later scanout parent. */
                add_res_flags(rt_va, sz, NM_LAYOUT_TILED_6_3, 0u, 0u);
                add_res_flags(rt_va, sz * 2ULL, NM_LAYOUT_TILED_6_3,
                              NM_VIS_SCANOUT_COMPATIBLE, NM_COHERENCY_HOST_IMPORT_EXPLICIT_MAINT);
            }
            for (uint32_t i = 0u; i < extra_res; ++i) {
                const uint64_t va = 0x60000000ULL + static_cast<uint64_t>(i) * 0x10000ULL;
                add_res_flags(va, 0x10000ULL, NM_LAYOUT_LINEAR, 0u, 0u);
            }
            /* High-address non-wrapping sentinel range to exercise binary-search upper bound. */
            add_res_flags(0xF000000000ULL, 0x2000ULL, NM_LAYOUT_LINEAR, 0u, 0u);

            NmRenderPassBeginPayload rp{};
            rp.render_width = w; rp.render_height = h; rp.sample_count = 1u;
            rp.color_count = 1u; rp.render_mode = NM_RENDER_MODE_SYSMEM;
            rp.colors[0].va = rt_va; rp.colors[0].size_bytes = sz;
            rp.colors[0].width = w; rp.colors[0].height = h; rp.colors[0].stride_bytes = stride;
            rp.colors[0].pixel_format = NM_FMT_BGRA8_UNORM; rp.colors[0].layout = NM_LAYOUT_TILED_6_3;
            rp.colors[0].load_action = NM_LOAD_ACTION_LOAD; rp.colors[0].store_action = NM_STORE_ACTION_STORE;
            rp.colors[0].sample_count = 1u;
            bb.add_cmd(NM_CMD_BEGIN_PASS, append_payload(bb.payload, rp), sizeof(rp));
            NmRenderPipelinePayload pl{};
            pl.vs_va = 0x100000ULL; pl.fs_va = 0x200000ULL;
            pl.vs_instrlen = 1u; pl.fs_instrlen = 2u;
            pl.vs_full_regs = 4u; pl.fs_full_regs = 8u;
            pl.vs_out_count = 1u; pl.mrt0_format = NM_FMT_BGRA8_UNORM;
            pl.color_write_mask = 0xFu; pl.ps_output_regid = 0u; pl.sample_count = 1u;
            bb.add_cmd(NM_CMD_BIND_RENDER_PIPELINE, append_payload(bb.payload, pl), sizeof(pl));
            bb.add_cmd(NM_CMD_DRAW_PRIMITIVES, 0u, 0u, NM_PRIM_TRIANGLE_LIST, (uint64_t)3ULL << 32u, 1ULL);
            bb.add_cmd(NM_CMD_END_PASS, 0u, 0u);

            if (include_cs_consts) {
                const uint64_t cs_va = 0x70000000ULL;
                add_res_flags(cs_va, 256ULL, NM_LAYOUT_LINEAR, 0u, 0u);
                const uint32_t cs_ri = static_cast<uint32_t>(bb.resources.size() - 1u);
                bb.add_cmd(NM_CMD_BIND_COMPUTE_PIPELINE, 0u, 0u, cs_va, 80ULL, 4ULL, 0ULL, 0ULL);
                bb.cmds.back().resource_start = cs_ri;
                bb.cmds.back().resource_count = 1u;
                /* Small constant payload (stack fast path: <= 64 vec4s, non-16B multiple tail pad). */
                std::vector<uint8_t> small_c(20u, 0x5Au);
                const uint32_t small_off = static_cast<uint32_t>(bb.payload.size());
                bb.payload.insert(bb.payload.end(), small_c.begin(), small_c.end());
                bb.add_cmd(NM_CMD_SET_GRAPHICS_CONSTANTS, small_off, static_cast<uint32_t>(small_c.size()),
                           5ULL /* CS */, 0ULL /* dst vec4 */);
                /* Large constant payload (heap fallback: 70 vec4s = 1120 bytes > 64 vec4s). */
                std::vector<uint8_t> large_c(70u * 16u, 0x3Cu);
                const uint32_t large_off = static_cast<uint32_t>(bb.payload.size());
                bb.payload.insert(bb.payload.end(), large_c.begin(), large_c.end());
                bb.add_cmd(NM_CMD_SET_GRAPHICS_CONSTANTS, large_off, static_cast<uint32_t>(large_c.size()),
                           5ULL /* CS */, 4ULL /* dst vec4 */);
                bb.add_cmd(NM_CMD_DISPATCH_COMPUTE, 0u, 0u,
                           (1ULL << 32u) | 1ULL, 1ULL, (1ULL << 32u) | 1ULL, 1ULL, 0ULL);
            }
            return bb.finalize();
        };

        const auto b_scan_small = build_overlap_batch(2u, true, false);
        const auto b_scan_large = build_overlap_batch(24u, true, true);
        const auto b_priv_large = build_overlap_batch(24u, false, false);

        NmPm4SegmentedResult r1{}, r2{}, r3{}, r4{};
        const NmEmitStatus s1 = nm_pm4_a830_emit_batch_inprocess_borrowed(
            b_scan_small.data(), b_scan_small.size(), 0u, nullptr, &r1);
        std::vector<uint32_t> w1(r1.words, r1.words + r1.word_count);
        nm_pm4_a830_release_borrowed();

        const NmEmitStatus s2 = nm_pm4_a830_emit_batch_inprocess_borrowed(
            b_scan_large.data(), b_scan_large.size(), 0u, nullptr, &r2);
        char d2[256]{};
        std::snprintf(d2, sizeof(d2), "%s", nm_pm4_a830_last_error_detail());
        std::vector<uint32_t> w2(r2.words, r2.words + r2.word_count);
        nm_pm4_a830_release_borrowed();

        /* Re-emit b_scan_large reusing thread-local buffers and verify byte-exact determinism. */
        const NmEmitStatus s3 = nm_pm4_a830_emit_batch_inprocess_borrowed(
            b_scan_large.data(), b_scan_large.size(), 0u, nullptr, &r3);
        const bool same_words = (s2 == NM_EMIT_OK && s3 == NM_EMIT_OK &&
                                 r3.word_count == w2.size() &&
                                 std::memcmp(r3.words, w2.data(), w2.size() * 4u) == 0);
        nm_pm4_a830_release_borrowed();

        const NmEmitStatus s4 = nm_pm4_a830_emit_batch_inprocess(
            b_priv_large.data(), b_priv_large.size(), 0u, nullptr, &r4);
        const bool ok_basic = (s1 == NM_EMIT_OK && s2 == NM_EMIT_OK && s3 == NM_EMIT_OK &&
                               s4 == NM_EMIT_OK && !w1.empty() && same_words);
        /* Verify small CS constant tail zero-padding (byte 20..31 of payload) & large const emitted. */
        bool found_small_pad = false;
        bool found_large_const = false;
        for (uint32_t i = 0u; i + 11u < w2.size(); ++i) {
            if ((w2[i] >> 28u) == 7u && ((w2[i] >> 16u) & 0x7Fu) == NMV2_CP_LOAD_STATE6_FRAG) {
                const uint32_t cnt = w2[i] & 0x7FFFu;
                const uint32_t hdr0 = w2[i + 1u];
                const uint32_t num_units = (hdr0 >> 22u) & 0x3FFu;
                if (num_units == 2u && cnt >= 11u &&
                    w2[i + 4u] == 0x5A5A5A5Au && w2[i + 8u] == 0x5A5A5A5Au &&
                    w2[i + 9u] == 0x00000000u && w2[i + 10u] == 0x00000000u &&
                    w2[i + 11u] == 0x00000000u) {
                    found_small_pad = true;
                }
                if (num_units == 70u && cnt >= 283u && w2[i + 4u] == 0x3C3C3C3Cu) {
                    found_large_const = true;
                }
            }
        }
        /* First-match overlap: scanout_first forces TILE6_LINEAR, priv_first keeps TILE6_3. */
        uint32_t scan_mrt[6]{}, priv_mrt[6]{};
        const bool ok_scan = find_type4_pkt(w2.data(), static_cast<uint32_t>(w2.size()),
                                            NMV2_REG_A6XX_RB_MRT_BUF_INFO(0), 6u, scan_mrt) >= 0;
        const bool ok_priv = find_type4_pkt(r4.words, r4.word_count,
                                            NMV2_REG_A6XX_RB_MRT_BUF_INFO(0), 6u, priv_mrt) >= 0;
        const uint32_t scan_mrt_info = scan_mrt[0];
        const uint32_t priv_mrt_info = priv_mrt[0];
        const bool overlap_parity = ok_scan && ok_priv &&
                                    ((scan_mrt_info & (3u << 8u)) == 0u) &&
                                    ((priv_mrt_info & (3u << 8u)) != 0u);
        nm_pm4_a830_result_free(&r4);

        if (!(ok_basic && found_small_pad && found_large_const && overlap_parity)) {
            std::fprintf(stderr,
                "[FAIL] w4b_cpu_hotpath: s=%d,%d,%d,%d detail='%s' ok_basic=%d same=%d small_pad=%d large=%d overlap=%d (scan=0x%x priv=0x%x)\n",
                (int)s1, (int)s2, (int)s3, (int)s4, d2,
                ok_basic, same_words, found_small_pad, found_large_const, overlap_parity,
                scan_mrt_info, priv_mrt_info);
            ++wf;
        } else {
            std::printf("[PASS] w4b_cpu_hotpath: borrowed buffer reuse deterministic, ResVaIndex overlap parity ok, "
                        "CS const stack/heap tail pad ok\n");
        }
        failures += wf;
    }
    std::printf("pm4_a830_flex_test: failures=%d\n", failures);
    return failures == 0 ? 0 : 1;
}
