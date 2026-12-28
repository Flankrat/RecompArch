# SPDX-License-Identifier: GPL-3.0-or-later
"""Turns a PlayStation Vita game into C++: its main program and every library it brings.

    python tools/vita/recompile.py GAME OUT [--missed FILE]

GAME: a VPK, or a game's folder (container.py). OUT gets code/ with the C++ files of tools/arm/emit_functions.py
and game.cpp (runtime/vita/vita_game.h: what the runtime has to know),
memory/ with the program as it lies in memory when it starts, and report.json. Compile the C++ with
-std=c++20 -frounding-math -ffp-contract=off -fno-math-errno and runtime/ in the include path. It is one ArmModule, vita_program.

How the pieces find each other. The console decides where a library goes when it loads it, and no program may count on
an address. So this puts each one at a place of its own when the game is built, and all of them are recompiled
together: a call from one to another is then a plain call. Each function a program takes from elsewhere has a
small stub in it that the console's loader fills in. Here the stub becomes
    a jump      if one of the game's own libraries offers the function
    a call to the system (SVC) with a number, else. report.json says which function each number is

--missed: places a run went to that nobody had found, one hex address per line, bit 0 set for Thumb code.
"""
import argparse
import importlib.util
import json
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.dirname(HERE)]
import relocations                                                   # noqa: E402
from arm import emit_functions, flow, isa                            # noqa: E402
from container import ET_SCE_RELEXEC, BadFile, Refused, open_package  # noqa: E402
from module import DEFAULT_BASE, Module                              # noqa: E402

# (under a name of its own: tools/ps3 has a survey.py too, and Python keeps one module per name)
_spec = importlib.util.spec_from_file_location('vita_survey', os.path.join(HERE, 'survey.py'))
survey = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(survey)

HEADER = 'vita/cpu/vita_code.h'
FIRST_CALL = 0x100              # numbers of system functions start here: Thumb's own SVC ends at 0xFF
END = 0xE0000000                # programs go below this
APART = 0x10000                 # libraries begin at multiples of this
SVC, BX_LR, LDR_PC = 0xEF000000, 0xE12FFF1E, 0xE51FF004      # svc #n; bx lr; ldr pc, [pc, #-4] (the word behind it)
_POINTERS = (relocations.ABS32, relocations.TARGET1, relocations.MOVW, relocations.THM_MOVW)


def place(package):
    """-> [(path in the game, Module)], the main program first, no two in the same memory"""
    out, taken = [], []
    programs = [('eboot.bin', package.main), *sorted(package.libraries.items())]
    at = DEFAULT_BASE
    for path, program in sorted(programs, key=lambda p: p[1].type == ET_SCE_RELEXEC):      # (those with fixed addresses first)
        movable = program.type == ET_SCE_RELEXEC
        while True:
            m = Module(program, at if movable else None)
            first, last = min(m.bases), max(b + len(i) for b, i in zip(m.bases, m.images))
            clash = [end for start, end in taken if first < end and start < last]
            if not clash:
                break
            if not movable:
                raise BadFile(f'{path} wants the same memory as another program')
            at = max(clash) + APART - 1 & -APART
        if last > END:
            raise BadFile("the game's programs don't fit in the console's memory")
        taken.append((first, last))
        out.append((path, m))
    return sorted(out, key=lambda p: (p[0] != 'eboot.bin', p[0]))


def link(modules):
    """Fills in the stubs. -> [Import] of the functions the system has to provide, by number from FIRST_CALL on"""
    offered = {}
    for _, m in modules:
        for e in m.exports:
            if e.library:
                offered.setdefault((e.library_nid, e.nid), e.address)
    numbers, calls = {}, []
    for path, m in modules:
        for i in m.imports:
            n = next((k for k, b in enumerate(m.bases) if m.executable[k] and b <= i.stub and i.stub + 8 <= b + len(m.images[k])), None)
            if n is None or i.stub & 3:
                raise BadFile(f'{path}: the stub of a function lies where no code is')
            key = i.library_nid, i.nid
            if key in offered:
                words = LDR_PC, offered[key]
            else:
                if key not in numbers:
                    numbers[key] = FIRST_CALL + len(calls)
                    calls.append(i)
                words = SVC | numbers[key], BX_LR
            struct.pack_into('<II', m.images[n], i.stub - m.bases[n], *words)
    return calls


