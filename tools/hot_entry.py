"""One piece of a game's code compiled while it plays: the function that holds an address, entered
at that address, as a small library of its own (runtime/cpu/hot_code.cpp asks for it and loads it).

  python tools/hot_entry.py --game <recipe> --release <ID> --addr <hex> --out <piece.dll|.so>
                            [--work <the game's build folder>] [--llvm <folder>] [--target ...]
  python tools/hot_entry.py -h

The game reached an address its library has no way in at: a return point a longjmp-like jump
resumes (it has no continuation, tools/recomp.py cont_text), or a jump through a register or a
function pointer into the middle of a function. The interpreter runs it meanwhile, and the address
is noted for the next full build (recomp_discovered.txt) as before; this compiles just that place
now, in the background, so the next time the game gets there it runs recompiled:

  1. the release's analysis as the last build left it (out/<ID>/functions.json and the rest,
     tools/recomp.py Release), and the function that holds the address;
  2. that function's code generated as the build would (FuncGen), entered at the address (the
     same goto after its declarations as a continuation's, cont_text);
  3. its calls to other functions go through the program's lookup by address
     (ppc_call_indirect) instead of by name: the piece is linked on its own, the game's library
     isn't in it; its calls to the runtime's overrides are filled in by name when it loads
     (runtime/cpu/hot_dll_support.cpp, PPC_HOT_DLL);
  4. compiled and linked with the build's own flags (tools/build_game_dll.py).

Exits 0 with the piece written, else 1 with why on stderr (a function of a code module, an
address in no function, code that doesn't compile on its own): the interpreter goes on running it.
"""
import argparse
import os
import re
import subprocess
import sys
import time

TOOLS = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(TOOLS)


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
    """FuncGen's names for the functions code calls: every one becomes hot_call_<address>,
    which the piece defines as a call through the program's lookup by address."""

    def __missing__(self, key):
        if not isinstance(key, int):
            raise LookupError('a call into a code module')   # (module functions: not supported)
        return f'hot_call_{key:08X}'


def generate(release, addr):
    """The C++ of the piece: (text, override names it calls)."""
    sys.path.insert(0, TOOLS)
    import recomp
    from regions import by_id
    rel = recomp.Release(by_id(release))
    rel.names = CallNames()
    f = next((f for f in rel.funcs if f['start'] <= addr < f['end']), None)
    if f is None:
        raise LookupError(f'{addr:08X} is in no function of {release}')
    body = recomp.FuncGen(rel, f).gen()
    off = addr - f['start']
    comment = f'{release} {f["start"]:08X}, entered at {addr:08X} (tools/hot_entry.py)'
    if off == 0:
        text = recomp.Generator.func_text('hot_fn', comment, body.labels, body.entries)
    else:
        text = recomp.Generator.cont_text('hot_fn', comment, body.labels, body.entries, off)
    calls = sorted(set(re.findall(r'\bhot_call_([0-9A-F]{8})\b', text)))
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
    out += ['', text, f'}}   // namespace {recomp.NS}', '',
            f'extern "C" const PPCFunc g_ppcHotFunc = {recomp.NS}::hot_fn;',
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
    objs = []
    for s, extra in ((src, []), (os.path.join(cpu, 'hot_dll_support.cpp'), ['-fno-builtin'])):
        obj = out + '.' + os.path.basename(s) + '.o'
        r = subprocess.run([*clang_cmd, *flags, *extra, '-c', s, '-o', obj], executable=clang,
                           capture_output=True, text=True)
        if r.returncode:
            raise RuntimeError(f'{os.path.basename(s)} did not compile:\n{r.stderr[:3000]}')
        objs.append(obj)
    tmp = out + '.tmp'
    if target == 'windows':
        cmd, linker = b.tool(llvm, 'lld-link')
        cmd += ['/dll', '/noentry', '/nodefaultlib', '/noimplib', '/out:' + tmp, *objs]
    else:
        cmd, linker = b.tool(llvm, 'ld.lld')
        cmd += ['-shared', '-z', 'defs', '-z', 'now', *b.LINK[target], '-o', tmp, *objs]
    r = subprocess.run(cmd, executable=linker, capture_output=True, text=True)
    if r.returncode:
        raise RuntimeError(f'link failed:\n{(r.stdout + r.stderr)[:3000]}')
    for o in objs:
        os.remove(o)   # (its own intermediate files)
    os.replace(tmp, out)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--game', required=True, help='recipe name (the game\'s library is game_code/<game>)')
    ap.add_argument('--release', required=True, help='the release being played, e.g. GALE01')
    ap.add_argument('--addr', required=True, help='the address to enter at (hex)')
    ap.add_argument('--out', required=True, help='the piece to write (.dll / .so)')
    ap.add_argument('--work', help="the game's build folder (the hub: games/<Name>/build)")
    ap.add_argument('--llvm', help='folder with clang and lld')
    ap.add_argument('--target', choices=['windows', 'linux', 'android'],
                    default='windows' if os.name == 'nt' else 'android' if sys.platform == 'android' else 'linux')
    a = ap.parse_args()
    t0 = time.time()
    setup_env(a.game, a.work)
    addr = int(a.addr, 16)
    gen = os.path.join(os.environ.get('RECOMP_WORK') or REPO, 'generated', a.game)
    try:
        text, _ = generate(a.release, addr)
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
