# SPDX-License-Identifier: GPL-3.0-or-later
"""Finds the code in a program: which addresses are functions, what blocks each has, where its
jump tables lead.

Nothing here has to be complete or certain. Code that isn't found is interpreted, noted and
handed in as an entry of the next build; bytes wrongly taken for code are compiled and never
run. So the finder may guess where a guess is cheap, as long as what it does write is a correct
translation of the bytes.

  prog = Program(variant, [Piece(base, data)], entries).find()
  prog.functions   [Function], in address order; no block belongs to two of them
"""
import bisect
import struct

from . import isa


class Piece:
    """Bytes of the program at the address they run at.
    relocs: for a module the console loads wherever there is room, {address: (kind, target)} of
    every field the loader changes, given for `base`. kind 'hi', 'lo', '16' (the low half too),
    '26' (j, jal) or '32' (a word of data); target: the full address (for 'lo' and '16' its low
    half is enough). The bytes needn't be relocated yet: the fields are filled in here."""

    def __init__(self, base, data, name='main', relocs=None):
        self.base, self.data, self.name, self.relocs = base, bytes(data), name, relocs
        self.end = base + len(self.data) // 4 * 4


RELOC_FIELD = {'hi': 0xFFFF, 'lo': 0xFFFF, '16': 0xFFFF, '26': 0x3FFFFFF, '32': 0xFFFFFFFF}


def fields_of(insn):
    """The kinds of relocation the instruction can have."""
    if insn.flow in ('jump', 'call'):
        return ('26',)
    if insn.op == 'lui':
        return ('hi',)
    return ('lo', '16') if insn.row.form in ('t,s,imm', 't,s,uimm') or insn.mem else ()


def reloc_value(kind, target):
    """What the loader writes into the field."""
    if kind == 'hi':
        target = target + 0x8000 >> 16   # (its other half is added as a signed number)
    elif kind == '26':
        target >>= 2
    return target & RELOC_FIELD[kind]


def goes_always(insn):
    """Whether nothing follows the instruction and its delay slot: `j`, `jr`, and the branch compilers
    write for a near jump (beq zero, zero; bgez zero)."""
    return insn.flow in ('jump', 'jump_reg') or (insn.flow == 'branch' and not insn.writes and not insn.reads
                                                 and insn.op in ('beq', 'bgez', 'blez'))


def has_stray_bits(insn):
    """A `jr` or `jalr` no compiler writes: to register 0, or with bits set in fields it doesn't have. The
    processor runs it all the same; where the finder only guesses, it says "this is data"."""
    if insn.op == 'jr':
        return insn.rs == 0 or insn.word & 0x001FFFC0 != 0
    return insn.op == 'jalr' and (insn.rs == 0 or insn.word & 0x001F07C0 != 0)


def _blood():
    """The bridge to the lifter in Blood, which does the same much faster (tools/blood_mips.py), or None."""
    try:
        import blood_mips
    except ImportError:     # (without it Python does the work)
        return None
    return blood_mips


class Block:
    """Straight code: `insns`, then how it ends.
    kind 'branch' / 'jump' / 'call' / 'jump_reg' / 'call_reg': the last two instructions are the
         jump and its delay slot; `target` its fixed target, `table` a jump_reg's known ones
    kind 'next': runs on into `next` (another block starts there, or the console has to look at
         interrupts, `sync`, or the finder can't say what the next word is)
    kind 'trap': ends with an instruction that always raises an exception
    kind 'eret': ends with a return from an exception"""
    __slots__ = ('start', 'insns', 'kind', 'target', 'table', 'next', 'sync')

    def __init__(self, start):
        self.start, self.insns, self.kind = start, [], 'next'
        self.target, self.table, self.next, self.sync = None, (), start, False

    @property
    def end(self):
        return self.start + 4 * len(self.insns)


class Function:
    def __init__(self, start):
        self.start, self.blocks = start, {}

    def ranges(self):
        """[(lo, hi)] of the bytes its blocks were made from, joined where they touch."""
        out = []
        for b in sorted(self.blocks.values(), key=lambda b: b.start):
            if out and b.start <= out[-1][1]:   # (a delay slot can be a block's start too)
                out[-1][1] = max(out[-1][1], b.end)
            else:
                out.append([b.start, b.end])
        return [tuple(r) for r in out]


