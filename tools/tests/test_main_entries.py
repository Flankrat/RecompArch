# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for a release's recipe "main_entries" (tools/regions.py) and how
tools/build_generated.py's discovered_main adds them to the main.dol function starts, next
to the program's recomp_discovered.txt lines.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import json
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
os.environ.setdefault('RECOMP_GAME', 'brawl')   # game_config needs a game to import
import build_generated   # noqa: E402
import rso               # noqa: E402
import regions           # noqa: E402

# one main.dol code section, 80004000-80010000, for discovered_main's range check
TEXT = [(0x80004000, 0xC000)]


class MainEntriesTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)
        os.makedirs(os.path.join(self.dir, 'sys'))
        open(os.path.join(self.dir, 'sys', 'main.dol'), 'wb').close()
        patcher = mock.patch.object(build_generated.dtk_symbols, 'dol_text_sections', return_value=TEXT)
        patcher.start()
        self.addCleanup(patcher.stop)

    def region(self, entries):
        r = regions.Region('TEST01', 'Test', 'test', main_entries=entries)
        r.data_dir = lambda: self.dir   # the fake install
        return r

    def test_parsed(self):
        self.assertEqual(self.region(['800e20c8']).main_entries, [0x800E20C8])
        self.assertEqual(self.region(None).main_entries, [])

    def test_recipe_only(self):
        # no recomp_discovered.txt (a fresh checkout): the recipe's entries still count;
        # outside main.dol's code or unaligned ones don't
        r = self.region(['80005000', '80020000', '80005002'])
        self.assertEqual(build_generated.discovered_main(r, b''), {0x80005000})

    def test_with_discovered_file(self):
        with open(os.path.join(self.dir, 'recomp_discovered.txt'), 'w') as fp:
            fp.write('80006000 main lr=80574884\n'
                     '80007000 patch word=4903a1f8\n')   # an instruction, not a function
        r = self.region(['80005000'])
        self.assertEqual(build_generated.discovered_main(r, b''), {0x80005000, 0x80006000})

    def test_return_point_left_out(self):
        # right after a bl, reached from a bl to somewhere else (a longjmp-like jump lands
        # there): a place a call returns to, not a function start. Right after a bl but
        # called through a pointer (blrl): a function start. After a plain b: one too
        dol = bytearray(0x100 + 0xC000)
        dol[0x00:0x04] = (0x100).to_bytes(4, 'big')          # section 0's file offset
        dol[0x48:0x4C] = (0x80004000).to_bytes(4, 'big')     # its address
        dol[0x90:0x94] = (0xC000).to_bytes(4, 'big')         # its size

        def put(addr, word):
            dol[0x100 + addr - 0x80004000:0x100 + addr - 0x80004000 + 4] = word.to_bytes(4, 'big')
        put(0x80005FFC, 0x4BFFFF05)   # bl before 80006000
        put(0x800072B0, 0x4BFFFF51)   # bl 80007200 (not 80006000): lr 800072B4
        put(0x80007FFC, 0x48000010)   # b before 80008000
        put(0x80008FFC, 0x4BFFF005)   # bl before 80009000
        put(0x80009100, 0x4E800021)   # blrl: lr 80009104
        with open(os.path.join(self.dir, 'recomp_discovered.txt'), 'w') as fp:
            fp.write('80006000 main lr=800072b4\n'
                     '80008000 main lr=80574884\n'
                     '80009000 main lr=80009104\n')
        r = self.region(['80005000'])
        self.assertEqual(build_generated.discovered_main(r, bytes(dol)), {0x80005000, 0x80008000, 0x80009000})
        self.assertEqual(build_generated.bl_target(bytes(dol), 0x800072B0), 0x80007200)



