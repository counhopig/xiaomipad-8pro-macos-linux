#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host ASan+UBSan oracle tests for boot/darwin/PianoMemoryFdt.c and dynamic ADT memory patching."""
import json
from pathlib import Path
import re
import runpy
import struct
import subprocess
import tempfile
import tomllib
import unittest

REPO = Path(__file__).resolve().parents[2]
MEMORY = runpy.run_path(str(REPO / 'tools/piano-memory.py'))
ORACLE = runpy.run_path(str(REPO / 'tests/boot/memory_oracle.py'))
ABL_DTS = REPO / 'tests/linux_uefi/fixtures/abl.dts'
BOARD_CFG = tomllib.loads((REPO / 'boards/piano/board.toml').read_text())
ROW_RE = re.compile(r'\s*\{"([^"]+)",\s*(0x[0-9a-fA-F]+)\w*,\s*(0x[0-9a-fA-F]+)\w*,\s*(.+?)\},?\s*$')


def board_table_text():
    patch = (REPO / 'firmware/piano/uefi-piano.patch').read_text()
    body = patch.split('+++ b/Platforms/Xiaomi/pianoPkg/Library/MemoryMapLib/MemoryMapLib.c\n', 1)[1]
    body = body.split('\ndiff --git', 1)[0].splitlines()[1:]
    return ''.join(line[1:] + '\n' for line in body if line.startswith('+'))


def parse_base_regions(text):
    rows = []
    idx = 0
    for line in text.splitlines():
        m = ROW_RE.fullmatch(line)
        if not m:
            continue
        name, addr, size, attrs = m.groups()
        a = int(addr, 16)
        b = a + int(size, 16)
        if name == 'DXE_Heap':
            kind = 2
        elif name in ('Kernel', 'PIL_Reserved'):
            kind = 3
        elif any(w in attrs.split(',')[0] for w in ('NoHob', 'AddDev')) or re.search(r'\b(Reserv|RtData|RtCode|MmIO)\b', attrs):
            kind = 1
        else:
            kind = 0
        rows.append((a, b, kind, idx, name, attrs))
        idx += 1
    return rows


def build_fdt(nodes_spec, *, mem_reserves=(), magic=0xd00dfeed):
    """Build a valid big-endian FDT blob from a nested (name, props_list, children_list) tree."""
    strings = bytearray()
    str_cache = {}

    def str_off(s):
        if s not in str_cache:
            str_cache[s] = len(strings)
            strings.extend(s.encode('ascii') + b'\0')
        return str_cache[s]

    struct_buf = bytearray()

    def emit(node):
        name, props, children = node
        struct_buf.extend(struct.pack('>I', 1))
        raw_name = name.encode('ascii') + b'\0'
        struct_buf.extend(raw_name + bytes(-len(raw_name) % 4))
        for k, v in props:
            struct_buf.extend(struct.pack('>III', 3, len(v), str_off(k)))
            struct_buf.extend(v + bytes(-len(v) % 4))
        for child in children:
            emit(child)
        struct_buf.extend(struct.pack('>I', 2))

    emit(nodes_spec)
    struct_buf.extend(struct.pack('>I', 9))

    rsv_buf = bytearray()
    for a, n in mem_reserves:
        rsv_buf.extend(struct.pack('>QQ', a, n))
    rsv_buf.extend(struct.pack('>QQ', 0, 0))

    off_rsv = 40
    off_struct = off_rsv + len(rsv_buf)
    off_strings = off_struct + len(struct_buf)
    totalsize = off_strings + len(strings)
    hdr = struct.pack('>10I', magic, totalsize, off_struct, off_strings, off_rsv,
                      17, 16, 0, len(strings), len(struct_buf))
    return bytes(hdr + rsv_buf + struct_buf + strings)


def u32(v):
    return struct.pack('>I', v)


def reg_pairs(*pairs):
    return b''.join(struct.pack('>QQ', a, n) for a, n in pairs)