class Program:
    """imports: {address of a stub: (library, number)}, the functions of the console's system that the
    program calls through stubs in itself. When a piece has relocs, all pieces of the program move
    together, by one distance."""

    def __init__(self, variant, pieces, entries, max_block=256, imports=None):
        self.variant, self.pieces, self.max_block = variant, sorted(pieces, key=lambda p: p.base), max_block
        self.imports = dict(imports or {})
        self.moves = any(p.relocs is not None for p in self.pieces)
        self.relocs = {}
        self.entries = [e for e in entries if self.is_code_address(e)]
        self.functions = []
        self._insns = {}
        self._inside = {}   # function start -> addresses in it that only data leads to (see _scan)
        self._judged = {}   # address -> what _sound said
        self._fmt = '<I' if variant.little else '>I'
        for p in self.pieces:
            self._fill_in(p)

    def _fill_in(self, piece):
        data = bytearray(piece.data)
        for a, (kind, target) in (piece.relocs or {}).items():
            at = a - piece.base
            if not 0 <= at <= len(data) - 4 or at & 3:
                raise ValueError(f'a relocation that is not a whole word of its piece: {a:08x}')
            w, = struct.unpack_from(self._fmt, data, at)
            struct.pack_into(self._fmt, data, at, w & ~RELOC_FIELD[kind] | reloc_value(kind, target))
            self.relocs[a] = (kind, target)
        piece.data = bytes(data)

    # ---- reading ----
    def word(self, addr):
        for p in self.pieces:
            if p.base <= addr < p.end and not addr & 3:
                return struct.unpack_from(self._fmt, p.data, addr - p.base)[0]
        return None

    def is_code_address(self, addr):
        return not addr & 3 and any(p.base <= addr < p.end for p in self.pieces)

    def insn(self, addr):
        """The instruction at addr; None where there is none (not in the program, a word the table
        has no row for, or the stub of an import: what is there is the console's)."""
        if addr not in self._insns:
            w = self.word(addr)
            i = None if w is None or addr in self.imports else isa.decode(w, self.variant, addr)
            if i and self.moves and i.flow in ('jump', 'call') and addr not in self.relocs:
                i = None   # a jump to a fixed address out of code that moves: the interpreter's
            if i and addr in self.relocs and self.relocs[addr][0] not in fields_of(i):
                i = None   # the loader changes something this instruction doesn't have: data
            self._insns[addr] = i
        return self._insns[addr]

    # ---- finding ----
    def find(self, scan=True):
        """Functions from the entries, from calls and code pointers in what they reach, and (scan)
        from the words between them that look like the start of a function."""
        blood = _blood()
        made = blood and blood.find(self, scan)
        if made is not None and not blood.blood_run.checking():
            self.functions = made
            return self
        self._find(scan)
        if made is not None:
            blood.same_functions(self.functions, made)
        return self

    def _find(self, scan):
        starts, seen = set(self.entries), set()
        while True:
            while starts - seen:
                for start in sorted(starts - seen):
                    seen.add(start)
                    for b in self._walk(start).values():
                        if b.kind == 'call' and self.is_code_address(b.target):
                            starts.add(b.target)
                        for a in self._code_pointers(b):
                            starts.add(a)
            if not scan:
                break
            more, grown = self._scan(seen)
            more -= seen
            if grown:   # (what the new parts of known functions call and point at)
                seen -= grown
            elif not more:
                break
            starts |= more
        self._build(sorted(seen))

    def _walk(self, start, limit=20000):
        """The blocks reached from start without following calls (cut at each other's starts)."""
        blocks, todo = {}, [start, *self._inside.get(start, ())]
        while todo and len(blocks) < limit:
            a = todo.pop()
            if a in blocks or self.insn(a) is None:
                continue
            b = blocks[a] = self._block(a)
            todo += [x for x in self.successors(b) if x not in blocks]
        return blocks

    def successors(self, b):
        """Addresses the block goes to inside its function."""
        out = []
        if b.kind == 'branch':
            out = [b.target] if goes_always(b.insns[-2]) else [b.target, b.end]
        elif b.kind == 'jump':
            out = [b.target]
        elif b.kind == 'jump_reg':
            out = list(b.table)
        elif b.kind in ('call', 'call_reg', 'next'):
            out = [b.end]
        elif b.kind == 'trap' and b.insns[-1].op == 'syscall':
            out = [b.end]   # (the system's handler comes back after it)
        return [a for a in out if self.is_code_address(a)]

    def _block(self, start, stops=()):
        b = Block(start)
        a = start
        while True:
            i = self.insn(a)
            if i is None or (b.insns and a in stops) or len(b.insns) >= self.max_block:
                break
            if i.has_slot:
                slot = self.insn(a + 4)
                if slot is None or slot.has_slot:
                    break   # a branch in a delay slot, or no instruction: the interpreter's
                b.insns += [i, slot]
                b.kind, b.target = i.flow, i.target
                b.sync = slot.flow == 'sync'
                if i.flow == 'jump_reg':
                    b.table = self.jump_table(a, i.rs)
                return b
            b.insns.append(i)
            a += 4
            if i.flow in ('trap', 'eret'):
                b.kind, b.next = i.flow, a
                return b
            if i.flow == 'sync':
                b.sync = True
                break
        b.next = a
        return b

    # ---- jump tables ----
    def jump_table(self, jr, reg, look_back=24, most=1024):
        """The targets of `jr reg`, when the code before it loads reg from a table at a fixed
        address:  lui b, hi / addu b, b, index / lw reg, lo(b) / jr reg
        (or the base built with lui + addiu). The bound of the switch isn't needed: the table is
        read as long as its words are code addresses near the jump. A wrong entry costs a few
        bytes, never a wrong jump (the code compares the register)."""
        if reg == 31:
            return ()
        load = None
        hi = {}
        a = jr - 4
        first = max(jr - 4 * look_back, 0)
        base = None
        while a >= first:
            i = self.insn(a)
            if i is None:
                break
            if load is None:
                if (i.delayed | i.writes) >> reg & 1:
                    if i.op != 'lw':
                        return ()
                    load = i
                    want = {i.rs}
            else:
                hit = i.writes & sum(1 << r for r in want)
                if hit:
                    if i.op == 'lui':
                        base = (i.uimm << 16) + sum(hi.values()) + load.imm & 0xFFFFFFFF
                        break
                    if i.op == 'addiu':
                        want.discard(i.rt)
                        want.add(i.rs)
                        hi[a] = i.imm
                    elif i.op == 'addu':   # base + index, either way round: follow both
                        want.discard(i.rd)
                        want |= {i.rs, i.rt}
                    elif i.op == 'sll':    # that one is the index
                        want.discard(i.rd)
                    else:
                        return ()
            a -= 4
        if base is None or base & 3:
            return ()
        out = []
        while len(out) < most:
            t = self.word(base + 4 * len(out))
            if t is None or not self.is_code_address(t) or abs(t - jr) > 0x20000 or self.insn(t) is None:
                break
            out.append(t)
        return tuple(out)

    # ---- guesses ----
    def _code_pointers(self, b):
        """Addresses of functions the block builds with lui + addiu / ori (callbacks)."""
        hi = {}
        for i in b.insns:
            if i.op == 'lui':
                hi[i.rt] = i.uimm << 16
            else:
                if i.op in ('addiu', 'ori') and i.rs in hi:
                    a = (hi[i.rs] + i.imm if i.op == 'addiu' else hi[i.rs] | i.uimm) & 0xFFFFFFFF
                    if self._looks_like_start(a):
                        yield a
                for r in list(hi):
                    if (i.writes | i.delayed) >> r & 1:
                        del hi[r]

    def _looks_like_start(self, a):
        """Whether a function may start at a: it makes room on the stack, or follows the end of
        another (a jump that always goes and its slot, then perhaps padding), and its first block is code."""
        if not self.is_code_address(a) or self.insn(a) is None or self._is_padding(a):
            return False
        w = self.word(a)
        makes_room = w >> 16 == 0x27BD and w & 0x8000           # addiu sp, sp, -n
        if not makes_room:
            back = a - 4
            while self.word(back) == 0:
                back -= 4
            # (the slot itself may be a zero word: then `back` is the jump)
            if not any(i and goes_always(i) for i in (self.insn(back), self.insn(back - 4))):
                return False
        return self._sound(a)

    def _is_padding(self, a):
        """Zero words are instructions that do nothing; a run of them isn't a function."""
        return all(self.word(a + 4 * n) == 0 for n in range(4))

    def _sound(self, start):
        """Whether what is reached from start is code all the way (data hits an impossible word
        soon). Asked for every pointer in the data, so each answer is kept and has to come soon."""
        if start not in self._judged:
            self._judged[start] = self._reads_as_code(start)
        return self._judged[start]

    def _reads_as_code(self, start, blocks=64, straight=1024):
        if self._is_padding(start):
            return False
        seen, todo = {}, [(start, 0)]
        while todo and len(seen) < blocks:
            a, before = todo.pop()   # (before: instructions since the last jump)
            if a in seen or self.insn(a) is None:
                continue
            b = seen[a] = self._block(a)
            if not b.insns or any(has_stray_bits(i) for i in b.insns):
                return False
            before += len(b.insns)
            if b.kind != 'next':
                before = 0
            elif before >= straight or (not b.sync and self.insn(b.next) is None):
                return False
            if any(i.target is not None and not self.is_code_address(i.target) for i in b.insns):
                return False
            todo += [(x, before) for x in self.successors(b)]
        return True

    def _scan(self, seen):
        """(new starts, known functions that got larger). When a function has a jump through a register
        whose table wasn't recognised (compilers work its address out far away from it, before a loop),
        words of data that point behind the function's start, before the next one, are taken for the
        cases of that switch. If one is a function after all, it is still compiled, as a part of this."""
        covered, starts, open_ended = set(), sorted(seen), set()
        for n, s in enumerate(starts):
            after = starts[n + 1] if n + 1 < len(starts) else 1 << 32
            for b in self._walk(s).values():
                covered.update(range(b.start, b.end, 4))
                if s <= b.start < after and b.kind == 'jump_reg' and not b.table and b.insns[-2].rs != 31:
                    open_ended.add(s)
        found, grown = set(), set()
        words = []
        for p in self.pieces:
            for a in range(p.base, p.end, 4):
                if a in covered:
                    continue
                w = self.word(a)
                if w >> 16 == 0x27BD and w & 0x8000 and self._looks_like_start(a):
                    found.add(a)
                elif self.is_code_address(w) and w not in covered:
                    words.append(w)
        if found:
            return found, grown   # (words of data come last: most are the switches of functions still to be found)
        for w in sorted(set(words)):
            k = bisect.bisect_right(starts, w) - 1
            if k >= 0 and starts[k] in open_ended:
                inside = self._inside.setdefault(starts[k], set())
                if w not in inside and self._sound(w):   # (each word once: that is what makes find() end)
                    inside.add(w)
                    grown.add(starts[k])
            elif self._looks_like_start(w):
                found.add(w)
        return found, grown

    # ---- the result ----
    def _build(self, starts):
        """Gives every block to one function: the first (by address) that reaches it without
        running into another function's start. Blocks are cut where another begins."""
        start_set = set(starts)
        owner, leaders = {}, {}
        for f in starts:
            todo = [f, *self._inside.get(f, ())]
            while todo:
                a = todo.pop()
                if a in owner or (a != f and a in start_set) or self.insn(a) is None:
                    continue
                owner[a] = f
                b = self._block(a)
                leaders[a] = b
                todo += self.successors(b)
        order = sorted(owner)
        functions = {}
        for n, a in enumerate(order):
            stop = order[n + 1] if n + 1 < len(order) else None
            b = leaders[a]
            if stop is not None and stop < b.end:
                b = self._block(a, {stop})   # (a block that starts in this one's delay slot: both keep it)
            if b.insns:
                functions.setdefault(owner[a], Function(owner[a])).blocks[a] = b
        self.functions = [functions[f] for f in sorted(functions)]

    def function_at(self, addr):
        starts = [f.start for f in self.functions]
        k = bisect.bisect_right(starts, addr) - 1
        return self.functions[k] if k >= 0 else None
