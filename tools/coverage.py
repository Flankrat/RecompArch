"""Coverage of a game's recompiled code: is every piece of its code recompiled?

  python tools/coverage.py <main.dol> <functions.json> [--discovered <recomp_discovered.txt>]
                           [--out <coverage.txt>] [--strict] [--json <coverage.json>]
  python tools/coverage.py -h

The analysis (tools/analyze.py) sweeps every text section, so every non-zero word of main.dol's
code lands in some function. What can still be missed is where code is *entered*: a jump
through a register (bctr) to a place only known while playing (the middle of a function, a
case label of a switch the analysis didn't recognise), and code that isn't in main.dol at all
(modules the game loads or makes while playing). Those are what the interpreter catches today
(runtime/cpu/cpu.cpp ppc_call_indirect), and what the experimental fully native mode
(runtime/config.h NativeMode) refuses to run.

So this counts, per text section and in total:
  words         every 4-byte word of code
  in functions  inside a function the build recompiles
  padding       zero words between functions
  unaccounted   non-zero words outside every function (should be 0: each one is code
                nothing recompiles, or data the sweep stopped at)
  not code      words inside functions that aren't PowerPC instructions (data inside the
                text section, e.g. a get-PC idiom's inline data; recompiled code reaching
                one stops with "illegal instruction")
and the jumps through a register:
  switch tables  bctr with its case table found: every case is a label (covered)
  tail calls     bctr right after the function's stack frame is torn down (mtlr + addi r1,
                 or no frame at all): a call to a function pointer's target, a function start
  dynamic jumps  any other bctr: its target is only known while playing; each is listed,
                 since a target that isn't a function start runs in the interpreter
  pointer calls  bctrl/blrl, calls through a function pointer (targets are function starts found from
                 the data's code pointers; one that isn't is a miss at run time)
and, for the native graphics work (docs/fully-native.md), the GPU command port writes:
  pipe stores    stores to the write-gather pipe at 0xCC008000 (lis rX,0xCC01 then a store
                 at -0x8000(rX)): the game's inlined vertex and command writes, which the
                 recompiler can turn into native calls; counted with the functions holding them
and from recomp_discovered.txt (what the interpreter ran while playing, tools/build_generated.py
reads it back), how many of its main.dol addresses the current functions.json has as function
starts, and which it doesn't (still missing: the next build adds them).

--strict exits with 1 when anything is unaccounted, discovered addresses are still missing, or
the interpreter ran return points (tools/build_generated.py passes those; alone this tool
can't tell them apart, so it counts every discovered address as one to recompile):
the build of the fully native mode (tools/build_game_code.py --native) uses it. Dynamic jumps
don't fail it (most are fine, and the analysis can't prove them either way); they are listed
for review.
"""
import argparse
import bisect
import json
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from dol import Dol          # noqa: E402
from ppc import decode       # noqa: E402

BCTR = 0x4E800420            # bctr (branch always to ctr, no link)
BCTRL = 0x4E800421           # bctrl
BLRL = 0x4E800021            # blrl (CodeWarrior's call through a function pointer: mtlr; blrl)
MTLR_R0 = 0x7C0803A6         # mtlr r0: an epilogue putting the return address back


def load_functions(path):
    """[(start, end, set of bctr addresses with a switch table)] sorted by start."""
    out = []
    for f in json.load(open(path)):
        jt = {int(k) for k in f.get('jt', {})}
        out.append((f['start'], f['end'], jt))
    out.sort()
    return out


def is_tail_call(words, a, fstart):
    """A bctr whose function has given its stack frame back (or never made one): the
    epilogue's "mtlr r0" / "addi r1,r1,N" within the 12 words before it, or no
    "stwu r1,-N(r1)" between the function start and it. Such a jump goes to another
    function's start, as a call would."""
    frame = False
    for b in range(fstart, a, 4):
        w = words.get(b, 0)
        if (w >> 16) == 0x9421:              # stwu r1,-N(r1): the function makes a frame
            frame = True
            break
    if not frame:
        return True
    for b in range(max(fstart, a - 48), a, 4):
        w = words.get(b, 0)
        if w == MTLR_R0 or (w >> 16) == 0x3821:   # mtlr r0 / addi r1,r1,N
            return True
    return False


def read_discovered(path):
    """main.dol addresses the interpreter ran (recomp_discovered.txt lines "<hex addr> ...";
    module entries ("entry module=...") are left to the module builds)."""
    out = set()
    if not path or not os.path.exists(path):
        return out
    for line in open(path, errors='replace'):
        parts = line.split()
        if not parts or 'module=' in line:
            continue
        try:
            out.add(int(parts[0], 16))
        except ValueError:
            pass
    return out


