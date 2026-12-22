# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for reading Nintendo 64 game files (tools/n64/n64_rom.py) and finding their code (tools/n64/n64_code.py),
on small programs made by the tests themselves (tests/n64/n64_programs.py); no game data.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import io
import json
import os
import random
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.dirname(HERE)
sys.path[:0] = [os.path.join(HERE, 'n64'), os.path.join(TOOLS, 'n64')]
import n64_asm as asm                  # noqa: E402
import n64_code                        # noqa: E402
import n64_flow as mips          # noqa: E402
import n64_programs as programs        # noqa: E402
import n64_recompile                   # noqa: E402
import n64_rom                         # noqa: E402


def swapped(data):
    out = bytearray(data)
    out[0::2], out[1::2] = data[1::2], data[0::2]
    return bytes(out)


def reversed_words(data):
    return b''.join(data[i:i + 4][::-1] for i in range(0, len(data), 4))


class Loader(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.data, _ = programs.main_program()

    def test_three_byte_orders_are_one_game(self):
        roms = [n64_rom.Rom(self.data), n64_rom.Rom(swapped(self.data)), n64_rom.Rom(reversed_words(self.data))]
        self.assertEqual([r.order for r in roms], ['big-endian', 'byte-swapped', 'little-endian'])
        for r in roms:
            self.assertEqual(r.data, self.data)
            self.assertEqual((r.sha1, r.entry, r.title, r.game_id), (roms[0].sha1, programs.ENTRY, 'RECOMPARCH TEST', 'NRTE'))
        self.assertEqual((roms[0].region, roms[0].pal), ('USA', False))

    def test_other_timing_settings(self):
        data = bytearray(self.data)
        data[1:4] = b'\x20\x07\x40'                          # homebrew may set the cartridge's timing itself
        self.assertEqual(n64_rom.Rom(bytes(data)).order, 'big-endian')
        self.assertEqual(n64_rom.Rom(swapped(data)).order, 'byte-swapped')
        self.assertEqual(n64_rom.Rom(reversed_words(data)).order, 'little-endian')

    def test_refuses_other_files(self):
        bad_entry = bytearray(self.data)
        bad_entry[8:12] = b'\x00\x00\x10\x00'
        for raw, why in ((b'', 'too small'), (b'PK\x03\x04' + bytes(0x8000), 'not a Nintendo 64'), (bytes(0x8000), 'not a Nintendo 64'),
                         (bytes(bad_entry), 'start address'), (self.data[:0x800], 'too small')):
            with self.assertRaisesRegex(n64_rom.NotARom, why):
                n64_rom.Rom(raw)

    def test_odd_sizes_and_strange_titles(self):
        r = n64_rom.Rom(self.data + b'\x01')                 # a trailing byte
        self.assertEqual(r.describe()['size'], len(self.data) + 1)
        data = bytearray(self.data)
        data[0x20:0x34] = b'\xff\x00\x83\x65\x83\x58\x83\x67' + bytes(12)      # not text, then "test" in Shift-JIS katakana
        r = n64_rom.Rom(bytes(data))
        self.assertIn('\u30c6\u30b9\u30c8', r.title)
        self.assertRegex(n64_rom.folder_name(r), r'^N64Game[0-9A-F]{8}$')

    def test_recipe_says_what_it_does_not_know(self):
        r = n64_rom.recipe(n64_rom.Rom(self.data))
        self.assertEqual((r['console'], r['core'], r['experimental'], r['save_type']), ('n64', 'core_n64', True, 'unknown'))
        self.assertEqual((r['title'], r['short']), ('Recomparch Test', 'RecomparchTest'))
        self.assertEqual(len(r['releases'][0]['sha1']), 40)

    def test_command_line(self):
        tool = os.path.join(TOOLS, 'n64', 'n64_rom.py')
        with tempfile.TemporaryDirectory() as tmp:
            game = os.path.join(tmp, 'game.v64')
            with open(game, 'wb') as f:
                f.write(swapped(self.data))
            out = subprocess.run([sys.executable, tool, game, '--json', '--recipe', os.path.join(tmp, 'r')], capture_output=True, text=True, check=True)
            self.assertEqual(json.loads(out.stdout)['byte_order'], 'byte-swapped')
            with open(os.path.join(tmp, 'r', 'recipe.json'), encoding='utf-8') as f:
                self.assertEqual(json.load(f)['console'], 'n64')
            with open(game, 'rb') as f:
                self.assertEqual(f.read(), swapped(self.data))        # the player's file is left alone
            bad = subprocess.run([sys.executable, tool, __file__], capture_output=True, text=True)
            self.assertEqual(bad.returncode, 1)
            self.assertNotIn('Traceback', bad.stderr)


class FindingCode(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.data, cls.labels = programs.main_program()
        cls.rom = n64_rom.Rom(cls.data)
        cls.pieces, cls.unplaced = n64_code.find(cls.rom)

    def test_functions_of_the_start(self):
        boot = self.pieces[0]
        want = {self.labels[n] for n in ('start', 'patched', 'sums', 'pick', 'floats', 'load_overlay', 'vector')}
        self.assertEqual(set(boot.functions), want)
        pick = boot.functions[self.labels['pick']]
        (table, targets), = pick.tables.values()
        self.assertEqual(table, self.labels['table'])
        self.assertEqual(targets, [self.labels[n] for n in ('case0', 'case1', 'case2', 'case3', 'case4', 'case1')])
        self.assertEqual(pick.unknown_jumps, [])

    def test_overlays_get_the_address_they_run_at(self):
        # nothing in the file says it: both are placed by where their own calls land
        self.assertEqual([(p.rom, p.start) for p in self.pieces[1:]], [(programs.OV_A, programs.OVERLAY), (programs.OV_B, programs.OVERLAY)])
        self.assertEqual([len(p.functions) for p in self.pieces[1:]], [4, 4])
        self.assertEqual(self.unplaced, [])

    def test_start_address_below_the_headers(self):
        # some cartridges' loader copies the game 1 MiB below the header's address; its calls say so
        data, _ = programs.main_program(header_entry=programs.ENTRY + 0x100000)
        boot = n64_code.boot_piece(n64_rom.Rom(data))
        self.assertEqual(boot.base, programs.ENTRY)
        self.assertEqual(set(boot.functions), set(self.pieces[0].functions))

    def test_too_little_to_place_is_said_not_guessed(self):
        lonely, _ = asm.assemble('addiu v0, a0, 1\nsll v0, v0, 2\nxor v0, v0, a1\njr ra\nnop', programs.OVERLAY)
        data = asm.cartridge([(0, self.data), (0x9800, lonely)], programs.ENTRY)
        data = self.data[:0x40] + data[0x40:]
        pieces, unplaced = n64_code.find(n64_rom.Rom(data))
        self.assertEqual(len(pieces), 3)
        self.assertEqual(unplaced, [(0x9800, 20)])
        # ... and a recording of the load settles it
        pieces, unplaced = n64_code.find(n64_rom.Rom(data), [{'rom': 0x9800, 'vram': 0x80280000, 'size': 20}])
        self.assertIn(0x80280000, [p.start for p in pieces])
        self.assertEqual(unplaced, [])

    def test_bad_recordings_are_ignored(self):
        for load in ({'rom': 0, 'vram': 0x80200000, 'size': 64}, {'rom': 0x9FF0, 'vram': 0x80200000, 'size': 4096},
                     {'rom': 0x8001, 'vram': 0x80200000, 'size': 64}, {'rom': 0x8000, 'vram': 0x1000, 'size': 64}):
            pieces, _ = n64_code.find(self.rom, [load])
            self.assertEqual(len(pieces), 3, load)

    def test_data_is_not_taken_for_code(self):
        rng = random.Random(3)
        noise = bytes(rng.getrandbits(8) for _ in range(0x8000))
        ramp = b''.join((i * 0x01010101 & 0xFFFFFFFF).to_bytes(4, 'big') for i in range(0x1000))
        data = asm.cartridge([(0, self.data), (0xA000, noise), (0x12000, ramp)], programs.ENTRY)
        pieces, unplaced = n64_code.find(n64_rom.Rom(self.data[:0x40] + data[0x40:]))
        self.assertEqual([p.start for p in pieces], [p.start for p in self.pieces])
        self.assertEqual(unplaced, [])

    def test_map_holds_no_code(self):
        m = n64_code.to_map(self.rom, self.pieces, self.unplaced)
        text = json.dumps(m)
        self.assertNotIn(self.data[0x1000:0x1008].hex(), text)
        self.assertEqual([p['rom'] for p in m['pieces']], [0x1000, programs.OV_A, programs.OV_B])

    def test_same_output_twice_and_untouched_files(self):
        with tempfile.TemporaryDirectory() as tmp:
            _, files, _ = n64_recompile.recompile(self.rom, tmp)
            before = {}
            for n in files:
                path = os.path.join(tmp, n)
                os.utime(path, (1, 1))
                with io.open(path, encoding='utf-8') as f:
                    before[n] = f.read()
            n64_recompile.recompile(self.rom, tmp)
            for n in files:
                self.assertEqual(os.stat(os.path.join(tmp, n)).st_mtime, 1, n)       # not written again
                with io.open(os.path.join(tmp, n), encoding='utf-8') as f:
                    self.assertEqual(f.read(), before[n])


class Functions(unittest.TestCase):
    """Shapes of code that are easy to get wrong."""

    def find(self, source, base=0x80001000):
        code, labels = asm.assemble(source, base)
        return mips.find_functions(mips.Code(code, base), {base: 'start'}), labels

    def test_jump_inside_and_call_in_the_last_line(self):
        funcs, at = self.find('''
        one: bne a0, zero, skip
             nop
             j out
             nop
        skip: jal two
             nop
        out: jr ra
             nop
        two: j three
             addiu a0, a0, 1
        three: jr ra
             nop
        four: jal three
             nop
             jr ra
             nop''')
        self.assertEqual(sorted(funcs), [at['one'], at['two'], at['three'], at['four']])
        self.assertIn(at['out'], funcs[at['one']].blocks)
        self.assertEqual(funcs[at['two']].tails, {at['three']})
        self.assertEqual(funcs[at['four']].why, 'gap')

    def test_function_used_only_through_a_pointer(self):
        funcs, at = self.find('''
        one: la a0, two
             sw a0, 0(sp)
             jr ra
             nop
             .word 0xFFFFFFFF
             .word 0xFFFFFFFF
        two: addiu v0, zero, 1
             jr ra
             nop''')
        self.assertEqual(funcs[at['two']].why, 'address taken')

    def test_unknown_jump_is_reported(self):
        funcs, at = self.find('one: lw t0, 0(a0)\njr t0\nnop')
        self.assertEqual(funcs[at['one']].unknown_jumps, [at['one'] + 4])

    def test_words_that_are_no_code(self):
        self.assertEqual(self.find('.word 0xFFFFFFFF\n.word 0x70000000')[0], {})
        self.assertEqual(self.find('jr ra')[0], {})                     # its delay slot lies outside


if __name__ == '__main__':
    unittest.main()
