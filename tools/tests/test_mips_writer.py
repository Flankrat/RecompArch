# SPDX-License-Identifier: GPL-3.0-or-later
"""What tools/mips/emit.py can do beyond the R3000A's needs, on short programs with the result written down
here: calls of the console's system through stubs, native system calls, modules a loader moved, accesses
that fault in the middle of a block, instructions with a cost of their own, 64-bit registers, both byte orders.
The processors are made up for the test: the MIPS I table with a few rows more.

  python -m unittest discover -s tools/tests -p test_mips_writer.py
"""
import os
import re
import struct
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.dirname(HERE)]
from test_mips_lockstep import CXX, build        # noqa: E402
from test_mips_rules import A0, NOP, STOP, T0, T1, V0, V1, i, li, lw, move, r   # noqa: E402
from mips import emit, flow, isa, semantics      # noqa: E402

BASE = 0x80010000
SYSCALL, ERET, MULT = 0x0000000C, 0x42000018, r(0x18, V0, V1, 0)
FAULTS = 0xE0000000


def jal(n): return 3 << 26 | (BASE + 4 * n) >> 2 & 0x3FFFFFF
def j(n): return 2 << 26 | (BASE + 4 * n) >> 2 & 0x3FFFFFF


def meaning(insn, ctx):
    if insn.op == 'syscall':
        return [f'test_call(s, {ctx.left});']
    if insn.op == 'eret':
        return ['s->pc = s->cop0[14];']
    if insn.op == 'daddu':
        return ctx.put_full(insn.rd, f'{ctx.full(insn.rs)} + {ctx.full(insn.rt)}')
    if insn.op == 'dsrl32':
        return ctx.put_full(insn.rd, f'{ctx.full(insn.rt)} >> {insn.sa + 32}')
    return semantics.emit(insn, ctx)


def after_mult(ctx):
    ctx.interpret_next = any(x.op == 'mult' for x in ctx.block.insns)


ROWS = isa.ROWS + [isa.op('beql', 0x14, 's,t,rel', flow='branch', likely=True),
                   isa.Row('eret', 0xFFFFFFFF, ERET, 'none', flow='eret')]
WIDE = [isa.special('daddu', 0x2D, 'd,s,t'), isa.special('dsrl32', 0x3E, 'd,t,sa')]


def processor(name='test', rows=ROWS, **kw):
    return isa.Variant(name, ['MIPS1', 'COP0_R3000'], rows, emit=meaning, **kw)


PLAIN = processor()
WAITS = processor(block_end=after_mult)      # as the PSP's vector prefixes
COSTS = {skipped: processor(cost=lambda x: {'mult': 7, 'mthi': 3}.get(x.op, 1), skipped_slot_costs=skipped) for skipped in (False, True)}
WIDE_LE, WIDE_BE = processor(rows=ROWS + WIDE, bits=64), processor(rows=ROWS + WIDE, bits=64, little=False)