def pairs(data):
    """The addresses a program without a relocation list makes with a MOVW and a MOVT (the lower and the upper half of a register, close behind
    each other, other instructions between them). Bytes that are something else can look so: the finder judges what lies there"""
    out = set()
    lows = {}                       # Thumb: register -> (where, value)
    halves = struct.unpack(f'<{len(data) // 2}H', data[:len(data) & ~1])
    for at in range(len(halves) - 1):
        first, second = halves[at], halves[at + 1]
        if first & 0xFB70 != 0xF240 or second & 0x8000:
            continue
        value, to = (first & 15) << 12 | (first >> 10 & 1) << 11 | (second >> 12 & 7) << 8 | second & 255, second >> 8 & 15
        if not first & 0x80:
            lows[to] = at, value
        elif to in lows and at - lows[to][0] <= 32:
            out.add(value << 16 | lows[to][1])
    lows = {}
    for at, (word,) in enumerate(struct.iter_unpack('<I', data[:len(data) & ~3])):
        if word >> 28 == 15 or word & 0x0FB00000 != 0x03000000:
            continue
        value, to = (word >> 16 & 15) << 12 | word & 0xFFF, word >> 12 & 15
        if not word & 0x00400000:
            lows[to] = at, value
        elif to in lows and at - lows[to][0] <= 16:
            out.add(value << 16 | lows[to][1])
    return out


def find_code(modules, missed=()):
    """-> flow.Program of all of them together"""
    segments, entries, hints, fixed = [], [], set(), False
    for _, m in modules:
        parts = [s for s in m.program.segments if s.type == 1]
        for part, image, base in zip(parts, m.images, m.bases):
            data = bytes(image[:len(part.data)])
            if data:
                segments.append(flow.Segment(base, data, code=part.executable, constant=not part.flags & 2))
        entries += [e.address for e in m.exports] + ([m.start] if m.start else [])
        if not m.movable:
            fixed = True
            for part, image in zip(parts, m.images):
                if part.executable:
                    hints |= pairs(bytes(image[:len(part.data)]))
        # Every address the program holds is in its relocation list. Which of them are functions, the finder sees for itself
        for r in m.relocations:
            if r.kind in _POINTERS and r.to_segment < len(m.bases) and m.executable[r.to_segment]:
                hints.add(m.bases[r.to_segment] + r.to_offset)
    image = flow.Image(segments)
    certain = [(v & ~1, bool(v & 1)) for v in [*entries, *missed]]
    entries = [e for e in dict.fromkeys(certain) if image.is_code(e[0])]
    program = flow.discover(image, entries, isa.V7A, pointers=fixed, hints=sorted(hints))
    # A thread's function often goes round for ever, and then a compiler needn't save where it would return to. The finder leaves out what only
    # a pointer says and looks like that: it might be data. Here the program itself names the place as an address of code, so it is believed
    finder, endless = flow.Finder(image, isa.V7A), []
    for value in sorted(hints):
        key = value & ~1, bool(value & 1)
        if key in program.refused and finder.plausible(*key) is None and finder.endless:
            endless.append(key)
    return flow.discover(image, entries + endless, isa.V7A, pointers=fixed, hints=sorted(hints)) if endless else program


