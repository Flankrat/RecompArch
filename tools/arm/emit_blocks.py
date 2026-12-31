# SPDX-License-Identifier: GPL-3.0-or-later
"""Writes ARM and Thumb code as C that can be entered and left between any two instructions, with
every instruction's time counted. For consoles whose games depend on exact timing and whose
interrupts may come anywhere (Game Boy Advance, Nintendo DS). For code that needs neither, there is
emit_functions.py.

  code = Code(read16, read32, arch)       read16/32(address) -> value or None: the program's memory
  code.take(program)                      everything flow.discover() found
  code.follow([(address, thumb), ..])     more places that are known to be code
  for group in code.groups(limit):        instructions that reach each other without calls
      text = emit(code, group, names)     one C function; emit_all(code, groups): all of them

An instruction may only be run where the console really is at that moment, so an address wrongly taken
for code costs space and does no harm.

What the C is written with (the console's header defines it, as macros; Game Boy Advance:
runtime/gameboy/gba_abi.h), beside the macros of semantics.py:

  ARM_FUNCTION(name)  ARM_ENTER(thumb)
  ARM_NEXT(address)            before every instruction: leaves if the console has something to do
  ARM_SKIP()                   its condition doesn't hold
  ARM_BEGIN(pc)  ARM_END()     around one that runs: starts and books its time
  ARM_LDM(address, list, before, down), ARM_STM(...)      -> the moved address; PC lands in ARM_R(15)
  ARM_COST_SHIFT()  ARM_COST_MULTIPLY(factor, extra, signed)
  ARM_JUMP_TO(address)         a jump that is taken; the code goes on right behind it
  ARM_JUMP(value)  ARM_JUMP_X(value)      a jump to a computed address (X: bit 0 chooses the state); leaves
  ARM_TAIL(name, entry)        on in another compiled function
  ARM_LEAVE(address)           no compiled code there
  ARM_STEP(address)            the console's interpreter runs this instruction, then the function is left

A console of which semantics.Context.turned_loads isn't true overrides BlockContext.
"""
from arm import isa, semantics
from arm.isa import LR, PC

CALLS = ('call', 'callx', 'computed-call')


class BlockContext(semantics.Context):
    turned_loads = True

    def goto(self, value, thumb):
        raise AssertionError('jumps to fixed addresses are written by emit()')

    def goto_value(self, value, switches):
        # (as it stands: what becomes of its lowest bits is the console's business)
        return f'ARM_JUMP{"_X" if switches else ""}({value});'


def name_of(address, thumb):
    return f'f_{address:08x}{"t" if thumb else ""}'


def label_of(address):
    return f'L{address:08X}'


def needs_interpreter(insn):
    """Instructions left to the console's interpreter: the ones that change the processor's mode or call the
    system, and the ones no compiler writes"""
    if insn.op in ('MSR', 'SVC', 'SWP', 'SWPB', 'COP', 'UNDEF', 'BKPT'):
        return True
    if not insn.regular:
        if insn.op in isa.COMPARES and insn.word >> 16 and insn.word >> 12 & 15 == PC:
            return True     # ARM's old CMPP, TEQP and kin: they put the saved status back, so the mode changes
        # (arithmetic with PC beside a shift by a register: what it does is known, semantics.py)
        return insn.op not in isa.DATA_OPS or insn.rd == PC or insn.rs == PC
    return bool(insn.mem and insn.mem.user) or insn.op == 'MRS' and bool(insn.imm)


