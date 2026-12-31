# SPDX-License-Identifier: GPL-3.0-or-later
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

Modules that always load at one place (tools/modules.py: out/<id>/rso_*, out/<id>/modules/)
are counted too when they are next to functions.json, with the discovered addresses inside them.
With --relmods <out/<id>/relmods> the code modules tools/rel_modules.py recompiled are
counted the same way, each at its stand-in address (their data between code sections left out);
tools/build_generated.py adds them to coverage.txt, with the modules that didn't link (those run
in the interpreter) and the module entries the interpreter found.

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
import blood_coverage       # noqa: E402  (the slow part in Blood; falls back to what is here)
import blood_run            # noqa: E402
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


def _scan_all(programs):
    """_scan of each of [(sections, funcs, data)]: from the Blood program, in one run, when it can be used."""
    found = blood_coverage.scan(programs)
    if found is None or blood_run.checking():
        python = [_scan(*p) for p in programs]
        if found is not None and found != python:
            sys.exit('tools/coverage.py: Blood and Python count the code differently (RECOMP_BLOOD=check)')
        found = python
    return found


def _scan(sections, funcs, data=frozenset()):
    """The per-word counts of the docstring over code [(name, address, bytes)], funcs as load_functions
    gives them; data: addresses of words known to be data (a module's data between its code sections),
    never unaccounted."""
    words = {}      # address -> word
    for _, addr, code in sections:
        n = len(code) // 4
        words.update(zip(range(addr, addr + 4 * n, 4), struct.unpack_from(f'>{n}I', code)))
    starts = [f[0] for f in funcs]

    illegal = {}   # word -> whether it is no instruction: most words come again and again
    r = {'sections': [], 'unaccounted': [], 'not_code': 0, 'switch_tables': 0, 'tail_calls': 0,
         'dynamic_jumps': [], 'bctrl_calls': 0, 'pipe_stores': 0, 'pipe_functions': set()}
    pipe_regs = {}   # register -> address of the "lis rX,0xCC01" that set it (in this function)
    for name, addr, code in sections:
        n = len(code) // 4
        sec = {'name': name, 'addr': addr, 'words': n, 'in_functions': 0, 'padding': 0, 'unaccounted': 0}
        at = bisect.bisect_right(starts, addr) - 1   # the last function that starts at or before a
        for i in range(n):
            a = addr + i * 4
            w = words[a]
            while at + 1 < len(starts) and starts[at + 1] <= a:
                at += 1
            f = funcs[at] if at >= 0 and a < funcs[at][1] else None
            if f is None:
                if w == 0 or a in data:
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
            if w not in illegal:
                illegal[w] = decode(w).op == 'illegal'
            if illegal[w]:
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
    r['functions'] = len(funcs)
    r['pipe_functions'] = sorted(r['pipe_functions'])
    return r


def analyse(dol, funcs, discovered, return_points=()):
    """The counts and lists described above, as a dict. return_points: addresses the
    interpreter ran that are places a call returns to, reached by a longjmp-like jump
    (tools/build_generated.py discovered_main leaves them out of the analysis): they stay
    interpreted, so they are listed and count against complete coverage."""
    return _main_result(_scan_all([_main_code(dol, funcs)])[0], dol, funcs, discovered, return_points)


def _main_code(dol, funcs):
    """What _scan needs of main.dol."""
    return [(f'text{s.index}', s.addr, s.data[:s.size & ~3]) for s in dol.text if not (s.embedded or s.container)], funcs, frozenset()


def _main_result(r, dol, funcs, discovered, return_points):
    """main.dol's counts (_scan) with what the interpreter ran in it."""
    func_starts = {f[0] for f in funcs}
    text_lo = min(s.addr for s in dol.text)
    text_hi = max(s.end for s in dol.text)
    main_disc = sorted(a for a in discovered if text_lo <= a < text_hi)
    r['discovered'] = len(main_disc)
    r['discovered_missing'] = [a for a in main_disc if a not in func_starts]
    r['return_points'] = sorted(a for a in return_points if text_lo <= a < text_hi)
    return r


