# SPDX-License-Identifier: GPL-2.0-or-later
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


def insn_body(word, pc, ops, ext, tmpl, inline=False, skip_nop_ext=False):
    """(C++ statements running the instruction word at pc, as the interpreter's fetch and execute,
    its size): the pc moves past the first word, the handlers run (a two-word instruction's
    handler reads its second word itself). inline: each handler call is inlined (AOT_INL), so the
    compiler sees the instruction word as a constant and folds its decoding away: the register
    numbers, immediates and condition codes are filled in, as a JIT would (stage 3's runs).
    skip_nop_ext: an extended instruction whose extension is the empty one (nop_ext, Dolphin's
    empty handler) gets neither the extension's call nor ApplyWriteBackLog: the extension
    writes nothing, so the write-back log is empty (each instruction with an extension applies
    and clears its own), and applying an empty log does nothing but walk it."""
    op, x, size = decode(word, ops, ext, tmpl)
    if skip_nop_ext and x == 'nop_ext':
        x = None
    inl = 'AOT_INL ' if inline else ''
    body = [f's.pc = 0x{(pc + 1) & 0xFFFF:04x};']
    if x:
        body.append(f'{inl}I.{x}(0x{word:04x});')
    body.append(f'{inl}I.{op}(0x{word:04x});')
    if x:
        body.append('I.ApplyWriteBackLog();')
    return ' '.join(body), size


# (DSPAnalyzer: the instructions after which Dolphin's JIT looks for exceptions, the loads and stores
# and every extended instruction: the only DSP instructions that can raise one, by reading or
# writing the accelerator's registers. The other source, the CPU's external interrupt, is set
# between runs: dsp_lle.cpp's RunCycles loop)
EXC_OPCODES = (0x00c0, 0x00e0, 0x1600, 0x1800, 0x1880, 0x1900, 0x1980, 0x1a00, 0x1a80,
               0x1b00, 0x1b80, 0x2000, 0x2800, 0x2c00)


def may_raise(inst, tmpl):
    """Whether the instruction can raise a DSP exception (DSPAnalyzer's CODE_CHECK_EXC rule)."""
    t = first(tmpl, inst)
    return bool(t) and (t[1] in EXC_OPCODES or t[4])


def loop_ends(words, base):
    """Every address the DSP analyzer can mark as a loop's end (CODE_LOOP_END, Analyzer::
    FindInstructionStarts) from these words: the address in a BLOOP/BLOOPI's second word, and
    the word after a LOOP/LOOPI. From every word, not only where instructions start, so the set
    holds whatever the analyzer's own walk through them finds."""
    ends = set()
    for x, w in enumerate(words):
        if (w & 0xffe0) == 0x0060 or (w & 0xff00) == 0x1100:
            if x + 1 < len(words):
                ends.add(words[x + 1])
        elif (w & 0xffe0) == 0x0040 or (w & 0xff00) == 0x1000:
            ends.add((base + x + 1) & 0xFFFF)
    return ends


def chunk_bounds(words, base, target, ops, ext, tmpl):
    """Where a program's run function is cut into pieces of about target words (--chunk):
    [(lo, hi)] word ranges. Never inside a counted loop (from a BLOOP/BLOOPI to its end word: a
    loop's iterations stay in one piece), by choice after an instruction that doesn't go on to
    the next word (RET, JMP, RTI, HALT), so that leaving a piece means a jump or call anyway;
    at twice the target at any word outside a loop."""
    n = len(words)
    if not target or n <= target:
        return [(0, n)]
    inside = [False] * (n + 1)          # inside[a]: no cut before word a
    for x, w in enumerate(words[:-1]):
        if (w & 0xffe0) == 0x0060 or (w & 0xff00) == 0x1100:
            e = words[x + 1] - base
            if x < e < n and e - x <= 1024:      # (a data word that looks like a loop over everything: not one)
                for k in range(x + 1, e + 1):
                    inside[k] = True
    bounds, lo, a, after_jump = [], 0, 0, False
    while a < n:
        if a > lo and not inside[a] and ((a - lo >= target and after_jump) or a - lo >= 2 * target):
            bounds.append((lo, a))
            lo = a
        op, _, size = decode(words[a], ops, ext, tmpl)
        after_jump = words[a] in (0x02df, 0x029f, 0x02ff, 0x0021)
        a += size
    bounds.append((lo, n))
    return bounds