class Code:
    """Single instructions by address and state. The two halves of a Thumb BL stay apart: an interrupt
    can come between them."""

    def __init__(self, read16, read32, arch):
        self.read16, self.read32, self.arch = read16, read32, arch
        self.insns = {False: {}, True: {}}
        self.known = {False: {}, True: {}}     # word -> its description, worked out once (it never changes, and most words come often)

    def __len__(self):
        return len(self.insns[False]) + len(self.insns[True])

    def counts(self):
        """How many ARM and Thumb instructions"""
        return len(self.insns[False]), len(self.insns[True])

    def at(self, address, thumb):
        if address & (1 if thumb else 3):
            return None
        word = (self.read16 if thumb else self.read32)(address)
        if word is None:
            return None
        known = self.known[thumb]
        if word not in known:
            known[word] = isa.decode(word, thumb, self.arch)
        return known[word]

    def _add(self, address, thumb):
        insn = self.at(address, thumb)
        if insn is not None:
            self.insns[thumb][address] = insn
        return insn

    def take(self, program):
        for f in program.functions.values():
            for address, size in f.spans():
                step = 2 if f.thumb else 4
                insns = self.insns[f.thumb]
                for k in range(0, size, step):
                    if address + k not in insns:
                        self._add(address + k, f.thumb)

    def target(self, address, thumb):
        """Where a jump or call with a fixed target goes -> (address, thumb), or None"""
        insn = self.insns[thumb].get(address)
        if insn is None:
            return None
        if insn.op == 'BL_SUFFIX':
            before = self.insns[True].get(address - 2)
            if before is None or before.op != 'BL_PREFIX':
                return None
            return address + 2 + before.imm + insn.imm & 0xFFFFFFFF, True
        return isa.target_of(insn, address, thumb)

    @staticmethod
    def goes_on(insn):
        """Whether the instruction behind it can be the next one (calls come back there later)"""
        return insn.cond != isa.ALWAYS or insn.flow in (None, 'exception')

    def follow(self, places):
        """Adds what can be reached from these places; a place that is no instruction is skipped"""
        todo = list(places)
        while todo:
            address, thumb = todo.pop()
            if address in self.insns[thumb]:
                continue
            insn = self._add(address, thumb)
            if insn is None:
                continue
            to = self.target(address, thumb)
            if insn.op == 'BL_PREFIX' and address + 2 in self.insns[True]:     # (its second half was reached first, on its own)
                to = self.target(address + 2, True)
            if to:
                todo.append(to)
            if self.goes_on(insn) or insn.flow in CALLS:
                todo.append((address + insn.size, thumb))

    def groups(self, limit):
        """[(thumb, [address, ...])]: at most `limit` instructions each. A cut costs a little time and
        nothing else."""
        out = []
        for thumb in (False, True):
            insns = self.insns[thumb]
            parent = {a: a for a in insns}

            def root(a):
                while parent[a] != a:
                    parent[a] = parent[parent[a]]
                    a = parent[a]
                return a
            for a, insn in insns.items():
                near = [a + insn.size] if self.goes_on(insn) or insn.flow in CALLS else []
                if insn.flow == 'jump':
                    near += [t for t, s in [self.target(a, thumb)] if s is thumb]
                for t in near:
                    if t in parent:
                        parent[root(t)] = root(a)
            found = {}
            for a in sorted(insns):
                found.setdefault(root(a), []).append(a)
            for g in found.values():
                out += [(thumb, g[k:k + limit]) for k in range(0, len(g), limit)]
        return sorted(out, key=lambda g: (g[1][0], g[0]))


def places_of(groups, name=name_of):
    """(address, thumb) -> (its function's name, the entry's number)"""
    return {(a, thumb): (name(g[0], thumb), i) for thumb, g in groups for i, a in enumerate(g)}