ALWAYS = i(4, 0, 0, 2)                       # beq zero, zero: over the slot and one more
# name: (processor, words, {register or address: value} before, {what is printed: value}, options)
CASES = {
    'an import returns to its caller':
        (PLAIN, [jal(5), li(A0, 7), i(9, V0, V1, 1), STOP, NOP, 0x03E00008, NOP], {},
         {'import': 'sys_lib/20@80010008', 'r2': 0x27, 'r3': 0x28, 'cycles': 6, 'epc': BASE + 12},
         dict(imports={5: ('sys_lib', 0x20)})),
    'an import may go on somewhere else':
        (PLAIN, [jal(6), NOP, li(V1, 1), STOP, li(T0, 2), STOP, 0x03E00008, NOP], {}, {'r3': 0, 'r8': 2, 'epc': BASE + 20},
         dict(imports={6: ('sys', 0x99)}, entries=[0, 4])),
    'an import called with a jump returns to the caller\'s caller':
        (PLAIN, [jal(4), NOP, li(V1, 1), STOP, j(6), li(A0, 1), 0x03E00008, NOP], {},
         {'import': 'sys/20@80010008', 'r2': 0x21, 'r3': 1}, dict(imports={6: ('sys', 0x20)})),
    'a native system call goes on after itself':
        (PLAIN, [li(V0, 1), SYSCALL, move(V1, V0), STOP], {}, {'call': '80010008@2', 'r3': 2}, {}),
    'one in the slot of a taken branch goes on at its target':
        (PLAIN, [ALWAYS, SYSCALL, li(V1, 9), li(T0, 1), STOP], {}, {'call': '8001000c@2', 'r3': 0, 'r8': 1}, {}),
    'one in the slot of a branch not taken goes on after it':
        (PLAIN, [i(5, 0, 0, 2), SYSCALL, li(V1, 9), li(T0, 1), STOP], {}, {'call': '80010008@2', 'r3': 9, 'r8': 1}, {}),
    'one in the slot of jr goes on where that leads':
        (PLAIN, [r(8, T1, 0, 0), SYSCALL, STOP, li(T0, 1), STOP], {T1: BASE + 12}, {'call': '8001000c@2', 'r8': 1},
         dict(entries=[0, 3])),
    'one in the slot of a likely branch':
        (PLAIN, [i(0x14, 0, 0, 2), SYSCALL, li(V1, 9), li(T0, 1), STOP], {}, {'call': '8001000c@2', 'r3': 0, 'r8': 1}, {}),
    'eret goes where the system says and has no delay slot':
        (PLAIN, [ERET, li(V1, 9), li(T0, 1), STOP], {0xE0: BASE + 8}, {'r3': 0, 'r8': 1, 'cycles': 3}, dict(entries=[0, 2])),
    'a likely branch not taken skips its slot and does not pay for it':
        (PLAIN, [i(0x14, 0, T0, 2), li(V1, 9), li(T1, 1), STOP], {T0: 5}, {'r3': 0, 'r9': 1, 'cycles': 3}, {}),
    'a fault leaves in the middle of a block':
        (PLAIN, [li(V0, 5), lw(V1, 8), li(V0, 6), STOP], {A0: FAULTS, V1: 3}, {'fault': '80010004/0@2', 'r2': 5, 'r3': 3, 'cycles': 2}, {}),
    'also in a delay slot':
        (PLAIN, [li(V0, 5), jal(4), lw(V1, 8), li(V0, 6), STOP], {A0: FAULTS}, {'fault': '80010008/1@3', 'r31': BASE + 12, 'r2': 5}, {}),
    'a waiting state hands the next instruction over':
        (WAITS, [li(V0, 5), MULT, ALWAYS, NOP, STOP, li(V0, 6), STOP], {}, {'r2': 5, 'pc': BASE + 20, 'cause': 0}, {}),
    'instructions cost what their processor says':
        (COSTS[False], [MULT, li(V0, 1), ALWAYS, MULT, NOP, STOP], {}, {'cycles': 17}, {}),
    'a fault gives back what the rest would have cost':
        (COSTS[False], [MULT, lw(V1, 0), MULT, r(0x11, V0, 0, 0), STOP], {A0: FAULTS}, {'fault': '80010004/0@8', 'cycles': 8}, {}),
    'also before an expensive slot':
        (COSTS[False], [lw(V1, 0), jal(4), MULT, STOP, STOP], {A0: FAULTS}, {'cycles': 1}, {}),
    'a skipped slot costs nothing':
        (COSTS[False], [i(0x14, 0, T0, 2), MULT, li(T1, 1), STOP], {T0: 5}, {'cycles': 3}, {}),
    'or its price, on a processor that says so':
        (COSTS[True], [i(0x14, 0, T0, 2), MULT, li(T1, 1), STOP], {T0: 5}, {'cycles': 10}, {}),
}
MOVED = 0x23450
CASES['a moved import and its caller'] = (
    PLAIN, CASES['an import returns to its caller'][1], {},
    {'import': f'sys_lib/20@{BASE + MOVED + 8:x}', 'r3': 0x28, 'epc': BASE + MOVED + 12, 'r31': BASE + MOVED + 8},
    dict(imports={5: ('sys_lib', 0x20)}, relocs={0: ('26', BASE + 20)}, distance=MOVED))
CASES['a moved fault, address and link'] = (
    PLAIN, [i(15, 0, V0, 0), i(9, V0, V0, 0), jal(5), lw(V1, 0), STOP, STOP], {A0: FAULTS},
    {'fault': f'{BASE + MOVED + 12:x}/1@4', 'r2': 0x8012FFF0 + MOVED, 'r31': BASE + MOVED + 16},
    dict(relocs={0: ('hi', 0x8012FFF0), 1: ('lo', 0x8012FFF0), 2: ('26', BASE + 20)}, distance=MOVED))
