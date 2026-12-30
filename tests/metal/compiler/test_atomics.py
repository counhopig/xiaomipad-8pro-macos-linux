# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Atomic operations, as Metal's functions and as instructions of LLVM: what they leave in memory, what they return and what they order."""
import functools
import math
import re
import struct
import unittest

import air
import lab
import test_stages

THREADS = 64
SCOPE, ORDER = 2, 0                                    # of the device, relaxed


def compile(body, locals='', cell_space=1, **options):
    """A kernel of the buffers %cell and %out, with %i the number of the thread and %own its place in %out."""
    return lab.compile(air.assemble(f'''{locals}
define void @test(ptr addrspace({cell_space}) %cell, ptr addrspace(1) %out, i32 %i) {{
%own = getelementptr i32, ptr addrspace(1) %out, i32 %i
{body}
ret void
}}
!air.kernel = !{{!0}}
!0 = !{{ptr @test, !{{}}, !{{!{{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write"}}, !{{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write"}}, !{{i32 2, !"air.thread_index_in_threadgroup"}}}}}}
'''), lab.COMPUTE, threads=(THREADS, 1, 1), **options)


def run(body, held, locals=''):
    """What a threadgroup leaves in %cell, which held these bytes, and in %out."""
    nir, header = compile(body, locals)
    cell, out = lab.Buffer(held), lab.Buffer(bytes(8 * THREADS))
    lab.dispatch(nir, header, lab.record(header, lab.Heap(), {0: cell.address, 1: out.address}), (1, 1, 1), (THREADS, 1, 1))
    return cell.bytes(), out.bytes()


def function(name, t, memory='global'):
    """The call of the AIR function, and its declaration."""
    space = 1 if memory == 'global' else 3
    called = f'@air.atomic.{memory}.{name}.{"f32" if t == "float" else t}'
    return f'call {t} {called}(ptr addrspace({space}) %cell, {t} %x, i32 {ORDER}, i32 {SCOPE}, i1 true)', f'declare {t} {called}(ptr addrspace({space}), {t}, i32, i32, i1)\n'


def signed(bits):
    return lambda x: x - (x >> bits - 1 << bits)