def analyse_module(folder, entries=(), prefix=''):
    """The same for one module tools/rel_modules.py recompiled (out/<id>/relmods/<name>/:
    image.bin, functions.json, info.json), at its stand-in address. Words info.json "masked"
    lists that no function holds are the module's data between code sections. entries: stand-in
    addresses other code entered the module at while playing (recomp_discovered.txt "entry
    module=" lines, tools/patch_sites.py module_entries): each should be a function start.
    prefix: the files' name prefix ('rso_' for a release's one fixed-place module, which
    tools/modules.py writes as out/<id>/rso_image.bin etc.)."""
    return _module_results([(folder, entries, prefix)])[0]


def _module_code(folder, prefix=''):
    """What _scan needs of a module."""
    with open(os.path.join(folder, prefix + 'info.json')) as f:
        info = json.load(f)
    with open(os.path.join(folder, prefix + 'image.bin'), 'rb') as f:
        img = f.read()
    return ([(info.get('name', os.path.basename(folder)), info['text'], img[:len(img) & ~3])],
            load_functions(os.path.join(folder, prefix + 'functions.json')), set(info.get('masked', [])))


def _module_results(modules):
    """analyse_module of each of [(folder, entries, prefix)]."""
    code = [_module_code(folder, prefix) for folder, _, prefix in modules]
    return [_module_result(r, funcs, entries) for r, (_, funcs, _), (_, entries, _) in zip(_scan_all(code), code, modules)]


def _module_result(r, funcs, entries=()):
    """A module's counts (_scan) with the places other code entered it at."""
    starts = {f[0] for f in funcs}
    r['starts'] = starts
    r['discovered'] = len(set(entries))
    r['discovered_missing'] = sorted(a for a in set(entries) if a not in starts)
    r['return_points'] = []
    return r


def fixed_modules(out_dir, discovered):
    """The modules that always load at one place (tools/modules.py: out/<id>/rso_* for a
    release's one module, .rel or .rso, and out/<id>/modules/<name>/ for one of several at the
    same place, Thousand-Year Door's areas), each as analyse_module gives it. discovered: the
    addresses the interpreter ran (read_discovered); one inside a module's code that isn't a
    function start of any module there is missing (several modules share the place, and the
    file doesn't say which one was loaded: it goes to the first)."""
    found = _fixed_folders(out_dir)
    return _fixed_results(dict(zip(found, _module_results([(folder, (), prefix) for folder, prefix in found.values()]))), discovered)


def _fixed_folders(out_dir):
    """{name: (folder, prefix)} of those modules."""
    found = {}
    if os.path.exists(os.path.join(out_dir, 'rso_info.json')):
        found['module'] = out_dir, 'rso_'
    many = os.path.join(out_dir, 'modules')
    if os.path.isdir(many):
        for n in sorted(os.listdir(many)):
            if os.path.exists(os.path.join(many, n, 'info.json')):
                found[n] = os.path.join(many, n), ''
    return found


def _fixed_results(mods, discovered):
    """Those modules' results with the discovered addresses inside them."""
    for a in sorted(discovered):
        here = [r for r in mods.values() if r['sections'][0]['addr'] <= a < r['sections'][0]['addr'] + 4 * r['sections'][0]['words']]
        if not here:
            continue
        for r in here:
            r['discovered'] += 1
        if not any(a in r['starts'] for r in here):
            here[0]['discovered_missing'].append(a)
    return mods


def analyse_release(dol, funcs, discovered, return_points, modules, out_dir, raw):
    """(analyse's result for main.dol, {name: analyse_module's} of modules {name: (folder, entries)},
    fixed_modules(out_dir, raw)), counted together: one run of the Blood program for all of them."""
    fixed = _fixed_folders(out_dir)
    folders = [(folder, entries, '') for folder, entries in modules.values()] + [(folder, (), prefix) for folder, prefix in fixed.values()]
    code = [_main_code(dol, funcs)] + [_module_code(folder, prefix) for folder, _, prefix in folders]
    main, *others = _scan_all(code)
    others = [_module_result(r, c[1], entries) for r, c, (_, entries, _) in zip(others, code[1:], folders)]
    return (_main_result(main, dol, funcs, discovered, return_points), dict(zip(modules, others)),
            _fixed_results(dict(zip(fixed, others[len(modules):])), raw))