def recompile(package, out, missed=(), header=HEADER, embed=False):
    """-> what report.json says. embed: the programs' bytes will be linked to the code (tools/build_vita_game.py)"""
    modules = place(package)
    calls = link(modules)
    program = find_code(modules, missed)
    report = emit_functions.write(program, os.path.join(out, 'code'), emit_functions.Options(header=header, name='vita_program', leaves=True))
    os.makedirs(os.path.join(out, 'memory'), exist_ok=True)
    table, listed = survey.load_table(), []
    for number, (path, m) in enumerate(modules):
        parts = []
        for k, (part, image, base) in enumerate(zip([s for s in m.program.segments if s.type == 1], m.images, m.bases)):
            name = f'{number}_{k}.bin'
            with open(os.path.join(out, 'memory', name), 'wb') as f:
                f.write(image[:len(part.data)])
            parts.append({'address': base, 'size': len(image), 'file': name, 'stored': len(part.data), 'writable': bool(part.flags & 2)})
        listed.append({'path': path, 'name': m.name, 'start': m.start, 'segments': parts, 'variablesMissing': m.variables})
    result = {'title': package.info.get('TITLE', ''), 'titleId': package.title_id, 'modules': listed,
              'systemFunctions': [{'number': FIRST_CALL + n, 'library': i.library, 'nid': i.nid, 'name': table[i.nid].name if i.nid in table else ''}
                                  for n, i in enumerate(calls)],
              'files': [*report.files, 'game.cpp'], 'functions': report.functions, 'instructions': report.instructions,
              'computedJumpsLeftOpen': len(report.unknown), 'pathsWithoutCode': len(report.bad), 'placesNotCompiled': len(report.missing),
              'decidedByLooks': len(report.guesses), 'leftOut': sum(thumb for _, thumb in program.refused), 'codeBytes': sum(len(s.data) for s in program.image.segments if s.code), 'reachedBytes': program.bytes_of_code()}
    write_game(os.path.join(out, 'code', 'game.cpp'), result, embed)
    with open(os.path.join(out, 'report.json'), 'w', encoding='utf-8', newline='\n') as f:
        json.dump(result, f, indent=1)
        f.write('\n')
    return result


def write_game(path, result, embed=False):
    """game.cpp: result as a VitaGame. Names come from the game's file, so only their harmless characters are taken.
    embed: segment n's bytes are at vita_segment_<n>"""
    plain = lambda text: ''.join(c for c in text if c.isascii() and (c.isalnum() or c == '_'))
    modules = result['modules']
    listed = [s for m in modules for s in m['segments']]
    segments = [f'    {{0x{s["address"]:08x}u, 0x{s["size"]:x}u, "{s["file"]}", {str(s["writable"]).lower()}'
                + (f', vita_segment_{n}, 0x{s["stored"]:x}u' if embed else '') + '},' for n, s in enumerate(listed)]
    outside = [f'extern "C" const uint8_t vita_segment_{n}[];' for n in range(len(listed))] if embed else []
    starts = [f'0x{m["start"]:08x}u' for m in [*modules[1:], modules[0]] if m['start']]
    imports = [f'    {{0x{f["number"]:x}u, 0x{f["nid"]:08x}u, "{plain(f["library"])}", "{plain(f["name"])}"}},' for f in result['systemFunctions']]
    with open(path, 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(['// Written by tools/vita/recompile.py. Do not edit', '#include "vita/vita_game.h"', '', *outside,
                           'static const VitaSegment segments[] = {', *segments, '};', f'static const uint32_t starts[] = {{{", ".join(starts) or "0"}}};',
                           'static const VitaImport imports[] = {', *(imports or ['    {0, 0, "", ""},']), '};', 'extern const VitaGame vita_game;',
                           f'const VitaGame vita_game = {{segments, {len(segments)}, starts, {len(starts)}, imports, {len(imports)}}};', '']))


def read_missed(path):
    with open(path, encoding='utf-8') as f:
        return [int(line.split('#')[0], 16) for line in f if line.split('#')[0].strip()]


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('game')
    ap.add_argument('out')
    ap.add_argument('--missed', metavar='FILE')
    args = ap.parse_args(argv)
    try:
        r = recompile(open_package(args.game), args.out, read_missed(args.missed) if args.missed else ())
    except (BadFile, Refused) as e:
        print(e, file=sys.stderr)
        return 1
    print(f'{r["title"]}: {len(r["modules"])} programs, {r["functions"]} functions, {r["instructions"]} instructions, {len(r["systemFunctions"])} system functions; '
          f'{r["reachedBytes"]} of {r["codeBytes"]} bytes reached, {r["computedJumpsLeftOpen"]} jumps open, {r["pathsWithoutCode"]} paths without code, {r["placesNotCompiled"]} places not compiled')
    return 0


if __name__ == '__main__':
    sys.exit(main())
