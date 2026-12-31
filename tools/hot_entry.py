# SPDX-License-Identifier: GPL-3.0-or-later
"""One piece of a game's code compiled while it plays: the function that holds an address, entered
at that address, as a small library of its own (runtime/cpu/hot_code.cpp asks for it and loads it).

  python tools/hot_entry.py --game <recipe> --release <ID> --addr <hex> --out <piece.dll|.so|.dylib>
                            [--module <name>] [--work <the game's build folder>] [--llvm <folder>]
                            [--target ...]
  python tools/hot_entry.py -h

The game reached an address its library has no way in at: a return point a longjmp-like jump
resumes (it has no continuation, tools/recomp.py cont_text), or a jump through a register or a
function pointer into the middle of a function. The interpreter runs it meanwhile, and the address
is noted for the next full build (recomp_discovered.txt) as before; this compiles just that place
now, in the background, so the next time the game gets there it runs recompiled:

  1. the release's analysis as the last build left it (out/<ID>/functions.json and the rest,
     tools/recomp.py Release), and the function that holds the address. --release is the program
     that was in main.dol's place (runtime/cpu/hot_code.cpp Program): the release's own ID, or
     another program of its disc ("GQCE52~prologue", tools/regions.py Executable), whose own
     analysis and code are used (its addresses hold other functions than main.dol's);
  2. that function's code generated as the build would (FuncGen), entered at the address (the
     same goto after its declarations as a continuation's, cont_text);
  3. its calls to other functions go through the program's lookup by address
     (ppc_call_indirect) instead of by name: the piece is linked on its own, the game's library
     isn't in it; its calls to the runtime's overrides are filled in by name when it loads
     (runtime/cpu/hot_dll_support.cpp, PPC_HOT_DLL);
  4. compiled and linked with the build's own flags (tools/build_game_dll.py).

--module: the address is in one of the release's code modules (out/<ID>/modules/<name>, a module
that always loads at one place: --addr is its real address; out/<ID>/relmods/<name>, one
recompiled for any load address: --addr is its stand-in address, cpu.cpp Cpu_ModuleStandIn). Its
calls to the module's own functions go through the lookup too: a stand-in address plus the
module's g_ppcModDelta entry (where the game linked it), as the module's own code computes it.
--module rso: the release's one module recompiled at its link address (out/<ID>/rso_*: Black
Knight's HOME menu .rso, Zero Gravity's _MAIN.REL, Super Paper Mario's rel.bin; the runtime's
s_moduleFunctions): --addr is its real address; the build analyses it with the release itself, so the
piece is made from the release (calls to its functions go through the lookup like main.dol's).

--image/--image-base: code the game loaded its own way into RAM (not main.dol's, not a module the
build knows: Rogue Leader's and Rebel Strike's), as it was in memory (runtime/cpu/hot_code.cpp
HotCode_FindLoaded writes a window of RAM around the address): its functions are found from the
address in those bytes (tools/analyze.py) and the one entered there compiled. Every call out of it
goes through the lookup (main.dol's code, and the loaded code's other functions, which get pieces
of their own). The piece records its function's range and the hash of its bytes (g_ppcHotCode,
loaded_hash): the program uses it only while the code in memory is still those bytes.

Exits 0 with the piece written, else 1 with why on stderr (an address in no function, code that
doesn't compile on its own): the interpreter goes on running it.
"""
import argparse
import os
import re
import subprocess
import sys
import time

TOOLS = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(TOOLS)
# --module's name for the release's one module recompiled at its link address (runtime/cpu/cpu.cpp
# kRsoModule, what Cpu_ModuleAt reports for it)
RSO_MODULE = 'rso'


def setup_env(game, work):
    """The environment tools/build_game_code.py gives the build (the recipe modules read it
    when they are imported): the game, its build folder, and a hub's games folder."""
    os.environ['RECOMP_GAME'] = game
    if work:
        work = os.path.abspath(work)
        os.environ['RECOMP_WORK'] = work
        games = os.path.dirname(os.path.dirname(work))
        if os.path.basename(work) == 'build' and os.path.basename(games) == 'games':
            os.environ.setdefault('RECOMP_HUB_GAMES', games)