# somebody led the call elsewhere after it was loaded: not this compiled code any more
CASES['a moved call that was changed is not run'] = (
    PLAIN, [li(V0, 1), jal(4), NOP, STOP, li(V0, 2), STOP], {}, {'r2': 0, 'pc': BASE + MOVED},
    dict(relocs={1: ('26', BASE + 16)}, distance=MOVED, patch={1: 1}))
# run, then moved: the old address leads to no compiled code (0xDE: the new distance)
CASES['a module is loaded a second time, elsewhere'] = (
    PLAIN, [i(9, V0, V0, 1), STOP], {0xDE: MOVED + 0x100}, {'r2': 2, 'pc': BASE + MOVED}, dict(relocs={}, distance=MOVED))

M = (1 << 64) - 1
LUI = i(15, 0, V0, 0x8000)
WIDE_CASES = {
    'a 32-bit result fills the register with its sign':
        ([LUI, li(V1, -1), r(0x21, V0, V1, T0), r(0x23, 0, V1, T1), STOP], {},
         {'r2': 0xFFFFFFFF80000000, 'r3': M, 'r8': 0x7FFFFFFF, 'r9': 1}),
    'logic works on all 64 bits':
        ([i(13, V0, V1, 0xF0F0), i(12, V0, T0, 0xFFFF), r(0x27, V0, 0, T1), STOP], {V0: 0x1234567800000001},
         {'r3': 0x123456780000F0F1, 'r8': 1, 'r9': 0xEDCBA987FFFFFFFE}),
    'comparisons too':
        ([r(0x2B, V0, V1, T0), r(0x2A, V0, V1, T1), i(11, V1, A0, -1), STOP], {V0: 0x100000000, V1: M},
         {'r8': 1, 'r9': 0, 'r4': 0}),
    'and branches':
        ([i(4, V0, V1, 5), NOP, i(1, V0, 0, 3), NOP, li(T0, 1), STOP, li(T0, 2), STOP], {V0: 0x80000000, V1: 0xFFFFFFFF80000000}, {'r8': 1}),
    'a link is an address with its sign':
        ([jal(3), NOP, STOP, STOP], {}, {'r31': 0xFFFFFFFF80010008, 'epc': BASE + 12}),
    'moves to and from the multiplier keep 64 bits':
        ([r(0x11, V0, 0, 0), r(0x10, 0, 0, V1), STOP], {V0: 0x1234567887654321}, {'r3': 0x1234567887654321}),
    'a product is two signed halves':
        ([MULT, STOP], {V0: 0xFFFFFFFFC0000000, V1: 2}, {'hi': M, 'lo': 0xFFFFFFFF80000000}),
    'rows of a variant\'s own':
        ([r(0x2D, V0, V0, V1), r(0x3E, 0, V0, T0), STOP], {V0: 0x1234567890000000}, {'r3': 0x2468ACF120000000, 'r8': 0x12345678}),
    'a word is loaded with its sign':
        ([lw(V0, 0), STOP], {A0: 0x80100000, 0x80100000: 0x81223344}, {'r2': 0xFFFFFFFF81223344}),
}
# lwl then lwr of a word that starts one byte on: bytes 11 22 33 44 | 55 66 77 88 in memory
UNALIGNED = {'little': ([i(0x22, A0, V0, 4), i(0x26, A0, V0, 1), STOP], 0x44332211, 0x88776655, 0x55443322),
             'big': ([i(0x22, A0, V0, 1), i(0x26, A0, V0, 4), STOP], 0x11223344, 0x55667788, 0x22334455)}