def run_chunked(words, base, name, ops, ext, tmpl, target):
    """<name>_Run for a game's library as several functions (--chunk): the pieces
    (<name>_Run<k>, run_function over a range of words) and the function that goes from one to
    the next. One function for a whole microcode (3,700 labels, each reachable from the
    dispatch) took clang minutes once the registers were values of its own (most of it in GVN),
    and its register allocation was worse than a small function's. A piece ends where the pc
    leaves its words; the driver then does what the one function's dispatch did before going
    on (the range, a pending exception, the idle loop) and calls the piece of the new pc. An
    instruction that goes straight on into the next piece's first word skips those checks
    there too (fall), as its goto did."""
    n = len(words)
    bounds = chunk_bounds(words, base, target, ops, ext, tmpl)
    out = []
    for k, (lo, hi) in enumerate(bounds):
        out += run_function(words, base, name, True, ops, ext, tmpl, lo, hi, k)
    end_hex = f'0x{(base + n) & 0xFFFF:04x}'
    out.append(f'static const unsigned char {name}_ChunkOf[{n}] = {{')
    of = [k for k, (lo, hi) in enumerate(bounds) for _ in range(lo, hi)]
    for k in range(0, n, 32):
        out.append('  ' + ','.join(str(c) for c in of[k:k + 32]) + ',')
    out += ['};',
            f'static int {name}_Run(View* v, int budget, u16 end)',
            '{',
            '  const u8* flags = v->code_flags;',
            '  int done = 0, fall = 0;',
            f'  if (end > {end_hex}) end = {end_hex};',
            '  for (;;)',
            '  {',
            '    const u16 pc = *v->pc;',
            '    if (fall && (flags[pc] & 0x02)) break;   // (straight on into an idle loop: the run ends)',
            '    if (!fall)',
            '    {',
            '      // (the one function\'s dispatch: the range, a pending exception, an idle loop)',
            f'      if (pc < 0x{base:04x} || pc >= end || *v->exceptions) break;',
            '      if (done && (flags[pc] & 0x02)) break;',
            '    }',
            '    int n = 0;',
            f'    switch ({name}_ChunkOf[pc - 0x{base:04x}])',
            '    {']
    out += [f'    case {k}: n = {name}_Run{k}(v, budget - done, end, fall); break;' for k in range(len(bounds))]
    out += ['    }',
            '    done += n;',
            '    if (!fall && n == 0) break;   // (the budget, or a word the program doesn\'t cover)',
            '  }',
            '  return done;',
            '}']
    return out