def make_adt_node(props, children=()):
    out = [struct.pack('<II', len(props), len(children))]
    for k, v in props:
        out.append(struct.pack('<32sI', k.encode('ascii'), len(v)))
        out.append(v)
        out.append(bytes(-len(v) % 4))
    for ch in children:
        out.append(ch)
    return b''.join(out)


def parse_adt_chosen(blob):
    def walk(off, depth):
        nprops, nchild = struct.unpack_from('<II', blob, off)
        off += 8
        props = {}
        for _ in range(nprops):
            name, length = struct.unpack_from('<32sI', blob, off)
            val = blob[off + 36:off + 36 + length]
            props[name.rstrip(b'\0').decode('ascii')] = val
            off += 36 + ((length + 3) & ~3)
        found = props if depth == 1 and props.get('name') == b'chosen\0' else None
        for _ in range(nchild):
            sub, off = walk(off, depth + 1)
            if sub is not None:
                found = sub
        return found, off

    chosen, end = walk(0, 0)
    assert end == len(blob), f'ADT length mismatch: {end} != {len(blob)}'
    return chosen


def parse_staged_rows(text):
    out = []
    for line in text.splitlines():
        m = ROW_RE.fullmatch(line)
        if m:
            a = int(m[2], 16)
            out.append((a, a + int(m[3], 16), m[1], m[4]))
    return out


class DynamicMemoryTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.root = Path(cls.tmp.name)
        (cls.root / 'PianoBoardReserved.h').write_text(MEMORY['render_board_reserved_header']())
        cls.bin = cls.root / 'test_dynamic_memory'
        subprocess.run([
            'cc', '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror',
            '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
            '-DDARWIN_IDENTITY_HOST_TEST',
            f'-I{cls.root}', f'-I{REPO / "boot/darwin"}',
            str(REPO / 'tests/boot/test_dynamic_memory.c'),
            str(REPO / 'boot/darwin/PianoMemoryFdt.c'),
            str(REPO / 'boot/darwin/DarwinBundle.c'),
            '-o', str(cls.bin),
        ], check=True)
        cls.base_text = board_table_text()
        cls.base_rows = parse_base_regions(cls.base_text)
        cls.base_file = cls.root / 'base.txt'
        cls.base_file.write_text(
            ''.join(f'{a:x} {b:x} {kind} {idx}\n' for a, b, kind, idx, _, _ in cls.base_rows)
        )
        cls.abl_dtb = cls.root / 'abl.dtb'
        subprocess.run(['dtc', '-q', '-I', 'dts', '-O', 'dtb', '-o', str(cls.abl_dtb), str(ABL_DTS)], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_parse(self, dtb_path, *, with_base=False):
        cmd = [str(self.bin), 'parse', str(dtb_path)]
        if with_base:
            cmd.append(str(self.base_file))
        out = subprocess.check_output(cmd, text=True)
        return json.loads(out)

    def assert_matches_python_oracle(self, dtb_path):
        extracted = MEMORY['extract'](dtb_path)
        py_layout = MEMORY['physical_layout'](extracted['banks'], extracted['granted'], extracted['reserved'])
        py_staged, py_elig = ORACLE['fd_map'](py_layout, self.base_text)

        c = self.run_parse(dtb_path, with_base=True)
        self.assertTrue(c['ok'])
        self.assertTrue(c['plan_ok'])
        self.assertEqual(c['banks'], py_layout['banks'])
        self.assertEqual(c['main'], py_layout['main'])
        self.assertEqual(c['excluded'], py_layout['excluded'])
        self.assertEqual(c['outside'], py_layout['outside'])
        self.assertEqual(c['dram_base'], py_layout['banks'][0][0])
        self.assertEqual(c['dram_size'], sum(b - a for a, b in py_layout['banks']))
        self.assertEqual(c['main_base'], py_layout['main'][0][0])
        self.assertEqual(c['main_span'], py_layout['main'][-1][1] - py_layout['main'][0][0])
        self.assertEqual(c['main_usable'], sum(b - a for a, b in py_layout['main']))
        self.assertEqual(c['outside_eligible'], py_elig)

        py_rows = sorted((a, b) for a, b, _, _ in parse_staged_rows(py_staged))
        c_rows = sorted((row[0], row[1]) for row in c['fd_rows'])
        self.assertEqual(c_rows, py_rows)
        # No two planned UEFI rows may overlap (SEC ValidateMemoryMap rejects overlaps).
        for left, right in zip(c_rows, c_rows[1:]):
            self.assertLessEqual(left[1], right[0], f'overlap: {left} vs {right}')
        return c

    def test_abl_16gb_fixture_matches_oracle(self):
        c = self.assert_matches_python_oracle(self.abl_dtb)
        self.assertEqual(c['dram_size'], 16 << 30)
        # Piano's cvp@0x9cb00000 is already inside PIL_ReservedHeld*, so no duplicate Ramoops row (source=6) is emitted.
        self.assertFalse(any(row[2] == 6 for row in c['fd_rows']))

    def test_synthetic_12gb_and_8gb_piano_models(self):
        for label, high_size, total_gib in (('12gb', 0x280000000, 12), ('8gb', 0x180000000, 8)):
            with self.subTest(sku=label):
                fdt = build_fdt(('', [('#address-cells', u32(2)), ('#size-cells', u32(2))], [
                    ('ddr-regions', [
                        ('region0', reg_pairs((0x80000000, 0x80000000))),
                        ('region1', reg_pairs((0x880000000, high_size))),
                    ], []),
                    ('memory@81960000', [
                        ('device_type', b'memory\0'),
                        ('reg', reg_pairs(
                            (0x81960000, 0xa0000),
                            (0x89d80000, 0x11280000),
                            (0x9ee00000, 0x19200000),
                            (0xbd980000, 0x174a3000),
                            (0xd5100000, 0x2f00000),
                            (0xe3720000, 0x100e0000),
                            (0x880000000, high_size),
                        )),
                    ], []),
                    ('reserved-memory', [('#address-cells', u32(2)), ('#size-cells', u32(2))], [
                        ('splash@fc800000', [('reg', reg_pairs((0xfc800000, 0x2b00000)))], []),
                    ]),
                ]))
                p = self.root / f'piano_{label}.dtb'
                p.write_bytes(fdt)
                c = self.assert_matches_python_oracle(p)
                self.assertEqual(c['dram_size'], total_gib << 30)

    def test_short_and_larger_adsp_and_omitted_cvp_reservations(self):
        adsp = BOARD_CFG['adsp']
        adsp_base, adsp_end = adsp['image_base'], adsp['image_base'] + adsp['image_size']
        cvp_base, cvp_end = 0x9cb00000, 0x9d200000
        # Shortened ADSP carve-out in live FDT (missing last 4 MiB) + omitted CVP node:
        # kPianoBoardReserved must still protect both and trim DXE_Heap to >= adsp_end.
        short_fdt = build_fdt(('', [('#address-cells', u32(2)), ('#size-cells', u32(2))], [
            ('ddr-regions', [
                ('region0', reg_pairs((0x80000000, 0x80000000))),
                ('region1', reg_pairs((0x880000000, 0x280000000))),
            ], []),
            ('memory@80000000', [
                ('device_type', b'memory\0'),
                ('reg', reg_pairs(
                    (0x89d80000, 0x6a280000),  # deliberately spans CVP, video, ADSP, DXE_Heap
                    (0x880000000, 0x280000000),
                )),
            ], []),
            ('reserved-memory', [('#address-cells', u32(2)), ('#size-cells', u32(2))], [
                ('adspslpi@b8200000', [('reg', reg_pairs((adsp_base, adsp['image_size'] - 0x400000)))], []),
            ]),
        ]))
        p_short = self.root / 'short_adsp.dtb'
        p_short.write_bytes(short_fdt)
        c_short = self.assert_matches_python_oracle(p_short)
        for a, b in c_short['outside']:
            self.assertFalse(a < adsp_end and adsp_base < b, f'ADSP leaked into outside: {a:#x}..{b:#x}')
            self.assertFalse(a < cvp_end and cvp_base < b, f'CVP leaked into outside: {a:#x}..{b:#x}')
        dxe_rows = [r for r in c_short['fd_rows'] if r[2] == 1]  # EM_FD_DXE_HEAP
        self.assertTrue(dxe_rows)
        self.assertGreaterEqual(min(r[0] for r in dxe_rows), adsp_end)

        # Larger live ADSP carve-out (+4 MiB): live reservation must also be honored.
        large_end = adsp_end + 0x400000
        large_fdt = build_fdt(('', [('#address-cells', u32(2)), ('#size-cells', u32(2))], [
            ('ddr-regions', [
                ('region0', reg_pairs((0x80000000, 0x80000000))),
                ('region1', reg_pairs((0x880000000, 0x280000000))),
            ], []),
            ('memory@80000000', [
                ('device_type', b'memory\0'),
                ('reg', reg_pairs(
                    (0x89d80000, 0x6a280000),
                    (0x880000000, 0x280000000),
                )),
            ], []),
            ('reserved-memory', [('#address-cells', u32(2)), ('#size-cells', u32(2))], [
                ('adspslpi@b8200000', [('reg', reg_pairs((adsp_base, large_end - adsp_base)))], []),
            ]),
        ]))
        p_large = self.root / 'large_adsp.dtb'
        p_large.write_bytes(large_fdt)
        c_large = self.assert_matches_python_oracle(p_large)
        for a, b in c_large['outside']:
            self.assertFalse(a < large_end and adsp_base < b, f'larger ADSP leaked: {a:#x}..{b:#x}')
        dxe_large = [r for r in c_large['fd_rows'] if r[2] == 1]
        self.assertGreaterEqual(min(r[0] for r in dxe_large), large_end)

    def test_malformed_and_invalid_fdts_rejected(self):
        raw_valid = self.abl_dtb.read_bytes()
        cases = {
            'empty': b'',
            'bad_magic': b'\x00\x00\x00\x00' + raw_valid[4:],
            'truncated_header': raw_valid[:20],
            'truncated_body': raw_valid[:-1],
            'overlapping_banks': build_fdt(('', [('#address-cells', u32(2)), ('#size-cells', u32(2))], [
                ('ddr-regions', [
                    ('region0', reg_pairs((0x80000000, 0x90000000))),
                    ('region1', reg_pairs((0x100000000, 0x200000000))),
                ], []),
                ('memory', [('device_type', b'memory\0'), ('reg', reg_pairs((0x80000000, 0x80000000)))], []),
                ('reserved-memory', [('#address-cells', u32(2)), ('#size-cells', u32(2))], []),
            ])),
            'hlos_outside_banks': build_fdt(('', [('#address-cells', u32(2)), ('#size-cells', u32(2))], [
                ('ddr-regions', [('region0', reg_pairs((0x80000000, 0x80000000)))], []),
                ('memory', [('device_type', b'memory\0'), ('reg', reg_pairs((0x880000000, 0x100000000)))], []),
                ('reserved-memory', [('#address-cells', u32(2)), ('#size-cells', u32(2))], []),
            ])),
            'straddles_4gib': build_fdt(('', [('#address-cells', u32(2)), ('#size-cells', u32(2))], [
                ('ddr-regions', [('region0', reg_pairs((0x80000000, 0x180000000)))], []),
                ('memory', [('device_type', b'memory\0'), ('reg', reg_pairs((0x80000000, 0x180000000)))], []),
                ('reserved-memory', [('#address-cells', u32(2)), ('#size-cells', u32(2))], []),
            ])),
            'unaligned_main_base': build_fdt(('', [('#address-cells', u32(2)), ('#size-cells', u32(2))], [
                ('ddr-regions', [
                    ('region0', reg_pairs((0x80000000, 0x80000000))),
                    ('region1', reg_pairs((0x880001000, 0x100000000))),
                ], []),
                ('memory', [('device_type', b'memory\0'),
                            ('reg', reg_pairs((0x80000000, 0x80000000), (0x880001000, 0x100000000)))], []),
                ('reserved-memory', [('#address-cells', u32(2)), ('#size-cells', u32(2))], []),
            ])),
            'u64_overflow': build_fdt(('', [('#address-cells', u32(2)), ('#size-cells', u32(2))], [
                ('ddr-regions', [('region0', reg_pairs((0xfffffffffffff000, 0x2000)))], []),
                ('memory', [('device_type', b'memory\0'), ('reg', reg_pairs((0x80000000, 0x80000000)))], []),
                ('reserved-memory', [('#address-cells', u32(2)), ('#size-cells', u32(2))], []),
            ])),
        }
        for name, blob in cases.items():
            with self.subTest(case=name):
                p = self.root / f'bad_{name}.dtb'
                p.write_bytes(blob)
                self.assertFalse(self.run_parse(p)['ok'], f'expected rejection for {name}')

    def test_darwin_adt_set_chosen_property_matches_python_update_adt(self):
        placeholder_adt = make_adt_node(
            [('name', b'device-tree\0'), ('model', b'Mac17,11\0')],
            [
                make_adt_node([('name', b'other\0'), ('foo', b'bar\0')]),
                make_adt_node(
                    [('name', b'chosen\0'), ('dram-base', struct.pack('<Q', 0x80000000)),
                     ('dram-size', struct.pack('<Q', 0x80000000)), ('keep-me', b'preserved\0')],
                    [make_adt_node([('name', b'memory-map\0'), ('TrustCache', b'\x00' * 16)])],
                ),
                make_adt_node([('name', b'cpus\0')]),
            ],
        )
        adt_in = self.root / 'in.adt'
        adt_out = self.root / 'out.adt'
        adt_in.write_bytes(placeholder_adt)
        subprocess.run([str(self.bin), 'patch-adt', str(self.abl_dtb), str(adt_in), str(adt_out)], check=True)

        extracted = MEMORY['extract'](self.abl_dtb)
        py_layout = MEMORY['physical_layout'](extracted['banks'], extracted['granted'], extracted['reserved'])
        py_adt = ORACLE['update_adt'](placeholder_adt, py_layout)

        c_chosen = parse_adt_chosen(adt_out.read_bytes())
        py_chosen = parse_adt_chosen(py_adt)
        self.assertEqual(c_chosen, py_chosen)

    def test_gunyah_queues_forwarded_to_chosen(self):
        source = self.root / 'rm.dts'
        dtb = self.root / 'rm.dtb'
        src, dst = self.root / 'rm.in', self.root / 'rm.out'
        src.write_bytes(make_adt_node([('name', b'device-tree\0')], [make_adt_node([('name', b'chosen\0')])]))
        for parent, nr, ni, status in [
            ('hypervisor', 16, 24, None), ('soc', 16, 24, None), ('hypervisor', 8, 24, None),
            ('hypervisor', 16, 28, None), ('hypervisor', 16, 0, None), ('hypervisor', 0, 0, None),
            ('hypervisor', 16, 24, 'okay'), ('hypervisor', 16, 24, 'disabled'), ('hypervisor', 16, 24, 'fail'),
        ]:
            with self.subTest(parent=parent, reg=nr, irq=ni, status=status):
                bus = f'status = "{status}";' if status else ''
                node = ''
                if nr:
                    irq = f'interrupts = [{bytes(range(16, 16 + ni)).hex()}];' if ni else ''
                    node = ('rm@1 { compatible = "qcom,rm", "gunyah-resource-manager"; '
                            f'reg = [{bytes(range(nr)).hex()}]; {irq} }};')
                source.write_text(ABL_DTS.read_text() + f'\n/ {{ {parent} {{ {bus} {node} }}; }};\n')
                subprocess.run(['dtc', '-q', '-I', 'dts', '-O', 'dtb', '-o', dtb, source], check=True)
                subprocess.run([self.bin, 'patch-adt', dtb, src, dst], check=True)
                chosen = parse_adt_chosen(dst.read_bytes())
                expected = bytes(range(40)) if (parent, nr, ni) == ('hypervisor', 16, 24) and status in (None, 'okay') else None
                self.assertEqual(chosen.get('gunyah-resource-manager'), expected)

    def test_deep_ignored_subtrees_parse_cleanly(self):
        deep = ('leaf', [('prop', u32(1))], [])
        for i in range(20):
            deep = (f'sub-{i}', [('level', u32(i))], [deep])
        fdt = build_fdt(('', [('#address-cells', u32(2)), ('#size-cells', u32(2))], [
            ('ddr-regions', [
                ('region0', reg_pairs((0x80000000, 0x80000000))),
                ('region1', reg_pairs((0x880000000, 0x200000000))),
            ], []),
            ('memory', [('device_type', b'memory\0'),
                        ('reg', reg_pairs((0x80000000, 0x80000000), (0x880000000, 0x200000000)))], []),
            ('reserved-memory', [('#address-cells', u32(2)), ('#size-cells', u32(2))], []),
            deep,
        ]))
        p = self.root / 'deep.dtb'
        p.write_bytes(fdt)
        self.assert_matches_python_oracle(p)

    def test_python_parser_matches_c_limits_and_bounds(self):
        base = bytearray(build_fdt(('', [('#address-cells', u32(2)), ('#size-cells', u32(2))], [
            ('ddr-regions', [
                ('region0', reg_pairs((0x80000000, 0x80000000))),
                ('region1', reg_pairs((0x880000000, 0x200000000))),
            ], []),
            ('memory', [('device_type', b'memory\0'),
                        ('reg', reg_pairs((0x80000000, 0x80000000), (0x880000000, 0x200000000)))], []),
            ('reserved-memory', [('#address-cells', u32(2)), ('#size-cells', u32(2))], []),
        ])))

        # Truncated header (< 40 bytes), unaligned off_dt_struct, unaligned off_mem_rsvmap, and > 16 MiB totalsize.
        with self.assertRaises(ValueError):
            MEMORY['nodes'](bytes(base[:20]))
        bad_struct_align = bytearray(base)
        struct.pack_into('>I', bad_struct_align, 8, struct.unpack_from('>I', bad_struct_align, 8)[0] + 2)
        with self.assertRaises(ValueError):
            MEMORY['nodes'](bytes(bad_struct_align))
        bad_rsv_align = bytearray(base)
        struct.pack_into('>I', bad_rsv_align, 16, 44)
        with self.assertRaises(ValueError):
            MEMORY['nodes'](bytes(bad_rsv_align))
        bad_total = bytearray(base)
        struct.pack_into('>I', bad_total, 4, MEMORY['MAX_FDT_SIZE'] + 4)
        with self.assertRaises(ValueError):
            MEMORY['nodes'](bytes(bad_total))

        # High RAM split into > MAX_MAIN (64) fragments must be rejected just like PianoMemoryFdt.c.
        holes = [[0x880000000 + i * 0x200000 + 0x100000, 0x880000000 + i * 0x200000 + 0x101000]
                 for i in range(65)]
        with self.assertRaises(ValueError):
            MEMORY['physical_layout'](
                [[0x80000000, 0x80000000 + 0x80000000], [0x880000000, 0x880000000 + 0x200000000]],
                [[0x80000000, 0x80000000 + 0x80000000], [0x880000000, 0x880000000 + 0x200000000]],
                holes,
            )


if __name__ == '__main__':
    unittest.main()