class CallNames(dict):
    """FuncGen's names for the functions code calls: every one becomes a call through the
    program's lookup by address. main.dol's (key: address) and a module's that always loads at
    one place (key: (module index, address), the real address) are hot_call_<address>; a module
    recompiled for any load address (its index in relmod: its g_ppcModDelta entry) is
    hot_rcall_<entry>_<stand-in address>: the stand-in plus where the game linked it."""

    def __init__(self, relmod):
        super().__init__()
        self.relmod = relmod   # module index -> its g_ppcModDelta entry (modules for any address)

    def __missing__(self, key):
        if isinstance(key, int):
            return f'hot_call_{key:08X}'
        idx, a = key
        if idx in self.relmod:
            return f'hot_rcall_{self.relmod[idx]}_{a:08X}'
        return f'hot_call_{a:08X}'


def loaded_hash(data):
    """The hash of a loaded-code piece's function bytes, as runtime/cpu/hot_code.cpp CodeHash
    computes it: FNV-1a style over the 32-bit words read little-endian."""
    import struct
    h = 0xCBF29CE484222325
    for (w,) in struct.iter_unpack('<I', data[:len(data) & ~3]):
        h = ((h ^ w) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


class ImageUnit:
    """Code the game loaded its own way, from a window of its memory (--image): seen together
    with main.dol like a module (tools/recomp.py ModuleUnit), its functions found from the address
    the game entered. Calls to them and to main.dol's go through the lookup (CallNames)."""

    def __init__(self, rel, base, img, seed):
        import copy
        from dol import Section
        from analyze import find_functions
        from rso import Image
        self.rel, self.idx, self.name = rel, None, 'loaded'
        text = Section('text', 7, 0, base, img)
        self.dol = copy.copy(rel.dol)
        # (first: its bytes win over anything of main.dol's at the same addresses)
        self.dol.sections = [text] + rel.dol.sections
        self.dol.text = [x for x in self.dol.sections if x.kind == 'text']
        _, funcs = find_functions(Image(text, []), [seed])
        self.funcs = [f.to_json() for f in funcs if base <= f.start < base + len(img)]
        self.starts = {f['start'] for f in self.funcs}
        self.probes, self.patches = {}, {}
        self.cname = 'loaded'
        self.img, self.base = img, base
        self.inside = set()   # the functions compiled into the piece itself (tail_closure)

    def is_func(self, a):
        return a in self.starts or self.rel.is_func(a)

    def fname(self, a):
        # one compiled into the piece: called directly; any other through the lookup
        return f'hot_img_{a:08X}' if a in self.inside else self.rel.names[a]

    def word(self, a):
        import struct
        return struct.unpack_from('>I', self.img, a - self.base)[0]

    def tail_closure(self, f):
        """The functions a piece entered at f needs inside it: f and every function of the loaded
        code it goes on into without a call (a branch to another function, or falling through
        into the next one), and theirs. Through the lookup such a jump would run the interpreter
        with the wrong return (it is no call: the code it reaches returns to f's caller), so they
        are compiled with f and reached directly, as in the game's library."""
        by_start = {g['start']: g for g in self.funcs}
        todo, seen = [f], {f['start']: f}
        while todo:
            g = todo.pop()
            targets = []
            for a in range(g['start'], g['end'], 4):
                w = self.word(a)
                op = w >> 26
                if op == 18 and not (w & 1):   # b / ba
                    d = w & 0x03FFFFFC
                    if d & 0x02000000:
                        d -= 0x04000000
                    targets.append(d if w & 2 else a + d)
                elif op == 16 and not (w & 1):   # bc
                    d = w & 0xFFFC
                    if d & 0x8000:
                        d -= 0x10000
                    targets.append(d if w & 2 else a + d)
            last = self.word(g['end'] - 4)
            if not (last in (0x4E800020, 0x4E800420, 0x4C000064) or (last >> 26 == 18 and not (last & 1))):
                targets.append(g['end'])   # (falls through)
            for t in targets:
                t &= 0xFFFFFFFF
                if not (g['start'] <= t < g['end']) and t in by_start and t not in seen:
                    seen[t] = by_start[t]
                    todo.append(by_start[t])
        return sorted(seen.values(), key=lambda g: g['start'])


def code_unit(rel, release, addr, module=None):
    """The unit a piece's function comes from (not loaded code): the release (main.dol's code, or
    its one module recompiled at its link address: --module rso), or one of its modules (rel.mods,
    by name). Raises LookupError when the module isn't there or the address isn't in its code."""
    if module == RSO_MODULE and rel.rso is not None and not any(m.name == module for m in rel.mods):
        # the release's one module recompiled at its link address (out/<ID>/rso_*): the build
        # analyses and generates it as part of the release itself (recomp.py Release: an extra
        # text section, its functions in rel.funcs), so the piece is made from the release, as
        # the build makes the module's functions; only the address must be in its code (not
        # main.dol's, which rel.funcs holds too)
        lo = rel.rso['text']
        if not lo <= addr < lo + rel.rso['size']:
            raise LookupError(f'{addr:08X} is not in {release}\'s module {RSO_MODULE} ({lo:08X}-{lo + rel.rso["size"]:08X})')
        return rel
    if module:
        unit = next((m for m in rel.mods if m.name == module), None)
        if unit is None:
            raise LookupError(f'{release} has no recompiled module {module}')
        return unit
    return rel


def generate(release, addr, module=None, image=None):
    """The C++ of the piece: (text, override names it calls). image: (base, bytes) of code the
    game loaded its own way."""
    sys.path.insert(0, TOOLS)
    import recomp
    from regions import by_id
    # (only the module the address is in: the others can be a hundred, each a few files)
    rel = recomp.Release(by_id(release), modules={module} if module and not image else ())
    rel.names = CallNames({m.idx: m.reloc_k for m in rel.mods if hasattr(m, 'reloc_k')})
    unit = ImageUnit(rel, image[0], image[1], addr) if image else code_unit(rel, release, addr, module)
    f = next((f for f in unit.funcs if f['start'] <= addr < f['end']), None)
    if f is None:
        raise LookupError(f'{addr:08X} is in no function of {release}{" " + module if module else ""}'
                          f'{" (loaded code)" if image else ""}')
    # a loaded-code piece: the functions it compiles (tail_closure), where they are and what
    # their bytes are (checked before each use)
    code = [0, 0, 0, 0]
    extra = ''
    if image:
        group = unit.tail_closure(f)
        unit.inside = {g['start'] for g in group}
        lo, hi = group[0]['start'], max(g['end'] for g in group)
        h = loaded_hash(unit.img[lo - unit.base:hi - unit.base])
        code = [lo, hi, h & 0xFFFFFFFF, h >> 32]
        decls = ''.join(f'PPC_GEN_FUNC(hot_img_{g["start"]:08X});\n' for g in group)
        texts = []
        for g in group:
            gb = recomp.FuncGen(unit, g).gen()
            texts.append(recomp.Generator.func_text(f'hot_img_{g["start"]:08X}', f'{release} loaded code {g["start"]:08X}',
                                                    gb.labels, gb.entries))
        extra = decls + '\n' + '\n'.join(texts)
    # the piece's own way in (FuncGen.find_lr_jumps: a value isn't followed back past it)
    unit.hot_entries = {addr}
    body = recomp.FuncGen(unit, f).gen()
    off = addr - f['start']
    comment = f'{release}{" " + module if module else ""} {f["start"]:08X}, entered at {addr:08X} (tools/hot_entry.py)'
    if off == 0:
        text = recomp.Generator.func_text('hot_fn', comment, body.labels, body.entries)
    else:
        text = recomp.Generator.cont_text('hot_fn', comment, body.labels, body.entries, off)
    text = extra + '\n' + text
    calls = sorted(set(re.findall(r'\bhot_call_([0-9A-F]{8})\b', text)))
    rcalls = sorted(set(re.findall(r'\bhot_rcall_(\d+)_([0-9A-F]{8})\b', text)))
    ovrs = sorted(set(re.findall(r'\bovr_(\w+)', text)))
    if 'PPC_STACK_SWITCH(' in text:   # (ppc_context.h's macro calls ovr_GameStackSwitch)
        ovrs = sorted(set(ovrs) | {'GameStackSwitch'})
    out = ['#include "ppc_recomp_base.h"', '']
    for n in ovrs:
        # (the slot PPC_HOST_OVERRIDE declares, defined here; RecompHot_Init fills it in)
        out.append(f'PPC_HOST_OVERRIDE(ovr_{n});')
        out.append(f'extern "C" PPCFunc g_ppcOvr_ovr_{n} = nullptr;')
    out += ['', f'namespace {recomp.NS} {{', '']
    for a in calls:
        out.append(f'static PPC_FORCEINLINE void hot_call_{a}(PPCContext& __restrict ctx, uint8_t* __restrict base) '
                   f'{{ ppc_call_indirect(ctx, base, 0x{a}u); }}')
    for k, a in rcalls:
        # (a module's own function: its stand-in address plus where the game linked it, as the
        # module's code computes its addresses, tools/recomp.py FuncGen.pc)
        out.append(f'static PPC_FORCEINLINE void hot_rcall_{k}_{a}(PPCContext& __restrict ctx, uint8_t* __restrict base) '
                   f'{{ ppc_call_indirect(ctx, base, 0x{a}u + g_ppcModDelta[{k}]); }}')
    out += ['', text, f'}}   // namespace {recomp.NS}', '',
            f'extern "C" const PPCFunc g_ppcHotFunc = {recomp.NS}::hot_fn;',
            'extern "C" const uint32_t g_ppcHotCode[4] = { ' + ', '.join(f'0x{x:08X}u' for x in code) + ' };',
            'extern "C" const PPCHostOverride g_ppcHostOverrides[] = {']
    out += [f'    {{ "ovr_{n}", &g_ppcOvr_ovr_{n} }},' for n in ovrs]
    out += ['    { nullptr, nullptr },', '};', '']
    return '\n'.join(out), ovrs


def build(src, out, gen, target, llvm_dir):
    """Compiles the piece and runtime/cpu/hot_dll_support.cpp and links them (tools/
    build_game_dll.py's flags and linker options)."""
    import build_game_dll as b
    runtime = os.path.join(REPO, 'runtime')
    cpu = os.path.join(runtime, 'cpu')
    llvm = '' if os.environ.get('RECOMP_LLVM_DRIVER') else b.find_llvm(llvm_dir)
    clang_cmd, clang = b.tool(llvm, 'clang++')
    if not os.path.exists(clang):
        clang_cmd, clang = b.tool(llvm, 'clang')
    flags = b.COMMON + b.TARGET[target] + ['-DPPC_HOT_DLL', '-I' + cpu, '-I' + runtime, '-I' + gen]
    if os.environ.get('RECOMP_CLANG_RESOURCE_DIR'):
        flags += ['-resource-dir', os.environ['RECOMP_CLANG_RESOURCE_DIR']]
    # (both at the same time: the game waits for the piece)
    jobs = []
    for s, extra in ((src, []), (os.path.join(cpu, 'hot_dll_support.cpp'), ['-fno-builtin'])):
        obj = out + '.' + os.path.basename(s) + '.o'
        jobs.append((s, obj, subprocess.Popen([*clang_cmd, *flags, *extra, '-c', s, '-o', obj], executable=clang,
                                              stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)))
    said = [(s, run.communicate()[0], run.returncode) for s, _, run in jobs]
    for s, text, code in said:
        if code:
            raise RuntimeError(f'{os.path.basename(s)} did not compile:\n{text[:3000]}')
    objs = [obj for _, obj, _ in jobs]
    tmp = out + '.tmp'
    cmd, linker = b.link_command(llvm, target, tmp, [os.path.abspath(o) for o in objs])
    r = b.run_linker(cmd, linker, tmp)
    if r.returncode:
        raise RuntimeError(f'link failed:\n{(r.stdout + r.stderr)[:3000]}')
    for o in objs:
        os.remove(o)   # (its own intermediate files)
    os.replace(tmp, out)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--game', required=True, help='recipe name (the game\'s library is game_code/<game>)')
    ap.add_argument('--release', required=True,
                    help='the program in main.dol\'s place: the release being played, e.g. GALE01, or another '
                         'program of its disc, e.g. GQCE52~prologue')
    ap.add_argument('--addr', required=True, help='the address to enter at (hex)')
    ap.add_argument('--out', required=True, help='the piece to write (.dll / .so / .dylib)')
    ap.add_argument('--module', help="the code module the address is in (its folder name in out/<ID>/modules or relmods)")
    ap.add_argument('--work', help="the game's build folder (the hub: games/<Name>/build)")
    ap.add_argument('--llvm', help='folder with clang and lld')
    ap.add_argument('--image', help='code the game loaded its own way: a window of its memory (binary)')
    ap.add_argument('--image-base', help='the guest address the --image bytes start at (hex)')
    import build_game_dll
    ap.add_argument('--target', choices=sorted(build_game_dll.TARGET), default=build_game_dll.host_target())
    a = ap.parse_args()
    t0 = time.time()
    setup_env(a.game, a.work)
    addr = int(a.addr, 16)
    gen = os.path.join(os.environ.get('RECOMP_WORK') or REPO, 'generated', a.game)
    try:
        image = None
        if a.image:
            with open(a.image, 'rb') as fp:
                image = (int(a.image_base, 16), fp.read())
        text, _ = generate(a.release, addr, a.module, image)
        os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
        src = a.out + '.cpp'
        with open(src, 'w', newline='\n') as f:
            f.write(text)
        build(src, a.out, gen, a.target, a.llvm)
    except (LookupError, RuntimeError) as e:
        sys.exit(f'hot_entry: {a.release} {addr:08X}: {e}')
    print(f'hot_entry: {a.release} {addr:08X} -> {a.out} in {time.time() - t0:.1f} s', flush=True)


if __name__ == '__main__':
    main()
