# SPDX-License-Identifier: GPL-3.0-or-later
"""Writes the functions flow.py found as C++, one C++ function each. For consoles that need speed more
than exact timing between two instructions (Nintendo 3DS, PlayStation Vita). How the functions work
together is told in runtime/arm/arm_functions.h.

  write(program, folder, Options(header='n3ds/cpu/n3ds_code.h', name='game'))

writes  code.h           every function's declaration
        code_000.cpp ..  the functions, some thousand instructions to a file, to compile side by side
        table.cpp        `extern const ArmModule <name>;`: where each function can be entered
and returns a Report. Files whose contents wouldn't change are left alone, so a build recompiles only
what is new.

Registers are local variables here. Two things are worked out for that, function by function:
  * which registers may have changed since the state in memory was last right (those are written back
    before a call and on leaving);
  * which of the flags N Z C V anybody still reads. That is followed through calls and returns of
    the whole program, because a flag that is set for nobody costs time. A call through a pointer is
    taken to follow ARM's calling standard, where flags mean nothing across it; exact_flags=True
    turns that off, for a program found to do otherwise.
"""
import os
import re
from collections import namedtuple
from dataclasses import dataclass, field

from arm import isa, semantics
from arm.isa import ALWAYS

ALL_FLAGS = 15
_FLAG = {'N': 8, 'Z': 4, 'C': 2, 'V': 1}
_REG = re.compile(r'ARM_R\((\d+)\)( = (?!=))?')
_FLAGS = re.compile(r'ARM_([NZCV])\b( = (?!=))?')
SAVE, LOAD = '@SAVE@', '@LOAD@'
_TICK = re.compile('@TICK:([0-9a-f]{8})@')         # (leaves=True: looks at the time before a jump back to that address)
# unknown: computed jumps nobody could explain; bad: where a path met no instruction; missing: places code goes to that
# aren't compiled; guesses: what flow.py decided by its looks, not by proof. Each a list of (function, address, ...)
# refused: addresses a value points to that begin like a function and were left out all the same
# written: (address, who) of words among the code that code writes to. Those are read while the program runs; where one is found,
# others may be written through a pointer, which nobody can see here: then Options.fold_constants=False is the safe way
Report = namedtuple('Report', 'functions instructions files unknown bad missing guesses refused written')


@dataclass
class Options:
    header: str                     # the console's header, included by every file
    name: str = 'arm_program'       # the ArmModule's name
    movable: bool = False           # can be loaded anywhere: addresses count from the module's start
    number: int = -1                # (movable) its place in ArmCode::bases
    start: int = 0                  # (movable) the address the image gives the module's start
    fold_constants: bool = True     # words in constant segments are read now, not while the game runs
    exact_flags: bool = False       # see above
    leaves: bool = False            # threads share one host stack: see c->leave in runtime/arm/arm_functions.h
    comments: bool = False          # the instruction beside its C++
    per_file: int = 6000            # instructions


@dataclass
class _Step:
    """An instruction as C++, before anybody knows what must be saved"""
    lines: list
    test: str
    reads: int = 0          # registers
    writes: int = 0
    flags_read: int = 0
    flags_set: int = 0      # for certain
    flags_maybe: int = 0
    syncs: bool = False     # the state in memory is right behind it
    call: object = None     # ('known', key), ('unknown',)
    leaves: list = field(default_factory=list)      # ('known', key), ('return',), ('unknown',)
    next: list = field(default_factory=list)        # addresses inside the function


def name_of(key):
    return f'f_{key[0]:08x}{"t" if key[1] else ""}'


class _Context(semantics.Context):
    def __init__(self, arch, thumb, image, options):
        super().__init__(arch, thumb)
        self.image, self.o = image, options
        self.replaced = None            # how the current instruction leaves, if not by ARM_GOTO

    def address(self, value):
        value &= 0xFFFFFFFF
        if self.o.movable:
            return f'(base + 0x{value - self.o.start & 0xFFFFFFFF:x}u)'
        return f'0x{value:08x}u'

    def literal(self, address):
        if self.o.movable or not self.o.fold_constants:
            return None
        v = self.image.read(address, 4, constant=True)
        return None if v is None else f'0x{v:08x}u'

    def goto(self, value, thumb):
        if self.replaced:
            return self.replaced(value, thumb)
        return f'{{ {SAVE} c->r[15] = {_with_bit(value, thumb)}; return; }}'


