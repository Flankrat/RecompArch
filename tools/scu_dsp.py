# SPDX-License-Identifier: GPL-3.0-or-later
"""Assembler, disassembler and static recompiler for the Saturn's SCU DSP.

  python tools/scu_dsp.py asm <program.dsp> [--out <words.bin>]        text -> big-endian words
  python tools/scu_dsp.py disasm <words.bin>                           words -> text
  python tools/scu_dsp.py recomp <words.bin|program.dsp> ... --out <file.cpp> [--entry <slot> ...]
  python tools/scu_dsp.py -h

The SCU DSP runs small programs (at most 256 instruction words) that games load for 3D matrix work
and sound decoding. `recomp` turns such programs into C++ ahead of time, as tools/recomp.py does for
PowerPC and tools/dsp_recomp.py for the GameCube/Wii sound DSP.

How: each instruction becomes a call of scudsp::Step (runtime/saturn/scu_dsp.h) with its word as a
constant. That is the interpreter's own function, so the results are the interpreter's; the compiler
folds the decoding and leaves only the work. After an instruction the code goes straight on to the
next one when that is where the DSP goes, and through a switch when it jumped. Only instructions that
can be reached from the entry points are compiled: program RAM often holds the rest of an older
program. Anything else is left to the interpreter, which takes over at any instruction and hands back.
A program is named by its contents, never by an address, because games load many over each other.

Assembly (our own notation): one instruction per line, `label:` and `; comments`. The parallel parts
of one instruction are separated by `|`:

    AD2 | MOV MUL,P | MOV MC0,X | MOV ALU,A | MOV MC1,Y | MOV ALL,MC2

  ALU     NOP AND OR XOR ADD SUB AD2 SR RR SL RL RL8
  X-bus   MOV MUL,P   MOV <ram>,P   MOV <ram>,X        ram: M0-M3, MC0-MC3 (then the counter moves on)
  Y-bus   CLR A   MOV ALU,A   MOV <ram>,A   MOV <ram>,Y
  D1-bus  MOV #imm,<dst>   MOV <ram>|ALL|ALH,<dst>     dst: MC0-MC3 RX PL RA0 WA0 LOP TOP CT0-CT3
  Alone   MVI #imm,<MC0-MC3|RX|PL|RA0|WA0|LOP|PC>[,<cond>]
          JMP [<cond>,]<slot or label>                 cond: Z NZ S NS ZS NZS C NC T0 NT0
          DMA|DMAH D0,<M0-M3|PRG>,<#count|ram>,+<0|4>  from the console (H: the address stays)
          DMA|DMAH <M0-M3>,D0,<#count|ram>,+<0|2|4...128>
          BTM  LPS  END  ENDI  .word <n>
The instruction after a jump still runs.
"""
import argparse
import hashlib
import re
import struct
import sys

SLOTS = 256
ALU = {'NOP': 0, 'AND': 1, 'OR': 2, 'XOR': 3, 'ADD': 4, 'SUB': 5, 'AD2': 6, 'SR': 8, 'RR': 9,
       'SL': 10, 'RL': 11, 'RL8': 15}
RAM = {**{f'M{i}': i for i in range(4)}, **{f'MC{i}': 4 + i for i in range(4)}}
D1_SRC = {**RAM, 'ALL': 9, 'ALH': 10}
D1_DST = {'MC0': 0, 'MC1': 1, 'MC2': 2, 'MC3': 3, 'RX': 4, 'PL': 5, 'RA0': 6, 'WA0': 7, 'LOP': 10,
          'TOP': 11, 'CT0': 12, 'CT1': 13, 'CT2': 14, 'CT3': 15}
MVI_DST = {'MC0': 0, 'MC1': 1, 'MC2': 2, 'MC3': 3, 'RX': 4, 'PL': 5, 'RA0': 6, 'WA0': 7, 'LOP': 10,
           'PC': 12}
COND = {'Z': 0x61, 'NZ': 0x41, 'S': 0x62, 'NS': 0x42, 'ZS': 0x63, 'NZS': 0x43, 'C': 0x64, 'NC': 0x44,
        'T0': 0x68, 'NT0': 0x48}
CONTROL = {'BTM': 0xE0000000, 'LPS': 0xE8000000, 'END': 0xF0000000, 'ENDI': 0xF8000000}


class AsmError(ValueError):
    pass


def _name(table, value):
    return next((k for k, v in table.items() if v == value), None)