class LoadsAndStores(unittest.TestCase):
    def test_atomic_cells(self):
        """AIR and LLVM must agree on the address spaces and types the GPU can access atomically."""
        for memory, space, cell in (('global', 1, '%cell'), ('local', 3, '@shared')):
            ptr = f'ptr addrspace({space})'
            for t in ('i8', 'i16', 'i32', 'i64', 'float'):
                shared = '' if space == 1 else f'@shared = internal addrspace(3) global {t} undef\n'
                suffix, bits, value = ('f32', 32, '1.0') if t == 'float' else (t, int(t[1:]), '1')
                load = f'@air.atomic.{memory}.load.{suffix}'
                store = f'@air.atomic.{memory}.store.{suffix}'
                declarations = (f'declare {t} {load}({ptr}, i32, i32, i1)\n'
                                f'declare void {store}({ptr}, {t}, i32, i32, i1)\n')
                for operation in (f'%v = call {t} {load}({ptr} {cell}, i32 0, i32 2, i1 true)',
                                  f'call void {store}({ptr} {cell}, {t} {value}, i32 0, i32 2, i1 true)',
                                  f'%v = load atomic {t}, {ptr} {cell} acquire, align {bits // 8}',
                                  f'store atomic {t} {value}, {ptr} {cell} release, align {bits // 8}'):
                    with self.subTest(operation):
                        if operation.startswith('%v'):
                            operation += f'\nstore {t} %v, ptr addrspace(1) %own'
                        if bits == 32 or (space == 1 and bits == 64):
                            compile(operation, shared + declarations)
                        else:
                            with self.assertRaisesRegex(lab.Refused, f'{bits} bits of'):
                                compile(operation, shared + declarations)

    def test_constant_buffer(self):
        # A constant buffer is passed as a 64-bit GPU address, just like writable device memory.
        for op in ('%x = load atomic i32, ptr addrspace(2) %cell acquire, align 4\nstore i32 %x, ptr addrspace(1) %own',
                   'store atomic i32 1, ptr addrspace(2) %cell release, align 4',
                   '%x = atomicrmw add ptr addrspace(2) %cell, i32 1 monotonic',
                   '%x = cmpxchg ptr addrspace(2) %cell, i32 0, i32 1 acq_rel acquire'):
            with self.subTest(op), self.assertRaisesRegex(lab.Refused, 'constant memory'):
                compile(op, cell_space=2)

    def test_resource_buffer(self):
        for op in ('%x = load atomic i32, ptr addrspace(8) %cell acquire, align 4\nstore i32 %x, ptr addrspace(1) %own',
                   'store atomic i32 1, ptr addrspace(8) %cell release, align 4',
                   '%x = atomicrmw add ptr addrspace(8) %cell, i32 1 monotonic',
                   '%x = cmpxchg ptr addrspace(8) %cell, i32 0, i32 1 acq_rel acquire'):
            with self.subTest(op), self.assertRaisesRegex(lab.Refused, 'resource memory'):
                compile(op, cell_space=8)

    def test_air_memory_name(self):
        for name, space in (('local', 1), ('global', 3)):
            ptr = f'ptr addrspace({space})'
            cell = '%cell' if space == 1 else '@shared'
            fn = f'@air.atomic.{name}.load.i32'
            with self.subTest(name), self.assertRaisesRegex(lab.Refused, 'address space'):
                compile(f'%x = call i32 {fn}({ptr} {cell}, i32 0, i32 2, i1 true)\nstore i32 %x, ptr addrspace(1) %own',
                        f'@shared = internal addrspace(3) global i32 undef\ndeclare i32 {fn}({ptr}, i32, i32, i1)')

    def test_read_and_write(self):
        # Each invocation owns one cell. Read it, then replace it with the invocation index.
        for t, code in (('i32', 'I'), ('i64', 'Q'), ('float', 'f')):
            size = struct.calcsize('<' + code)
            suffix = 'f32' if t == 'float' else t
            cast = {'i32': 'add i32 %i, 0', 'i64': 'zext i32 %i to i64', 'float': 'uitofp i32 %i to float'}[t]
            load, store = f'@air.atomic.global.load.{suffix}', f'@air.atomic.global.store.{suffix}'
            layout = f'<{THREADS}{code}'
            before = struct.pack(layout, *range(100, 100 + THREADS))
            for metal in (True, False):
                with self.subTest(t, metal=metal):
                    ptr = 'ptr addrspace(1)'
                    instructions = (f'%v = call {t} {load}({ptr} %at, i32 0, i32 2, i1 true)\n'
                                    f'call void {store}({ptr} %at, {t} %x, i32 0, i32 2, i1 true)') if metal else (
                                    f'%v = load atomic {t}, {ptr} %at acquire, align {size}\n'
                                    f'store atomic {t} %x, {ptr} %at release, align {size}')
                    after, output = run(f'%at = getelementptr {t}, {ptr} %cell, i32 %i\n%x = {cast}\n{instructions}\n'
                                        f'%to = getelementptr {t}, {ptr} %out, i32 %i\nstore {t} %v, {ptr} %to', before,
                                        f'declare {t} {load}({ptr}, i32, i32, i1)\ndeclare void {store}({ptr}, {t}, i32, i32, i1)')
                    self.assertEqual(output[:len(before)], before)
                    self.assertEqual(after, struct.pack(layout, *range(THREADS)))

    def test_private_memory(self):
        for op in ('%v = load atomic i32, ptr %p acquire, align 4', 'store atomic i32 1, ptr %p release, align 4'):
            with self.subTest(op), self.assertRaisesRegex(lab.Refused, 'no other thread'):
                compile('%p = alloca i32\n' + op)


