# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/recomp.py: the programs of one disc share the functions that have the same code but for addresses, and nothing else. Made-up
programs; what a shared function says for each of them is what its own function said, also when another program takes over while
it runs."""
import os
import random
import re
import subprocess
import sys
import tempfile
import types
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
os.environ.setdefault('RECOMP_GAME', 'brawl')
import recomp                                   # noqa: E402
import region_map                               # noqa: E402
from dol import Section                         # noqa: E402
from regions import Executable                  # noqa: E402

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cxx_compiler import find_cxx                # noqa: E402

BASE = 0x80004000


def function(data_at, extra=0, words=10):
    """A function's words: it loads from an address, adds registers (which ones, `extra` says) and returns."""
    return [0x3C600000 | (data_at + 0x8000 >> 16), 0x80630000 | data_at & 0xFFFF, *(0x7C840214 | (extra + k & 31) << 21 | (extra + k >> 5) << 11 for k in range(words - 3)), 0x4E800020]


class Program:
    def __init__(self, functions):
        self.funcs, words = [], []
        for f in functions:
            self.funcs.append((BASE + 4 * len(words), BASE + 4 * (len(words) + len(f))))
            words += f
        self.sections = [Section('text', 0, 0, BASE, b''.join(w.to_bytes(4, 'big') for w in words))]

    def words_at(self, a, count):
        s = self.sections[0]
        at = a - s.addr
        return None if at + 4 * count > s.size else tuple(int.from_bytes(s.data[at + 4 * k:at + 4 * k + 4], 'big') for k in range(count))


def release(program, position, ns, other=True):
    """What Generator asks of a Release."""
    region = object.__new__(Executable) if other else types.SimpleNamespace()
    region.ns, region.game_id = ns, ns
    return types.SimpleNamespace(region=region, index=position, dol=program, main_funcs=program.funcs, rso=None, mods=[], names={},
                                 funcs=[{'start': s, 'end': e} for s, e in program.funcs])


def groups(*programs):
    g = recomp.Generator([release(p, k, f'p{k}', other=k > 0) for k, p in enumerate(programs)])
    g.pair()
    return g


