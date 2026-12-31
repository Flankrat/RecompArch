# SPDX-License-Identifier: GPL-3.0-or-later
"""Static recompiler for the GameCube/Wii audio DSP's code (its ROM and the games' microcode).

  python tools/dsp_recomp.py <code.bin> --base <hex address> --name <C++ name> --out <file.cpp>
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

Output: C++ with a function <name>_Run(View* v, int budget, u16 end) that runs up to budget
instructions from the DSP's pc, exactly as that many Interpreter::Step (DSPInterpreter.cpp) would, and
returns how many it ran (0: it can't run from this address, or not a whole block: one Step
does it), and <name>_Program2 (an Aot::FreeProgram2, aot/dsp_aot_view.h) that lists it.

Each instruction is decoded here, at build time, into direct calls of the interpreter's own
handlers with the instruction word as a constant. The handlers and their helpers are inline
(Interpreter/DSPIntInline.h, Dolphin's code), so register numbers, conditions and immediates fold
away and each becomes that instruction's own code. The instructions are put together in
blocks, with what Step looks at between two of them only where it can matter (run_blocks
below). They are built against runtime/audio/dsp_lle/aot/dll_shim, an SDSP and DSPCore that
work on the program's DSP state through an Aot::View the program hands over: a game's library
is built without the C++ library and can't call the program's DSP code. The boot ROM's version, in
the program itself, is built the same way (CMakeLists.txt).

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


_decoded = {}   # instruction word -> decode()'s answer, for the tables in _decoded_with
_decoded_with = None


def decode(inst, ops, ext, tmpl):
    """_decode, remembered: a program asks for the same words again and again."""
    global _decoded_with
    if _decoded_with is None or any(a is not b for a, b in zip(_decoded_with, (ops, ext, tmpl))):
        _decoded.clear()
        _decoded_with = ops, ext, tmpl
    if inst not in _decoded:
        _decoded[inst] = _decode(inst, ops, ext, tmpl)
    return _decoded[inst]


def _decode(inst, ops, ext, tmpl):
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
        # (only places with a jump in them can be one, and few have: found by their bytes, then looked at)
        jumps = (m.start() for m in re.finditer(b'\x02\x9f', sec.data))
        for i in sorted({jump // 32 * 16 for jump in jumps if jump % 4 == 0}):
            if i + 16 >= n:
                break
            words = struct.unpack_from('>16H', sec.data, i * 2)
            slots = list(zip(words[::2], words[1::2]))
            if slots[0][0] not in (0x029F, 0x0000):
                continue
            if not all((a == 0x029F and b < 0x1000) or (a in (0x02FF, 0x0021, 0x0000) and b == 0) for a, b in slots):
                continue
            if sum(1 for a, _ in slots if a == 0x029F) < 2:
                continue
            count = min(0x1000, n - i)
            out.append((sec.addr + i * 2, list(struct.unpack_from(f'>{count}H', sec.data, i * 2))))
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


# ---- The run function: blocks (stage 5; docs/fully-native.md section 2)

# Handlers that jump: a block ends with them
JUMPS = {'call', 'callr', 'ifcc', 'jcc', 'jmprcc', 'ret', 'rti', 'halt', 'loop', 'loopi', 'bloop', 'bloopi'}
CONDITIONAL = {'call', 'callr', 'ifcc', 'jcc', 'jmprcc', 'ret', 'rti'}      # (the low 4 bits: the condition)
# Handlers with a register number (0-31) in their word: bits 0-4, and MRR's second in bits 5-9
REG_LOW = {'mrr', 'lri', 'lrr', 'lrrd', 'lrri', 'lrrn', 'srr', 'srrd', 'srri', 'srrn', 'lr', 'sr', 'loop', 'bloop'}
MEMORY = {'lr', 'sr', 'si', 'lrs', 'srs', 'srsh', 'lrr', 'lrrd', 'lrri', 'lrrn', 'srr', 'srrd', 'srri', 'srrn'}
EXT_NO_MEMORY = {None, 'nop_ext', 'dr', 'ir', 'nr', 'mv'}
REG_SR = 0x13
MAX_BLOCK = 32         # instructions: a slice that ends inside a block runs its rest one at a time
# The first words of the analyzer's idle loops (DSPAnalyzer.cpp idle_skip_sigs): only at one of
# these can an address have its CODE_IDLE_SKIP flag, which is what the code looks at
IDLE_FIRST = (0x26fc, 0x27fc, 0x26fe, 0x27fe, 0x00de, 0x00da, 0x8100)
FLAG_IDLE, FLAG_LOOP_END = 0x02, 0x08       # (DSPAnalyzer.h CODE_IDLE_SKIP, CODE_LOOP_END)


def flag_setters():
    """The handlers that set all the status register's result bits (SR_CMP_MASK), read from the
    interpreter's sources: those that call UpdateSR64 (or ...Add / ...Sub) or UpdateSR16, which
    each does as its last word on them and in every case (none returns early)."""
    out = set()
    for f in ('DSPIntArithmetic.inl', 'DSPIntMultiplier.inl'):
        with open(os.path.join(LLE, 'Core', 'DSP', 'Interpreter', f), encoding='utf-8') as fp:
            text = fp.read()
        parts = re.split(r'\ninline void Interpreter::(\w+)\(', text)
        for name, body in zip(parts[1::2], parts[2::2]):
            if re.search(r'\n  UpdateSR(64|64Add|64Sub|16)\(', body):
                if 'return;' in body:
                    sys.exit(f'dsp_recomp: {name} returns early: may not set the flags')
                out.add(name)
    return out


class Insn:
    """One decoded instruction: at word at, its word, handler, extension (None: none, or the
    empty one, which writes nothing) and size."""

    def __init__(self, at, word, op, x, size):
        self.at, self.word, self.op, self.size = at, word, op, size
        self.x = None if x == 'nop_ext' else x

    @property
    def next(self):
        return self.at + self.size

    @property
    def always(self):
        return self.op not in CONDITIONAL or (self.word & 0xF) == 0xF

    def may_enable_exceptions(self):
        """writes the status register, or its bit that lets exceptions 1 to 6 be taken"""
        return self.uses_sr() or self.op == 'sbset' and (self.word & 7) + 6 == 9

    def uses_sr(self):
        """reads, writes or saves the status register itself (not only a condition)"""
        if self.op == 'rti':
            return True
        if self.op in ('sbclr', 'sbset'):
            return (self.word & 7) + 6 == 7          # (the sticky overflow bit; the others aren't noted)
        if self.op in REG_LOW and (self.word & 0x1F) == REG_SR:
            return True
        return self.op == 'mrr' and ((self.word >> 5) & 0x1F) == REG_SR


class Program:
    """A program cut into blocks: straight runs of instructions that are only entered at the
    first and left at the last (or, rarely, through a side exit)."""

    def __init__(self, words, base, ops, ext, tmpl):
        self.words, self.base, self.n = words, base, len(words)
        self.tables = (ops, ext, tmpl)
        self.setters = flag_setters()
        self.ends = {(e - base) & 0xFFFF for e in loop_ends(words, base)}   # every possible loop end
        self.loop_starts = {}         # a loop's end -> where it starts, from the loops found
        self.find_blocks()

    def insn(self, a):
        """The instruction at word a; None where the run function leaves it to single steps: past
        the program, its second word is, or the size of what it would skip isn't known."""
        if not 0 <= a < self.n:
            return None
        i = Insn(a, self.words[a], *decode(self.words[a], *self.tables))
        if i.next > self.n:
            return None
        if i.op in ('ifcc', 'loop', 'loopi') and i.next >= self.n:
            return None
        if i.op in ('bloop', 'bloopi') and not i.next <= self.rel(self.words[a + 1]) < self.n:
            return None
        return i

    def rel(self, address):
        return (address - self.base) & 0xFFFF

    def size_at(self, a):
        return decode(self.words[a], *self.tables)[2]

    def zeros_from(self, a):
        """padding: a stretch of zero words (NOPs) no code runs through"""
        return not any(self.words[a:a + 8])

    def targets(self, i):
        """The words an instruction that ends a block can go on to, as far as they are known here"""
        if i.op == 'ifcc':
            return [i.next, i.next + self.size_at(i.next)]
        if i.op in ('loop', 'loopi'):
            return [i.next, i.next + self.size_at(i.next)]
        if i.op in ('bloop', 'bloopi'):
            end = self.rel(self.words[i.at + 1])
            return [i.next, end + self.size_at(end)]
        if i.op in ('jcc', 'call'):
            to = self.rel(self.words[i.at + 1])
            # (a call comes back to the next word: a block starts there, though it isn't gone to from here)
            return [to] if i.op == 'jcc' and i.always else [i.next, to]
        if i.op in ('ret', 'jmprcc') and not i.always or i.op == 'callr':
            return [i.next]
        return []

    def find_blocks(self):
        # Block starts: the program's start and the exception vectors, where jumps and calls lead,
        # and the word after a jump that never goes on (a function or a jump table's target
        # usually starts there), then whatever those reach
        todo = [0] + [2 * k for k in range(1, 8) if self.base == 0]
        todo += [a + 1 for a in range(self.n - 1) if self.words[a] in (0x02df, 0x02ff, 0x0021)]
        todo += [a + 2 for a in range(self.n - 2) if self.words[a] == 0x029f]
        # (and the first word after padding: the boot ROM's functions, called from the games' programs,
        # stand at the real ROM's addresses with zeros between them)
        todo += [a for a in range(4, self.n) if self.words[a] and not any(self.words[a - 4:a])]
        starts, seen = set(), set()
        while todo:
            a = todo.pop()
            if a in starts or not 0 <= a < self.n or self.zeros_from(a):
                continue
            starts.add(a)
            while a not in seen:
                seen.add(a)
                i = self.insn(a)
                if i is None or self.words[a] == 0 and self.zeros_from(a):
                    break
                if i.at and self.words[a] in IDLE_FIRST:
                    starts.add(a)
                if i.op in ('loop', 'loopi'):
                    # (the loop's end is the next instruction's first word: LOOP repeats one-word ones)
                    self.loop_starts.setdefault(i.next, set()).add(i.next)
                if i.op in ('bloop', 'bloopi'):
                    end = self.rel(self.words[a + 1])
                    self.loop_starts.setdefault(end, set()).add(i.next)
                    todo.append(end + 1)
                if i.op in JUMPS:
                    todo += self.targets(i)
                    break
                a = i.next
        self.blocks = {}
        todo = sorted(starts)
        while todo:
            a = todo.pop()
            if a in self.blocks:
                continue
            block, at = [], a
            while True:
                i = self.insn(at)
                if i is None or self.words[at] == 0 and self.zeros_from(at):
                    break
                block.append(i)
                at = i.next
                if i.op in JUMPS or at - 1 in self.loop_starts or at in starts:
                    break
                if len(block) == MAX_BLOCK:
                    starts.add(at)
                    todo.append(at)
                    break
            if block:
                self.blocks[a] = block

    def needs(self, a):
        """The words that have to be loaded for block a: its last word, and what it skips over"""
        block = self.blocks[a]
        last = block[-1]
        n = last.next
        if last.op in ('ifcc', 'loop', 'loopi'):
            n += 1
        elif last.op in ('bloop', 'bloopi'):
            n = max(n, self.rel(self.words[last.at + 1]) + 1)
        return n

    def data_test(self, i):
        """For an instruction that reads or writes memory, the C++ test that all its addresses are
        in data memory (below 0x1000); 'true' or 'false' where the address is a constant;
        None: no memory access"""
        w = i.word
        if i.op in ('lr', 'sr'):
            return 'true' if self.words[i.at + 1] < 0x1000 else 'false'
        if i.op == 'si':
            return 'true' if not w & 0x80 else 'false'
        if i.op in ('lrs', 'srs', 'srsh'):
            return 's.r.cr < 0x10'
        if i.op in MEMORY:
            return f's.r.ar[{(w >> 5) & 3}] < 0x1000'
        if i.x in EXT_NO_MEMORY:
            return None
        if i.x in ('s', 'sn', 'l', 'ln'):
            return f's.r.ar[{w & 3}] < 0x1000'
        first = (w >> 5) & 1 if i.x.startswith('ldax') else w & 3 if i.x.startswith('ld') else 0
        return f'(s.r.ar[{first}] | s.r.ar[3]) < 0x1000'

    def replaces_flags(self, a):
        """Whether block a sets all the status register's result bits before an instruction uses
        the ones it was entered with. (A side exit may come first: it writes them into the
        register then, whatever they were noted from)"""
        for i in self.blocks[a]:
            if i.may_enable_exceptions() or i.op in CONDITIONAL and not i.always:
                return False
            if i.op in self.setters:
                return True
            if i.op in JUMPS:
                return False
        return False

    def counted_loop(self, a):
        """Whether block a is the whole body of a counted loop, leaving alone what the loop runs
        on (its three stacks) and the settings run_piece's quick version of it takes as given
        (the address wrapping, the 40-bit mode)"""
        end = self.blocks[a][-1].next - 1
        if a not in self.loop_starts.get(end, ()) or end not in self.ends or self.blocks[a][-1].op in JUMPS:
            return False
        for i in self.blocks[a]:
            regs = [i.word & 0x1F] if i.op in REG_LOW else []
            if i.op == 'mrr':
                regs.append((i.word >> 5) & 0x1F)
            if any(8 <= r <= 0x0F or r == REG_SR for r in regs) or i.may_enable_exceptions():
                return False
            if i.op == 'srbith' and (i.word >> 8) & 7 >= 6 or i.op in ('sbclr', 'sbset') and (i.word & 7) + 6 == 14:
                return False
            if i is not self.blocks[a][-1] and i.next - 1 in self.ends:
                return False
        return True


