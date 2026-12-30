# SPDX-License-Identifier: GPL-3.0-or-later
"""A loop that is spread over two functions lets an interrupt in, as one inside a function does.

GameCube and Wii code takes a waiting interrupt where it jumps backwards (PPC_CHECK_IRQ). The way a
loop goes can lead through two functions of ours: the part that opens a stack frame of its own,
behind the other's return, is one (tools/analyze.py is_tail_call_target). Its jump back was a call
without the check, so a loop that waits for a word an interrupt handler writes never ended.

The made-up program here is found, translated and run (where a C++ compiler is there).

  python -m unittest discover -s tools/tests -p test_loop_over_functions.py
"""
import os
import struct
import subprocess
import sys
import tempfile
import types
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.dirname(HERE)
sys.path[:0] = [TOOLS, HERE]
os.environ.setdefault('RECOMP_GAME', 'brawl')
import analyze                                          # noqa: E402
import make_rpx as m                                    # noqa: E402
from cafe_recomp import EspressoGen                     # noqa: E402
from cxx_compiler import find_cxx                       # noqa: E402
from dol import Section                                 # noqa: E402
from recomp import FuncGen, Generator                   # noqa: E402
from rso import Image                                   # noqa: E402

CXX = find_cxx()
RUNTIME = os.path.join(os.path.dirname(TOOLS), 'runtime')
TEXT, FLAG = 0x80004000, 0x80100000
SLOW = TEXT + 4 * 5                                     # the part with a frame of its own
WORK = SLOW + 4 * 8                                     # what it calls: the test's own function
WORDS = [
    m.lis(4, 0x8010), m.lwz(3, 0, 4), m.cmpwi(3, 0), m.beq(SLOW - TEXT - 12), m.BLR,
    # the slow way: a frame, a call, and back to the beginning
    m.stwu(1, -16, 1), m.mflr(0), m.stw(0, 20, 1), m.bl(WORK - SLOW - 12), m.lwz(0, 20, 1), m.mtlr(0),
    m.addi(1, 1, 16), m.b(TEXT - SLOW - 28),
    m.BLR]

HOST = '''
#include "cpu/ppc_context.h"
#include <cstdio>
#include <cstdlib>
#include <vector>
static uint32_t waiting = 1;
static uint8_t* flag;
static int turns = 0;
extern "C" PPCGuestVars g_ppcGuest{ &waiting };
extern "C" void ppc_check_irq(PPCContext&, uint8_t*) { waiting = 0; flag[3] = 7; }   // the handler writes the word
extern "C" void ppc_call_indirect(PPCContext&, uint8_t*, uint32_t address) { printf("went to %08x\\n", address); exit(1); }
extern "C" PPCFunc ppc_lookup(uint32_t) { return nullptr; }
#define WORK_BODY { if (++turns == 1000) { printf("still waiting after 1000 turns\\n"); exit(1); } }
'''
MAIN = '''
int main()
{
    std::vector<uint8_t> ram(0x01800000);
    uint8_t* base = ram.data() - 0x80000000ull;
    flag = base + 0x80100000u;
    static PPCContext ctx{};
    ctx.r[1] = 0x80200000u;
    ctx.lr = 0x80003000u;
    fn_80004000(ctx, base);
    printf("%u after %d turns, r1 %08x, lr %08x\\n", (unsigned)ctx.r[3], turns, (unsigned)ctx.r[1], (unsigned)ctx.lr);
}
'''


def translated(generator=FuncGen, **unit):
    """{start: Body} of the functions the finder makes of the program."""
    image = Image(Section('text', 0, None, TEXT, struct.pack(f'>{len(WORDS)}I', *WORDS)), [Section('data', 1, None, FLAG, bytes(16))])
    functions = [f.to_json() for f in analyze.find_functions(image)[1]]
    starts = {f['start'] for f in functions}
    program = types.SimpleNamespace(dol=image, is_func=lambda a: a in starts, fname=lambda a: f'fn_{a:08X}', **unit)
    return {f['start']: generator(program, f).gen() for f in functions}


class LoopTest(unittest.TestCase):
    def test_the_loop_is_two_functions(self):
        self.assertEqual(set(translated()), {TEXT, SLOW, WORK})

    def test_only_the_jump_backwards_looks_for_an_interrupt(self):
        looks = {start: [k for k, entry in enumerate(body.entries[1:]) if 'PPC_CHECK_IRQ' in entry] for start, body in translated().items()}
        self.assertEqual(looks, {TEXT: [], SLOW: [7], WORK: []})
        self.assertEqual([line.strip() for line in translated()[SLOW].entries[8].splitlines()],
                         ['PPC_CHECK_IRQ();', 'fn_80004000(ctx, base);', 'return;'])

    def test_the_wii_u_keeps_its_own_way(self):
        text = '\n'.join(entry for body in translated(EspressoGen, far_jumps={}).values() for entry in body.entries)
        self.assertNotIn('PPC_CHECK_IRQ', text)
        self.assertEqual(text.count('ESPRESSO_SPEND(1);'), 1)            # (into the other function)

    @unittest.skipUnless(CXX, 'no C++ compiler on PATH')
    def test_it_ends(self):
        bodies = translated()
        del bodies[WORK]
        code = HOST + f'PPC_GEN_FUNC(fn_{WORK:08X}) WORK_BODY\n' + ''.join(f'PPC_GEN_FUNC(fn_{start:08X});\n' for start in bodies)
        code += ''.join(Generator.func_text(f'fn_{start:08X}', b.name, b.labels, b.entries) for start, b in bodies.items()) + MAIN
        with tempfile.TemporaryDirectory() as folder:
            source, program = os.path.join(folder, 'loop.cpp'), os.path.join(folder, 'loop.exe')
            with open(source, 'w', encoding='utf-8') as out:
                out.write(code)
            system = [] if os.name == 'nt' else ['-include', os.path.join(RUNTIME, 'platform', 'compat.h')]
            subprocess.run([*CXX, '-std=c++20', '-O1', '-w', *system, '-I', RUNTIME, source, '-o', program], check=True)
            done = subprocess.run([program], capture_output=True, text=True, timeout=60)
        self.assertEqual((done.returncode, done.stdout), (0, '7 after 1 turns, r1 80200000, lr 80003000\n'))


if __name__ == '__main__':
    unittest.main()