class SharedProgramsTest(unittest.TestCase):
    def test_same_but_for_addresses(self):
        a = Program([function(0x80100010), function(0x80100020, 5), function(0x80100030, 9)])
        b = Program([function(0x80200020, 5), function(0x80200010), function(0x80200030, 11)])
        found = dict(groups(a, b).groups)
        at = lambda p, k: p.funcs[k][0]
        self.assertEqual(found[f'fn_{at(a, 0):08X}'], {0: at(a, 0), 1: at(b, 1)})
        self.assertEqual(found[f'fn_{at(a, 1):08X}'], {0: at(a, 1), 1: at(b, 0)})
        self.assertEqual(found[f'fn_{at(a, 2):08X}'], {0: at(a, 2)})
        self.assertEqual(found[f'fn_p1_{at(b, 2):08X}'], {1: at(b, 2)})

    def test_programs_share_what_the_first_has_not(self):
        a = Program([function(0x80100010)])
        b, c, d = (Program([function(0x80100000 + k, 40), *([function(0x80100000, 60)] * (k == 8))]) for k in (4, 8, 12))
        g = groups(a, b, c, d)
        self.assertEqual(dict(g.groups)[f'fn_p1_{BASE:08X}'], {1: BASE, 2: BASE, 3: BASE})
        self.assertEqual([r.names.get(BASE) for r in g.rels], [f'fn_{BASE:08X}', *[f'fn_p1_{BASE:08X}'] * 3])
        members = [(k, a) for _, m in g.groups for k, a in m.items()]
        self.assertEqual(sorted(members), sorted((k, s) for k, r in enumerate(g.rels) for s, _ in r.main_funcs))    # (every function once)

    def test_several_of_a_kind(self):
        kinds = lambda p: region_map.kinds_of(p, p.funcs)
        at = lambda p, k: p.funcs[k][0]
        # as many on both sides: in order
        two = Program([function(0x80100010), function(0x80100020)])
        self.assertEqual(region_map.same_functions(kinds(two), kinds(two)), {s: s for s, _ in two.funcs})
        # not as many: as far as they go
        one = Program([function(0x80100010)])
        self.assertEqual(region_map.same_functions(kinds(two), kinds(one)), {at(two, 0): at(one, 0)})
        self.assertEqual(region_map.same_functions(kinds(one), kinds(two)), {at(one, 0): at(two, 0)})
        # but the one behind a function that is there once goes with the one behind its partner
        ours = Program([function(0x80100010), function(0x80100020, 5), function(0x80100030)])
        theirs = Program([function(0x80200020, 5), function(0x80200030)])
        self.assertEqual(region_map.same_functions(kinds(ours), kinds(theirs)), {at(ours, 1): at(theirs, 0), at(ours, 2): at(theirs, 1)})

    def test_small_data_lies_elsewhere(self):
        # lwz r3, offset(r13) and stw r3, offset(r2): each program has its own layout; from the stack pointer an offset is the code's own
        with_offsets = lambda small, stack: [*function(0x80100010)[:-1], 0x806D0000 | small & 0xFFFF, 0x90620000 | small + 8 & 0xFFFF, 0x80610000 | stack, 0x4E800020]
        a, b, c = (Program([with_offsets(*x)]) for x in ((-0x7000, 8), (-0x6F00, 8), (-0x7000, 12)))
        kinds = [set(region_map.kinds_of(p, p.funcs)) for p in (a, b, c)]
        self.assertEqual(kinds[0], kinds[1])
        self.assertNotEqual(kinds[0], kinds[2])

    def test_too_short(self):
        short = Program([[0x38600000, 0x4E800020]])
        self.assertEqual(region_map.kinds_of(short, short.funcs), {})

    def test_what_a_shared_function_says_for_each(self):
        a, b, c = (Program([function(at)]) for at in (0x80100010, 0x80203450, 0x8010FFF0))
        g = groups(a, b, c)
        members = sorted(g.groups[0][1].items())
        self.enterContext(mock.patch.object(recomp, 'REGIONS', range(4)))
        texts = [[f'ctx.r[3] = 0x{0x8010 + 0x100 * k:04X}0000u;', 'x = 1;', 'y();' if k < 2 else ''] for k in range(3)]
        bodies = [types.SimpleNamespace(entries=['', *t, ''], labels=frozenset()) for t in texts]
        _, entries = g.merge(members, bodies)
        deltas = [[offsets[r.index] for offsets in g.deltas] for r in g.rels]
        for k in range(3):
            said = re.sub(r'\((0x[0-9A-F]+)u \+ g_ppcDelta\[(\d+)\]\)', lambda m: f'0x{int(m[1], 16) + deltas[k][int(m[2])] & 0xFFFFFFFF:X}u', entries[1])
            self.assertEqual(said, texts[k][0])
        self.assertIn('g_ppcRelease == 0 || g_ppcRelease == 1', entries[3])

    def test_a_setjmp_buffer_lives_as_long_as_the_function(self):
        """A longjmp comes back to a host setjmp after its call is long over (a game's task switch): its buffer may not be declared
        inside the braces of one program's branch, where it ends with them, nor twice. The second program's function lies as far
        behind the first's as the two calls are apart, so that one's second buffer has the name of the other's first."""
        f = function(0x80100010)
        programs = Program([f]), Program([f])
        g = groups(*programs)
        call = lambda a: '\n'.join('\t' + line for line in recomp.FuncGen._host_setjmp_lines(None, a, f'0x{a:08X}u', 'GameSetjmp'))
        body = lambda start: recomp.Body('f', frozenset(), ['', '\tctx.r[3] = 1;', call(start + 0x10), '\tctx.r[4] = 2;', call(start + 0x30)])
        members = [(0, BASE), (1, BASE + 0x20)]
        labels, entries = g.merge(members, [body(a) for _, a in members], of_programs=True)
        said = g.func_text('fn_80004000', '', labels, entries).split('\n')
        self.assertEqual([k for k, line in enumerate(said) if 'PPCHostJmpBuf ' in line], [2, 3, 4])    # (first of all, each once)
        self.assertEqual(said[2:5], [f'\tPPCHostJmpBuf host_jump_buffer_{a:X};' for a in (0x80004010, 0x80004030, 0x80004050)])
        self.assertEqual(sum('ppc_host_setjmp(&' in line for line in said), 4)
        # also a function of one program, with the call inside braces (a code or an option there)
        said = g.func_text('fn_80004000', '', set(), ['', '\tif (x) {\n' + call(BASE + 16).replace('\t', '\t\t', 1) + '\n\t}']).split('\n')
        self.assertEqual([k for k, line in enumerate(said) if 'PPCHostJmpBuf ' in line], [2])

    def test_no_room_for_another_offset(self):
        a, b = Program([function(0x80100010)]), Program([function(0x80200010)])
        g = groups(a, b)
        self.enterContext(mock.patch.object(recomp, 'REGIONS', range(4)))
        g.deltas = {(k,): k for k in range(recomp.MOST_DELTAS)}
        self.assertIsNone(g.merge_literals([(0, BASE), (1, BASE)], ['f(0x80100010u)', 'f(0x80200010u)']))
        self.assertEqual(len(g.deltas), recomp.MOST_DELTAS)