def analyse(dol, funcs, discovered, return_points=()):
    """The counts and lists described above, as a dict. return_points: addresses the
    interpreter ran that are places a call returns to, reached by a longjmp-like jump
    (tools/build_generated.py discovered_main leaves them out of the analysis): they stay
    interpreted, so they are listed and count against complete coverage."""
    starts = [f[0] for f in funcs]
    func_starts = set(starts)
    words = {}
    for s in dol.text:
        if s.embedded or s.container:
            continue
        for i in range(s.size // 4):
            words[s.addr + i * 4] = struct.unpack_from('>I', s.data, i * 4)[0]

    def func_at(a):
        i = bisect.bisect_right(starts, a) - 1
        if i >= 0 and funcs[i][0] <= a < funcs[i][1]:
            return funcs[i]
        return None

    r = {'sections': [], 'unaccounted': [], 'not_code': 0, 'switch_tables': 0, 'tail_calls': 0,
         'dynamic_jumps': [], 'bctrl_calls': 0, 'pipe_stores': 0, 'pipe_functions': set()}
    pipe_regs = {}   # register -> address of the "lis rX,0xCC01" that set it (in this function)
    for s in dol.text:
        if s.embedded or s.container:
            continue
        sec = {'name': f'text{s.index}', 'addr': s.addr, 'words': s.size // 4, 'in_functions': 0, 'padding': 0,
               'unaccounted': 0}
        for i in range(s.size // 4):
            a = s.addr + i * 4
            w = words[a]
            f = func_at(a)
            if f is None:
                if w == 0:
                    sec['padding'] += 1
                else:
                    sec['unaccounted'] += 1
                    r['unaccounted'].append(a)
                continue
            sec['in_functions'] += 1
            if a == f[0]:
                pipe_regs = {}
            if (w >> 26) == 15 and ((w >> 16) & 31) == 0 and (w & 0xFFFF) == 0xCC01:   # lis rX,0xCC01
                pipe_regs[(w >> 21) & 31] = a
            elif (w >> 26) in (36, 37, 38, 39, 44, 45, 52, 53, 54, 55) and (w & 0xFFFF) == 0x8000 \
                    and pipe_regs.get((w >> 16) & 31, -1) >= f[0]:
                # stw/stwu/stb/stbu/sth/sthu/stfs/stfsu/stfd/stfdu at -0x8000(rX): the pipe
                r['pipe_stores'] += 1
                r['pipe_functions'].add(f[0])
            if decode(w).op == 'illegal':
                r['not_code'] += 1
            if w == BCTR:
                if a in f[2]:
                    r['switch_tables'] += 1
                elif is_tail_call(words, a, f[0]):
                    r['tail_calls'] += 1
                else:
                    r['dynamic_jumps'].append((a, f[0]))
            elif w in (BCTRL, BLRL):
                r['bctrl_calls'] += 1
        r['sections'].append(sec)
    text_lo = min(s.addr for s in dol.text)
    text_hi = max(s.end for s in dol.text)
    main_disc = sorted(a for a in discovered if text_lo <= a < text_hi)
    r['discovered'] = len(main_disc)
    r['discovered_missing'] = [a for a in main_disc if a not in func_starts]
    r['return_points'] = sorted(a for a in return_points if text_lo <= a < text_hi)
    r['functions'] = len(funcs)
    r['pipe_functions'] = sorted(r['pipe_functions'])
    return r


def report(r):
    """The coverage report as text."""
    t = ['Code coverage of the recompiled game', '=' * 60]
    words = sum(s['words'] for s in r['sections'])
    inf = sum(s['in_functions'] for s in r['sections'])
    pad = sum(s['padding'] for s in r['sections'])
    un = sum(s['unaccounted'] for s in r['sections'])
    t.append(f"functions:      {r['functions']}")
    t.append(f'code words:     {words}')
    t.append(f'  in functions: {inf} ({100.0 * inf / max(words, 1):.3f}%)')
    t.append(f'  padding:      {pad}')
    t.append(f'  unaccounted:  {un}' + ('' if not un else '   <- code nothing recompiles'))
    t.append(f"  not code:     {r['not_code']} (data inside functions)")
    for s in r['sections']:
        t.append(f"    {s['name']} {s['addr']:08x}: {s['words']} words, {s['in_functions']} in functions, "
                 f"{s['padding']} padding, {s['unaccounted']} unaccounted")
    t.append('jumps through a register:')
    t.append(f"  switch tables: {r['switch_tables']} (every case recompiled)")
    t.append(f"  tail calls:    {r['tail_calls']} (to function starts)")
    t.append(f"  dynamic jumps: {len(r['dynamic_jumps'])} (target known only while playing)")
    t.append(f"  pointer calls: {r['bctrl_calls']} (bctrl/blrl through function pointers)")
    t.append(f"GPU command port writes: {r['pipe_stores']} stores to 0xCC008000 in {len(r['pipe_functions'])} functions")
    t.append(f"interpreter while playing (recomp_discovered.txt): {r['discovered']} main.dol addresses, "
             f"{len(r['discovered_missing'])} not recompiled yet")
    t.append(f"return points reached by longjmp-like jumps (interpreted): {len(r['return_points'])}")
    if r['unaccounted']:
        t.append('\nunaccounted words (first 200):')
        t += [f'  {a:08x}' for a in r['unaccounted'][:200]]
    if r['discovered_missing']:
        t.append('\nran in the interpreter, not recompiled yet (the next build adds them):')
        t += [f'  {a:08x}' for a in r['discovered_missing']]
    if r['return_points']:
        t.append('\nreturn points run in the interpreter (no recompiled entry there yet):')
        t += [f'  {a:08x}' for a in r['return_points']]
    if r['dynamic_jumps']:
        t.append('\ndynamic jumps (bctr in function):')
        t += [f'  {a:08x} in {f:08x}' for a, f in r['dynamic_jumps']]
    return '\n'.join(t) + '\n'


def strict_ok(r):
    """Nothing unaccounted and nothing the interpreter ran left out."""
    return not r['unaccounted'] and not r['discovered_missing'] and not r.get('return_points')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('dol')
    ap.add_argument('functions')
    ap.add_argument('--discovered')
    ap.add_argument('--out')
    ap.add_argument('--json')
    ap.add_argument('--strict', action='store_true')
    a = ap.parse_args()
    r = analyse(Dol(a.dol), load_functions(a.functions), read_discovered(a.discovered))
    text = report(r)
    if a.out:
        open(a.out, 'w').write(text)
    else:
        sys.stdout.write(text)
    if a.json:
        json.dump({k: v for k, v in r.items()}, open(a.json, 'w'))
    if a.strict and not strict_ok(r):
        print('coverage: not complete (see the report)', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