class Group:
    """Cases that share a build."""

    def __init__(self, tmp, name, flags):
        self.dir, self.flags, self.files, self.names = os.path.join(tmp, name), flags, {}, []
        os.mkdir(self.dir)

    def add(self, variant, words, imports=None, relocs=None, entries=(0,), distance=0, patch=None, **write):
        """Compiles a program; returns the arguments that run it."""
        name = f'c{len(self.names)}'
        order = '<' if variant.little else '>'
        data = struct.pack(f'{order}{len(words)}I', *words)
        piece = flow.Piece(BASE, data, relocs={BASE + 4 * a: t for a, t in relocs.items()} if relocs is not None else None)
        prog = flow.Program(variant, [piece], [BASE + 4 * e for e in entries],
                            imports={BASE + 4 * a: t for a, t in (imports or {}).items()}).find(scan=False)
        self.files.update(emit.write(prog, name, **write))
        self.names.append(name)
        words = list(words)
        for a, (kind, target) in (relocs or {}).items():     # the loader's work
            words[a] = words[a] & ~flow.RELOC_FIELD[kind] | flow.reloc_value(kind, target + distance)
        for a, change in (patch or {}).items():
            words[a] ^= change
        return [name, f'{distance:x}', f'{BASE + distance:x}', struct.pack(f'{order}{len(words)}I', *words).hex()]

    def build(self):
        # one C file: the generated code uses the driver's own functions
        parts = [n for n in self.files if n.endswith('.c')]
        with open(os.path.join(HERE, 'mips', 'writer.c')) as f:
            driver = f.read()
        at = driver.index('static int stopped;')
        files = {n[:-2] + '.inc' if n in parts else n: t for n, t in self.files.items()}
        files['one.c'] = driver[:at] + ''.join(f'#include "{n[:-2]}.inc"\n' for n in parts) + driver[at:]
        # (the tables' own names are the same in every piece)
        for n in parts:
            if n.endswith('_table.c'):
                own = n[:-len('_table.c')]
                text = files[n[:-2] + '.inc']
                files[n[:-2] + '.inc'] = re.sub(r'\b(funcs|ranges|sorted|entries|relocs)\b', own + r'_\1', text)
        files['all_pieces.h'] = 'static const MipsPiece* const test_pieces[] = { ' + \
            ' '.join(f'&mips_piece_{n},' for n in self.names) + ' 0 };\n'
        self.exe = os.path.join(self.dir, 'writer.exe')
        build(files, [], self.exe, self.dir, self.flags)

    def run(self, args, before):
        out = subprocess.run([self.exe, *args, *(f'{k:x}={v:x}' for k, v in before.items())],
                             capture_output=True, text=True, check=True).stdout
        return dict(re.findall(r'(\w+)=(\S+)', out))