def run_function(words, base, name, freestanding, ops, ext, tmpl, lo=0, hi=None, chunk=None):
    """Stage 3: <name>_Run, which runs up to budget instructions in a row, each exactly as one
    Interpreter::Step (the step counter, the instruction, a loop's end by the analyzer's flags, as
    Step checks it), going straight on to the next instruction's code when the pc is where the
    instruction ended, and back to its dispatch after a jump. It stops before an instruction
    when an exception is pending (Step's CheckExceptions takes it then), at the budget, or at an
    address the program doesn't cover (end: the first word past what the game loaded), and
    returns how many it ran. Every word gets an entry, as in <name>_Exec (code can jump to the
    second word of a two-word instruction). chunk (run_chunked): piece number chunk, the words
    lo to hi only; it also ends where the pc leaves them, with fall set when an instruction
    went straight on into the next piece."""
    n = len(words)
    if hi is None:
        hi = n
    end_hex = f'0x{(base + n) & 0xFFFF:04x}'
    if chunk is not None:
        out = [f'[[gnu::noinline]] static int {name}_Run{chunk}(View* v, int budget, u16 end, int& fall)',
               '{',
               '  SDSP s(*v);',
               '  DSPCore core(s);',
               '  Interpreter::Interpreter I(core);',
               '  const u8* flags = v->code_flags;',
               '#define AOT_EXC (*v->exceptions)',
               '#define AOT_RET() do { *v->step_counter += done; return done; } while (0)']
    elif freestanding:
        out = [f'static int {name}_Run(View* v, int budget, u16 end)',
               '{',
               '  SDSP s(*v);',
               '  DSPCore core(s);',
               '  Interpreter::Interpreter I(core);',
               '  const u8* flags = v->code_flags;',
               '#define AOT_EXC (*v->exceptions)',
               '#define AOT_RET() do { *v->step_counter += done; return done; } while (0)']
    else:
        out = [f'int {name}_Run(Interpreter::Interpreter& I, SDSP& s, int budget, u16 end)',
               '{',
               '  const u8* flags = s.GetAnalyzer().CodeFlagsData();',
               '#define AOT_EXC (s.exceptions)',
               '#define AOT_RET() do { *s.StepCounterPtr() += done; return done; } while (0)']
    out += ['  int done = 0;']
    if chunk is not None:
        # (come straight on from the piece before, into this one's first word: its label,
        # without the dispatch's checks, as the goto there was)
        entry = '  if (fall) { fall = 0;'
        if lo + 1 < hi and words[lo + 1] != 0:
            entry += f' if (s.pc == 0x{(base + lo + 1) & 0xFFFF:04x}) goto L{lo + 1:04x};'
        if words[lo] != 0:
            entry += f' goto L{lo:04x};'
        out += [entry + ' }',
                'dispatch:',
                f'  if (s.pc < 0x{(base + lo) & 0xFFFF:04x} || s.pc >= 0x{(base + hi) & 0xFFFF:04x} || s.pc >= end || AOT_EXC) AOT_RET();']
    else:
        out += [f'  if (end > {end_hex}) end = {end_hex};',
                'dispatch:',
                f'  if (s.pc < 0x{base:04x} || s.pc >= end || AOT_EXC) AOT_RET();']
    out += [
            # (idle skipping, as Dolphin's DSP JIT does it: a jump back into one of the
            # analyzer's idle loops (CODE_IDLE_SKIP = 2, e.g. the microcode polling its mailbox
            # for the CPU's next mail) ends the run, and Interpreter::RunCycles ends the slice
            # there, instead of spinning through the loop for the rest of the budget)
            '  if (done && (flags[s.pc] & 0x02)) AOT_RET();',
            '  switch (s.pc)',
            '  {']
    # (a zero word, NOP or padding, gets no entry: the interpreter runs it. The free ROM is 94% zero
    # words, and a case for each made a function so big that clang-cl crashed building it)
    covered = [a for a in range(lo, hi) if words[a] != 0]
    # (an exception pending before an instruction was raised by the one before it, which then went
    # on to its next word: only there is it looked for, and at dispatch (after jumps and a loop's
    # end), which every other way in passes. Interpreter::Step looks before every instruction, and
    # the run stops at the same place it would: a pending exception can only appear there)
    check_exc = set()
    for a in covered:
        if may_raise(words[a], tmpl):
            check_exc.add(a + first(tmpl, words[a])[3])
    out += [f'  case 0x{(base + a) & 0xFFFF:04x}: goto L{a:04x};' for a in covered]
    ends = loop_ends(words, base)
    out += ['  default: AOT_RET();', '  }']
    # (the step counter, which only Dolphin's save states read, is added once per run: AOT_RET)
    # (Step: HandleLoop where the analyzer marks a loop's end, which does something only when
    # the loop address is pc - 1 and the counter isn't 0: those compared first, the same result)
    loop_check = ('s.r.st[2] == (u16)(s.pc - 1) && s.r.st[2] && s.r.st[3] && '
                  '(flags[(u16)(s.pc - 1)] & 0x08)')
    for a in covered:
        pc = (base + a) & 0xFFFF
        body, size = insn_body(words[a], pc, ops, ext, tmpl, inline=True, skip_nop_ext=True)
        nxt = a + size
        nxt_pc = (base + nxt) & 0xFFFF
        out.append(f'L{a:04x}:')
        out.append(f'  if (done >= budget{" || AOT_EXC" if a in check_exc else ""}) AOT_RET();')
        out.append(f'  {body}')
        out.append('  done++;')
        # Gone on to the next instruction (the usual case): its last word, pc - 1, can only be a
        # loop's end where some BLOOP/BLOOPI names it or a LOOP/LOOPI precedes it (loop_ends:
        # every place the analyzer can mark), so only there is HandleLoop looked at; after it
        # the pc may be the loop's start, so dispatch. Jumped elsewhere: looked at always.
        if (nxt_pc - 1) & 0xFFFF in ends:
            out.append(f'  if (s.pc == 0x{nxt_pc:04x} && ({loop_check})) {{ I.HandleLoop(); goto dispatch; }}')
        if nxt < n and words[nxt] != 0 and nxt >= hi:
            # (on into the next piece, to the label of its first word, or of its second after a
            # two-word instruction at this piece's last word: by way of the driver, which
            # skips the dispatch's checks as the goto did)
            out.append(f'  if (s.pc == 0x{nxt_pc:04x} && s.pc < end) {{ fall = 1; AOT_RET(); }}')
        elif nxt < n and words[nxt] != 0:
            # (straight on into an idle loop's first instruction: the run ends there too. RunCycles
            # looks for an idle loop before every Step, not only after a jump, and a loop that
            # waits for the CPU's mail is first reached from the code above it)
            out.append(f'  if (s.pc == 0x{nxt_pc:04x} && s.pc < end) {{ if (flags[0x{nxt_pc:04x}] & 0x02) AOT_RET(); goto L{nxt:04x}; }}')
        else:
            out.append(f'  if (s.pc == 0x{nxt_pc:04x}) goto dispatch;')
        out.append(f'  if ({loop_check}) I.HandleLoop();')
        out.append('  goto dispatch;')
    out += ['#undef AOT_EXC', '#undef AOT_RET', '}']
    return out


