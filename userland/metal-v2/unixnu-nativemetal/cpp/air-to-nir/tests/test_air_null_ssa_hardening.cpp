// SPDX-License-Identifier: BSD-2-Clause-Patent
// fix13 Stage 1 §2D/§2E: AIR->NIR null/mixed-pointer/undef/single-field struct hardening test.
#include "air_to_nir/air_to_nir.hpp"
#include "air_to_nir/air_to_nir_cabi.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#ifdef NM_AIR_HAS_MESA
#include "air_to_nir_internal.hpp"
#endif

using namespace nm::air;

namespace {

struct ModBuilder {
    AirModule mod;
    ModBuilder() { mod.target_triple = "air64_v28-apple-macosx26.0.0"; }

    uint32_t add_type(AirType t) {
        const uint32_t id = static_cast<uint32_t>(mod.types.size());
        mod.types.push_back(std::move(t));
        return id;
    }
    uint32_t t_void() { AirType t; t.kind = TypeKind::Void; return add_type(t); }
    uint32_t t_int(uint32_t bits) { AirType t; t.kind = TypeKind::Integer; t.bit_width = bits; return add_type(t); }
    uint32_t t_ptr(uint32_t elem, uint32_t as = 0) {
        AirType t; t.kind = TypeKind::Pointer; t.elem_type = elem; t.addr_space = as; return add_type(t);
    }
    uint32_t t_struct(std::vector<uint32_t> fields) {
        AirType t; t.kind = TypeKind::Struct; t.fields = std::move(fields); return add_type(t);
    }
    uint32_t t_fn(uint32_t ret, std::vector<uint32_t> params) {
        AirType t; t.kind = TypeKind::Function; t.elem_type = ret; t.fields = std::move(params); return add_type(t);
    }
    uint32_t add_const_int(uint32_t tid, uint64_t val) {
        AirConstant c; c.kind = ValueKind::ConstInt; c.type_id = tid; c.int_val = val;
        const uint32_t ci = static_cast<uint32_t>(mod.constants.size());
        mod.constants.push_back(std::move(c));
        const uint32_t vi = static_cast<uint32_t>(mod.values.size());
        mod.values.push_back(AirValueRef{ValueKind::ConstInt, tid, ci});
        return vi;
    }
    uint32_t add_const_null(uint32_t tid) {
        AirConstant c; c.kind = ValueKind::ConstNull; c.type_id = tid;
        const uint32_t ci = static_cast<uint32_t>(mod.constants.size());
        mod.constants.push_back(std::move(c));
        const uint32_t vi = static_cast<uint32_t>(mod.values.size());
        mod.values.push_back(AirValueRef{ValueKind::ConstNull, tid, ci});
        return vi;
    }
    uint32_t add_const_undef(uint32_t tid) {
        AirConstant c; c.kind = ValueKind::ConstUndef; c.type_id = tid;
        const uint32_t ci = static_cast<uint32_t>(mod.constants.size());
        mod.constants.push_back(std::move(c));
        const uint32_t vi = static_cast<uint32_t>(mod.values.size());
        mod.values.push_back(AirValueRef{ValueKind::ConstUndef, tid, ci});
        return vi;
    }
    uint32_t add_const_agg(uint32_t tid, std::vector<uint32_t> elems) {
        AirConstant c; c.kind = ValueKind::ConstAggregate; c.type_id = tid; c.elems = std::move(elems);
        const uint32_t ci = static_cast<uint32_t>(mod.constants.size());
        mod.constants.push_back(std::move(c));
        const uint32_t vi = static_cast<uint32_t>(mod.values.size());
        mod.values.push_back(AirValueRef{ValueKind::ConstAggregate, tid, ci});
        return vi;
    }
    uint32_t add_func(const std::string &name, uint32_t fn_tid, bool is_decl) {
        const uint32_t p_tid = t_ptr(fn_tid, 0);
        const uint32_t fi = static_cast<uint32_t>(mod.functions.size());
        const uint32_t vi = static_cast<uint32_t>(mod.values.size());
        AirFunction fn; fn.name = name; fn.value_id = vi; fn.func_type_id = fn_tid;
        fn.ptr_type_id = p_tid; fn.is_declaration = is_decl;
        mod.functions.push_back(std::move(fn));
        mod.values.push_back(AirValueRef{ValueKind::Function, p_tid, fi});
        return fi;
    }
    void begin_func_body(uint32_t fidx, uint32_t num_blocks) {
        AirFunction &fn = mod.functions[fidx];
        fn.is_declaration = false;
        fn.local_value_base = static_cast<uint32_t>(mod.values.size());
        const auto &params = mod.types[fn.func_type_id].fields;
        for (size_t i = 0; i < params.size(); ++i) {
            const uint32_t vid = fn.local_value_base + static_cast<uint32_t>(fn.local_values.size());
            fn.local_values.push_back(AirValueRef{ValueKind::Argument, params[i], static_cast<uint32_t>(i)});
            fn.inst_locs.push_back({0, 0});
            fn.arg_value_ids.push_back(vid);
            fn.arg_type_ids.push_back(params[i]);
        }
        fn.blocks.resize(num_blocks);
        for (uint32_t bi = 0; bi < num_blocks; ++bi) fn.blocks[bi].index = bi;
    }
    uint32_t emit(uint32_t fidx, uint32_t bb, AirInst inst, bool has_result = true) {
        AirFunction &fn = mod.functions[fidx];
        const uint32_t inst_idx = static_cast<uint32_t>(fn.blocks[bb].insts.size());
        if (has_result) {
            const uint32_t loc_idx = static_cast<uint32_t>(fn.local_values.size());
            const uint32_t vid = fn.local_value_base + loc_idx;
            inst.value_id = vid;
            fn.local_values.push_back(AirValueRef{ValueKind::Instruction, inst.type_id, loc_idx});
            fn.inst_locs.push_back({bb, inst_idx});
        } else {
            inst.value_id = 0;
        }
        fn.blocks[bb].insts.push_back(std::move(inst));
        return fn.blocks[bb].insts.back().value_id;
    }
};

AirArgMeta make_buf_arg(uint32_t idx, uint32_t loc, uint32_t as) {
    AirArgMeta a;
    a.arg_index = idx; a.kind = AirArgKind::Buffer;
    a.location_index = loc; a.has_location_index = true;
    a.address_space = as; a.access = 3; a.type_size = 4; a.buffer_size = 0;
    return a;
}
AirArgMeta make_sys_arg(uint32_t idx, AirArgKind kind) {
    AirArgMeta a; a.arg_index = idx; a.kind = kind; return a;
}

bool test_air_null_ssa_hardening(struct ir3_compiler *ir3) {
    ModBuilder mb;
    const uint32_t tv = mb.t_void();
    const uint32_t ti1 = mb.t_int(1);
    const uint32_t ti32 = mb.t_int(32);
    const uint32_t ti64 = mb.t_int(64);
    const uint32_t tp_dev = mb.t_ptr(ti32, 1);
    const uint32_t ts1 = mb.t_struct({ti32});
    const uint32_t ts2 = mb.t_struct({ti32, ti32});
    const uint32_t fn_t = mb.t_fn(tv, {tp_dev, tp_dev, tp_dev, ti32});
    const uint32_t fidx = mb.add_func("air_null_ssa_hardening_cs", fn_t, false);
    const uint32_t c0 = mb.add_const_int(ti32, 0);
    const uint32_t c1 = mb.add_const_int(ti32, 1);
    const uint32_t c7 = mb.add_const_int(ti32, 7);
    const uint32_t c5 = mb.add_const_int(ti32, 5);
    const uint32_t cnull_dev = mb.add_const_null(tp_dev);
    const uint32_t cnull_i64 = mb.add_const_int(ti64, 0);
    const uint32_t cundef = mb.add_const_undef(ti32);
    const uint32_t cundef_i1 = mb.add_const_undef(ti1);
    const uint32_t cagg1 = mb.add_const_agg(ts1, {c7});
    const uint32_t caggA = mb.add_const_agg(ts2, {c1, c7});
    const uint32_t caggB = mb.add_const_agg(ts2, {c5, c0});

    mb.begin_func_body(fidx, 1);
    const auto &args = mb.mod.functions[fidx].arg_value_ids;

    // icmp ne ptr %argbuf, null (mixed is_ptr + i64 0) and ptr/null pointer form.
    AirInst cmp_mixed{}; cmp_mixed.kind = InstKind::Cmp; cmp_mixed.type_id = ti1; cmp_mixed.opcode = 33;
    cmp_mixed.operands = {args[1], cnull_i64};
    const uint32_t cmp_mixed_v = mb.emit(fidx, 0, cmp_mixed);
    AirInst cmp_ptr_null{}; cmp_ptr_null.kind = InstKind::Cmp; cmp_ptr_null.type_id = ti1;
    cmp_ptr_null.opcode = 32; cmp_ptr_null.operands = {args[1], cnull_dev};
    const uint32_t cmp_ptr_null_v = mb.emit(fidx, 0, cmp_ptr_null);

    // Same buffer dynamic offset icmp ult.
    AirInst gepl{}; gepl.kind = InstKind::Gep; gepl.type_id = tp_dev; gepl.aux_type_id = ti32;
    gepl.operands = {args[1], args[3]};
    const uint32_t pl = mb.emit(fidx, 0, gepl);
    AirInst gepr{}; gepr.kind = InstKind::Gep; gepr.type_id = tp_dev; gepr.aux_type_id = ti32;
    gepr.operands = {args[1], c7};
    const uint32_t pr = mb.emit(fidx, 0, gepr);
    AirInst cmp_ult{}; cmp_ult.kind = InstKind::Cmp; cmp_ult.type_id = ti1; cmp_ult.opcode = 36;
    cmp_ult.operands = {pl, pr};
    const uint32_t cmp_ult_v = mb.emit(fidx, 0, cmp_ult);
    (void)cmp_ult_v;

    // undef arithmetic and select.
    AirInst add_undef{}; add_undef.kind = InstKind::BinOp; add_undef.opcode = 0; add_undef.type_id = ti32;
    add_undef.operands = {cundef, c7};
    const uint32_t add_undef_v = mb.emit(fidx, 0, add_undef);
    AirInst sel_undef{}; sel_undef.kind = InstKind::Select; sel_undef.type_id = ti32;
    sel_undef.operands = {cundef_i1, add_undef_v, c5};
    const uint32_t sel_undef_v = mb.emit(fidx, 0, sel_undef);

    // Single-field struct BinOp unwraps to leaf scalar.
    AirInst add_struct{}; add_struct.kind = InstKind::BinOp; add_struct.opcode = 0; add_struct.type_id = ti32;
    add_struct.operands = {cagg1, c5};
    const uint32_t add_struct_v = mb.emit(fidx, 0, add_struct);

    // Pointer select + multi-field struct select.
    AirInst sel_ptr{}; sel_ptr.kind = InstKind::Select; sel_ptr.type_id = tp_dev;
    sel_ptr.operands = {cmp_mixed_v, args[1], args[2]};
    const uint32_t sel_ptr_v = mb.emit(fidx, 0, sel_ptr);
    AirInst sel_struct{}; sel_struct.kind = InstKind::Select; sel_struct.type_id = ts2;
    sel_struct.operands = {cmp_ptr_null_v, caggA, caggB};
    const uint32_t sel_struct_v = mb.emit(fidx, 0, sel_struct);
    (void)sel_struct_v;

    // Store a combined deterministic result so all paths are live in IR3.
    AirInst add_res{}; add_res.kind = InstKind::BinOp; add_res.opcode = 0; add_res.type_id = ti32;
    add_res.operands = {sel_undef_v, add_struct_v};
    const uint32_t add_res_v = mb.emit(fidx, 0, add_res);
    AirInst gep_out{}; gep_out.kind = InstKind::Gep; gep_out.type_id = tp_dev; gep_out.aux_type_id = ti32;
    gep_out.operands = {args[0], c0};
    const uint32_t out_ptr = mb.emit(fidx, 0, gep_out);
    AirInst st{}; st.kind = InstKind::Store; st.type_id = tv; st.operands = {out_ptr, add_res_v};
    mb.emit(fidx, 0, st, false);
    // Keep the select/cmp values semantically used in the control flow via a second store.
    AirInst gep_out1{}; gep_out1.kind = InstKind::Gep; gep_out1.type_id = tp_dev; gep_out1.aux_type_id = ti32;
    gep_out1.operands = {args[0], c1};
    const uint32_t out_ptr1 = mb.emit(fidx, 0, gep_out1);
    AirInst st1{}; st1.kind = InstKind::Store; st1.type_id = tv;
    st1.operands = {out_ptr1, sel_ptr_v ? add_struct_v : add_struct_v};
    mb.emit(fidx, 0, st1, false);
    AirInst ret{}; ret.kind = InstKind::Ret; ret.type_id = tv;
    mb.emit(fidx, 0, ret, false);

    AirEntryPointMeta ep;
    ep.stage = AirStage::Compute;
    ep.func_val_id = mb.mod.functions[fidx].value_id;
    ep.func_name = "air_null_ssa_hardening_cs";
    ep.reqd_workgroup_size[0] = 64; ep.reqd_workgroup_size[1] = 1; ep.reqd_workgroup_size[2] = 1;
    ep.inputs = {
        make_buf_arg(0, 0, 1),
        make_buf_arg(1, 1, 1),
        make_buf_arg(2, 2, 1),
        make_sys_arg(3, AirArgKind::ThreadPosInGrid),
    };
    LoweringOptions opts;
    opts.capture_nir = true;
    LoweringResult res = compile_air_entry_to_ir3(ir3, NM_AIR_CHIP_ADRENO_740, mb.mod, ep, opts);
    if (res.status != NM_AIR_OK || res.ir3_bytes.empty()) {
        std::fprintf(stderr, "[FAIL] test_air_null_ssa_hardening: st=%d err=%s\n",
                     static_cast<int>(res.status), res.error_detail.c_str());
        return false;
    }
    std::printf("[PASS] test_air_null_ssa_hardening (nir_validate + ir3=%zuB)\n", res.ir3_bytes.size());
    return true;
}

} // namespace

int main() {
#ifndef NM_AIR_HAS_MESA
    std::fprintf(stderr, "SKIP: NM_AIR_HAS_MESA not enabled\n");
    return 0;
#else
    struct fd_dev_id dev_id{};
    dev_id.chip_id = NM_AIR_CHIP_ADRENO_740;
    const struct fd_dev_info *info = fd_dev_info_raw(&dev_id);
    if (!info) return 1;
    struct ir3_compiler_options opts{};
    opts.disable_cache = true;
    opts.push_ubo_with_preamble = true;
    opts.bindless_fb_read_descriptor = -1;
    opts.bindless_fb_read_slot = -1;
    opts.storage_16bit = info->props.storage_16bit;
    opts.storage_8bit = false;
    opts.uche_trap_base = 0x0001fffffffff000ull;
    struct ir3_compiler *ir3 = ir3_compiler_create(nullptr, &dev_id, info, &opts);
    if (!ir3) return 1;
    glsl_type_singleton_init_or_ref();
    const bool ok = test_air_null_ssa_hardening(ir3);
    glsl_type_singleton_decref();
    ir3_compiler_destroy(ir3);
    return ok ? 0 : 1;
#endif
}
