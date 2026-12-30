# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Synthetic data only. Exercise both the CLI and the encoded ICC values."""
import ctypes as ct
import ctypes.util
import runpy
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from struct import unpack_from

TOOL = Path(__file__).resolve().parents[2] / 'tools/qdcm-to-icc.py'
ICC = runpy.run_path(str(TOOL))
DISPLAY_P3 = '.68 .32 .265 .69 .15 .06 .3127 .3290'.split()
POINTS = '''<PrimaryRed x=".64" y=".33"/><PrimaryGreen>.30 .60</PrimaryGreen>
<PrimaryBlue>.15 .06</PrimaryBlue><WhitePoint>.3127 .329</WhitePoint>'''
MODES = f'''<Root><Mode name="One"><Calibration>{POINTS}<Gamma>2.2</Gamma></Calibration></Mode>
<Mode><Name>Two</Name><Calibration>{POINTS}<PCC>1 .1 0 0 .9 0 0 0 1</PCC>
<IGC>0 .25 1</IGC></Calibration></Mode></Root>'''


def decode(data):
    count, = unpack_from('>I', data, 128)
    entries = [unpack_from('>4sII', data, 132+i*12) for i in range(count)]
    return entries, {sig: data[pos:pos+n] for sig, pos, n in entries}


def values(tag):
    return [v/65536 for v in unpack_from(f'>{(len(tag)-8)//4}i', tag, 8)]


class ProfileTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.xml = Path(temp.name) / 'synthetic.xml'
        self.xml.write_text(MODES)
        self.output = self.xml.with_suffix('.icc')

    def cli(self, *args, success=True):
        r = subprocess.run([sys.executable, TOOL, *args], text=True, capture_output=True)
        self.assertEqual(r.returncode, 0 if success else 2, r.stderr)
        self.assertNotIn('Traceback', r.stderr)
        return r.stdout if success else r.stderr

    def close(self, actual, expected):
        self.assertEqual(len(actual), len(expected))
        for a, b in zip(actual, expected):
            self.assertAlmostEqual(a, b, delta=1e-4)

    def test_reference_colorants(self):
        # D65 RGB-to-XYZ columns and Bradford adaptation to the ICC PCS illuminant.
        for gamut, native, pcs in [
            ('SRGB', [.412391,.212639,.019331, .357584,.715169,.119195, .180481,.072192,.950532],
             [.43604,.22248,.01392, .38511,.71691,.09707, .14305,.06061,.71391]),
            ('P3', [.486571,.228975,0, .265668,.691739,.045113, .198217,.079287,1.043944],
             [.51512,.24119,-.00105, .29198,.69224,.04188, .15710,.06657,.78407])]:
            xy = DISPLAY_P3 if gamut == 'P3' else '.64 .33 .30 .60 .15 .06 .3127 .329'.split()
            out = self.output.with_name(gamut+'.icc')
            summary = self.cli('--xy', *xy, '--inspect', '-o', out)
            self.assertIn('6505 K', summary)
            self.assertIn('sRGB 100.00%', summary)
            self.assertIn('Display P3 100.00%' if gamut == 'P3' else 'Display P3 73.', summary)
            data = out.read_bytes()
            entries, tags = decode(data)
            self.assertEqual(unpack_from('>I', data)[0], len(data))
            self.assertEqual(data[8:24], b'\x02\x40\0\0mntrRGB XYZ ')
            self.assertEqual(data[36:40], b'acsp')
            self.assertEqual(len(data) % 4, 0)
            self.assertEqual(len(entries), 10)
            end = 132 + 12*len(entries)
            for _, pos, length in entries:
                self.assertEqual(pos % 4, 0)
                self.assertGreaterEqual(pos, end)
                self.assertEqual(data[end:pos], bytes(pos-end))
                end = pos+length
                self.assertLessEqual(end, len(data))
            self.assertEqual(tags[b'desc'][:4], b'desc')
            self.assertEqual(tags[b'cprt'][:4], b'text')
            self.assertEqual(tags[b'chad'][:4], b'sf32')
            chad = values(tags[b'chad'])
            self.close(chad, [1.04789,.02292,-.05022, .02958,.99048,-.01708, -.00925,.01507,.75168])
            inv = ICC['inverse']([chad[i:i+3] for i in range(0, 9, 3)])
            cols = [values(tags[k]) for k in (b'rXYZ', b'gXYZ', b'bXYZ')]
            self.close(sum(cols, []), pcs)
            self.close([ICC['dot'](r, col) for col in cols for r in inv], native)
            self.close(values(tags[b'wtpt']), [.9642,1,.8249])
            self.close(list(map(sum, zip(*cols))), values(tags[b'wtpt']))
            for k in (b'rTRC', b'gTRC', b'bTRC'):
                self.assertEqual(unpack_from('>4sII', tags[k]), (b'curv', 0, 4096))
                self.assertAlmostEqual(unpack_from('>H', tags[k], 12+2*2048)[0]/65535, .21415, delta=.0001)

    def test_modes(self):
        self.assertEqual(self.cli(self.xml, '--list-modes'), 'One\nTwo\n')
        for extra in ([], ['--mode', 'missing']):
            self.cli(self.xml, '--inspect', *extra, success=False)
        self.cli(self.xml, '--mode', 'One', '-o', self.output)
        tag = decode(self.output.read_bytes())[1][b'rTRC']
        self.assertEqual(unpack_from('>IH', tag, 8), (1, 563))
        self.cli(self.xml, '--mode', 'Two', '-o', self.output, success=False)
        self.output.unlink()
        self.cli(self.xml, '--mode', 'Two', '-o', self.output)
        tags = decode(self.output.read_bytes())[1]
        self.assertEqual(unpack_from('>I3H', tags[b'bTRC'], 8), (3, 0, 16384, 65535))
        p, matrix, _ = ICC['calibration'](ICC['modes'](self.xml)['Two'])
        model, _ = ICC['model'](p, matrix)
        scale = 1 + .1*(.212639-.715169)
        self.close(model[1], [.212639/scale, (.0212639+.9*.715169)/scale, .072192/scale])
        self.close(values(tags[b'chad']), sum(ICC['model'](p, matrix)[1], []))

    def test_invalid(self):
        for xml in ['<broken', '<!DOCTYPE Root>'+MODES, '<Root/>', MODES.replace('Two', 'One'),
                    MODES.replace(POINTS, ''), MODES.replace('.64', '-.1'), MODES.replace('.64', '.9'),
                    MODES.replace('.30 .60', '.15 .06'), MODES.replace('.329', 'nan'),
                    MODES.replace('.3127', '.01'), MODES.replace('2.2', '0')]:
            with self.subTest(xml=xml):
                self.xml.write_text(xml)
                self.cli(self.xml, '--mode', 'One', '-o', self.output, success=False)
                self.assertFalse(self.output.exists())
        for bad in ['<GC/>', '<GC>0 .8 .5 1</GC>', '<IGC>0 2 1</IGC>', '<GC>0 1</GC><IGC>0 1</IGC>',
                    '<PCC>1 2</PCC>', '<PCC>1 0 0 1 0 0 1 0 0</PCC>', '<Gamma>inf</Gamma>']:
            self.xml.write_text(f'<Calibration>{POINTS}{bad}</Calibration>')
            self.cli(self.xml, '--inspect', success=False)

    def test_standalone_gc(self):
        self.xml.write_text(f'<Calibration>{POINTS}<GC>0,0.5,1</GC></Calibration>')
        self.cli(self.xml, '-o', self.output)
        self.assertEqual(unpack_from('>I3H', decode(self.output.read_bytes())[1][b'gTRC'], 8),
                         (3, 0, 32768, 65535))

    def test_channel_curves(self):
        points = POINTS.replace('.15 .06', '<x>.15</x><y>.06</y>')
        lut = '<GC><B>0 .75 1</B><R>0 .25 1</R><G>0 .5 1</G></GC>'
        self.xml.write_text(f'<Calibration>{points}{lut}</Calibration>')
        self.cli(self.xml, '-o', self.output)
        tags = decode(self.output.read_bytes())[1]
        for k, value in zip((b'rTRC', b'gTRC', b'bTRC'), (16384, 32768, 49151)):
            self.assertEqual(unpack_from('>H', tags[k], 14)[0], value)

    def test_ambiguous_mode(self):
        for extra in ['Name="Other"', 'naME="One"', 'NAME="Other"']:
            self.xml.write_text(MODES.replace('name="One"', f'name="One" {extra}'))
            self.assertIn('ambiguous mode name', self.cli(self.xml, '--list-modes', success=False))
            self.assertIn('ambiguous mode name', self.cli(self.xml, '--mode', 'One', '-o',
                                                          self.output, success=False))
            self.assertFalse(self.output.exists())
        self.xml.write_text(MODES.replace('<Name>Two', '<Name>Other</Name><Name>Two'))
        self.assertIn('ambiguous mode name', self.cli(self.xml, '--list-modes', success=False))

    def test_invalid_colorants(self):
        points = '.64 .33 .30 .60 .15 .06 .3127 .329'
        for pcc, error in [('1 0 0 0 1 0 0 0 0.000001', 'singular matrix'),
                           ('1 0 -0.5 0 1 0 0 0 2', 'negative PCC panel drive'),
                           ('1 0 -0.5 0 1 .05 0 0 1', 'invalid PCC primaries'),
                           ('1 1 0 0 .0002 0 0 0 1', 'ill-conditioned PCS matrix'),
                           ('1 0 0 0 1 0 -0.1 0 1', 'invalid PCC primaries')]:
            with self.subTest(pcc=pcc):
                err = self.cli('--xy', *points.split(), '--pcc', *pcc.split(), '-o', self.output,
                               success=False)
                self.assertIn(error, err)
                self.assertIn(error, self.cli('--xy', *points.split(), '--pcc', *pcc.split(),
                                               '--inspect', success=False))
                self.assertFalse(self.output.exists())
        for xy in (points.replace('.64', '0'), points.replace('.33', '0'),
                   points.replace('.64 .33', '.68000001 .32'), points.replace('.3127 .329', '.5 .51')):
            self.assertIn('invalid xy', self.cli('--xy', *xy.split(), '--inspect', success=False))

    def linear_gc(self, count):
        lut = ' '.join(str(i/(count-1)) for i in range(count))
        self.xml.write_text(f'<Calibration>{POINTS}<GC>{lut}</GC></Calibration>')

    def test_gc_limit(self):
        self.linear_gc(32768)
        self.assertIn('32767', self.cli(self.xml, '-o', self.output, success=False))
        self.assertFalse(self.output.exists())
        self.linear_gc(32767)
        self.cli(self.xml, '-o', self.output)
        for key in (b'rTRC', b'gTRC', b'bTRC'):
            self.assertEqual(unpack_from('>I', decode(self.output.read_bytes())[1][key], 8), (32767,))

    @unittest.skipUnless(ctypes.util.find_library('lcms2'), 'Little CMS unavailable')
    def test_lcms_roundtrip(self):
        cms = ct.CDLL(ctypes.util.find_library('lcms2'))
        ptr, uint = ct.c_void_p, ct.c_uint32

        def bind(name, result, *args):
            func = getattr(cms, name)
            func.restype, func.argtypes = result, args
            return func

        open_profile = bind('cmsOpenProfileFromFile', ptr, ct.c_char_p, ct.c_char_p)
        close = bind('cmsCloseProfile', ct.c_int, ptr)
        create = bind('cmsCreateTransform', ptr, ptr, uint, ptr, uint, uint, uint)
        delete = bind('cmsDeleteTransform', None, ptr)
        transform = bind('cmsDoTransform', None, ptr, ptr, ptr, uint)
        xyz = bind('cmsCreateXYZProfile', ptr)()
        self.assertTrue(xyz)
        self.addCleanup(close, xyz)
        # lcms2.h TYPE_RGB_DBL and TYPE_XYZ_DBL, relative colorimetric intent.
        rgb_fmt, xyz_fmt = [(1 << 22) | (space << 16) | (3 << 3) for space in (4, 9)]
        for mode in ('One', 'Two', 'linear', 'sRGB', 'Display P3'):
            with self.subTest(mode=mode):
                if mode == 'linear':
                    self.linear_gc(32767)
                if mode == 'sRGB':
                    self.xml.write_text(f'<Calibration>{POINTS}</Calibration>')
                args = [self.xml, '--mode', mode] if mode in ('One', 'Two') else [self.xml]
                if mode == 'Display P3':
                    args = ['--xy', *DISPLAY_P3]
                self.cli(*args, '-o', self.output)
                rgb = open_profile(bytes(self.output), b'r')
                self.assertTrue(rgb)
                self.addCleanup(close, rgb)
                self.output.unlink()
                pixel = ct.c_double * 3
                src, pcs, dst = pixel(.25, .5, .75), pixel(), pixel()
                for a, b, af, bf, start, end in [(rgb, xyz, rgb_fmt, xyz_fmt, src, pcs),
                                                (xyz, rgb, xyz_fmt, rgb_fmt, pcs, dst)]:
                    handle = create(a, af, b, bf, 1, 0)
                    self.assertTrue(handle)
                    self.addCleanup(delete, handle)
                    transform(handle, start, end, 1)
                self.close(dst, src)