def _number(text, labels, lo, hi):
    name = text.lstrip('#')
    if labels and name in labels:
        value = labels[name]
    else:
        try:
            value = int(name, 0)
        except ValueError:
            raise AsmError(f'not a number or label: {text}') from None
    if not lo <= value <= hi:
        raise AsmError(f'{text} is outside {lo}..{hi}')
    return value


def _pick(table, key):
    if key not in table:
        raise AsmError(f'unknown operand {key}')
    return table[key]


def _encode_dma(head, ops):
    if len(ops) != 4 or (ops[0] == 'D0') == (ops[1] == 'D0') or not ops[3].startswith('+'):
        raise AsmError(f'{head} <from>,<to>,<count>,+<step>')
    to_bus = ops[1] == 'D0'
    ram = _pick({'M0': 0, 'M1': 1, 'M2': 2, 'M3': 3} if to_bus else
                {'M0': 0, 'M1': 1, 'M2': 2, 'M3': 3, 'PRG': 4}, ops[0] if to_bus else ops[1])
    steps = [0, 2, 4, 8, 16, 32, 64, 128] if to_bus else [0, None, 4]
    step = _number(ops[3][1:], None, 0, 128)
    if step not in steps:
        raise AsmError(f'no step +{step} in this direction')
    if ops[2].startswith('#'):
        from_ram, count = 0, _number(ops[2], None, 1, 256) & 0xFF
    else:
        from_ram, count = 1, _pick(RAM, ops[2])
    return (0xC0000000 | steps.index(step) << 15 | (head == 'DMAH') << 14 | from_ram << 13 |
            to_bus << 12 | ram << 8 | count)


def _encode_parallel(parts, labels):
    word, used, source = 0, set(), {}
    for part in parts:
        head, _, rest = part.partition(' ')
        ops = [o.strip() for o in rest.split(',')] if rest else []
        if head in ALU and not ops:
            field, bits = 'ALU', ALU[head] << 26
        elif part == 'CLR A':
            field, bits = 'A', 1 << 17
        elif head == 'MOV' and len(ops) == 2 and ops == ['MUL', 'P']:
            field, bits = 'P', 2 << 23
        elif head == 'MOV' and len(ops) == 2 and ops == ['ALU', 'A']:
            field, bits = 'A', 2 << 17
        elif head == 'MOV' and len(ops) == 2 and ops[1] in ('X', 'P', 'Y', 'A'):
            field, src = ops[1], _pick(RAM, ops[0])
            bus, op_at, src_at = ('X', 23, 20) if field in 'XP' else ('Y', 17, 14)
            if source.setdefault(bus, src) != src:
                raise AsmError(f'the {bus}-bus reads one place at a time')
            bits = (4 if field in 'XY' else 3) << op_at | src << src_at
        elif head == 'MOV' and len(ops) == 2:
            field, bits = 'D1-bus', _pick(D1_DST, ops[1]) << 8
            if ops[0].startswith('#'):
                bits |= 1 << 12 | _number(ops[0], labels, -128, 255) & 0xFF
            else:
                bits |= 3 << 12 | _pick(D1_SRC, ops[0])
        else:
            raise AsmError(f'cannot read "{part}"')
        if field in used:
            raise AsmError(f'two operations for {field}')
        used.add(field)
        word |= bits
    return word


def encode(text, labels=None):
    """One instruction's text to its word."""
    parts = [' '.join(p.split()) for p in text.split('|')]
    head, _, rest = parts[0].partition(' ')
    ops = [o.strip() for o in rest.split(',')] if rest else []
    if len(parts) == 1:
        if head == '.word':
            return _number(rest, None, 0, 0xFFFFFFFF)
        if head in CONTROL and not ops:
            return CONTROL[head]
        if head == 'JMP' and len(ops) in (1, 2):
            cond = _pick(COND, ops[0]) << 19 if len(ops) == 2 else 0
            return 0xD0000000 | cond | _number(ops[-1], labels, 0, 255)
        if head == 'MVI' and len(ops) in (2, 3):
            word, bits = 0x80000000 | _pick(MVI_DST, ops[1]) << 26, 25
            if len(ops) == 3:
                word, bits = word | _pick(COND, ops[2]) << 19, 19
            return word | _number(ops[0], labels, -(1 << bits - 1), (1 << bits) - 1) & (1 << bits) - 1
        if head in ('DMA', 'DMAH'):
            return _encode_dma(head, ops)
    return _encode_parallel(parts, labels)


