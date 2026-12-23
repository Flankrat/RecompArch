# SPDX-License-Identifier: GPL-3.0-or-later
"""Turns a Nintendo 3DS program into C++: the main program and every code module it can load.

  recomparch_n3ds_unpack GAME FOLDER          takes the game file apart (tools/n3ds_unpack)
  python tools/n3ds/recompile.py FOLDER OUT [--missed FILE]

FOLDER holds program.json and the pieces it names. OUT gets one folder per program or module, with
the C++ files of tools/arm/emit_functions.py, and report.json. Compile them with -std=c++20
-frounding-math -ffp-contract=off -fno-math-errno and runtime/ in the include path; each folder gives one
ArmModule, named in the report.

--missed: places a run went to that nobody had found, one per line: `ADDRESS` for the main program,
`NUMBER ADDRESS` for a module (its number in the report; counted from the module's start). Hex, bit 0 set
for Thumb code. The runtime writes such a file; the next build then has them.
"""
import argparse
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from arm import emit_functions, flow, isa  # noqa: E402
from n3ds import modules  # noqa: E402

HEADER = 'n3ds/cpu/n3ds_code.h'


def read_missed(path):
    """-> {module number, 0 for the main program: [address]}"""
    out = {}
    with open(path, encoding='utf-8') as f:
        for line in f:
            words = line.split('#')[0].split()
            if words:
                out.setdefault(int(words[0]) if len(words) > 1 else 0, []).append(int(words[-1], 16))
    return out


def _entry(value):
    return value & ~1, bool(value & 1)


def _segment(folder, part, **kind):
    with open(os.path.join(folder, part['file']), 'rb') as f:
        data = f.read()
    return flow.Segment(part['address'], data, **kind)


def recompile_main(folder, info, out, description=None, missed=()):
    """The main program. description: its .crs, read by modules.py, if it has modules"""
    segments = [_segment(folder, info['text'], code=True), _segment(folder, info['readOnly'], constant=True), _segment(folder, info['data'])]
    image = flow.Image([s for s in segments if s.data], description.patched if description else ())
    entries = [_entry(info['entry']), *map(_entry, description.exports if description else ()), *map(_entry, missed)]
    program = flow.discover(image, [e for e in entries if image.is_code(e[0])], isa.V6K)
    return program, emit_functions.write(program, out, emit_functions.Options(header=HEADER, name='n3ds_main', leaves=True))


def recompile_module(module, number, out, missed=()):
    """A module: code for wherever it is loaded"""
    parts = {modules.CODE: dict(code=True), modules.READ_ONLY: dict(constant=True)}
    segments = [flow.Segment(at, module.data[at:at + size], **parts[kind]) for at, size, kind in module.segments if size and kind in parts]
    image = flow.Image(segments, module.patched)
    entries = [_entry(v) for v in [*module.exports, *missed]]
    program = flow.discover(image, [e for e in entries if image.is_code(e[0])], isa.V6K, pointers=False, hints=module.pointers)
    options = emit_functions.Options(header=HEADER, name=f'n3ds_module_{number}', movable=True, number=number, leaves=True)
    return program, emit_functions.write(program, out, options)


def _numbers(program, report, name):
    code = sum(len(s.data) for s in program.image.segments if s.code)
    return {'name': name, 'functions': report.functions, 'instructions': report.instructions, 'files': report.files,
            'codeBytes': code, 'reachedBytes': program.bytes_of_code(), 'computedJumpsLeftOpen': len(report.unknown), 'pathsWithoutCode': len(report.bad),
            'placesNotCompiled': len(report.missing), 'decidedByLooks': len(report.guesses),
            'leftOut': [f'{a | t:x}' for a, t in report.refused],       # (begins like a function, but not all of it like code)
            'foundBy': {why: sum(1 for w in program.found_by.values() if w == why) for why in ('entry', 'call', 'table', 'pointer', 'gap')}}


def recompile(folder, out, missed=None, say=lambda text: None):
    """-> what report.json says"""
    with open(os.path.join(folder, 'program.json'), encoding='utf-8') as f:
        info = json.load(f)
    missed = missed or {}
    description, found = None, []
    for m in info.get('modules', []):
        with open(os.path.join(folder, m['file']), 'rb') as f:
            data = f.read()
        is_main = m['name'].lower().endswith('.crs')
        try:
            module = modules.read(data, main_program=is_main)
        except modules.BadModule as e:
            say(f'{m["name"]}: left out, {e}')
            continue
        if module.odd:
            say(f'{m["name"]}: relocations of a kind nobody has seen used: {sorted(module.odd)}')
        if is_main:
            description = module
        else:
            found.append((m['name'], module))
    program, report = recompile_main(folder, info, os.path.join(out, 'main'), description, missed.get(0, ()))
    result = {'main': _numbers(program, report, 'n3ds_main'), 'modules': {}}
    say(f'main program: {report.functions} functions')
    for number, (name, module) in enumerate(found, 1):
        program, report = recompile_module(module, number, os.path.join(out, f'module_{number}'), missed.get(number, ()))
        result['modules'][name] = _numbers(program, report, f'n3ds_module_{number}')
        say(f'{name}: {report.functions} functions')
    with open(os.path.join(out, 'report.json'), 'w', encoding='utf-8', newline='\n') as f:
        json.dump(result, f, indent=1)
        f.write('\n')
    return result


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('folder')
    ap.add_argument('out')
    ap.add_argument('--missed', metavar='FILE')
    args = ap.parse_args()
    recompile(args.folder, args.out, read_missed(args.missed) if args.missed else None, print)


if __name__ == '__main__':
    main()