def run_blocks(words, base, name, ops, ext, tmpl, target, apart=0):
    """<name>_Run: up to budget instructions in a row from the pc, each with the result of one
    Interpreter::Step. The program is cut into blocks (class Program), and what Step does between
    two instructions is done once for a block, where it can matter:
      - the budget and the end of what the game loaded: before a block, for all of it. One that
        doesn't fit ends the run (single steps do the rest: Interpreter::RunCycles);
      - an exception: only an access to a hardware register can raise one, and only a write to the status
        register can enable them, so it is looked for after those (SDSP::hw_access,
        ExceptionDue), and ends the run;
      - an idle loop: before a block that starts with one's first word;
      - a loop's end: after an instruction whose last word can be one (loop_ends).
    So the compiler sees a block's instructions as one piece: registers stay in the host's, and
    what a later instruction replaces is never worked out, above all the status register's
    result bits (SDSP::NotedFlag). A block goes straight to the next one's code, a loop's end to
    its start; only returns and jumps through a register look the address up.
    target: the function is cut into pieces of about that many words (0: one piece), which is
    quicker to build and better for the compiler's register allocation; <name>_Run calls the
    piece the pc is in.
    apart: the pieces go into files of their own, that many in each -> (the lines without them, [each file's lines])"""
    p = Program(words, base, ops, ext, tmpl)
    n = len(words)
    bounds = chunk_bounds(words, base, target, ops, ext, tmpl)
    # (a piece holds the blocks that start in it)
    pieces = [run_piece(p, name, lo, hi, k, own_file=bool(apart)) for k, (lo, hi) in enumerate(bounds)]
    if apart:
        out = [piece[0] + ';' for piece in pieces]
        files = [[line for piece in pieces[k:k + apart] for line in piece] for k in range(0, len(pieces), apart)]
    else:
        out = [line for piece in pieces for line in piece]
    of = [k for k, (lo, hi) in enumerate(bounds) for _ in range(lo, hi)]
    out.append(f'static const unsigned char {name}_PieceOf[{n}] = {{')
    for k in range(0, n, 32):
        out.append('  ' + ','.join(str(c) for c in of[k:k + 32]) + ',')
    out += ['};',
            f'static int {name}_Run(View* v, int budget, u16 end)',
            '{',
            '  const u8* flags = v->code_flags;',
            '  int done = 0;',
            f'  if (end > 0x{(base + n) & 0xFFFF:04x}) end = 0x{(base + n) & 0xFFFF:04x};',
            '  // (until an exception has to be taken, the DSP is halted, or a hardware access ended it)',
            '  for (bool stop = false; !stop && !ExceptionDue(*v->exceptions, v->r->sr) && !(done && (*v->control_reg & CR_HALT));)',
            '  {',
            '    const u16 pc = *v->pc;',
            f'    if (pc < 0x{base:04x} || pc >= end) break;',
            f'    if (done && (flags[pc] & 0x{FLAG_IDLE:02x})) break;   // (an idle loop: RunCycles ends the slice)',
            '    int n = 0;',
            f'    switch ({name}_PieceOf[pc - 0x{base:04x}])',
            '    {']
    out += [f'    case {k}: n = {name}_Run{k}(v, budget - done, end, stop); break;' for k in range(len(bounds))]
    out += ['    }',
            '    if (n == 0) break;   // (the budget, or no block starts at the pc)',
            '    done += n;',
            '  }',
            '  return done;',
            '}']
    return (out, files) if apart else out