def assemble(text):
    """A program's text to its list of words."""
    labels, lines = {}, []
    for number, raw in enumerate(text.splitlines(), 1):
        line = raw.split(';')[0].strip()
        while m := re.match(r'(\w+):\s*', line):
            if m[1] in labels:
                raise AsmError(f'line {number}: label {m[1]} twice')
            labels[m[1]] = len(lines)
            line = line[m.end():]
        if line:
            lines.append((number, line))
    if len(lines) > SLOTS:
        raise AsmError(f'{len(lines)} instructions; program RAM holds {SLOTS}')
    words = []
    for number, line in lines:
        try:
            words.append(encode(line, labels))
        except AsmError as e:
            raise AsmError(f'line {number}: {e}') from None
    return words


def _signed(value, bits):
    value &= (1 << bits) - 1
    return value - (1 << bits) if value >> bits - 1 else value


def _decode(word):
    kind = word >> 28
    if kind < 4:
        x, y = word >> 23 & 7, word >> 17 & 7
        xs, ys = _name(RAM, word >> 20 & 7), _name(RAM, word >> 14 & 7)
        dst, src = _name(D1_DST, word >> 8 & 15), f'#{_signed(word, 8)}'
        if word >> 13 & 1:
            src = _name(D1_SRC, word & 15)
        alu = _name(ALU, word >> 26 & 15)
        parts = [alu if alu != 'NOP' else '',
                 {2: 'MOV MUL,P', 3: f'MOV {xs},P'}.get(x & 3, ''), f'MOV {xs},X' if x & 4 else '',
                 {1: 'CLR A', 2: 'MOV ALU,A', 3: f'MOV {ys},A'}.get(y & 3, ''),
                 f'MOV {ys},Y' if y & 4 else '', f'MOV {src},{dst}' if word >> 12 & 1 else '']
        return None if alu is None else ' | '.join(p for p in parts if p) or 'NOP'
    if kind in (8, 9, 10, 11):
        dst, cond = _name(MVI_DST, word >> 26 & 15), word >> 19 & 0x7F
        if cond & 0x40:
            return f'MVI #{_signed(word, 19)},{dst},{_name(COND, cond)}'
        return f'MVI #{_signed(word, 25)},{dst}'
    if kind == 12:
        ram, to_bus = word >> 8 & 7, word >> 12 & 1
        bank = 'PRG' if ram == 4 else f'M{ram}'
        count = _name(RAM, word & 7) if word >> 13 & 1 else f'#{(word & 0xFF) or 256}'
        step = 1 << (word >> 15 & (7 if to_bus else 2)) & ~1
        return f'DMA{"H" if word >> 14 & 1 else ""} {f"{bank},D0" if to_bus else f"D0,{bank}"},{count},+{step}'
    if kind == 13:
        cond = word >> 19 & 0x7F
        return f'JMP {_name(COND, cond)},{word & 0xFF}' if cond & 0x40 else f'JMP {word & 0xFF}'
    return _name(CONTROL, word & 0xF8000000) if kind >= 14 else None


def disassemble(word):
    """One word to text that assembles back to it; `.word` for bits the notation has no name for."""
    text = _decode(word)
    try:
        if text and encode(text) == word:
            return text
    except AsmError:
        pass
    return f'.word 0x{word:08X}'


def reachable(words, entries):
    """The slots the DSP can get to from the entry points, the ones after jumps included."""
    # A state is (the slot that runs now, a jump target waiting behind it or None for straight on).
    seen, todo = set(), [(e, None) for e in entries]
    while todo:
        slot, target = state = todo.pop()
        if state in seen or slot >= len(words):
            continue
        seen.add(state)
        word, kind = words[slot], words[slot] >> 28
        after = (slot + 1) % SLOTS if target is None else target
        if kind == 13:
            todo += [(after, word & 0xFF)] + ([(after, None)] if word >> 19 & 0x40 else [])
        elif kind in (8, 9, 10, 11) and word >> 26 & 15 == 12:   # MVI to PC; TOP is the way back
            todo += [(after, word & 0xFF), (after, None)]
        elif kind != 15:
            todo.append((after, None))
            if kind < 4 and word >> 12 & 3 == 1 and word >> 8 & 15 == 11:   # MOV #imm,TOP
                todo.append((word & 0xFF, None))
    return {slot for slot, _ in seen}


