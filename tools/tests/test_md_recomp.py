# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/genesis/md_recomp.py with made-up games: which code goes into which file, and what a routine
found later changes. With clang and lld also whether the library builds, and what a second build compiles.

  python -m unittest discover -s tools/tests -v
"""
import os
import re
import subprocess
import sys
import tempfile
import unittest

TOOLS = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
sys.path.insert(0, TOOLS)
sys.path.insert(0, os.path.join(TOOLS, 'genesis'))
import build_game_dll  # noqa: E402
import md_recomp  # noqa: E402

FAR = 0x30000      # a routine nothing in the file points at
ROUTINES = 40      # this many are called, 0x1000 apart


def game():
    """Starts at 200, calls routines at 1000, 2000 ... and stops in a loop. A routine is 50 times
    addq.l #1,d0 and rts."""
    rom = bytearray(0x40000)
    rom[0:8] = bytes([0x00, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00])
    at = 0x200
    for n in range(1, ROUTINES + 1):
        rom[at:at + 6] = b'\x4e\xb9' + (n * 0x1000).to_bytes(4, 'big')      # jsr n000
        at += 6
        rom[n * 0x1000:n * 0x1000 + 102] = b'\x52\x80' * 50 + b'\x4e\x75'
    rom[at:at + 2] = b'\x60\xfe'                                            # bra to itself
    rom[FAR:FAR + 102] = b'\x52\x80' * 50 + b'\x4e\x75'
    return bytes(rom)


def sound(op):
    """8 KB of sound memory: an instruction, then a jump back to it"""
    return bytes([op, 0x18, 0xFD]) + bytes(0x1FFD)


class ChangingTest(unittest.TestCase):
    """Sound programs that change their own code"""

    def program(self, number=0x10, other=0x3C):
        """0: 40 times inc a; ld b,<number>; call 80; jr 0. 80: ld (29),a (the number); ret"""
        p = bytearray(0x2000)
        p[0:0x28] = b'\x3c' * 0x27 + bytes([other])
        p[0x28:0x2F] = bytes([0x06, number, 0xCD, 0x80, 0x00, 0x18, 0xD1])
        p[0x80:0x84] = bytes([0x32, 0x29, 0x00, 0xC9])
        return bytes(p)

    def test_states_of_one_program_are_one(self):
        notes = [(0, self.program(n)) for n in range(5)] + [(0x80, self.program(9))]
        one, = md_recomp.sound_programs(notes)
        self.assertEqual(one.changing, {0x29})
        functions, left = one.functions('s')
        self.assertEqual(left, [(0x28, '0', 0x28, 0, 0)])
        self.assertEqual([t[0][2:4] for _, _, t in functions], [(0, 0x28), (0x2A, 5), (0x80, 4)])
        # behind the instruction left out there is a way in
        self.assertIn(0x2A, [r[0] for r in functions[1][2]])
        # in another order, the same
        other, = md_recomp.sound_programs(notes[::-1])
        self.assertEqual([t for _, _, t in other.functions('s')[0]], [t for _, _, t in functions])

    def test_what_lies_around_the_code_may_change(self):
        a, b = bytearray(self.program()), bytearray(self.program())
        b[0x1000:0x1800] = bytes(range(256)) * 8
        one, = md_recomp.sound_programs([(0, bytes(a)), (0, bytes(b))])
        self.assertEqual(one.functions('s')[1], [])

    def test_another_program_stays_another(self):
        other = bytes([0x04] * 0x28 + [0x18, 0xD6]) + bytes(0x1FD6)
        self.assertEqual(len(md_recomp.sound_programs([(0, self.program()), (0, other), (0, self.program(3))])), 2)
        # a small one at the same place, nearly all of it different, doesn't spoil the big one either
        small = bytearray(self.program())
        small[0x80:0x84] = bytes([0x3C, 0x3D, 0x18, 0xFC])
        self.assertEqual(len(md_recomp.sound_programs([(0, self.program()), (0x80, bytes(small))])), 2)

    def test_the_table_has_the_instructions_left_out(self):
        with tempfile.TemporaryDirectory() as d:
            files, found = md_recomp.recompile(game(), 'game', d, ((), [(0, self.program(1)), (0, self.program(2))]))
            with open(files[-1], encoding='utf-8') as f:
                index = f.read()
        self.assertIn('    {0x28, 0, 0x28, 0, 0x00000000u},', index)
        count = int(re.search(r'\d+, (\d+), s_m68k, s_z80', index).group(1))
        table = index[index.index('s_z80[] = {'):]
        self.assertEqual(count, table[:table.index('};')].count('\n    {'))
        self.assertIn('1 of them change', found)


class SplitTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.addCleanup(tmp.cleanup)
        self.dir = tmp.name

    def recompile(self, missed=((), ()), **more):
        files, _ = md_recomp.recompile(game(), 'game', self.dir, missed, **more)
        out = {}
        for path in files:
            with open(path, encoding='utf-8') as f:
                out[os.path.basename(path)] = f.read()
        self.assertEqual(len(out), len(files))   # no name twice
        return out

    def check_whole(self, files):
        """Every function the table names is declared once and written once; returns their names"""
        index = files['game_index.c']
        named = set(re.findall(r'^    \{0x[0-9A-F]+, (\w+),', index, re.M))
        declared = re.findall(r'^HIDDEN void (\w+)\(\w+\* c\);', index, re.M)
        written = [n for name, text in files.items() if name != 'game_index.c'
                   for n in re.findall(r'^HIDDEN void (\w+)\(\w+\* c\)$', text, re.M)]
        self.assertEqual(sorted(declared), sorted(named))
        self.assertEqual(sorted(written), sorted(named))
        return named

    def test_the_code_is_spread_over_files(self):
        whole = self.recompile(per_file=10 ** 9)
        self.assertEqual(len(whole), 2)          # one file and the index
        cut = self.recompile(per_file=200)
        self.assertGreater(len(cut), 8)
        self.assertEqual(self.check_whole(cut), self.check_whole(whole))
        for name, text in cut.items():
            if name != 'game_index.c':
                self.assertLessEqual(text.count('\n    { /* '), 200, name)
        self.assertEqual(cut['game_index.c'], whole['game_index.c'])

    def test_a_routine_found_later_changes_its_own_file(self):
        before = self.recompile(per_file=200)
        after = self.recompile(((FAR,), ()), per_file=200)
        self.assertEqual(len(self.check_whole(after)), len(self.check_whole(before)) + 1)
        changed = {n for n in after if after[n] != before.get(n)}
        self.assertEqual(len(changed), 2, changed)      # the file it is in, and the index
        self.assertIn('game_index.c', changed)
        # none went away: the far routine's stretch was empty or had room
        self.assertLessEqual(set(before), set(after))

    def test_a_sound_program_has_a_file_of_its_own(self):
        before = self.recompile(per_file=200)
        one = self.recompile(((), [(0, sound(0x3C))]), per_file=200)
        self.assertEqual({n for n in one if one[n] != before.get(n)}, {'game_sound0.c', 'game_index.c'})
        two = self.recompile(((), [(0, sound(0x3C)), (0, sound(0x3D))]), per_file=200)
        self.assertEqual({n for n in two if two[n] != one.get(n)}, {'game_sound1.c', 'game_index.c'})
        self.check_whole(two)

    def test_one_long_routine_is_not_cut(self):
        self.assertEqual([(f, len(g)) for f, g in md_recomp.pieces([(0x500, 9000, 'a')], 100)], [(0, 1)])
        self.assertEqual(list(md_recomp.pieces([], 100)), [])
        # two that begin side by side, both over the limit: halved until they are apart
        two = [(0x500, 900, 'a'), (0x502, 900, 'b')]
        self.assertEqual([g for _, g in md_recomp.pieces(two, 100)], [two[:1], two[1:]])

    def test_the_library_builds_and_a_second_build_does_little(self):
        try:
            llvm = build_game_dll.find_llvm(None)
        except SystemExit:
            self.skipTest('no clang and lld here')
        if not all(os.path.exists(build_game_dll.tool(llvm, t)[1]) for t in ('clang', 'lld-link' if os.name == 'nt' else 'ld.lld')):
            self.skipTest('no clang and lld here')
        rom, missed = os.path.join(self.dir, 'rom.bin'), os.path.join(self.dir, 'missed_code.txt')
        with open(rom, 'wb') as f:
            f.write(game())

        def build():
            r = subprocess.run([sys.executable, os.path.join(TOOLS, 'build_rom_code.py'), '--core', 'core_md', '--rom', rom,
                                '--out', os.path.join(self.dir, 'game.dll'), '--work', os.path.join(self.dir, 'work'),
                                '--missed', missed], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            return tuple(map(int, re.search(r'compiling (\d+) of (\d+) files', r.stdout).groups()))
        todo, count = build()
        self.assertEqual(todo, count)
        self.assertGreater(count, 3)             # (over 2000 instructions: more than one file of code)
        self.assertEqual(build(), (0, count))
        with open(missed, 'w') as f:
            f.write(f'm68k rom {FAR:x} 0\n')
        todo, count = build()
        self.assertEqual(todo, 2)


if __name__ == '__main__':
    unittest.main()