class DumpToolTest(unittest.TestCase):
    """Memory dumps the program saved, through the whole of tools/build_generated.py on a made-up disc
    (one empty function): one no module can be made from must not stop the build, and the module of
    an earlier dump is only built in when its files belong together."""

    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)
        self.game = os.path.join(self.dir, 'games', 'Made Up')
        disc = os.path.join(self.game, 'game', 'GZZE01')
        self.out = os.path.join(self.game, 'build', 'out', 'GZZE01')
        self.dump = os.path.join(self.dir, 'module_dump', 'GZZE01', 'mem1_dump.bin')
        for folder in (os.path.join(disc, 'sys'), os.path.join(disc, 'files'), os.path.dirname(self.dump)):
            os.makedirs(folder)
        boot = bytearray(0x440)
        boot[:6] = b'GZZE01'
        boot[0x1C:0x20] = bytes.fromhex('C2339F3D')   # a GameCube disc
        boot[0x20:0x27] = b'Made Up'
        dol = bytearray(0x120)
        for at, word in ((0x00, 0x100), (0x48, 0x80003100), (0x90, 0x20), (0xE0, 0x80003100),
                         (0x100, 0x48000009), (0x104, 0x48000000), (0x108, 0x4E800020)):   # bl; b itself; blr
            dol[at:at + 4] = word.to_bytes(4, 'big')
        for name, data in (('boot.bin', boot), ('main.dol', dol)):
            with open(os.path.join(disc, 'sys', name), 'wb') as f:
                f.write(data)
        self.tool('new_game.py', disc, '--local')

    def tool(self, script, *args):
        env = {**os.environ, 'RECOMP_GAME': 'xgzze', 'RECOMP_HUB_GAMES': os.path.join(self.dir, 'games'),
               'RECOMP_WORK': os.path.join(self.game, 'build'), 'PYTHONDONTWRITEBYTECODE': '1'}
        r = subprocess.run([sys.executable, os.path.join(build_generated.TOOLS, script), *args], env=env,
                           cwd=build_generated.ROOT, capture_output=True, text=True, encoding='utf-8', errors='replace')
        self.assertEqual(r.returncode, 0, r.stdout[-2000:] + r.stderr[-2000:])
        return r.stdout

    def save_dump(self, *code):
        """MEM1 with one linked module holding this code (none: a module without a code section)"""
        mem = bytearray(24 << 20)

        def put(addr, *words):
            for i, w in enumerate(words):
                mem[addr - 0x80000000 + 4 * i:addr - 0x80000000 + 4 * i + 4] = w.to_bytes(4, 'big')
        put(0x800030C8, 0x80700000)                                      # the OS' list of modules
        put(0x80700000, 1, 0, 0, 1, 0x80700100)                          # id, next, previous, sections, their table
        put(0x80700100, 0x80700200 | 1 if code else 0, 4 * len(code))    # (bit 0: code)
        put(0x80700200, *code)
        with open(self.dump, 'wb') as f:
            f.write(mem)

    def module(self):
        """the module that would be built in: its code, whether it is what its hash stands for; None: none"""
        try:
            with open(os.path.join(self.out, 'rso_info.json')) as f, open(os.path.join(self.out, 'rso_image.bin'), 'rb') as image:
                code = image.read()
                return code[:4].hex(), json.load(f)['hash'] == rso.fnv1a64(code)
        except FileNotFoundError:
            return None

    def test_unusable_dump(self):
        self.save_dump()
        self.assertIn('the build goes on', self.tool('build_generated.py'))
        self.assertTrue(os.path.exists(os.path.join(self.out, 'overrides.txt')))
        self.assertIsNone(self.module())

    def test_module_of_an_earlier_dump(self):
        self.save_dump(0x38600001, 0x4E800020)    # li r3,1; blr
        self.tool('build_generated.py')
        self.assertEqual(self.module(), ('38600001', True))
        # a dump that can't be used: the earlier module stays
        self.save_dump()
        self.tool('build_generated.py')
        self.assertEqual(self.module(), ('38600001', True))
        # one that can, but its second file can't be written (a folder stands there): the new code must
        # not be built in under the old module's hash
        functions = os.path.join(self.out, 'rso_functions.json')
        os.remove(functions)
        os.mkdir(functions)
        self.save_dump(0x38600002, 0x4E800020)
        self.assertIn('left out of this build', self.tool('build_generated.py'))
        self.assertIsNone(self.module())
        # and the next build has it
        os.rmdir(functions)
        self.tool('build_generated.py')
        self.assertEqual(self.module(), ('38600002', True))

    def test_files_of_a_cancelled_build(self):
        # ended between its files; the dump there now can't be used
        self.save_dump(0x38600001, 0x4E800020)
        self.tool('build_generated.py')
        with open(os.path.join(self.out, 'rso_image.bin'), 'wb') as f:
            f.write(bytes.fromhex('386000034E800020'))
        self.save_dump()
        self.tool('build_generated.py')
        self.assertIsNone(self.module())
        # the same without an image at all
        self.save_dump(0x38600001, 0x4E800020)
        self.tool('build_generated.py')
        os.remove(os.path.join(self.out, 'rso_image.bin'))
        self.save_dump()
        self.tool('build_generated.py')
        self.assertFalse(os.path.exists(os.path.join(self.out, 'rso_info.json')))

    def test_other_steps_still_stop_the_build(self):
        with mock.patch('builtins.print'), self.assertRaises(subprocess.CalledProcessError):
            build_generated.run('-c', 'import sys; sys.exit(1)')


if __name__ == '__main__':
    unittest.main()