def _with_bit(value, thumb):
    if thumb == '0':
        return f'({value})'
    return f'(({value}) | 1u)' if thumb == '1' else f'(({value}) | ({thumb}))'


class _Function:
    def __init__(self, f, program, options, known):
        self.f, self.program, self.o, self.known = f, program, options, known
        self.ctx = _Context(program.arch, f.thumb, program.image, options)
        self.order = sorted(f.code)
        self.leaders = {f.entry} | f.labels
        self.returns = sorted(f.doors)  # places inside it that can be entered: these, and the ones behind calls
        self.steps = {}
        self.tops = set()               # (leaves) where loops begin, and where a call that chooses by a table comes back to
        for a in self.order:
            insn = f.code[a]
            after = f.next(a)
            if (a in f.calls or a in f.links or insn.flow == 'computed-call' or options.leaves and insn.op == 'SVC') and a + insn.size in f.code and a + insn.size not in f.doors:
                self.returns.append(a + insn.size)
        self.leaders.update(self.returns)
        for k, a in enumerate(self.order):
            after = f.next(a)
            jumps = f.code[a].flow not in (None, 'exception')      # (a jump that is taken doesn't run what is behind it)
            if after in f.code and (jumps or k + 1 == len(self.order) or self.order[k + 1] != after):
                self.leaders.add(after)
        self.cost = self._costs()
        for a in self.order:
            self.steps[a] = self._step(a)
        self.returns += sorted(self.tops - set(self.returns) - {f.entry})
        self.saved_flags = 0            # flags somebody reads after this function returned (the program decides)
        self.real_saved = 0             # the same without the guess behind lost calls (see flags_at_entry)

    # ---- one instruction ----
    def _costs(self):
        """How many instructions run from each leader to the next"""
        cost, at = {}, None
        for a in self.order:
            if a in self.leaders or at is None or self.f.next(before) != a:
                at = a
                self.leaders.add(a)
            cost[at] = cost.get(at, 0) + 1
            before = a
        return cost

    def _back(self, a, to):
        """What a jump back does first: others may want their turn"""
        if to > a:
            return ''
        if not self.o.leaves:
            return 'ARM_TICK(); '
        self.tops.add(to)
        return f'@TICK:{to:08x}@ '

    def _enter(self, key):
        """Go on in another function for good"""
        c = _with_bit(self.ctx.address(key[0]), str(int(key[1])))
        return f'{{ {SAVE} ARM_TAIL({name_of(key)}, {c}); }}' if key in self.known else f'{{ {SAVE} ARM_TAIL_TO({c}); }}'

    def _step(self, a):
        f, ctx, insn = self.f, self.ctx, self.f.code[a]
        s = _Step([], semantics.test(insn))
        after = a + insn.size
        back = _with_bit(ctx.address(after), str(int(f.thumb)))
        state = str(int(f.thumb))
        if a in f.calls:
            to = f.calls[a]
            s.call = ('known', to) if to in self.known else ('unknown',)
            run = f'{name_of(to)}(c, 0);' if to in self.known else f'arm_call(c, {_with_bit(ctx.address(to[0]), str(int(to[1])))});'
            s.lines = [f'ARM_R(14) = {back};', f'{SAVE} {run}']
            if a in f.tables:
                s.lines += [LOAD, self._switch(a, 'c->r[15] & ~1u', None)]
                s.next = list(f.tables[a])
                if self.o.leaves:           # (the function called may be left, and comes back later by itself)
                    self.tops.update(to for to in s.next if to in f.code)
            elif a in f.lost:       # (taken for a call that never comes back. If it does, the run ends there and says where)
                s.lines += ['return;']
            else:
                s.lines += [f'if (c->r[15] != {back}) return;', LOAD]
            s.syncs = True
        elif insn.flow == 'computed-call' and insn.op == 'BLX_REG' or a in f.links:
            came_back = 'return;' if a in f.lost else f'if (c->r[15] != {back}) return; {LOAD}'
            called = lambda value: f'{SAVE} arm_call(c, {value}); {came_back}'
            if a in f.links:
                ctx.replaced = lambda value, thumb: f'{{ {called(_with_bit(value, thumb))} }}'
                s.lines = semantics.emit(insn, a, ctx)
                ctx.replaced = None
            else:
                s.lines = [f'{{ const uint32_t t = {self._register(insn.rm, a)}; ARM_R(14) = {back}; {called("(t & 1u ? t : t & ~3u)")} }}']
            s.call, s.syncs = ('unknown',), True
        elif a in f.tails and a not in f.fixed:     # (what flow.py worked out is for finding code: the jump itself is computed)
            s.lines = [f'ARM_R(14) = {back};'] * (a in f.far) + [self._enter(f.tails[a])]
            s.leaves.append(('known', f.tails[a]) if f.tails[a] in self.known else ('unknown',))
        elif insn.flow == 'jump' or a in f.far:
            to = isa.target_of(insn, a, f.thumb)[0]
            if to in f.code:
                s.lines = [f'{self._back(a, to)}goto L_{to:08x};']
                s.next = [to]
            else:                   # (no instruction is there: the run ends, and says where)
                s.lines = [f'{{ {SAVE} c->r[15] = {_with_bit(ctx.address(to), state)}; return; }}']
                s.leaves.append(('unknown',))
            if a in f.far:          # (a call by its form: it leaves the address behind it in LR, though nobody goes back there)
                s.lines.insert(0, f'ARM_R(14) = {back};')
        elif a in f.backs:
            s.lines = semantics.emit(insn, a, ctx)
            s.leaves.append(('return',))
        elif a in f.tables:
            ctx.replaced = lambda value, thumb: self._switch(a, value, thumb)
            s.lines = semantics.emit(insn, a, ctx)
            ctx.replaced = None
            s.next = list(f.tables[a])
            s.leaves += [('unknown',), *(('known', to) for to in f.cuts.get(a, ()) if to in self.known)]
        elif insn.flow in ('computed', 'table'):
            ctx.replaced = lambda value, thumb: f'{{ {SAVE} ARM_TAIL_TO({_with_bit(value, thumb)}); }}'
            s.lines = semantics.emit(insn, a, ctx)
            ctx.replaced = None
            s.leaves.append(('known', f.tails[a]) if f.tails.get(a) in self.known else ('unknown',))
            s.leaves += [('known', to) for to in f.cuts.get(a, ()) if to in self.known]
        else:
            s.lines = semantics.emit(insn, a, ctx)
            if insn.ext in ('v5te', 'v6k') and self.o.movable:         # (extensions write PC-relative addresses as numbers)
                s.lines = [line.replace(f'0x{a + 8:08x}u', ctx.address(a + 8)) for line in s.lines]
            if insn.flow == 'return':
                s.leaves.append(('return',))
        text = '\n'.join(s.lines)
        for n, assigned in _REG.findall(text):
            if assigned:
                s.writes |= 1 << int(n)
            else:
                s.reads |= 1 << int(n)
        for n, assigned in _FLAGS.findall(text):
            if assigned:
                s.flags_set |= _FLAG[n]
            else:
                s.flags_read |= _FLAG[n]
        for n in _FLAGS.findall(s.test or ''):
            s.flags_read |= _FLAG[n[0]]
        for n in _REG.findall(s.test or ''):
            s.reads |= 1 << int(n[0])
        if 'ARM_CPSR()' in text:
            s.flags_read = ALL_FLAGS
        if 'ARM_SET_CPSR(' in text:
            s.flags_maybe = ALL_FLAGS
        if s.test:
            s.flags_maybe, s.flags_set = s.flags_maybe | s.flags_set, 0
        if 'ARM_SWI(' in text:          # the system reads and writes the registers
            if self.o.leaves:
                s.lines = [f'c->r[15] = {back};'] + s.lines + ['if (c->leave) return;']
            s.lines = [SAVE] + s.lines + [LOAD]
            s.syncs = True
        elif 'ARM_UNDEF(' in text:      # (never comes back, but whoever looks at the crash wants to see them)
            s.lines = [line.replace('ARM_UNDEF(', SAVE + ' ARM_UNDEF(') for line in s.lines]
        onward = f.next(a)
        if onward is not None:
            if a in f.falls:
                s.leaves.append(('known', f.falls[a]) if f.falls[a] in self.known else ('unknown',))
            else:
                s.next.append(onward)
        return s

    def _register(self, n, a):
        return self.ctx.address(isa.reads_pc_as(a, self.f.thumb)) if n == isa.PC else f'ARM_R({n})'

    def _switch(self, a, value, thumb):
        """Go to one of a table's targets. thumb None: the value is in c->r[15] and the state is saved"""
        start = self.o.start if self.o.movable else 0
        cases = ' '.join(f'case 0x{t - start & 0xFFFFFFFF:08x}u: {self._back(a, t)}goto L_{t:08x};'
                         for t in self.f.tables[a] if t in self.f.code)
        moved = f'({value}) - base' if self.o.movable else value
        lost = 'return;' if thumb is None else f'{SAVE} ARM_TAIL_TO({_with_bit(value, thumb)});'
        return f'switch ({moved}) {{ {cases} default: {lost} }}'

    # ---- what must be kept ----
    def flags_at_entry(self, entry_of, returned, guess=True):
        """Follows the flags backwards. entry_of(key): the flags a function reads before setting them;
        returned(key, flags): called for flags read after a call. -> flags read by this one's caller's values
        guess=True: the analysis the C++ is written from. A call taken for one that never comes back (f.lost) counts as if
          all flags were read behind it, should it come back after all. Its result goes to self.live and self.live_after.
        guess=False: only what code really reads, without that guess (self.real_live, self.real_saved). Only this one tells
          every function about flags read behind a call through a pointer: the guess's ALL_FLAGS flows backwards into
          the code above a lost call, and in every newlib program (exit(): `blx r3` to the cleanup hook, then `bl _exit`)
          it would make every function keep all four flags (review of #191, FIX-1).
          For that call only the flags that this function's own instructions read behind it, before the next call or the
          function's end, count (`inner`). Flags that go on through a later call's entry or through the return to this
          function's caller come from the may-liveness of compiled code (a conditional instruction that reads a flag only one
          path sets; a call sets no flag here, so that flag reaches the function's entry and its callers). Counted, they made
          every function of a big newlib program (own.3dsx, 2,379 functions) keep C through `blx r3; mov r0, r4; bl dtor`.
          A hand-written function that hands a pointer callee's flags on further than its own instructions needs exact_flags"""
        live = {a: 0 for a in self.order}       # before each instruction
        inner = {a: 0 for a in self.order}      # (guess=False) read by this function's instructions before the next call or end
        live_after = {}
        exact = ALL_FLAGS if self.o.exact_flags else 0
        saved = self.saved_flags if guess else self.real_saved
        changed = True
        while changed:
            changed = False
            for a in reversed(self.order):
                s = self.steps[a]
                after = mine = 0
                for n in s.next:
                    after |= live.get(n, 0)
                    mine |= inner.get(n, 0)
                for kind, *key in s.leaves:
                    after |= entry_of(key[0]) if kind == 'known' else saved | exact
                if guess and a in self.f.lost:  # (should it come back after all, the run may go on behind it: whatever flags it left are read there)
                    after = ALL_FLAGS
                before = after & ~s.flags_set | s.flags_read
                mine_before = mine & ~s.flags_set | s.flags_read      # (leaving the function adds nothing to it)
                if s.call:
                    before |= entry_of(s.call[1]) if s.call[0] == 'known' else exact
                    mine_before = s.flags_read      # (whatever is read behind a call: that call's own answer)
                    if after and s.call[0] == 'known':
                        returned(s.call[1], after)
                    elif mine and not guess and not self.o.exact_flags and a not in self.f.calls:
                        # A call through a pointer whose answer the code behind it reads in the flags (hand-written; no compiler
                        # does that): nobody knows which function it is, so every function keeps those flags for its caller.
                        # (A direct call to an address that isn't one of the functions is left out: it is none of them)
                        returned(None, mine)
                live_after[a] = after
                if before != live[a] or mine_before != inner[a]:
                    live[a], inner[a] = before, mine_before
                    changed = True
        if guess:
            self.live, self.live_after = live, live_after
        else:
            self.real_live = live
        return live[self.f.entry]

    def _dirty(self):
        """Forwards: which registers (bits 0-14) and flags (bits 16-19) may differ from memory -> before each step"""
        dirty = {a: 0 for a in self.order}
        todo = list(reversed(self.order))
        queued = set(todo)
        while todo:
            a = todo.pop()
            queued.discard(a)
            s = self.steps[a]
            changed = s.writes | (s.flags_set | s.flags_maybe) << 16
            out = dirty[a] | changed
            if s.syncs:
                out = dirty[a] if s.test else 0     # (a call that isn't made syncs nothing)
            for n in s.next:
                if n in dirty and out | dirty[n] != dirty[n]:
                    dirty[n] |= out
                    if n not in queued:
                        queued.add(n)
                        todo.append(n)
        return dirty

    # ---- all together ----
    def write(self, entry_of):
        f, out = self.f, []
        used = used_flags = 0
        for s in self.steps.values():
            used |= s.reads | s.writes
            used_flags |= s.flags_read | s.flags_set | s.flags_maybe
        registers = [n for n in range(15) if used >> n & 1]
        flags = [n for n in 'NZCV' if used_flags & _FLAG[n]]
        load = ' '.join([f'r{n} = c->r[{n}];' for n in registers])
        entry = self.live[f.entry]
        inside = 0
        for a in self.returns:
            inside |= self.live[a]

        out.append(f'void {name_of(f.key)}(ArmCtx* c, uint32_t at)')
        out.append('{')
        out.append('    int32_t k = 0;')
        if self.o.movable:
            out.append(f'    const uint32_t base = c->code->bases[{self.o.number}];')
        if registers:
            out.append('    uint32_t ' + ', '.join(f'r{n} = c->r[{n}]' for n in registers) + ';')
        if flags:
            out.append('    uint32_t ' + ', '.join(f'f{n} = {f"c->{n.lower()}" if (entry | inside) & _FLAG[n] else "0"}' for n in flags) + ';')
        start = self.o.start if self.o.movable else 0
        if self.returns:
            out.append('    if (at) switch (at)')
            out.append('    {')
            out += [f'    case 0x{a - start & 0xFFFFFFFF:08x}u: goto L_{a:08x};' for a in self.returns]
            out.append('    default: __builtin_unreachable();')
            out.append('    }')
        else:
            out.append('    (void)at;')
        if self.order[0] != f.entry:
            out.append(f'    goto L_{f.entry:08x};')
            self.leaders.add(f.entry)
        dirty = self._dirty()
        listed = self._flag_loads(flags)
        for k, a in enumerate(self.order):
            s = self.steps[a]
            if a in self.leaders:
                out.append(f'L_{a:08x}: k += {self.cost[a]};')
            save = self._save(dirty[a], s, entry_of, lost=a in f.lost)
            lines = [line.replace(SAVE, save).replace(LOAD, load + listed(s, a)) for line in s.lines]
            lines = [_TICK.sub(lambda m: self._look(int(m[1], 16), dirty[a] | s.writes), line) for line in lines if line.strip()]
            note = ''
            if self.o.comments:
                from arm import text
                note = f'   // {a:08x} {text.text(f.code[a], a, f.thumb, False)}'
            if s.test:
                if len(lines) == 1:
                    out.append(f'    if ({s.test}) {{ {lines[0]} }}{note}')
                else:
                    out += [f'    if ({s.test}) {{{note}'] + ['    ' + line for line in lines] + ['    }']
            else:
                out += ['    ' + line for line in lines[:1]] if not note else [f'    {lines[0] if lines else ""}{note}']
                out += ['    ' + line for line in lines[1:]]
            onward = f.next(a)
            if onward is None:
                continue
            if a in f.falls:
                out.append('    ' + self._enter(f.falls[a]).replace(SAVE, self._save(self._after(dirty[a], s), s, entry_of, fall=True)))
            elif onward not in f.code:
                state = _with_bit(self.ctx.address(onward), str(int(f.thumb)))
                out.append(f'    {{ {self._save(self._after(dirty[a], s), s, entry_of, fall=True)} c->r[15] = {state}; return; }}')
            elif k + 1 == len(self.order) or self.order[k + 1] != onward:
                out.append(f'    goto L_{onward:08x};')
        out.append('}')
        return '\n'.join(out)

    def _look(self, to, dirty):
        """ARM_TICK with the registers in *c when time is up, and a way out"""
        kept = self._stores(dirty, self.live[to] | self.saved_flags)
        return (f'c->ticks -= k; k = 0; if (__builtin_expect(c->ticks < 0, 0)) {{ {kept} '
                f'c->r[15] = {_with_bit(self.ctx.address(to), str(int(self.f.thumb)))}; c->code->tick(c); if (c->leave) return; }}')

    @staticmethod
    def _stores(dirty, flags):
        return ' '.join([f'c->r[{n}] = r{n};' for n in range(15) if dirty >> n & 1] +
                        [f'c->{n.lower()} = (uint8_t)f{n};' for n in 'NZCV' if flags & _FLAG[n] and dirty >> 16 & _FLAG[n]])

    @staticmethod
    def _after(dirty, s):
        if s.syncs:
            return dirty if s.test else 0
        return dirty | s.writes | (s.flags_set | s.flags_maybe) << 16

    def _flag_loads(self, flags):
        def loads(s, a):
            wanted = self.live_after[a]
            return ''.join(f' f{n} = c->{n.lower()};' for n in flags if wanted & _FLAG[n])
        return loads

    def _save(self, dirty, s, entry_of, fall=False, lost=False):
        """Everything that must be in memory when the function is left here"""
        dirty |= 0 if fall else s.writes
        wanted = 0
        if s.call:
            wanted = (entry_of(s.call[1]) if s.call[0] == 'known' else 0) | (ALL_FLAGS if self.o.exact_flags or lost else 0)
        elif s.syncs:
            wanted = ALL_FLAGS
        for kind, *key in s.leaves:
            wanted |= entry_of(key[0]) if kind == 'known' else self.saved_flags | (ALL_FLAGS if self.o.exact_flags else 0)
        # flags read after the call go through memory too: the function called may set them
        if s.syncs:
            for n in s.next:
                wanted |= self.live.get(n, 0)
        return ' '.join(filter(None, [self._stores(dirty, wanted), 'c->ticks -= k; k = 0;']))