def generate(words, base, name, freestanding=False, chunk=0):
    """The C++ for one program (see the module text). freestanding: for a game's library (built
    without the C++ library): the handlers come from aot/dll_shim and work on the program's DSP
    state through an Aot::View; the function is <name>_Exec(View*) and <name>_Program describes it.
    chunk: its run function in pieces of about that many words (run_chunked; 0: one function)."""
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
    # (clang's statement attribute: inline this call whatever its size heuristics say. Without it
    # clang called the handlers out of line with the instruction word, decoding it at run time
    # again (Dec 10 2026: 8,082 calls in Sunshine's microcode), which made the runs no faster than
    # the interpreter's own dispatch. GCC and MSVC: their usual inlining)
    out += ['#if defined(__clang__)',
            '#define AOT_INL [[clang::always_inline]]',
            '#else',
            '#define AOT_INL',
            '#endif']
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
        if inst != 0:   # (a zero word, NOP or padding, gets no case: run_function)
            out.append(f'  case 0x{pc:04x}: {" ".join(body)} return true;')
        # the second word of a two-word instruction can be jumped to as well (it is decoded
        # as an instruction of its own then, as the interpreter would)
        for k in range(1, size):
            if a + k < len(words) and words[a + k] != 0:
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
    out += ['  default: return false;', '  }', '}', '']
    if freestanding and chunk:
        out += run_chunked(words, base, name, ops, ext, tmpl, chunk)
    else:
        out += run_function(words, base, name, freestanding, ops, ext, tmpl)
    if freestanding:
        # (the words it was made from: the program matches the part a game uploads against them)
        out.append(f'static const u16 {name}_Words[{len(words)}] = {{')
        for k in range(0, len(words), 16):
            out.append('  ' + ', '.join(f'0x{w:04x}' for w in words[k:k + 16]) + ',')
        out.append('};')
        out += [f'extern const FreeProgram {name}_Program = {{"{name}", 0x{base:04x}, {len(words)}, 0x{crc:08x}u, '
                f'&{name}_Exec, {name}_Words}};',
                f'extern const FreeProgram2 {name}_Program2 = {{{name}_Program, &{name}_Run}};']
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
    ap.add_argument('--chunk', type=int, default=0,
                    help="with --freestanding: the run function in pieces of about this many words "
                         "(quicker to build, see run_chunked); 0: one function")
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
    text, crc = generate(words, base, name, a.freestanding, a.chunk)
    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    open(a.out, 'w', encoding='utf-8', newline='\n').write(text)
    print(f'dsp_recomp: {name}: {len(words)} words at {base:04x}, CRC-32 {crc:08x} -> {a.out}')


if __name__ == '__main__':
    sys.exit(main())
