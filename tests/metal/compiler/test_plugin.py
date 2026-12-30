# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The library as Metal's compiler service calls it."""
from pathlib import Path
import re
import subprocess
import sys
import unittest

import air
import lab

CHIP = int(re.search(r'chipID = (\w+)', (Path(__file__).parents[3] / 'userland/metal/shader_abi.h').read_text())[1], 16)
CALL = '''import ctypes as c, sys
import lab
plugin = c.CDLL(str(lab.BUILD / 'compiler.so'))
plugin.MTLCompilerCreate.restype = c.c_void_p
c.CDLL(None).openlog(b'test', 0x20, 0)                 # LOG_PERROR: also to standard error
chip, key, bitcode = c.c_uint32(int(sys.argv[1])), bytes.fromhex(sys.argv[2]), sys.stdin.buffer.read()
out, error = [c.c_uint64() for _ in range(6)], c.c_char_p()
failed = plugin.MTLCompilerBuildRequestWithSerializedBitcode(c.c_void_p(plugin.MTLCompilerCreate(c.byref(chip), c.c_size_t(4))), key or None, c.c_size_t(len(key)), 0, bitcode,
                                                             c.c_size_t(len(bitcode)), *map(c.byref, out), c.byref(error))
print(failed, out[1].value > 0, (error.value or b'').decode())
'''


class Refusals(unittest.TestCase):
    def build(self, text, stage=lab.COMPUTE, chip=CHIP, key=None):
        """Whether it failed, whether there is code, what the application gets to know, and the lines in the system's log."""
        run = subprocess.run([sys.executable, '-c', CALL, str(chip), bytes(lab.CompileKey(stage=stage) if key is None else key).hex()],
                             input=air.assemble(text), cwd=Path(__file__).parent, capture_output=True, check=True)
        failed, code, why = run.stdout.decode().rstrip('\n').split(' ', 2)
        return int(failed), code == 'True', why, [line.split(': ', 1)[1] for line in run.stderr.decode().splitlines()]

    def test_leave_a_line_in_the_log(self):
        good = air.kernel('%r0 = add i32 %x0, 1', ['i32'], ['i32'])
        self.assertEqual((0, True, '', []), self.build(good))
        for text, options, name, why in (
                (air.kernel('%r0 = call i32 @air.unheard_of(i32 %x0)', ['i32'], ['i32'], 'declare i32 @air.unheard_of(i32)'), {},
                 'kernel function test', 'The function air.unheard_of is not supported'),
                (good, {'stage': lab.VERTEX}, 'vertex function test', 'The function is not of the stage its key names'),
                (good.replace('air.thread_position_in_grid', 'air.unheard_of'), {}, 'kernel function test', 'unheard_of'),
                (good, {'key': b'\x01'}, 'fragment function without a name', 'The shader key is of another version of the driver'),
                (good, {'key': b''}, 'vertex function without a name', 'The shader key is of another version of the driver'),
                (good, {'chip': 7}, 'kernel function without a name', 'The GPU 7 is not supported')):
            with self.subTest(why):
                failed, code, told, log = self.build(text, **options)
                self.assertEqual((1, False, [f'Adreno Metal: refused: {name}: {told}']), (failed, code, log))
                self.assertIn(why, told)


if __name__ == '__main__':
    unittest.main()