CXX = find_cxx()
RUNTIME = os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))), 'runtime')
# The program's side: it runs every function of every program from the same registers and prints what they end with. A computed call
# makes another program the current one, as the runtime does while a loader brings it in, runs one of its functions, and comes back.
MAIN = """
#include <stdio.h>
#include <string.h>
#include "ppc_recomp.h"
extern "C" const PPCRegionCode* const g_ppcGameCodes[];
#undef g_ppcRelease
#undef g_ppcDelta
extern "C" const PPCContinuation* RecompGame_Continuations();
extern "C" const PPCHostOverride g_ppcHostOverrides[];
static void Runtimes(PPCContext& __restrict ctx, uint8_t* __restrict) { ctx.r[4] = ctx.r[4] * 3u + 7u; }
extern "C" void ModsHook(PPCContext& ctx, uint8_t*) { ctx.r[3] += 5u; }
PPCGuestVars g_ppcGuest;
PPCHwAccess g_ppcHw;
static uint32_t s_release, s_delta[PPC_MAX_DELTAS];
static int s_depth;
static void Use(const PPCRegionCode* c) { s_release = c->release; memcpy(s_delta, c->deltas, 4 * c->deltaCount); }
extern "C" void ppc_call_indirect(PPCContext& __restrict ctx, uint8_t* __restrict base, uint32_t addr)
{
    int n = 0;
    while (g_ppcGameCodes[n]) n++;
    const PPCRegionCode* c = g_ppcGameCodes[addr % n];
    Use(c);
    if (s_depth++ < 2) c->funcs[addr / 16 % 3].host(ctx, base);
    s_depth--;
}
int main()
{
    static PPCContext ctx;
    g_ppcGuest.g_ppcRelease = &s_release;
    g_ppcGuest.g_ppcDelta = s_delta;
    for (const PPCHostOverride* o = g_ppcHostOverrides; o->name; o++) *o->slot = Runtimes;
    for (int k = 0; g_ppcGameCodes[k]; k++)
        for (const PPCFuncMapping* f = g_ppcGameCodes[k]->funcs; f->host; f++)
        {
            memset(&ctx, 0, sizeof(ctx));
            Use(g_ppcGameCodes[k]);
            f->host(ctx, nullptr);
            printf("%d %08X %08X %08X\\n", k, f->guest, ctx.r[3], ctx.r[4]);
        }
#ifdef CONTINUATIONS
    for (const PPCContinuation* c = RecompGame_Continuations(); c->fn; c++)
    {
        memset(&ctx, 0, sizeof(ctx));
        Use(g_ppcGameCodes[c->release]);
        c->fn(ctx, nullptr);
        printf("from %d %08X %08X %08X\\n", (int)c->release, c->addr, ctx.r[3], ctx.r[4]);
    }
#endif
}
"""