def run_piece(p, name, lo, hi, k, own_file=False):
    """Piece k of the run function: the blocks that start in the words lo to hi - 1. It returns how
    many instructions it ran, with the pc where it stopped."""
    here = [a for a in sorted(p.blocks) if lo <= a < hi]
    adr = lambda a: f'0x{(p.base + a) & 0xFFFF:04x}'
    out = [f'[[gnu::noinline]] {"" if own_file else "static "}int {name}_Run{k}(View* v, int budget, u16 end, bool& stop)',
           '{',
           '  SDSP s(*v);',
           '  DSPCore core(s);',
           '  Interpreter::Interpreter I(core);',
           '  const u8* flags = v->code_flags;',
           '  int left = budget;']

    def loop_check(last):
        # (HandleLoop where the analyzer marks a loop's end does something only when the loop
        # address register is that address and the counter isn't 0)
        return (f'__builtin_expect(s.r.st[2] == {last}, 0) && s.r.st[2] && s.r.st[3] && (flags[{last}] & 0x{FLAG_LOOP_END:02x})')

    def edge(a, cur):
        """going on to word a from block cur: straight to its block's code if it is in this piece"""
        go = f's.pc = {adr(a)}; '
        if a not in p.blocks or not lo <= a < hi:
            return '{ ' + go + 'goto out; }'
        tests = [f'left < {len(p.blocks[a])}']
        if cur is None or p.needs(a) > p.needs(cur):
            tests.append(f'end < {adr(p.needs(a) - 1)} + 1')
        if p.words[a] in IDLE_FIRST:
            tests.append(f'(flags[{adr(a)}] & 0x{FLAG_IDLE:02x})')
        flush = '' if p.replaces_flags(a) else 's.FlushSR(); '
        return f'{{ if ({" || ".join(tests)}) {{ {go}goto out; }} {flush}goto B{a:04x}; }}'

    def instruction(i, undo):
        """Instruction i: the lines that run it and leave the block after it if they have to
        (undo: what the budget gets back then)"""
        pre = [f's.pc = {adr(i.at + 1)};']
        if i.size == 2:
            pre.append(f's.second_word = 0x{p.words[i.at + 1]:04x};')
        if i.op in ('ifcc', 'loop', 'loopi'):
            pre.append(f's.skipped_size = {p.size_at(i.next)};')
        elif i.op in ('bloop', 'bloopi'):
            pre.append(f's.skipped_size = {p.size_at(p.rel(p.words[i.at + 1]))};')
        if i.uses_sr():
            pre.append('s.FlushSRAll();')
        op = f'AOT_INL I.{i.op}(0x{i.word:04x});'
        if i.op == 'clrp':
            op += ' s.prod_known = false;'
        if i.x:
            op += ' I.ApplyWriteBackLog();'
        x = f'AOT_INL I.{i.x}(0x{i.word:04x});' if i.x else ''
        end_here = i.next - 1 in p.ends
        loop = f'if ({loop_check(adr(i.next - 1))}) I.HandleLoop(); ' if end_here else ''
        test = p.data_test(i)
        if test is None:
            lines = [' '.join(z for z in pre + [x, op] if z)]
        else:
            # The access itself is x (then op does the rest) or op. In data memory, nearly always:
            # a plain load or store. Anywhere else: the interpreter's way, and a look at what a
            # hardware register may have started
            access, rest = (x, op) if x else (op, '')
            other = (f'{access} if (s.hw_access) {{ s.hw_access = false; if (s.ExceptionDue() || s.leave) '
                     f'{{ {rest} {undo}{loop}goto out; }} }}')
            quickly = f's.data_only = true; {access} s.data_only = false;'
            if test == 'true':
                lines = [' '.join(pre + [quickly, rest])]
            elif test == 'false':
                lines = [' '.join(pre + [other, rest])]
            else:
                lines = [' '.join(pre), f'if (__builtin_expect({test}, 1)) {{ {quickly} }}', f'else {{ {other} }}', rest]
        if i.may_enable_exceptions() and i.op != 'rti':
            lines.append(f'if (s.ExceptionDue()) {{ {undo}{loop}goto out; }}')
        return ['  ' + x.rstrip() for x in lines if x]

    body, quick_loops = [], []
    for a in here:
        block = p.blocks[a]
        count = len(block)
        # What the block is entered with: the status register's bits right, or (where the block
        # sets them before it uses them) noted from any instruction before it
        entry = '' if p.replaces_flags(a) else 's.sr_noted = s.SR_NOTED_NONE; '
        entry += 's.prod_known = false;'
        body.append(f'B{a:04x}:')
        if p.counted_loop(a):
            # A counted loop that is one block, where mixers spend their time: a version of it for the
            # usual settings (no address wrapping; one for each accumulator mode), which goes
            # round by itself. What it starts with is tested once: this loop is the one on the
            # stacks. Nothing in the block changes any of it.
            end, after = block[-1].next - 1, block[-1].next
            uses_mode = any(i.x or i.op in REG_LOW or i.op in ('lrs', 'lris', 'srs', 'srsh') or i.op.startswith('ilrr') for i in block)
            body.append(f'  if (s.r.st[2] == {adr(end)} && s.r.st[0] == {adr(a)} && s.r.st[3] && {adr(end)} != 0 && '
                        f'(flags[{adr(end)}] & 0x{FLAG_LOOP_END:02x}) && (s.r.wr[0] & s.r.wr[1] & s.r.wr[2] & s.r.wr[3]) == 0xffff)')
            body.append('  {' + (f' if (s.r.sr & SR_40_MODE_BIT) goto F{a:04x}_40;' if uses_mode else '') + f' goto F{a:04x}; }}')
            for mode in (0, 1) if uses_mode else (None,):
                label = f'F{a:04x}' + ('_40' if mode else '')
                given = 's.r.wr[0] = s.r.wr[1] = s.r.wr[2] = s.r.wr[3] = 0xffff;'
                if mode is not None:
                    given += ' s.r.sr |= SR_40_MODE_BIT;' if mode else ' s.r.sr &= (u16)~SR_40_MODE_BIT;'
                text = [f'{label}:', f'  {entry} {given}', f'  left -= {count};']
                for q, i in enumerate(block):
                    text += instruction(i, f'left += {count - 1 - q}; ' if q < count - 1 else '')
                flush = '' if p.replaces_flags(a) else 's.FlushSR(); '
                text += [f'  if (--s.r.st[3] != 0) {{ if (left < {count}) {{ s.pc = {adr(a)}; goto out; }} {flush}goto {label}; }}',
                         '  s.PopStack(StackRegister::Call); s.PopStack(StackRegister::LoopAddress); s.PopStack(StackRegister::LoopCounter);',
                         f'  {edge(after, a)}']
                quick_loops += text
        body += [f'  {entry}', f'  left -= {count};']
        for q, i in enumerate(block):
            last = q == count - 1
            undo = '' if last else f'left += {count - 1 - q}; '
            body += instruction(i, undo)
            if not last:
                if i.next - 1 in p.ends:
                    body.append(f'  if ({loop_check(adr(i.next - 1))}) {{ {undo}I.HandleLoop(); goto dispatch_flush; }}')
                continue
            # the block's end
            known = [i.next] if i.op not in JUMPS else [] if i.op == 'callr' else p.targets(i)
            if i.op == 'call' and i.always:
                known = known[1:]
            for j, t in enumerate(known):
                only = j == len(known) - 1 and i.op not in ('ret', 'jmprcc')
                cond = '' if only else f'if (s.pc == {adr(t)}) '
                text = []
                if (t - 1) & 0xFFFF in p.ends:
                    e = adr(t - 1)
                    inner = ''.join(f'if (s.pc == {adr(x)}) {edge(x, a)} ' for x in sorted(p.loop_starts.get(t - 1, ())))
                    if t in p.blocks:
                        inner += f'if (s.pc == {adr(t)}) {edge(t, a)} '
                    text.append(f'if ({loop_check(e)}) {{ I.HandleLoop(); {inner}goto dispatch_flush; }}')
                text.append(edge(t, a))
                body.append(f'  {cond}{{ ' + ' '.join(text) + ' }')
            if i.op in ('ret', 'jmprcc', 'callr', 'rti', 'halt'):
                body.append('  s.FlushSR();')
                body.append(f'  if ({loop_check("(u16)(s.pc - 1)")}) I.HandleLoop();')
                if i.op == 'rti':
                    body.append('  if (s.ExceptionDue()) goto out;')
                body.append('  goto out;' if i.op == 'halt' else '  goto dispatch;')
    body += quick_loops
    # (the first dispatch jumps over the labels it is reached by from the blocks)
    out += ['  goto dispatch;',
            'dispatch_flush:',
            '  s.FlushSR();',
            'dispatch:',
            f'  if (left != budget && (flags[s.pc] & 0x{FLAG_IDLE:02x})) goto out;',
            '  switch (s.pc)',
            '  {']
    out += [f'  case {adr(a)}: if (left < {len(p.blocks[a])} || end < {adr(p.needs(a) - 1)} + 1) goto out; goto B{a:04x};' for a in here]
    out += ['  default: goto out;', '  }'] + body
    out += ['out:',
            '  s.FlushSRAll();',
            '  stop = s.leave;',
            '  *v->step_counter += budget - left;',
            '  return budget - left;',
            '}']
    return out


