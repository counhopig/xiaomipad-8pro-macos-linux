# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check discovery of the shared multiplyAdd shader without invoking clang."""
from contextlib import redirect_stdout
from io import StringIO
import sys
import unittest
from unittest.mock import patch

import check_shaders


class ShaderDiscovery(unittest.TestCase):
    def test_shared_kernel(self):
        gpu = check_shaders.CONFORMANCE / 'Gpu.mm'
        expression = 'word = word * by.x + by.y;'
        text = gpu.read_text()
        start = text.rindex('R"metal(', 0, text.index(expression))
        line = text.count('\n', 0, start) + 1

        def record(clang, prelude, source):
            bodies.append(source)
            self.assertNotEqual(source, prelude)
            return 'injected failure' if expression in source else ''

        for files in ([], [str(gpu)]):
            with self.subTest(files=files):
                bodies = []
                output = StringIO()
                with patch.object(sys, 'argv', ['check_shaders.py', 'clang++', *files]), \
                        patch.object(check_shaders, 'problems', record), redirect_stdout(output):
                    failed = check_shaders.main()
                kernels = [body for body in bodies if expression in body]
                self.assertEqual(len(kernels), 1)
                self.assertIn('kernel void run', kernels[0])
                self.assertTrue(failed)
                self.assertIn(f'Gpu.mm:{line}:', output.getvalue())
                self.assertIn('injected failure', output.getvalue())


if __name__ == '__main__':
    unittest.main()