class Discs:
    """A made-up disc: programs with some of the same functions at other addresses and in another order."""

    def __init__(self, seed):
        rng = random.Random(seed)
        kinds = [[(rng.choice(('address', 'mix', 'call', 'computed', 'own')), rng.randrange(1 << 16), rng.random()) for _ in range(rng.randrange(1, 9))]
                 for _ in range(12)]
        self.programs, self.does = [], []       # does: {start: [(what, value)]} with calls as starts
        # what the runtime has a version of its own of, what a mod hooks, and where a jump comes back in the middle: per program
        self.overrides, self.hooks, self.points = [], [], []
        for k in range(rng.choice((2, 3, 5))):
            has = [i for i in range(len(kinds)) if i < 3 or rng.random() < .7]
            rng.shuffle(has)
            data = 0x80100000 + 0x10000 * rng.randrange(100)
            p = Program([function(data + 16 * i, 40 * i, 10 + i) for i in has])
            at = {i: s for i, (s, _) in zip(has, p.funcs)}
            does = {}
            for i in has:
                steps = does[at[i]] = []
                for what, value, chance in kinds[i]:
                    if what == 'call':
                        below = [j for j in sorted(has) if j < i]
                        steps.append((what, at[below[value % len(below)]]) if below else ('mix', value))
                    elif what == 'computed':
                        steps.append((what, value))
                    elif what == 'own':         # (only some of the programs have it)
                        steps.append(('mix', value) if (value + k) % 3 else ('nothing', 0))
                    else:
                        steps.append((what, data + value))
            self.programs.append(p)
            self.does.append(does)
            self.overrides.append({s: 'Same' for s, _ in p.funcs if rng.random() < .15})
            self.hooks.append({s: (['ModsHook'], [], None) for s, _ in p.funcs if rng.random() < .1})
            self.points.append({s + 4 * rng.randrange(1, len(does[s])) for s, _ in p.funcs if len(does[s]) > 1 and rng.random() < .15})

    def bodies(self, k, names):
        """The C++ of program k's functions, as FuncGen gives it."""
        lines = {'address': 'ctx.r[3] += 0x{:08X}u;', 'mix': 'ctx.r[4] = ctx.r[4] * 5u + (ctx.r[3] ^ 0x{:08X}u);',
                 'computed': 'PPC_CALL_INDIRECT(0x{:08X}u);'}
        return {start: recomp.Body(None, frozenset(), ['\tPPC_COUNT_CALL(0x0u);', *(
            '' if what == 'nothing' else '\t' + (f'{names[value]}(ctx, base);' if what == 'call' else lines[what].format(value))
            for what, value in steps), '']) for start, steps in self.does[k].items()}

    def expected(self):
        out = []
        for k, p in enumerate(self.programs):
            for start, _ in p.funcs:
                regs = [0, 0]
                self.run(k, start, regs, [0])
                out.append(f'{k} {start:08X} {regs[0]:08X} {regs[1]:08X}')
        for k, p in enumerate(self.programs):
            for point in sorted(self.points[k]):
                start = max(s for s, _ in p.funcs if s < point)
                if start not in self.overrides[k] and start not in self.hooks[k]:
                    regs = [0, 0]
                    self.steps(k, self.does[k][start][(point - start) // 4:], regs, [0])
                    out.append(f'from {k} {point:08X} {regs[0]:08X} {regs[1]:08X}')
        return out

    def run(self, k, start, regs, depth):
        if start in self.hooks[k]:
            regs[0] = regs[0] + 5 & 0xFFFFFFFF
        if start in self.overrides[k]:
            regs[1] = regs[1] * 3 + 7 & 0xFFFFFFFF
        else:
            self.steps(k, self.does[k][start], regs, depth)

    def steps(self, k, steps, regs, depth):
        for what, value in steps:
            if what == 'address':
                regs[0] = regs[0] + value & 0xFFFFFFFF
            elif what == 'mix':
                regs[1] = regs[1] * 5 + (regs[0] ^ value) & 0xFFFFFFFF
            elif what == 'call':
                self.run(k, value, regs, depth)
            elif what == 'computed':
                other = value % len(self.programs)
                depth[0] += 1
                if depth[0] <= 2:
                    self.run(other, self.programs[other].funcs[value // 16 % 3][0], regs, depth)
                depth[0] -= 1


@unittest.skipUnless(CXX, 'no C++ compiler')
class RunTest(unittest.TestCase):
    def files(self, disc, folder):
        rels = [release(p, k, f'p{k}', other=k > 0) for k, p in enumerate(disc.programs)]
        for r in rels:
            r.region.name = r.region.ns
            r.__dict__.update(overrides=disc.overrides[r.index], hooks=disc.hooks[r.index], hook_files=[], return_points=disc.points[r.index], addrs=[], dol_patch=None, options=[], presets=[],
                              restores=[], code_mods='', patch_text='', switched={}, staged_info=dict, funcs=[{**f, 'name': ''} for f in r.funcs])
        g = recomp.Generator(rels)
        g.pair()
        with mock.patch.object(recomp, 'REGIONS', [r.region for r in rels]), mock.patch('builtins.print'):
            g.write([disc.bodies(k, r.names) for k, r in enumerate(rels)], folder, 200)
        return g

    def test_each_program_goes_on_as_itself(self):
        shared, apart, by_table = 0, 0, 0
        for seed in range(12):
            disc = Discs(seed)
            with self.subTest(seed=seed), tempfile.TemporaryDirectory() as folder:
                g = self.files(disc, folder)
                shared, apart, by_table = shared + g.stats['shared'], apart + g.stats['per release'], by_table + len(g.calls)
                with open(os.path.join(folder, 'main.cpp'), 'w', encoding='utf-8') as f:
                    f.write(MAIN)
                with open(os.path.join(folder, 'sources.txt'), encoding='utf-8') as f:
                    sources = [os.path.join(folder, *n.split('/')) for n in [*f.read().split(), 'main.cpp']]
                exe = os.path.join(folder, 'run.exe')
                made = subprocess.run([*CXX, '-std=c++20', '-O1', '-w', *(['-DCONTINUATIONS'] if any(line.startswith('from') for line in disc.expected()) else []), '-I', folder, '-I', os.path.join(RUNTIME, 'cpu'), '-I', RUNTIME, *sources, '-o', exe],
                                      capture_output=True, text=True)
                self.assertEqual(made.returncode, 0, made.stderr[-3000:])
                ran = subprocess.run([exe], capture_output=True, text=True, timeout=60)
                self.assertEqual(ran.stdout.split('\n')[:-1], disc.expected())
        self.assertGreater(shared, 30)
        self.assertGreater(apart, 3)
        self.assertGreater(by_table, 10)


if __name__ == '__main__':
    unittest.main()