class Integers(unittest.TestCase):
    def operations(self, bits):
        most, number = 2**bits - 1, signed(bits)
        return {'xchg': ('xchg', 7, lambda x, y: y), 'add': ('add.s', 3, lambda x, y: x + y & most), 'sub': ('sub.u', 3, lambda x, y: x - y & most),
                'and': ('and.u', most, lambda x, y: x & y), 'or': ('or.s', 0, lambda x, y: x | y), 'xor': ('xor.u', 5, lambda x, y: x ^ y),
                'min': ('min.s', 9, lambda x, y: min(x, y, key=number)), 'max': ('max.s', most, lambda x, y: max(x, y, key=number)),
                'umin': ('min.u', most, min), 'umax': ('max.u', 9, max)}

    def test_what_they_leave_and_return(self):
        """Threads that each bring another number: the values they find are those that lead from the first to the last."""
        for t, bits, code in (('i32', 32, 'I'), ('i64', 64, 'Q')):
            brought = [(n * 0x9e3779b97f4a7c15 | 1) % 2**bits for n in range(1, THREADS + 1)]
            table = '@table = internal addrspace(2) constant [64 x {t}] [{x}]\n'.format(t=t, x=', '.join(f'{t} {x}' for x in brought))
            for name, (spelled, start, apply) in self.operations(bits).items():
                for metal in (False, True):
                    with self.subTest(name, t=t, metal=metal):
                        call, declaration = function(spelled, t)
                        cell, out = run(f'''%at = getelementptr [64 x {t}], ptr addrspace(2) @table, i32 0, i32 %i
%x = load {t}, ptr addrspace(2) %at
%old = {call if metal else f'atomicrmw {name} ptr addrspace(1) %cell, {t} %x monotonic'}
%place = getelementptr {t}, ptr addrspace(1) %out, i32 %i
store {t} %old, ptr addrspace(1) %place''', struct.pack(f'<{code}', start), table + declaration)
                        last, = struct.unpack(f'<{code}', cell)
                        found = struct.unpack_from(f'<{THREADS}{code}', out)
                        self.assertEqual(sorted([*found, last]), sorted([start, *(apply(x, y) for x, y in zip(found, brought))]))
                        if name != 'xchg':
                            self.assertEqual(last, functools.reduce(apply, brought, start))

    def test_exchange_what_is_expected(self):
        """Every thread counts up once, again and again until nobody was faster, and leaves the number it found."""
        loop = '''br label %again
again:
%was = phi {t} [ 0, %0 ], [ %old, %again ]
%new = add {t} %was, 1
{exchange}
br i1 %done, label %left, label %again
left:
%word = {word}
store i32 %word, ptr addrspace(1) %own
'''
        instruction = '%pair = cmpxchg {weak} ptr addrspace({space}) {cell}, {t} %was, {t} %new acq_rel monotonic\n%old = extractvalue {{ {t}, i1 }} %pair, 0\n%done = extractvalue {{ {t}, i1 }} %pair, 1'
        called = '''store i32 %was, ptr %expected
%old = call i32 @air.atomic.global.cmpxchg.weak.i32(ptr addrspace(1) %cell, ptr %expected, i32 %new, i32 0, i32 0, i32 2, i1 true)
%left_there = load i32, ptr %expected
%done = icmp eq i32 %left_there, %was'''
        for t, weak in (('i32', ''), ('i32', 'weak'), ('i64', '')):
            with self.subTest(t, weak=weak):
                cell, out = run(loop.format(t=t, exchange=instruction.format(t=t, weak=weak, space=1, cell='%cell'), word='trunc i64 %was to i32' if t == 'i64' else 'add i32 %was, 0'), bytes(8))
                self.assertEqual((THREADS, list(range(THREADS))), (struct.unpack('<Q', cell)[0], sorted(struct.unpack_from(f'<{THREADS}I', out))))
        with self.subTest('of Metal'):
            body = '%expected = alloca i32\n' + loop.format(t='i32', exchange=called, word='add i32 %was, 0')
            cell, out = run(body, bytes(4), 'declare i32 @air.atomic.global.cmpxchg.weak.i32(ptr addrspace(1), ptr, i32, i32, i32, i32, i1)\n')
            self.assertEqual((THREADS, list(range(THREADS))), (struct.unpack('<I', cell)[0], sorted(struct.unpack_from(f'<{THREADS}I', out))))
        with self.subTest('in threadgroup memory'):
            body = 'store i32 0, ptr addrspace(3) @shared\ncall void @air.wg.barrier(i32 2, i32 1)\n'
            body += loop.format(t='i32', exchange=instruction.format(t='i32', weak='', space=3, cell='@shared'), word='add i32 %was, 0')
            _, out = run(body, bytes(4), '@shared = internal addrspace(3) global i32 undef\ndeclare void @air.wg.barrier(i32, i32)\n')
            self.assertEqual(list(range(THREADS)), sorted(struct.unpack_from(f'<{THREADS}I', out)))

    def test_compare_exchange_result(self):
        """Exactly one thread observes zero and succeeds. Every other thread observes one and fails."""
        cell, out = run("""%pair = cmpxchg ptr addrspace(1) %cell, i32 0, i32 1 acq_rel acquire
%old = extractvalue { i32, i1 } %pair, 0
%ok = extractvalue { i32, i1 } %pair, 1
%result = select i1 %ok, i32 2, i32 0
%both = or i32 %old, %result
store i32 %both, ptr addrspace(1) %own""", bytes(4))
        self.assertEqual(cell, struct.pack('<I', 1))
        self.assertEqual(sorted(struct.unpack_from(f'<{THREADS}I', out)), [1] * (THREADS - 1) + [2])

    def test_in_threadgroup_memory(self):
        for metal in (False, True):
            with self.subTest(metal=metal):
                call, declaration = function('add.u', 'i32', 'local')
                call = call.replace('%cell', '@shared') if metal else 'atomicrmw volatile add ptr addrspace(3) @shared, i32 %x acq_rel'
                _, out = run(f'''store i32 1, ptr addrspace(3) @shared
call void @air.wg.barrier(i32 2, i32 1)
%x = add i32 %i, 0
%old = {call}
call void @air.wg.barrier(i32 2, i32 1)
%sum = load atomic i32, ptr addrspace(3) @shared monotonic, align 4
store i32 %sum, ptr addrspace(1) %own''', bytes(4), '@shared = internal addrspace(3) global i32 undef\ndeclare void @air.wg.barrier(i32, i32)\n' + declaration)
                self.assertEqual({1 + sum(range(THREADS))}, set(struct.unpack_from(f'<{THREADS}I', out)))


