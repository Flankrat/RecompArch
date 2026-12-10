"""Static recompiler for the GameCube/Wii audio DSP's code (its ROM and the games' microcode).

  python tools/dsp_recomp.py <code.bin> --base <hex address> --name <C++ name> --out <file.cpp>
  python tools/dsp_recomp.py <code.bin> --base 0 --name <C++ name> --freestanding --out <file.cpp>
  python tools/dsp_recomp.py --rom --out runtime/audio/dsp_lle/aot/dsp_rom_aot.cpp
  python tools/dsp_recomp.py -h

Part of the experimental fully native mode (docs/fully-native.md): the DSP's programs become PC
code ahead of time, as the game's PowerPC code does (tools/recomp.py), instead of running in the
DSP interpreter (runtime/audio/dsp_lle, Dolphin's) or being imitated by high-level versions of
some microcodes (runtime/hw/dsp.cpp AX / Zelda).

Input: the program's 16-bit instruction words, big-endian as the DSP sees them (<code.bin>),
and the DSP address of its first word (--base: 0x0000 for code in instruction RAM, 0x8000 for
the ROM). --rom takes the free ROM the program ships (runtime/audio/dsp_lle/dsp_roms.inc,
Dolphin's) instead.

Output: C++ with one function per program,

    bool <name>_Exec(DSP::Interpreter::Interpreter& I, DSP::SDSP& s)

that runs the instruction at s.pc, as Interpreter::Step's fetch-and-execute does
(DSPInterpreter.cpp ExecuteInstruction), and returns false for an address the program doesn't
cover (the interpreter runs it then). Stage 1 of the recompiler: each instruction is decoded
here, at build time, into direct calls of the interpreter's own handlers with the instruction
word as a constant, so the run-time decoding (two table lookups and a call through a member
pointer per instruction) is gone and the result is the interpreter's, bit for bit. Stage 2:
the handlers and their helpers are inline definitions (Interpreter/DSPIntInline.h, Dolphin's
code marked inline), so the compiler inlines each one into its case with the instruction word
known: register numbers, conditions and immediates fold away and each case becomes that
instruction's own code (see docs/fully-native.md).

--freestanding: for a game's library, which is built without the C++ library and can't call the
program's DSP code: the same handlers are built into it against runtime/audio/dsp_lle/aot/dll_shim
(an SDSP and DSPCore that work on the program's DSP state through an Aot::View the program hands
over, aot/dsp_aot_view.h), and the function is <name>_Exec(View*), listed by <name>_Program
(an Aot::FreeProgram) for the program to register.

The instruction tables are read from the interpreter's sources (DSPTables.cpp for each
instruction's size and whether it has an extension op, Interpreter/DSPIntTables.cpp for its
handler), first match in table order, as Dolphin builds its lookup tables, so the decoding is
the interpreter's own.
"""
import argparse
import os
import re
import struct
import sys
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LLE = os.path.join(ROOT, 'runtime', 'audio', 'dsp_lle')


def read_table(path, start_marker, row_re):
    """Rows of the table that follows start_marker in a source file, as regex matches."""
    text = open(path, encoding='utf-8').read()
    at = text.index(start_marker)
    end = text.index('}};', at)
    return [m for m in re.finditer(row_re, text[at:end])]


def load_tables():
    """(ops, ext_ops, templates): ops/ext_ops: [(opcode, mask, handler name)], templates:
    [(name, opcode, mask, size, extended)], each in table order."""
    ints = os.path.join(LLE, 'Core', 'DSP', 'Interpreter', 'DSPIntTables.cpp')
    row = r'\{\s*(0x[0-9a-fA-F]+),\s*(0x[0-9a-fA-F]+),\s*&Interpreter::(\w+)\s*\}'
    ops = [(int(m[1], 16), int(m[2], 16), m[3]) for m in
           read_table(ints, 'std::array<InterpreterOpInfo, 125> s_opcodes', row)]
    ext = [(int(m[1], 16), int(m[2], 16), m[3]) for m in
           read_table(ints, 's_opcodes_ext', row)]
    tbl = os.path.join(LLE, 'Core', 'DSP', 'DSPTables.cpp')
    trow = (r'\{\s*"(\w+)",\s*(0x[0-9a-fA-F]+),\s*(0x[0-9a-fA-F]+),\s*(\d+),\s*\d+,\s*\{.*?\},\s*'
            r'(true|false),')
    tmpl = [(m[1], int(m[2], 16), int(m[3], 16), int(m[4]), m[5] == 'true') for m in
            read_table(tbl, 'std::array<DSPOPCTemplate, 230> s_opcodes', trow)]
    if len(ops) != 125 or len(ext) != 25 or len(tmpl) != 230:
        sys.exit(f'dsp_recomp: the interpreter tables changed ({len(ops)} ops, {len(ext)} ext ops, '
                 f'{len(tmpl)} templates): update the parser')
    return ops, ext, tmpl