def _settle_flags(functions):
    """Which flags cross function borders, until nothing changes. Twice: first only what code really reads
    (flags_at_entry guess=False: that one tells every function about flags read behind a call through a pointer),
    then, starting from that, with the guess behind lost calls: what the C++ is written from"""
    callers = {}
    for key, w in functions.items():
        for to in w.f.leaves_to():
            callers.setdefault(to, set()).add(key)
    _settle(functions, callers, 'real_saved', guess=False)
    for w in functions.values():
        w.saved_flags |= w.real_saved
    return _settle(functions, callers, 'saved_flags', guess=True)


def _settle(functions, callers, saved, guess):
    """One round of _settle_flags; saved: the attribute of _Function that `returned` fills"""
    entry = {key: 0 for key in functions}
    todo = list(functions)
    waiting = set(todo)

    def again(key):
        if key in functions and key not in waiting:
            waiting.add(key)
            todo.append(key)

    def returned(key, flags):
        """Somebody reads these after `key` came back: it and whatever it ends in must keep them. key None: a function nobody
        knows (a call through a pointer): then all of them"""
        if key is None:
            for k in functions:
                returned(k, flags)
            return
        w = functions.get(key)
        if w is None or getattr(w, saved) | flags == getattr(w, saved):
            return
        setattr(w, saved, getattr(w, saved) | flags)
        again(key)
        for a, s in w.steps.items():
            for kind, *to in s.leaves:
                if kind == 'known':
                    returned(to[0], flags)

    while todo:
        key = todo.pop()
        waiting.discard(key)
        now = functions[key].flags_at_entry(lambda k: entry.get(k, 0), returned, guess)
        if now != entry[key]:
            entry[key] = now
            for c in callers.get(key, ()):
                again(c)
    return entry