def generate(words, base, name, chunk=0, apart=0):
    """The C++ for one program (see the module text), and its CRC-32. The handlers come from
    aot/dll_shim and work on the program's DSP state through an Aot::View; <name>_Exec(View*) runs
    one instruction, <name>_Run a stretch of them, and <name>_Program2 lists both.
    chunk: the run function in pieces of about that many words (run_blocks; 0: one function).
    apart: so many of these pieces in a file of their own: then a list of texts comes back instead of one, the first with
    everything else. Nothing is inlined into or out of a piece, so it is the same code either way."""
    ops, ext, tmpl = load_tables()
    raw = b''.join(struct.pack('>H', w) for w in words)
    crc = zlib.crc32(raw) & 0xFFFFFFFF
    out = [f'// Generated by tools/dsp_recomp.py from {len(words)} DSP words at {base:04x} (CRC-32 {crc:08x}).',
           '// Do not edit: run the tool again. The handlers are the DSP interpreter\'s own',
           '// (runtime/audio/dsp_lle, Dolphin\'s, GPL-2.0-or-later), built against aot/dll_shim, on the',
           '// program\'s DSP state.',
           '#include "dsp_dll_interp.h"',
           '',
           '// (clang\'s statement attribute: inline this call whatever its size heuristics say. Without it',
           '// clang called the handlers out of line with the instruction word, decoding it at run time',
           '// again: 8,082 calls in Sunshine\'s microcode, which made the runs no faster than the',
           '// interpreter\'s own dispatch)',
           '#define AOT_INL [[clang::always_inline]]',
           '',
           'namespace DSP::Aot',
           '{',
           '// (one instruction at a time, as the start and the end of a slice inside a block need it: the',
           '// interpreter\'s Step does it faster than a compiled case per instruction did, which had to',
           '// take the registers over and hand them back for each)',
           f'static bool {name}_Exec(View*) {{ return false; }}',
           '']
    head = out[:out.index('{') + 1]
    ran = run_blocks(words, base, name, ops, ext, tmpl, chunk, apart)
    files = []
    if apart:
        ran, files = ran
    out += ran
    # (the words it was made from: the program matches the part a game uploads against them)
    out.append(f'static const u16 {name}_Words[{len(words)}] = {{')
    for k in range(0, len(words), 16):
        out.append('  ' + ', '.join(f'0x{w:04x}' for w in words[k:k + 16]) + ',')
    out.append('};')
    out += [f'extern const FreeProgram {name}_Program = {{"{name}", 0x{base:04x}, {len(words)}, 0x{crc:08x}u, '
            f'&{name}_Exec, {name}_Words}};',
            f'extern const FreeProgram2 {name}_Program2 = {{{name}_Program, &{name}_Run}};']
    out += ['}  // namespace DSP::Aot', '']
    if apart:
        return ['\n'.join(out), *('\n'.join([*head, *lines, '}  // namespace DSP::Aot', '']) for lines in files)], crc
    return '\n'.join(out), crc


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('code', nargs='?')
    ap.add_argument('--base', default='0')
    ap.add_argument('--name')
    ap.add_argument('--rom', action='store_true', help="the program's free DSP ROM (dsp_roms.inc)")
    ap.add_argument('--chunk', type=int, default=0,
                    help="the run function in pieces of about this many words (quicker to build, see "
                         "run_blocks); 0: one function")
    ap.add_argument('--apart', type=int, default=0, help='so many of these pieces in a file of their own: OUT_1.cpp, OUT_2.cpp, ...')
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
    text, crc = generate(words, base, name, a.chunk, a.apart)
    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    for k, part in enumerate(text if a.apart else [text]):
        with open(f'{os.path.splitext(a.out)[0]}_{k}.cpp' if k else a.out, 'w', encoding='utf-8', newline='\n') as f:
            f.write(part)
    print(f'dsp_recomp: {name}: {len(words)} words at {base:04x}, CRC-32 {crc:08x} -> {a.out}')


if __name__ == '__main__':
    sys.exit(main())
