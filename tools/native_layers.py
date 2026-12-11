"""Which of a game's console layers could be native: its SDK libraries vs the hardware it touches.

  python tools/native_layers.py <main.dol> <functions.json> <sdk_libs.txt> [--report <native_report.txt>]
                                [--out <native_layers.txt>]
  python tools/native_layers.py -h

Part of the fully native mode (docs/fully-native.md): a game gets closer to a PC port as each
Nintendo SDK library it uses (GX graphics, VI video, AX/DSP sound, DVD disc, PAD controllers,
CARD memory card, OS) is replaced by native code, so its part of the console's hardware is no
longer used. A layer can only be replaced for a game whose hardware access all goes through
that library. This finds, without running the game:

  sdk functions  the library's functions the build named (tools/sdk_libs.py, sdk_libs.txt), and
                 the unnamed ones lying between two of the same library's (the linker keeps a
                 library's code together: small static helpers the pack can't key)
  bypasses       functions that are NOT named SDK library functions but still read or write that
                 layer's hardware registers: a load or store through an address made with lis
                 (0xCC00 / 0xCD00, plus addi), or loaded from a global the SDK keeps one in
                 (GX's __cpReg / __peReg, found where a hardware address is stored to a global): unnamed library code (a library build the
                 reference pack lacks) or the game's own hardware code. Either keeps the layer
                 emulated until it is named or handled.
  inline pipe    stores to the GPU command port (0xCC008000) in functions that aren't GX's own:
                 GX's vertex macros, compiled into the game's code. A native GX layer turns each
                 into a direct call (they don't block it; they are its work list).

and, with --report (runtime/native_report.h: written while playing, native_report.txt in the
installed game's data), how often the game really reached each layer's hardware per second.

Verdict per layer: "ready" when the library is named and nothing bypasses it (it can be made
native for this game), "blocked" otherwise, with the reasons. tools/build_generated.py writes
out/<ID>/native_layers.txt for every release.
"""
import argparse
import json
import os
import struct
import sys

if __name__ == '__main__' and ('-h' in sys.argv or '--help' in sys.argv):
    print(__doc__)
    sys.exit(0)
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from dol import Dol   # noqa: E402

# The layers: the SDK libraries (name prefixes in sdk_libs.txt) and the hardware blocks
# (runtime/hw/mmio.cpp Block names, as in native_report.txt) each one is the only user of.
LAYERS = [
    ('graphics', ('GX', '__GX'), ('CP', 'PE', 'GXFIFO', 'EFB')),
    ('video', ('VI', '__VI'), ('VI',)),
    ('sound', ('AX', '__AX', 'DSP', '__DSP', 'AR', '__AR', 'ARQ', 'AI', '__AI'), ('DSP', 'AI')),
    ('disc', ('DVD', '__DVD', 'DI'), ('DI', 'HLW_DI')),
    ('controllers', ('PAD', '__PAD', 'SI', '__SI', 'WPAD', '__WPAD', 'KPAD'), ('SI',)),
    ('memory card', ('CARD', '__CARD', 'EXI', '__EXI'), ('EXI',)),
    ('os', ('OS', '__OS'), ('PI', 'MI')),
]


def block_of(addr):
    """runtime/hw/mmio.cpp's Block of a hardware address (None: not hardware)."""
    if 0xC8000000 <= addr < 0xCC000000:
        return 'EFB'
    if (addr >> 24) == 0xCD:
        o = addr & 0xFFFFFF
        if 0x6000 <= o < 0x7000:
            return ('HLW_DI', 'SI', 'EXI', 'AI')[(o >> 10) & 3]
        if 0x8000 <= o < 0x9000:
            return 'GXFIFO'
        return 'HLW'
    if (addr >> 24) == 0xCC:
        o = addr & 0xFFFFFF
        if 0x8000 <= o < 0x9000:
            return 'GXFIFO'
        if (o >> 12) == 6:
            return ('DI', 'SI', 'EXI', 'AI')[(o >> 10) & 3]
        return {0: 'CP', 1: 'PE', 2: 'VI', 3: 'PI', 4: 'MI', 5: 'DSP'}.get(o >> 12)
    return None


STORES = (36, 37, 38, 39, 44, 45, 47, 52, 53, 54, 55)
NOT_RD = STORES + (16, 18, 19, 10, 11)   # (opcodes whose rD field isn't a register written)