def first(table, inst):
    """The first row whose mask/opcode matches inst (Dolphin's FindByOpcode), or None."""
    for r in table:
        if inst & r[1 if len(r) == 3 else 2] == r[0 if len(r) == 3 else 1]:
            return r
    return None


def decode(inst, ops, ext, tmpl):
    """(handler, ext handler or None, size in words) of one instruction word, as the
    interpreter decodes it (GetOp / GetExtOp default to nop; GetOpTemplate to CW, size 1)."""
    op = first(ops, inst)
    t = first(tmpl, inst)
    size = t[3] if t else 1
    extended = t[4] if t else False
    if not extended:
        return (op[2] if op else 'nop'), None, size
    # (the 7-bit extension of 0x3xxx instructions, else 8 bits: Interpreter GetExtOp)
    e = inst & 0x7F if (inst >> 12) == 0x3 else inst & 0xFF
    x = first(ext, e)
    return (op[2] if op else 'nop'), (x[2] if x else 'nop'), size


def find_microcode(dol, limit=8):
    """DSP microcode stored in a main.dol (a tools/dol.py Dol), found without running the game:
    [(address, words)]. A microcode starts with the DSP's eight exception vectors, two words each
    (its first 16 words): each a jump (029F <address in instruction RAM>), an RTI (02FF 0000), a
    HALT (0021 0000) or nothing (0000 0000), with at least two jumps (Nintendo's AX microcode
    leaves the reset vector empty; JAudio's jumps from it). Uploads are 32-byte aligned, so only
    such places are looked at. Its length isn't written anywhere, so each comes with the words up
    to the end of its section, at most a full instruction RAM (4096 words): the program uses the
    part the game uploads (aot/dsp_aot.cpp IramLoaded matches a prefix). Found Dec 10 2026 at the
    addresses the games boot their microcode from: Melee 80403240, Sunshine 803E47A0, TTYD
    803BEF20, Brawl 80479140, and in Super Paper Mario and Animal Crossing."""
    out = []
    for sec in dol.data + dol.text:
        n = sec.size // 2
        words = [struct.unpack_from('>H', sec.data, i * 2)[0] for i in range(n)]
        for i in range(0, n - 16, 16):
            slots = [(words[i + 2 * k], words[i + 2 * k + 1]) for k in range(8)]
            if slots[0][0] not in (0x029F, 0x0000):
                continue
            if not all((a == 0x029F and b < 0x1000) or (a in (0x02FF, 0x0021, 0x0000) and b == 0) for a, b in slots):
                continue
            if sum(1 for a, _ in slots if a == 0x029F) < 2:
                continue
            out.append((sec.addr + i * 2, words[i:i + 0x1000]))
            if len(out) >= limit:
                return out
    return out


