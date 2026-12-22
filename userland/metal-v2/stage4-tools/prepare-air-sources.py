"""在独立构建目录生成 X1E 的 AIR 编译单元，保留上游源文件和缓存格式。"""

import argparse
from pathlib import Path


def replace_once(text, anchor, replacement):
    if text.count(anchor) != 1:
        raise ValueError(f"AIR 源文件版本不匹配，未找到唯一位置 {anchor[:70]!r}")
    return text.replace(anchor, replacement, 1)


def parser_source(text):
    anchor = "void sha256_bytes(const uint8_t *data, size_t len, uint8_t out[32]) {"
    return replace_once(text, anchor, anchor + """
    if (x1e_air::digest(data, len, nullptr, 0, out))
        return;""")


def cache_source(text):
    for digest, header, payload, length in (
        ("file_sha", "file_buf.data()", "payload.data()", "payload.size()"),
        ("calc_sha", "raw_data", "raw_data + 128", "payload_bytes"),
    ):
        original = f"""    std::vector<uint8_t> auth_buf;
    auth_buf.reserve(96 + {length});
    put_bytes(auth_buf, {header}, 96);
    put_bytes(auth_buf, {payload}, {length});
    uint8_t {digest}[32]{{}};
    nm::air::sha256_bytes(auth_buf.data(), auth_buf.size(), {digest});"""
        revised = f"""    uint8_t {digest}[32]{{}};
    if (!x1e_air::digest({header}, 96, {payload}, {length}, {digest}))
        return NM_AIR_CACHE_ERR_IO;"""
        text = replace_once(text, original, revised)
    return text


def lowering_source(text):
    text = replace_once(text, "            AirArgMeta arg = raw_arg;", """            const bool dynamic = raw_arg.fc_pred_global_val_id != UINT32_MAX ||
                                 raw_arg.location_index_global_val_id != UINT32_MAX ||
                                 raw_arg.array_length_global_val_id != UINT32_MAX;
            AirArgMeta resolved;
            if (dynamic)
                resolved = raw_arg;
            AirArgMeta &arg = resolved;""")
    text = replace_once(text, "const uint32_t vid = fn.arg_value_ids[arg.arg_index];\n"
                        "            const uint32_t tid = fn.arg_type_ids[arg.arg_index];",
                        "const uint32_t vid = fn.arg_value_ids[raw_arg.arg_index];\n"
                        "            const uint32_t tid = fn.arg_type_ids[raw_arg.arg_index];")
    text = replace_once(text, "bind_single_entry_arg(arg, tid, explicit_frag_vars,",
                        "bind_single_entry_arg(dynamic ? resolved : raw_arg, tid, explicit_frag_vars,")
    text = replace_once(text, """        std::string op = name;
        if (starts_with(op, "air.fast_")) {
            op = "air." + op.substr(9);
        }""", """        std::string normalized;
        if (starts_with(name, "air.fast_")) {
            normalized.reserve(name.size() - 5);
            normalized.assign("air.").append(name, 9, std::string::npos);
        }
        const std::string &op = normalized.empty() ? name : normalized;""")
    return replace_once(text, 'std::to_string(arg.arg_index) + " (" + arg.arg_name + ")");',
                        '''std::to_string(arg.arg_index) + " (" + arg.arg_name + ")" +
                                " phase=AIR-entry kind=" + std::to_string(static_cast<unsigned>(arg.kind)) +
                                " type=" + arg.type_name + " addrspace=" + std::to_string(arg.address_space) +
                                " size=" + std::to_string(arg.type_size) + " access=" + std::to_string(arg.access));''')


def prepare(source, output):
    if source.resolve() == output.resolve():
        raise ValueError("请使用独立输出目录")
    output.mkdir(parents=True, exist_ok=True)
    for name, transform in (("air_to_nir.cpp", lowering_source),
                            ("air_cache.cpp", cache_source), ("mtlb_parser.cpp", parser_source)):
        text = transform((source / name).read_text())
        if name != "air_to_nir.cpp":
            text = replace_once(text, '#include "air_to_nir/mtlb_parser.hpp"',
                                '#include "air_to_nir/mtlb_parser.hpp"\n#include "X1EAirDigest.hpp"')
        (output / name).write_text(text)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    prepare(args.source, args.output)
