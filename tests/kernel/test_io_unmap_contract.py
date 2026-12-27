#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1
"""Guard against passing permanent ml_io_map*() mappings to ml_io_unmap()."""
from pathlib import Path
import re
import unittest


PATCH_ROOT = Path(__file__).resolve().parents[2] / 'kernel/patches/xnu-12377.121.6'
SDAM_PATCH = PATCH_ROOT / 'local/arm64-export-serialized-PMIC-SDAM-read-write-helpers.patch'

UNMAP_CALL_RE = re.compile(r'\bml_io_unmap\s*\(([^,]+),')
IDENT_RE = re.compile(r'\b([A-Za-z_][A-Za-z0-9_]*)\b')
PERM_MAP_RE = re.compile(r'\b(ml_io_map|ml_io_map_with_prot|ml_io_map_wcomb)\s*\(')
UNMAPPABLE_MAP_RE = re.compile(r'\b(ml_io_map_unmappable|io_map)\s*\(')
CAST_KEYWORDS = {'vm_offset_t', 'uintptr_t', 'trunc_page', 'void', 'const', 'volatile'}


def extract_new_lines_by_file(patch_text):
    """Return {target_path: [post_patch_line, ...]} (context + added) for a unified diff."""
    files = {}
    current = None
    in_hunk = False
    for line in patch_text.splitlines():
        if line.startswith('+++ b/'):
            current = line[6:]
            files.setdefault(current, [])
            in_hunk = False
        elif line.startswith('+++ '):
            current = None
            in_hunk = False
        elif line.startswith('@@ '):
            in_hunk = True
        elif line.startswith('diff --git '):
            in_hunk = False
        elif current is not None and in_hunk and (line.startswith('+') or line.startswith(' ')):
            files[current].append(line[1:])
    return files


def extract_unmapped_var(arg_expr):
    """Pull the mapped pointer identifier out of an ml_io_unmap first argument."""
    for match in IDENT_RE.finditer(arg_expr):
        name = match.group(1)
        if name not in CAST_KEYWORDS:
            return name
    return None


def find_assignment_expr(lines, var_name):
    """Collect the full initializer expression for assignments to var_name."""
    assign_re = re.compile(rf'(?<!->)(?<!\.)\b{re.escape(var_name)}\s*(?<![=!<>])=(?!=)\s*(.*)')
    exprs = []
    i = 0
    while i < len(lines):
        m = assign_re.search(lines[i])
        if m:
            chunk = m.group(1)
            j = i + 1
            while ';' not in chunk and j < len(lines):
                chunk += ' ' + lines[j].strip()
                j += 1
            exprs.append(chunk)
        i += 1
    return exprs


class IoUnmapContractTests(unittest.TestCase):
    def test_sdam_map_uses_unmappable_windows(self):
        post = extract_new_lines_by_file(SDAM_PATCH.read_text())
        lines = post['osfmk/arm64/machine_routines.c']
        body = []
        in_fn = False
        for line in lines:
            if line.startswith('sm8750_sdam_map('):
                in_fn = True
            elif in_fn and line == '}':
                body.append(line)
                break
            if in_fn:
                body.append(line)
        self.assertTrue(body, 'sm8750_sdam_map() body not found in patch')
        text = '\n'.join(body)
        self.assertIsNone(
            PERM_MAP_RE.search(text),
            'sm8750_sdam_map() must not allocate unmapped windows with permanent ml_io_map*()',
        )
        for var in ('core', 'cnfg', 'obsv_page', 'chnl'):
            exprs = find_assignment_expr(body, var)
            self.assertEqual(len(exprs), 1, f'expected single mapping assignment for {var}')
            self.assertIn('ml_io_map_unmappable(', exprs[0], f'{var} must use ml_io_map_unmappable()')
            self.assertIn('VM_WIMG_IO', exprs[0], f'{var} must map with VM_WIMG_IO')

    def test_series_ml_io_unmap_targets_are_unmappable(self):
        series = [
            line.strip()
            for line in (PATCH_ROOT / 'series').read_text().splitlines()
            if line.strip() and not line.strip().startswith('#')
        ]
        checked = 0
        for rel in series:
            post = extract_new_lines_by_file((PATCH_ROOT / rel).read_text())
            for target, lines in post.items():
                for line in lines:
                    m = UNMAP_CALL_RE.search(line)
                    if not m:
                        continue
                    var = extract_unmapped_var(m.group(1))
                    if not var:
                        continue
                    exprs = find_assignment_expr(lines, var)
                    for expr in exprs:
                        if PERM_MAP_RE.search(expr):
                            self.fail(
                                f'{rel} ({target}): {var} is passed to ml_io_unmap() '
                                f'but allocated permanently via {expr.strip()}'
                            )
                        if UNMAPPABLE_MAP_RE.search(expr):
                            checked += 1
                            if re.search(r'\bio_map\s*\(', expr):
                                self.assertRegex(
                                    expr,
                                    r'\btrue\s*\)',
                                    f'{rel} ({target}): {var} uses io_map() without unmappable=true: {expr.strip()}',
                                )
        self.assertGreaterEqual(checked, 6, 'expected to verify SDAM, LLCC, RPMh, and FBDUMP mappings')


if __name__ == '__main__':
    unittest.main()