@unittest.skipUnless(CXX, 'no C compiler')
class Writer(unittest.TestCase):
    def check(self, group, runs):
        group.build()
        for name, args, before, want in runs:
            with self.subTest(name):
                got = group.run(args, before)
                self.assertEqual({k: got.get(k) for k in want}, {k: v if isinstance(v, str) else f'{v:x}' for k, v in want.items()})

    def test_cases(self):
        with tempfile.TemporaryDirectory() as tmp:
            for check in ('block', 'taken'):
                g, runs = Group(tmp, check, []), []
                for name, (variant, words, before, want, options) in CASES.items():
                    runs.append((f'{name} ({check})', g.add(variant, words, check=check, **options), before, want))
                self.check(g, runs)

    def test_64_bits(self):
        with tempfile.TemporaryDirectory() as tmp:
            for order, variant in (('little', WIDE_LE), ('big', WIDE_BE)):
                g, runs = Group(tmp, order, ['-DMIPS_BITS=64', *(['-DTEST_BIG'] if order == 'big' else [])]), []
                for name, (words, before, want) in WIDE_CASES.items():
                    runs.append((f'{name} ({order})', g.add(variant, words), before, want))
                words, one, two, want = UNALIGNED[order]
                runs.append((f'a word across two ({order})', g.add(variant, words),
                             {A0: 0x80100000, 0x80100000: one, 0x80100004: two}, {'r2': want}))
                runs.append((f'moved ({order})', g.add(variant, [i(15, 0, V0, 0), i(13, V0, V1, 0), i(9, V0, V0, 0), STOP],
                             relocs={0: ('hi', 0x7FFF8010), 1: ('lo', 0x7FFF8010), 2: ('lo', 0x7FFF8010)}, distance=0x10000), {},
                             {'r2': 0xFFFFFFFF80008010, 'r3': 0xFFFFFFFF80018010}))
                self.check(g, runs)

    def test_time_is_looked_at_only_where_asked(self):
        words = [li(V0, 3), i(5, 0, 0, 2), NOP, i(9, V0, V0, -1), i(5, V0, 0, -2), NOP, STOP]
        for check, falls in (('block', 0), ('taken', 3)):
            prog = flow.Program(PLAIN, [flow.Piece(BASE, struct.pack(f'<{len(words)}I', *words))], [BASE]).find(scan=False)
            text = emit.write(prog, check=check)['main_code_0.c']
            self.assertEqual(len(re.findall(r'goto F_', text)), falls, check)
        # a processor whose reference looks at the time after some branches that aren't taken
        picky = processor(runs_past=lambda branch: branch is None or branch.op != 'bne')
        prog = flow.Program(picky, [flow.Piece(BASE, struct.pack(f'<{len(words)}I', *words))], [BASE]).find(scan=False)
        self.assertEqual(len(re.findall(r'goto F_', emit.write(prog, check='taken')['main_code_0.c'])), 1)

    def test_a_moved_jump_table_stays_inside_its_function(self):
        table = BASE + 24
        words = [i(15, 0, V0, 0), r(0x21, V0, A0, V0), lw(V0, 0, V0), r(8, V0, 0, 0), NOP, STOP, 0]
        prog = flow.Program(PLAIN, [flow.Piece(BASE, struct.pack('<7I', *words), relocs={
            BASE: ('hi', table), BASE + 8: ('lo', table), table: ('32', BASE + 20)})], [BASE]).find(scan=False)
        text = emit.write(prog)['main_code_0.c']
        self.assertRegex(text, r'switch \(to - D\) \{\s+case 0x80010014u: goto L_80010014;')

    def test_generated_code_is_also_cxx(self):
        with tempfile.TemporaryDirectory() as tmp:
            prog = flow.Program(isa.R3000A, [flow.Piece(BASE, struct.pack('<6I', jal(4), lw(V0, 0), STOP, NOP, i(0x22, A0, V0, 4), STOP),
                                                        relocs={BASE: ('26', BASE + 16)})], [BASE]).find(scan=False)
            files = emit.write(prog, suffix='.cpp')
            for name, text in files.items():
                with open(os.path.join(tmp, name), 'w') as f:
                    f.write(text)
            self.assertEqual(sum(n.endswith('.cpp') for n in files), 2)
            for name in files:
                if name.endswith('.cpp'):
                    subprocess.run([*CXX, '-x', 'c++', '-std=c++17', '-fsyntax-only', '-Wall', '-Werror', '-Wno-unused', '-I', tmp,
                                    '-I', os.path.join(HERE, 'mips'), '-I', os.path.join(HERE, '..', '..', 'runtime', 'mips'),
                                    os.path.join(tmp, name)], check=True)

    def test_the_stub_of_an_import_is_not_the_program_s(self):
        data = struct.pack('<6I', jal(4), NOP, STOP, NOP, 0x03E00008, NOP)
        for imports, starts in (({}, [BASE, BASE + 16]), ({BASE + 16: ('sys', 1)}, [BASE])):
            prog = flow.Program(PLAIN, [flow.Piece(BASE, data)], [BASE], imports=imports).find()
            self.assertEqual([f.start for f in prog.functions], starts)

    def test_a_field_the_instruction_cannot_have_leaves_it_to_the_interpreter(self):
        for word, kind in ((li(V0, 1), 'hi'), (i(15, 0, V0, 1), 'lo'), (r(0x21, V0, V1, T0), 'lo'), (jal(1), 'lo'), (li(V0, 1), '32')):
            data = struct.pack('<4I', li(V1, 1), word, NOP, STOP)
            prog = flow.Program(PLAIN, [flow.Piece(BASE, data, relocs={BASE + 4: (kind, BASE)})], [BASE]).find(scan=False)
            emit.write(prog)
            self.assertEqual([f.ranges() for f in prog.functions], [[(BASE, BASE + 4)]], (word, kind))
        # a call that never comes back, and behind it pointers that read as `lb`
        words = [jal(6), NOP, 0, 0, 0, 0, 0x03E00008, NOP]
        relocs = {BASE: ('26', BASE + 24), BASE + 8: ('32', BASE + 24), BASE + 12: ('32', BASE + 24)}
        prog = flow.Program(PLAIN, [flow.Piece(BASE, struct.pack('<8I', *words), relocs=relocs)], [BASE]).find()
        emit.write(prog)
        self.assertEqual([f.ranges() for f in prog.functions], [[(BASE, BASE + 8)], [(BASE + 24, BASE + 32)]])
        with self.assertRaises(ValueError):
            flow.Program(PLAIN, [flow.Piece(BASE, bytes(8), relocs={BASE + 8: ('32', BASE)})], [BASE])

    def test_a_fixed_jump_out_of_a_module_that_moves_is_not_compiled(self):
        data = struct.pack('<5I', li(V0, 1), jal(4), NOP, STOP, STOP)
        prog = flow.Program(PLAIN, [flow.Piece(BASE, data, relocs={})], [BASE]).find(scan=False)
        self.assertEqual([f.ranges() for f in prog.functions], [[(BASE, BASE + 4)]])


if __name__ == '__main__':
    unittest.main()