class Floats(unittest.TestCase):
    def left(self, name, start, x, metal):
        call, declaration = function(name, 'float')
        cell, out = run(f'%x = bitcast i32 {struct.unpack("<i", struct.pack("<f", x))[0]} to float\n'
                        f'%old = {call if metal else f"atomicrmw f{name} ptr addrspace(1) %cell, float %x monotonic"}\nstore float %old, ptr addrspace(1) %own', struct.pack('<f', start), declaration)
        return struct.unpack('<f', cell)[0], struct.unpack_from(f'<{THREADS}f', out)

    def test_what_they_leave_and_return(self):
        for metal in (False, True):
            for name, start, x, last in (('add', 0.5, 1.5, 96.5), ('sub', 0.5, 1.5, -95.5), ('min', 2.0, -1.0, -1.0), ('max', 2.0, 3.0, 3.0)):
                with self.subTest(name, metal=metal):
                    left, found = self.left(name, start, x, metal)
                    self.assertEqual(last, left)
                    self.assertEqual({start + n * (last - start) / THREADS for n in range(THREADS)} if name in ('add', 'sub') else {start, last} if start != last else {start}, set(found))

    def test_of_no_number(self):
        """The least and the most are the number, whichever side it is on, and a sum of infinities stays one."""
        for metal in (False, True):
            for name, start, x, last in (('min', 1.0, math.nan, 1.0), ('max', 1.0, math.nan, 1.0), ('min', math.nan, 1.0, 1.0), ('max', math.nan, 1.0, 1.0), ('add', math.inf, 1.0, math.inf)):
                with self.subTest(name, start=start, x=x, metal=metal):
                    self.assertEqual(last, self.left(name, start, x, metal)[0])
            self.assertTrue(math.isnan(self.left('add', math.inf, -math.inf, metal)[0]))
            self.assertEqual(1.0, math.copysign(1.0, self.left('add', -0.0, 0.0, metal)[0]))

    def test_exchange(self):
        cell, _ = run('%x = uitofp i32 %i to float\n%old = atomicrmw xchg ptr addrspace(1) %cell, float 3.0 monotonic\nstore float %old, ptr addrspace(1) %own', struct.pack('<f', 1.0))
        self.assertEqual(3.0, struct.unpack('<f', cell)[0])