def _put(path, text):
    """Writes a file unless it already says that"""
    try:
        with open(path, encoding='utf-8') as f:
            if f.read() == text:
                return
    except OSError:
        pass
    with open(path, 'w', encoding='utf-8', newline='\n') as f:
        f.write(text)


def python_write(program, folder, options):
    """write()'s files, all of it in Python -> their names, code.h left out"""
    known = program.functions
    functions = {key: _Function(known[key], program, options, known) for key in sorted(known)}
    entry = _settle_flags(functions)
    head = '// Written by RecompArch from a game\'s own code. Not to be passed on.\n'
    declare = [head + '#pragma once', f'#include "{options.header}"']
    declare += [f'void {name_of(key)}(ArmCtx* c, uint32_t at);' for key in functions]
    _put(os.path.join(folder, 'code.h'), '\n'.join(declare) + '\n')
    files, body, size = [], [], 0

    def flush():
        nonlocal body, size
        if body:
            name = f'code_{len(files):03}.cpp'
            _put(os.path.join(folder, name), head + '#include "code.h"\n\n' + '\n\n'.join(body) + '\n')
            files.append(name)
            body, size = [], 0

    entries = {}
    for key, w in functions.items():
        body.append(w.write(lambda k: entry.get(k, 0)))
        size += len(w.order)
        if size >= options.per_file:
            flush()
        base = options.start if options.movable else 0
        entries[key[0] - base | int(key[1])] = f'{{0x{key[0] - base | int(key[1]):08x}u, 0, {name_of(key)}}},'
    flush()
    for key, w in functions.items():
        base = options.start if options.movable else 0
        for a in w.returns:
            entries.setdefault(a - base | int(key[1]), f'{{0x{a - base | int(key[1]):08x}u, 0x{a - base:08x}u, {name_of(key)}}},')
    end = max((s.end for s in program.image.segments), default=0) - (options.start if options.movable else 0)
    table = [head + '#include "code.h"', '', 'static const ArmEntry entries[] = {', *(entries[a] for a in sorted(entries)), '};',
             f'extern const ArmModule {options.name};',
             f'const ArmModule {options.name} = {{"{options.name}", entries, {len(entries)}, 0x{end:x}u, {options.number if options.movable else -1}}};']
    _put(os.path.join(folder, 'table.cpp'), '\n'.join(table) + '\n')
    return [*files, 'table.cpp']


def write(program, folder, options):
    """The Blood program does this work where it can (tools/blood_arm.py); python_write() is what it is tested against."""
    import blood_arm
    os.makedirs(folder, exist_ok=True)
    texts = blood_arm.write(program, options, lambda: python_write(program, folder, options), folder)
    if texts is None:
        files = python_write(program, folder, options)
    else:
        for name, text in texts:
            _put(os.path.join(folder, name), text)
        files = [name for name, _ in texts if name != 'code.h']
    # leftovers of an earlier, larger program
    for old in os.listdir(folder):
        if re.fullmatch(r'code_\d+\.cpp', old) and old not in files:
            os.remove(os.path.join(folder, old))
    functions = program.functions.values()
    return Report(len(functions), sum(f.size() for f in functions), files,
                  sorted((f.entry, a) for f in functions for a in f.unknown),
                  sorted((f.entry, a, why) for f in functions for a, why in f.bad.items()),
                  sorted((key[0], to[0]) for to, who in program.missing.items() for key in who),
                  sorted((f.entry, a, why) for f in functions for a, why in f.guesses.items()),
                  sorted(program.refused),
                  sorted((to, a) for to, who in program.written.items() for a in who))