def _words(dol):
    words = {}
    for s in dol.text:
        if s.embedded or s.container:
            continue
        for i in range(s.size // 4):
            words[s.addr + i * 4] = struct.unpack_from('>I', s.data, i * 4)[0]
    return words


def _walk(words, f, ptrs, on_access, on_store_hw):
    """One function, in order: the registers known to hold a hardware address (from lis/addi/
    ori, or loaded from a global in ptrs), each D-form access through one (on_access(block)),
    and each store of one to a global (on_store_hw(key, value)). A global is keyed ('r13', d) /
    ('r2', d) for the small-data areas, or by its address when its base came from a lis."""
    val = {}    # register -> hardware address it holds
    addr = {}   # register -> any other constant address it holds (lis of a non-hardware half)
    for a in range(f['start'], f['end'], 4):
        w = words.get(a)
        if w is None:
            continue
        op, rd, ra = w >> 26, (w >> 21) & 31, (w >> 16) & 31
        simm = ((w & 0xFFFF) ^ 0x8000) - 0x8000
        if (op == 18 and (w & 1)) or w in (0x4E800421, 0x4E800021):   # bl / bctrl / blrl
            for r in [0] + list(range(3, 13)):
                val.pop(r, None)
                addr.pop(r, None)   # (a call: the volatile registers hold something else after it)
            continue
        if op == 15 and ra == 0:   # lis rD,imm
            hi = (w & 0xFFFF) << 16
            val.pop(rd, None)
            addr.pop(rd, None)
            (val if 0xC8000000 <= hi < 0xCE000000 else addr)[rd] = hi
            continue
        if op == 14 and ra in val:   # addi rD,rA,imm on a hardware address
            v = (val[ra] + simm) & 0xFFFFFFFF
            val.pop(rd, None)
            addr.pop(rd, None)
            val[rd] = v
            continue
        key = None
        if 32 <= op <= 55:
            key = ('r13', simm) if ra == 13 else ('r2', simm) if ra == 2 else \
                (addr[ra] + simm) & 0xFFFFFFFF if ra in addr else None
        if 32 <= op <= 55 and ra in val:   # a load or store at a hardware address
            b = block_of((val[ra] + simm) & 0xFFFFFFFF)
            if b:
                on_access(b)
        elif op in (36, 37) and rd in val and key is not None:   # stw of a hardware address to a global
            on_store_hw(key, val[rd])
        elif op == 32 and key is not None and key in ptrs:   # lwz of a global holding one
            addr.pop(rd, None)
            val[rd] = ptrs[key]
            continue
        if op not in NOT_RD:
            val.pop(rd, None)   # (the register written with something else)
            addr.pop(rd, None)


def scan(dol, funcs):
    """{block: set of function starts} of the functions that access each hardware block. Two
    passes: the globals the SDK keeps hardware addresses in (GX's __cpReg / __peReg, set once in
    GXInit, then loaded wherever a register is read), then every access through a lis-made
    address or one loaded from such a global."""
    words = _words(dol)
    ptrs = {}
    for f in funcs:
        _walk(words, f, {}, lambda b: None, lambda k, v: ptrs.__setitem__(k, v))
    out = {}
    for f in funcs:
        _walk(words, f, ptrs, lambda b, s=f['start']: out.setdefault(b, set()).add(s), lambda k, v: None)
    return out


def read_names(path):
    """{address: name} from sdk_libs.txt ("ADDRESS NAME" lines)."""
    out = {}
    if path and os.path.exists(path):
        for line in open(path):
            p = line.split()
            if len(p) >= 2:
                out[int(p[0], 16)] = p[1]
    return out


def read_report(path):
    """native_report.txt: ({block: accesses per second}, {other key: value line})."""
    hw, other = {}, {}
    if path and os.path.exists(path):
        for line in open(path, errors='replace'):
            p = line.split()
            if not p or p[0].startswith('#'):
                continue
            if p[0] == 'hw' and len(p) >= 5:
                hw[p[1]] = float(p[4])
            else:
                other[p[0]] = ' '.join(p[1:])
    return hw, other


def library_of(name):
    """The LAYERS entry a library function's name belongs to (None: not one of them)."""
    for i, (_, prefixes, _) in enumerate(LAYERS):
        if name.startswith(prefixes):
            return i
    return None


def between_named(funcs, names):
    """{function start: layer index} of the unnamed functions that sit between two named
    functions of the same library. The linker keeps each SDK library's code together (its
    object files in order), so a small static helper the reference pack can't name (its code
    too common to key: GXClearGPMetric, VI's getCurrentFieldEvenOdd) lies inside its library's
    run of named functions."""
    starts = sorted(f['start'] for f in funcs)
    out, prev = {}, None
    pending = []
    for a in starts:
        if a in names:
            lib = library_of(names[a])
            if prev is not None and lib is not None and lib == prev:
                for p in pending:
                    out[p] = lib
            prev, pending = lib, []
        else:
            pending.append(a)
    return out


def analyse(dol_path, funcs_path, names, report=None):
    """The layers: [{'name', 'named', 'bypass': [addr], 'inline_pipe': n, 'runtime': {block: per s},
    'ready'}] and the report's other lines."""
    dol = Dol(dol_path)
    funcs = json.load(open(funcs_path))
    access = scan(dol, funcs)
    hw, other = read_report(report)
    inside = between_named(funcs, names)
    layers = []
    for li, (name, prefixes, blocks) in enumerate(LAYERS):
        named = sorted(a for a, n in names.items() if n.startswith(prefixes))
        named_set = set(named) | {a for a, l in inside.items() if l == li}
        all_named = set(names) | set(inside)
        bypass, inline = set(), 0
        for b in blocks:
            for f in access.get(b, ()):
                if f in named_set or (f in all_named and b != 'GXFIFO'):
                    continue   # (the library's own code, or another SDK library's: replaced with the SDK)
                if b == 'GXFIFO' and f not in all_named:
                    inline += 1   # (GX's vertex macros in the game's code: the native layer's work list)
                    continue
                bypass.add(f)
        layers.append({'name': name, 'named': len(named), 'bypass': sorted(bypass), 'inline_pipe': inline,
                       'runtime': {b: hw[b] for b in blocks if b in hw}, 'ready': bool(named) and not bypass})
    return layers, other


# Libraries only the Wii has: a GameCube game's function named after one of them is a lookalike
WII_ONLY = ('WPAD', '__WPAD', 'KPAD', 'WUD', '__WUD', 'WENC', 'NAND', '__NAND', 'SC', '__SC',
            'IPC', '__IPC', 'IOS', 'ES_', '__ES')
# The fewest instructions a function needs to be named here by its code alone. A name in
# native_names.json reaches the runtime's overrides, which replace the game's function; a
# short function's masked code (tools/sdk_find.py code_hash) is shared by many unrelated
# ones. Star Fox Adventures' 800431a4, 7 instructions (interrupts off, read a small-data
# word, interrupts back on), matched Brawl's WPADIsMotorEnabled; the runtime's override made
# it return 0 and the game stopped drawing after its first 39 frames.
MIN_WORDS = 16


def func_blocks(dol_path, funcs_path):
    """{function start: set of hardware blocks its code reads or writes} (scan, inverted)."""
    out = {}
    for b, fs in scan(Dol(dol_path), json.load(open(funcs_path))).items():
        for f in fs:
            out.setdefault(f, set()).add(b)
    return out


def _layer_blocks(name):
    """The hardware blocks of the layer whose library a function name belongs to."""
    for _, pre, blocks in LAYERS:
        if name.startswith(pre):
            return set(blocks)
    return set()


def ready_names(names, ready, sizes=None, console='gc', touches=None):
    """{name: address} of the named library functions of the ready layers (names given once: a
    name the game has twice is left out, as the runtime overrides one address per name).
    sizes: {address: instructions}; a function shorter than MIN_WORDS is left out, unless its
    code reads or writes its own layer's hardware (touches: func_blocks): that code is its
    library's own (the DSP library's mail functions, 4-6 instructions each, on the DSP's
    mailbox registers), not a lookalike. A GameCube game (console 'gc') gets no name of a
    Wii-only library."""
    prefixes = tuple(p for name, pre, _ in LAYERS if name in ready for p in pre)
    seen, out = set(), {}
    for a, n in sorted(names.items()):
        if not n.startswith(prefixes):
            continue
        if console == 'gc' and n.startswith(WII_ONLY):
            continue
        if sizes is not None and sizes.get(a, 0) < MIN_WORDS and \
                not (touches and touches.get(a, set()) & _layer_blocks(n)):
            continue
        if n in seen:
            out.pop(n, None)
            continue
        seen.add(n)
        out[n] = a
    return out


def report_text(layers, other):
    t = ['Native layers: what each SDK library would need to be made native for this game',
         '(tools/native_layers.py; docs/fully-native.md)', '=' * 60]
    for l in layers:
        rt = ', '.join(f'{b} {v:.0f}/s' for b, v in l['runtime'].items()) or 'no data from playing'
        t.append(f"{l['name']:12} {'ready' if l['ready'] else 'blocked':8} {l['named']:4} library functions named, "
                 f"{len(l['bypass'])} other functions touch its hardware"
                 + (f", {l['inline_pipe']} functions with inline GX command writes" if l['inline_pipe'] else '')
                 + f"; while playing: {rt}")
        if not l['named']:
            t.append('    blocked: none of its library functions named (tools/sdk_libs.py reference pack)')
        for a in l['bypass'][:30]:
            t.append(f'    hardware access outside the library: {a:08x}')
    for k in ('interpreted', 'dsp', 'graphics', 'seconds'):
        if k in other:
            t.append(f'{k}: {other[k]}')
    return '\n'.join(t) + '\n'


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('dol')
    ap.add_argument('functions')
    ap.add_argument('sdk_libs')
    ap.add_argument('--report', help='native_report.txt written while playing')
    ap.add_argument('--out')
    a = ap.parse_args()
    layers, other = analyse(a.dol, a.functions, read_names(a.sdk_libs), a.report)
    text = report_text(layers, other)
    if a.out:
        open(a.out, 'w').write(text)
    else:
        sys.stdout.write(text)
    return 0


if __name__ == '__main__':
    sys.exit(main())