def rom_words():
    """The free ROM's 4096 words (dsp_roms.inc kDspIrom, big-endian bytes)."""
    text = open(os.path.join(LLE, 'dsp_roms.inc'), encoding='utf-8').read()
    at = text.index('kDspIrom')
    body = text[text.index('{', at) + 1:text.index('};', at)]
    data = bytes(int(x, 0) for x in body.replace('\n', ' ').split(',') if x.strip())
    return [struct.unpack_from('>H', data, i * 2)[0] for i in range(len(data) // 2)]


def generate(words, base, name, freestanding=False):
    """The C++ for one program (see the module text). freestanding: for a game's library (built
    without the C++ library): the handlers come from aot/dll_shim and work on the program's DSP
    state through an Aot::View; the function is <name>_Exec(View*) and <name>_Program describes it."""
    ops, ext, tmpl = load_tables()
    raw = b''.join(struct.pack('>H', w) for w in words)
    crc = zlib.crc32(raw) & 0xFFFFFFFF
    out = [f'// Generated by tools/dsp_recomp.py from {len(words)} DSP words at {base:04x} (CRC-32 {crc:08x}).',
           '// Do not edit: run the tool again. The handlers are the DSP interpreter\'s own',
           '// (runtime/audio/dsp_lle, Dolphin\'s, GPL-2.0-or-later).',
           ]
    if freestanding:
        out += ['// (a game\'s library: the handlers built against aot/dll_shim, on the program\'s DSP state)',
                '#include "dsp_dll_interp.h"',
                '',
                'namespace DSP::Aot',
                '{',
                f'static bool {name}_Exec(View* v)',
                '{',
                '  SDSP s(*v);',
                '  DSPCore core(s);',
                '  Interpreter::Interpreter I(core);']
    else:
        out += ['#include "Core/DSP/DSPCore.h"',
                '#include "Core/DSP/Interpreter/DSPInterpreter.h"',
                '#include "Core/DSP/Interpreter/DSPIntInline.h"   // (the handlers, inlined into each case)',
                '',
                'namespace DSP::Aot',
                '{',
                f'extern const u32 {name}_Crc = 0x{crc:08x}u;      // of the words it was made from',
                f'extern const u16 {name}_Base = 0x{base:04x};',
                f'extern const u16 {name}_Size = {len(words)};',
                '',
                f'bool {name}_Exec(Interpreter::Interpreter& I, SDSP& s)',
                '{']
    out += ['  switch (s.pc)',
            '  {']
    a = 0
    while a < len(words):
        inst = words[a]
        op, x, size = decode(inst, ops, ext, tmpl)
        pc = base + a
        # (fetch: pc moves past the first word; a two-word instruction's handler reads the
        # second itself, as in the interpreter)
        body = [f's.pc = 0x{(pc + 1) & 0xFFFF:04x};']
        if x:
            body.append(f'I.{x}(0x{inst:04x});')
        body.append(f'I.{op}(0x{inst:04x});')
        if x:
            body.append('I.ApplyWriteBackLog();')
        out.append(f'  case 0x{pc:04x}: {" ".join(body)} return true;')
        # the second word of a two-word instruction can be jumped to as well (it is decoded
        # as an instruction of its own then, as the interpreter would)
        for k in range(1, size):
            if a + k < len(words):
                i2 = words[a + k]
                op2, x2, _ = decode(i2, ops, ext, tmpl)
                b2 = [f's.pc = 0x{(pc + k + 1) & 0xFFFF:04x};']
                if x2:
                    b2.append(f'I.{x2}(0x{i2:04x});')
                b2.append(f'I.{op2}(0x{i2:04x});')
                if x2:
                    b2.append('I.ApplyWriteBackLog();')
                out.append(f'  case 0x{pc + k:04x}: {" ".join(b2)} return true;')
        a += size
    out += ['  default: return false;', '  }', '}']
    if freestanding:
        # (the words it was made from: the program matches the part a game uploads against them)
        out.append(f'static const u16 {name}_Words[{len(words)}] = {{')
        for k in range(0, len(words), 16):
            out.append('  ' + ', '.join(f'0x{w:04x}' for w in words[k:k + 16]) + ',')
        out.append('};')
        out += [f'extern const FreeProgram {name}_Program = {{"{name}", 0x{base:04x}, {len(words)}, 0x{crc:08x}u, '
                f'&{name}_Exec, {name}_Words}};']
    out += ['}  // namespace DSP::Aot', '']
    return '\n'.join(out), crc


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('code', nargs='?')
    ap.add_argument('--base', default='0')
    ap.add_argument('--name')
    ap.add_argument('--rom', action='store_true', help="the program's free DSP ROM (dsp_roms.inc)")
    ap.add_argument('--freestanding', action='store_true',
                    help="for a game's library: built against runtime/audio/dsp_lle/aot/dll_shim (put it "
                         "first on the include path, then runtime/audio/dsp_lle)")
    ap.add_argument('--out', required=True)
    a = ap.parse_args()
    if a.rom:
        words, base, name = rom_words(), 0x8000, a.name or 'Rom'
    else:
        if not a.code or not a.name:
            ap.error('give <code.bin> and --name, or --rom')
        data = open(a.code, 'rb').read()
        words = [struct.unpack_from('>H', data, i * 2)[0] for i in range(len(data) // 2)]
        base, name = int(a.base, 16), a.name
    text, crc = generate(words, base, name, a.freestanding)
    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    open(a.out, 'w', encoding='utf-8', newline='\n').write(text)
    print(f'dsp_recomp: {name}: {len(words)} words at {base:04x}, CRC-32 {crc:08x} -> {a.out}')


if __name__ == '__main__':
    sys.exit(main())