def program_name(words, covered):
    h = hashlib.sha1()
    for s in sorted(covered):
        h.update(struct.pack('>BI', s, words[s]))
    return 'scudsp_' + h.hexdigest()[:12]


def emit(programs):
    """C++ for [(words, entries)]; the table is saturn::kScuDspPrograms."""
    out = ['// Generated by tools/scu_dsp.py: do not edit.',
           '#include "saturn/scu_dsp.h"', '', 'namespace saturn {', 'namespace {', '']
    names = []
    for given, entries in programs:
        words = list(given) + [0] * (SLOTS - len(given))
        covered = reachable(given, entries)
        name = program_name(words, covered)
        if name in names:
            continue
        names.append(name)
        lps = {s for s in covered if words[s] & 0xF8000000 == 0xE8000000}
        # after these the next slot is usually the one behind them: go straight there
        straight = {s for s in covered - lps if s + 1 in covered}
        out += [f'void {name}_run(ScuDsp& d)', '{', '    uint64_t n = 0;', 'next:']
        loops = sorted(s + 1 for s in lps if s + 1 in covered)
        out += ['    if (d.next_looped) // LPS: the slot behind it, in its repeating form', '    {',
                '        switch (d.next_slot)', '        {']
        out += [f'        case {s}: n++; if (scudsp::Step(d, 0x{words[s]:08X}u, true)) goto next; goto done;'
                f' // {disassemble(words[s])}' for s in loops]
        out += ['        default: goto done;', '        }', '    }', '    switch (d.next_slot)', '    {']
        for s in sorted(covered):
            label = f's{s}: ' if s - 1 in straight else ''
            out += [f'    case {s}: {label}n++; if (!scudsp::Step(d, 0x{words[s]:08X}u, false)) goto done;'
                    f' // {disassemble(words[s])}',
                    '        ' + (f'if (d.next_slot == {s + 1}) goto s{s + 1}; ' if s in straight else '') + 'goto next;']
        out += ['    default: break;', '    }', 'done:', '    d.n_compiled += n;', '}', '']
        mask = [sum(1 << b for b in range(32) if w * 32 + b in covered) for w in range(8)]
        out += [f'const uint32_t {name}_words[256] = {{']
        out += ['    ' + ' '.join(f'0x{w:08X},' for w in words[i:i + 8]) for i in range(0, SLOTS, 8)]
        out += ['};', f'const ScuDspProgram {name} = {{"{name}",',
                f'    {{{", ".join(f"0x{m:08X}" for m in mask)}}},', f'    {name}_words, {name}_run}};', '']
    out += ['} // namespace', '', 'extern const ScuDspProgram* const kScuDspPrograms[];',
            'extern const unsigned kScuDspProgramCount;', 'const ScuDspProgram* const kScuDspPrograms[] = {']
    out += [f'    &{n},' for n in names]
    out += ['    nullptr};', f'const unsigned kScuDspProgramCount = {len(names)};', '', '} // namespace saturn', '']
    return '\n'.join(out)


def load(path):
    if path.endswith('.dsp'):
        with open(path, encoding='utf-8') as f:
            return assemble(f.read())
    with open(path, 'rb') as f:
        data = f.read()
    if not data or len(data) % 4 or len(data) > SLOTS * 4:
        raise AsmError(f'{path}: not a program (1 to 256 big-endian 32-bit words)')
    return list(struct.unpack(f'>{len(data) // 4}I', data))


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('mode', choices=('asm', 'disasm', 'recomp'))
    ap.add_argument('files', nargs='+')
    ap.add_argument('--out')
    ap.add_argument('--entry', type=lambda s: int(s, 0), action='append', help='slots a program starts at (default 0)')
    a = ap.parse_args(argv)
    if a.mode == 'recomp' and not a.out:
        ap.error('recomp needs --out')
    try:
        programs = [load(f) for f in a.files]
    except (AsmError, OSError) as e:
        sys.exit(f'scu_dsp: {e}')
    if a.mode == 'recomp':
        with open(a.out, 'w', encoding='utf-8', newline='\n') as f:
            f.write(emit([(w, a.entry or [0]) for w in programs]))
    elif a.mode == 'asm' and a.out:
        with open(a.out, 'wb') as f:
            f.write(b''.join(struct.pack(f'>{len(w)}I', *w) for w in programs))
    else:
        for w in (w for p in programs for w in p):
            print(f'{w:08X}' if a.mode == 'asm' else f'{disassemble(w):60} ; {w:08X}')


if __name__ == '__main__':
    main()
