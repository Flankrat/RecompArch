# SPDX-License-Identifier: GPL-2.0-or-later
"""Tests for tools/code_mods.py (what counts as a code mod, the fingerprint) and the mod part
of tools/stage.py (replacement main.dol, patches per release) on made-up mod folders.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import shutil
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import code_mods   # noqa: E402
import patches     # noqa: E402
from test_patches import bps   # noqa: E402


def write(root, rel, data=b'x'):
    p = os.path.join(root, *rel.split('/'))
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, 'wb') as fp:
        fp.write(data if isinstance(data, bytes) else data.encode())
    return p


class CodeModTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()

    def tearDown(self):
        shutil.rmtree(self.dir)   # this test's own temporary folder

    def mod(self, name, files):
        root = os.path.join(self.dir, name)
        for rel, data in files.items():
            write(root, rel, data)
        return code_mods.CodeMod(root)

    def test_kinds(self):
        asset = self.mod('a', {'mod.ini': 'title = A', 'readme.txt': 'hi', 'files/a.bin': 'x'})
        self.assertEqual(asset.kind(), 'asset')
        code = self.mod('c', {'mod.ini': 'x', 'preview.png': 'x', 'main.dol.bps': 'p', 'hooks/h.cpp': '//'})
        self.assertEqual(code.kind(), 'code')
        hybrid = self.mod('h', {'gecko/codes.txt': '$a', 'files/a.bin': 'x'})
        self.assertEqual(hybrid.kind(), 'hybrid')

    def test_parts_and_unsupported(self):
        m = self.mod('m', {'sys/main.dol': 'd', 'patches/x.bps': 'p', 'other.ips': 'i', 'main.dol.ips': 'i',
                           'fix.xdelta': 'x', 'gecko/G8ME01.ini': '', 'gecko/all.txt': '', 'codes.gct': '',
                           'hooks/a.cpp': '', 'hooks/sub/b.cpp': ''})
        self.assertTrue(m.dol.endswith('main.dol'))
        self.assertEqual(sorted(os.path.basename(p) for p in m.patches), ['main.dol.ips', 'x.bps'])
        self.assertEqual(sorted(os.path.basename(p) for p, _ in m.unsupported), ['fix.xdelta', 'other.ips'])
        self.assertEqual(sorted(os.path.basename(p) for p in m.gecko_for('G8ME01')), ['G8ME01.ini', 'all.txt', 'codes.gct'])
        self.assertEqual(sorted(os.path.basename(p) for p in m.gecko_for('G8MP01')), ['all.txt', 'codes.gct'])
        self.assertEqual([os.path.basename(p) for p in m.hooks], ['a.cpp'])   # only hooks/ itself

    def test_patch_kinds(self):
        k = code_mods.patch_kind
        self.assertEqual([k('main.dol.xdelta'), k('patches/main.dol.ups'), k('sys/main.dol.bps')], ['dol'] * 3)
        self.assertEqual([k('MyMod.bps'), k('patches/v2.ups')], ['dol', 'dol'])      # unnamed: by checksum
        self.assertEqual([k('rel/aaa.rel.bps'), k('files/rel/gor.rel.xdelta'), k('patches/x.rso.ips')], ['module'] * 3)
        self.assertEqual([k('files/a.bin.ips'), k('dir/c.one.vcdiff'), k('patches/b.tpl.bps')], ['asset'] * 3)
        self.assertEqual([k('Hack v1.0.xdelta'), k('fix.ips'), k('sub/x.bps'), k('game.ppf')], [None] * 4)

    def test_modules_and_file_patches(self):
        m = self.mod('r', {'rel/aaa.rel.xdelta': 'p', 'files/rel/gor.rel': 'r', 'files/a.bin.ips': 'i',
                           'iso.xdelta': 'x'})
        self.assertEqual(m.kind(), 'hybrid')            # the .ips for a.bin is applied by the program
        self.assertEqual(sorted((t, w) for t, w, _ in m.module_parts()),
                         [('rel/aaa.rel', '.xdelta'), ('rel/gor.rel', 'file')])
        self.assertEqual([os.path.basename(p) for p, _ in m.unsupported], ['iso.xdelta'])
        fp = m.fingerprint()
        write(m.dir, 'rel/aaa.rel.xdelta', 'q')         # a module patch is a code part
        self.assertNotEqual(code_mods.CodeMod(m.dir).fingerprint(), fp)

    def test_modded_file_like_the_program(self):
        os.environ.setdefault('RECOMP_GAME', 'thousandyeardoor')
        import stage
        orig = b'ABCDEFGH'
        ips = b'PATCH' + b'\x00\x00\x00\x00\x01Z' + b'EOF'
        a = self.mod('a', {'files/rel/x.rel': b'REPLACED', 'patches/rel/x.rel.ips': ips})
        b = self.mod('b', {'rel/X.REL.ips': b'PATCH' + b'\x00\x00\x01\x00\x01Y' + b'EOF'})
        data, notes = stage.modded_file([a, b], 'G8ME01', 'rel/x.rel', orig)
        self.assertEqual(data, b'ZYPLACED')            # a's file, then a's and b's patches in order
        self.assertEqual(len(notes), 3)
        self.assertEqual(stage.modded_file([], 'G8ME01', 'rel/x.rel', orig), (orig, []))

    def test_manifest_names_the_parts(self):
        m = self.mod('j', {'mod.json': '{"title": "J", "releases": ["g8me01"], '
                                       '"code": {"patches": ["p/x.bps"], "hooks": ["src/h.cpp"]}}',
                           'p/x.bps': 'p', 'src/h.cpp': '', 'hooks/ignored.cpp': ''})
        self.assertEqual(m.title, 'J')
        self.assertEqual([os.path.basename(p) for p in m.hooks], ['h.cpp'])
        self.assertEqual(m.kind(), 'hybrid')            # hooks/ignored.cpp is just a file here
        self.assertTrue(m.for_release('G8ME01') and not m.for_release('G8MP01'))

    def test_fingerprint_follows_the_code_parts(self):
        m = self.mod('f', {'hooks/a.cpp': 'one', 'files/a.bin': 'x'})
        fp = m.fingerprint()
        write(m.dir, 'files/a.bin', 'changed')          # not a code part
        self.assertEqual(code_mods.CodeMod(m.dir).fingerprint(), fp)
        write(m.dir, 'hooks/a.cpp', 'two')
        self.assertNotEqual(code_mods.CodeMod(m.dir).fingerprint(), fp)

    def test_stage_applies_replacement_then_patches_per_release(self):
        sys.argv = ['x']
        os.environ.setdefault('RECOMP_GAME', 'thousandyeardoor')
        import stage   # needs RECOMP_GAME for game_config
        base = b'BASE' * 16
        other = b'OTHR' * 16
        fits = bps(base, base[:4] + b'MOD!' + base[8:], [(0, 4, None), (1, 4, b'MOD!'), (0, 56, None)])
        not_this = bps(other, other[:-1] + b'!', [(0, 63, None), (1, 1, b'!')])
        m1 = self.mod('m1', {'a.bps': fits, 'b.bps': not_this})

        class Region:
            game_id = 'G8ME01'
        dol, reps = stage.apply_mods(Region(), [m1], base)
        self.assertEqual(dol[4:8], b'MOD!')
        self.assertEqual(reps[0]['applied'], ['patch a.bps'])
        self.assertIn('another file', reps[0]['skipped'][0])
        # a replacement main.dol: the first mod in load order wins, its patches still apply on top
        m2 = self.mod('m2', {'main.dol': base})
        m3 = self.mod('m3', {'main.dol': other})
        dol, reps = stage.apply_mods(Region(), [m2, m3, m1], other)
        self.assertEqual(dol[4:8], b'MOD!')
        self.assertIn('comes first', reps[1]['skipped'][0])


if __name__ == '__main__':
    unittest.main()