def relmods_list(folder):
    """The modules tools/rel_modules.py recompiled (its index.json), [] when there are none."""
    path = os.path.join(folder, 'index.json')
    return json.load(open(path)) if os.path.exists(path) else []


def modules_report(mods, not_linked=(), title='Code modules (.rel, recompiled for any load address)'):
    """The modules' part of coverage.txt: mods {name: analyse_module result}; not_linked:
    module files tools/rel_modules.py couldn't link (they run in the interpreter)."""
    t = ['', title, '=' * 60]
    if not mods and not not_linked:
        return []
    tot = lambda k: sum(sum(s[k] for s in r['sections']) for r in mods.values())
    words = tot('words')
    inf = tot('in_functions')
    t.append(f'modules:        {len(mods)} recompiled, {len(not_linked)} not linked (interpreted)')
    t.append(f"functions:      {sum(r['functions'] for r in mods.values())}")
    t.append(f'code words:     {words}')
    t.append(f'  in functions: {inf} ({100.0 * inf / max(words, 1):.3f}%)')
    t.append(f"  unaccounted:  {tot('unaccounted')}")
    t.append(f"dynamic jumps:  {sum(len(r['dynamic_jumps']) for r in mods.values())}")
    t.append(f"pointer calls:  {sum(r['bctrl_calls'] for r in mods.values())}")
    t.append(f"GPU command port writes: {sum(r['pipe_stores'] for r in mods.values())}")
    t.append(f"entries from other code while playing: {sum(r['discovered'] for r in mods.values())}, "
             f"{sum(len(r['discovered_missing']) for r in mods.values())} not recompiled yet")
    for p in not_linked:
        t.append(f'  not linked: {p}')
    for name, r in sorted(mods.items()):
        un = len(r['unaccounted'])
        if un or r['discovered_missing']:
            t.append(f"  {name}: {un} unaccounted words, {len(r['discovered_missing'])} entries not recompiled")
            t += [f'    unaccounted {a:08x}' for a in r['unaccounted'][:20]]
            t += [f'    entry {a:08x}' for a in r['discovered_missing']]
    return t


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


def modules_ok(mods, not_linked=()):
    """strict_ok for every module, and every module linked."""
    return not not_linked and all(strict_ok(r) for r in mods.values())


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('dol')
    ap.add_argument('functions')
    ap.add_argument('--discovered')
    ap.add_argument('--out')
    ap.add_argument('--json')
    ap.add_argument('--relmods', help='out/<id>/relmods: count the recompiled code modules too')
    ap.add_argument('--strict', action='store_true')
    a = ap.parse_args()
    discovered = read_discovered(a.discovered)
    modules = {n: (os.path.join(a.relmods, n), ()) for n in relmods_list(a.relmods)} if a.relmods else {}
    r, mods, fixed = analyse_release(Dol(a.dol), load_functions(a.functions), discovered, (), modules,
                                     os.path.dirname(os.path.abspath(a.functions)), discovered)
    text = report(r)
    if a.relmods:
        text += '\n'.join(modules_report(mods)) + '\n'
        r['modules_ok'] = modules_ok(mods)
    if fixed:
        text += '\n'.join(modules_report(fixed, title='Code modules loaded at one place')) + '\n'
        r['modules_ok'] = r.get('modules_ok', True) and modules_ok(fixed)
    if a.out:
        open(a.out, 'w').write(text)
    else:
        sys.stdout.write(text)
    if a.json:
        json.dump({k: v for k, v in r.items() if k != 'starts'}, open(a.json, 'w'))
    if a.strict and not (strict_ok(r) and r.get('modules_ok', True)):
        print('coverage: not complete (see the report)', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