def emit(code, group, places, context=BlockContext, name=name_of):
    """One group as a C function. places: places_of() of all groups"""
    thumb, addresses = group
    inside = {a: k for k, a in enumerate(addresses)}
    ctx = context(code.arch, thumb)
    out = [f'ARM_FUNCTION({name(addresses[0], thumb)})', '{', f'    ARM_ENTER({int(thumb)});', '    switch (at)', '    {']
    out += [f'    case {k}: goto {label_of(a)};' for a, k in inside.items()]
    out += ['    default: return;', '    }']

    def go(to, state):
        """The way on to an address the processor stands at already, or is about to run on to"""
        if state is thumb and to in inside:
            return f'goto {label_of(to)};'
        known = places.get((to, state))
        return f'ARM_TAIL({known[0]}, {known[1]});' if known else None

    for k, a in enumerate(addresses):
        insn = code.insns[thumb][a]
        at = f'0x{a:08x}u'
        out.append(f'{label_of(a)}: ARM_NEXT({at});')
        if needs_interpreter(insn):
            out.append(f'    ARM_STEP({at});')
            continue
        body = _body(code, insn, a, thumb, ctx, go)
        test = semantics.condition(insn.cond)
        leaves = insn.cond == isa.ALWAYS and insn.flow is not None
        body = [f'ARM_BEGIN({ctx.address(isa.reads_pc_as(a, thumb))});', *body] + ([] if insn.flow else ['ARM_END();'])
        if test:
            out.append(f'    if (!({test})) ARM_SKIP(); else {{ {" ".join(body)} }}')
        else:
            out.append(f'    {{ {" ".join(body)} }}')
        after = a + insn.size
        if not leaves and (k + 1 == len(addresses) or addresses[k + 1] != after):
            out.append(f'    {go(after, thumb) or f"ARM_LEAVE(0x{after & 0xFFFFFFFF:08x}u);"}')
    out.append('}')
    return '\n'.join(out) + '\n'


def emit_all(code, groups, name=name_of):
    """emit() of every group -> [C function]. The Blood program does this work where it can (tools/blood_arm.py)"""
    import blood_arm

    def python():
        places = places_of(groups, name)
        return [emit(code, group, places, name=name) for group in groups]
    return blood_arm.blocks(code, groups, name, python) or python()


_MULTIPLY = {'MUL': (0, 1), 'MLA': (1, 1), 'UMULL': (1, 0), 'SMULL': (1, 1), 'UMLAL': (2, 0), 'SMLAL': (2, 1)}


def _body(code, insn, at, thumb, ctx, go):
    op = insn.op
    if op in ('LDM', 'STM'):
        return _block(insn, ctx)
    if op in ('B', 'BL', 'BL_SUFFIX'):
        target = code.target(at, thumb)
        after = at + insn.size | int(thumb)
        lines = []
        if op == 'BL_SUFFIX':
            # (its first half may have been run long ago, or not at all: the register decides)
            lines = [f'const uint32_t to = ARM_R({LR}) + {insn.imm}u;', f'ARM_R({LR}) = {ctx.address(after)};', 'ARM_JUMP_TO(to);']
            way = target and go(*target)
            return lines + ([f'if (to == {ctx.address(target[0])}) {way}'] if way else []) + ['return;']
        if op == 'BL':
            lines = [f'ARM_R({LR}) = {ctx.address(after)};']
        return lines + [f'ARM_JUMP_TO({ctx.address(target[0])});', go(*target) or 'return;']
    lines = []
    if insn.shift and insn.shift[1] is None:
        lines = ['ARM_COST_SHIFT();']
    if op in _MULTIPLY:
        extra, is_signed = _MULTIPLY[op]
        lines = [f'ARM_COST_MULTIPLY(ARM_R({insn.rs}), {extra}, {is_signed});']
    return lines + semantics.emit(insn, at, ctx)


def _block(insn, ctx):
    m, held = insn.mem, insn.reglist >> insn.rn & 1
    call = f'ARM_{"STM" if m.store else "LDM"}(ARM_R({insn.rn}), 0x{insn.reglist:x}u, {int(m.index)}, {int(not m.add)})'
    if m.writeback and (m.store or not held):
        lines = [f'const uint32_t moved = {call};', f'ARM_R({insn.rn}) = moved;']
    else:
        lines = [f'(void){call};']
    if insn.flow:
        lines.append(ctx.goto_value(f'ARM_R({PC})', ctx.vary.pc_load_switches))
    return lines
