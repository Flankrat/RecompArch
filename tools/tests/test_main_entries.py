# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for a release's recipe "main_entries" (tools/regions.py) and how
tools/build_generated.py's discovered_main adds them to the main.dol function starts, next
to the program's recomp_discovered.txt lines.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import shutil
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
os.environ.setdefault('RECOMP_GAME', 'brawl')   # game_config needs a game to import
import build_generated   # noqa: E402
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
    """A memory dump no module can be made from must not stop the build (tools/rel_dump.py exits with
    an error then); any other step's failure still does."""

    def script(self, text):
        d = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, d)
        path = os.path.join(d, 'step.py')
        with open(path, 'w', encoding='utf-8') as f:
            f.write(text)
        return path

    def test_build_goes_on(self):
        failing = self.script("import sys; sys.exit('module 0 has no executable section')")
        with mock.patch('builtins.print'):
            build_generated.run_dump_tool(failing, 'GAFE01')   # (raises nothing)
            with self.assertRaises(build_generated.subprocess.CalledProcessError):
                build_generated.run(failing, 'GAFE01')


if __name__ == '__main__':
    unittest.main()