class Fragments(unittest.TestCase):
    def test_each_pixel_counts_once(self):
        """And the threads that only help it to its derivatives not at all. What the GPU does as a loop until an exchange succeeds is not for them:
        their exchanges do nothing."""
        target = test_stages.Target(lab.Heap())
        cells = lab.Buffer(struct.pack('<2f2Q', 0.5, 0.5, 5, 5))
        shade = test_stages.fragment('''%word = getelementptr float, ptr addrspace(1) %cell, i32 1
%whole = getelementptr i64, ptr addrspace(1) %cell, i32 1
%other = getelementptr i64, ptr addrspace(1) %cell, i32 2
%f0 = atomicrmw fadd ptr addrspace(1) %cell, float %one monotonic
%f1 = call float @air.atomic.global.add.f32(ptr addrspace(1) %word, float %one, i32 0, i32 2, i1 true)
%w0 = atomicrmw add ptr addrspace(1) %whole, i64 1 monotonic
%w1 = atomicrmw umax ptr addrspace(1) %other, i64 9 monotonic
%w = add i64 %w0, %w1
%w2 = uitofp i64 %w to float
%sum = fadd float %f0, %f1
%all = fadd float %sum, %w2
%d = call float @air.dfdx.f32(float %all)
%r = insertelement <4 x float> zeroinitializer, float %d, i32 0
ret <4 x float> %r''', [('float %one', test_stages.varying(0, 0)), ('ptr addrspace(1) %cell', '!"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write"')],
                                     declarations='declare float @air.atomic.global.add.f32(ptr addrspace(1), float, i32, i32, i1)\ndeclare float @air.dfdx.f32(float)')
        test_stages.draw(test_stages.corners([('float', '1.0', 0)]), shade, [target], buffers={0: cells.address})
        pixels = len(target.pixels())
        self.assertEqual((pixels + 0.5, pixels + 0.5, pixels + 5, 9), struct.unpack('<2f2Q', cells.bytes()))


class Orders(unittest.TestCase):
    def fences(self, instruction):
        """How many the GPU gets before and after what it does with %cell, and how often a core forgets what it read of other threadgroups' memory."""
        code = test_stages.machine_code('@shared = internal addrspace(3) global i32 undef\n' + air.kernel(
            instruction, [], ['i32'], extra=[('ptr addrspace(1) %cell', '!"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write"')])).split('Native code')[1]
        before, after = re.match(r'(.*)\b(?:atomic|ldg|stg)\.(.*)\bstg\.', code, re.DOTALL).groups()
        return before.count('fence.'), after.count('fence.'), code.count('ccinv')

    def test_what_the_gpu_is_told(self):
        """Only other threadgroups may have left something else in memory than a core remembers."""
        for order, before, after in (('monotonic', 0, 0), ('release', 1, 0), ('acquire', 0, 1), ('acq_rel', 1, 1), ('seq_cst', 1, 1)):
            with self.subTest(order):
                self.assertEqual((before, after, after), self.fences(f'%r0 = atomicrmw xchg ptr addrspace(1) %cell, i32 1 {order}'))
                self.assertEqual((before, after, 0), self.fences(f'%r0 = atomicrmw xchg ptr addrspace(3) @shared, i32 1 {order}'))

    def test_of_other_instructions(self):
        for instruction, fences in (('%r0 = load atomic i32, ptr addrspace(1) %cell acquire, align 4', (0, 1, 1)), ('%r0 = load atomic i32, ptr addrspace(1) %cell monotonic, align 4', (0, 0, 0)),
                                    ('%pair = cmpxchg ptr addrspace(1) %cell, i32 0, i32 1 release acquire\n%r0 = extractvalue { i32, i1 } %pair, 0', (1, 1, 1)),
                                    ('%r0 = load i32, ptr addrspace(1) %cell\nfence acquire', (0, 1, 1)), ('fence release\n%r0 = load i32, ptr addrspace(1) %cell', (1, 0, 0)),
                                    ('store atomic i32 1, ptr addrspace(1) %cell release, align 4\n%r0 = add i32 0, 0', (1, 0, 0))):
            with self.subTest(instruction):
                self.assertEqual(fences, self.fences(instruction))


class Refusals(unittest.TestCase):
    def test_what_the_gpu_does_not_have(self):
        shared = '@shared = internal addrspace(3) global i64 undef\n'
        for body, why in (('%x = atomicrmw nand ptr addrspace(1) %cell, i32 1 monotonic', 'nand'), ('%x = atomicrmw uinc_wrap ptr addrspace(1) %cell, i32 1 monotonic', 'uinc_wrap'),
                          ('%x = atomicrmw add ptr addrspace(3) @shared, i64 1 monotonic', '64 bits of threadgroup memory'), ('%x = atomicrmw xchg ptr addrspace(1) %cell, i8 1 monotonic', '8 bits of device'),
                          ('%own_ = alloca i32\n%x = cmpxchg ptr %own_, i32 0, i32 1 monotonic monotonic', 'no other thread')):
            with self.subTest(why), self.assertRaisesRegex(lab.Refused, why):
                compile(body, shared)


if __name__ == '__main__':
    unittest.main()
