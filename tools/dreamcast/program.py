# SPDX-License-Identifier: GPL-3.0-or-later
"""Turns a Dreamcast program into C++: the build step for what the console loads first.

  python tools/dreamcast/program.py PROGRAM.bin --out FOLDER [--base 8C010000] [--found REPORT ...]

PROGRAM.bin is the plain image as it lies in memory. FOLDER gets part_000.cpp, part_001.cpp ... (about
the same amount of code each, so they can be compiled at the same time) and program.cpp with the list of
the parts, runtime/dreamcast/dc_program.h. Files that would come out the same aren't written again, and
parts left over from an earlier, larger result are removed.

--found takes the report of a run (DcMachine::NativeReport): where the interpreter had to begin is code
nothing in the image leads to, and becomes an entry this time. So a second build knows more than the first.
What runs have found is kept in FOLDER/entries.txt: once a place is compiled, no later report names it.
A wrong address costs a little space, never correctness: a piece runs only when the program goes to exactly
that place and memory holds exactly the bytes the piece was made from.
"""
import argparse
import os
import re
import sys

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
if TOOLS not in sys.path:
    sys.path.insert(0, TOOLS)
from superh import cgen, flow, isa   # noqa: E402

BASE = 0x8C010000
HEAD = '// Made by tools/dreamcast/program.py from the player\'s own copy. Not for passing on.\n'
PART_BYTES = 24 * 1024                  # of the program's code in one file
KEPT = 'entries.txt'


class Image:
    """A program as flow.find wants it: its bytes at the address it is loaded to."""
    arch = isa.SH4

    def __init__(self, data, base=BASE):
        self.data, self.base, self.end = data, base, base + len(data)

    def read(self, addr, size):
        at = addr - self.base
        return int.from_bytes(self.data[at:at + size], 'little') if 0 <= at and at + size <= len(self.data) else None

    def bytes(self, first, end):
        return self.data[first - self.base:end - self.base]


def found_in(text):
    """The addresses a run's report names as places the interpreter had to begin at."""
    return {int(a, 16) for a in re.findall(r'^start ([0-9A-Fa-f]{8})\b', text, re.M)}


def functions(image, entries):
    """Everything the entries, the calls and the words that look like addresses of code lead to. A piece that
    needs bytes behind the image (data that looks like code, near the end) is left to the interpreter."""
    return {a: f for a, f in _all(image, entries).items() if image.base <= f.first and f.end <= image.end}


def _all(image, entries):
    entries = {a for a in entries if image.base <= a < image.end and not a & 1}
    found = flow.find(image, entries)
    while True:
        more = set(flow.pointers(image, image.base, image.end, found)) - set(found)
        if not more:
            return found
        entries |= more
        size = len(found)
        found = flow.find(image, entries)
        if len(found) == size:
            return found


def emit(image, found):
    """{file name: text}"""
    parts, size = [[]], 0
    for start, f in sorted(found.items()):
        if size >= PART_BYTES:
            parts.append([])
            size = 0
        parts[-1].append((f, f'f_{start:08X}', image.bytes(f.first, f.end)))
        size += f.end - f.first
    files = {}
    for i, pieces in enumerate(parts):
        text = [HEAD, '#include "dreamcast/dc_program.h"\n\n']
        text += [cgen.emit_function(f, name, cost='exact') + '\n' for f, name, _ in pieces]
        text += [cgen.emit_table(pieces, 'pieces'), f'extern const DcProgramPart dc_part_{i:03};\n',
                 f'const DcProgramPart dc_part_{i:03} = {{pieces, pieces_count}};\n']
        files[f'part_{i:03}.cpp'] = ''.join(text)
    names = [f'dc_part_{i:03}' for i in range(len(parts))]
    files['program.cpp'] = (HEAD + '#include "dreamcast/dc_program.h"\n\n' + ''.join(f'extern const DcProgramPart {n};\n' for n in names)
                            + 'const DcProgramPart* const dc_program[] = {' + ', '.join('&' + n for n in names) + '};\n'
                            + f'const unsigned dc_program_parts = {len(names)};\n')
    return files


def write(folder, files):
    """How many files were new or different."""
    os.makedirs(folder, exist_ok=True)
    changed = 0
    for name, text in files.items():
        path, data = os.path.join(folder, name), text.encode()
        if os.path.exists(path):
            with open(path, 'rb') as f:
                if f.read() == data:
                    continue
        with open(path + '.new', 'wb') as f:
            f.write(data)
        os.replace(path + '.new', path)
        changed += 1
    for name in os.listdir(folder):
        if re.fullmatch(r'part_\d{3,}\.cpp', name) and name not in files:
            os.remove(os.path.join(folder, name))
    return changed


def build(data, folder, base=BASE, entries=()):
    """The whole step. Returns (functions, lines about the result)."""
    image = Image(data, base)
    entries, kept = set(entries), os.path.join(folder, KEPT)
    if os.path.exists(kept):
        with open(kept, encoding='utf-8') as f:
            entries |= found_in(f.read())
    entries = {a for a in entries if base <= a < image.end and not a & 1}
    found = functions(image, {base, *entries})
    files = emit(image, found)
    if entries:
        files[KEPT] = ''.join(f'start {a:08X}\n' for a in sorted(entries))
    changed = write(folder, files)
    unknown = sum(len(f.unknown) for f in found.values())
    return found, [f'{len(found)} functions, {flow.coverage(found, base, image.end)} of {len(data)} bytes are code that is compiled',
                   f'{unknown} jumps and calls go to an address only a run can tell',
                   f'{len(files)} files, {changed} of them new or changed']


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('program')
    p.add_argument('--out', required=True, help='folder for the C++ files')
    p.add_argument('--base', type=lambda x: int(x, 16), default=BASE, help='where the image lies in memory (hex)')
    p.add_argument('--found', action='append', default=[], help="a run's report")
    a = p.parse_args(argv)
    entries = set()
    for path in a.found:
        with open(path, encoding='utf-8', errors='replace') as f:
            entries |= found_in(f.read())
    with open(a.program, 'rb') as f:
        data = f.read()
    if not data:
        p.error('the program is empty')
    print('\n'.join(build(data, a.out, a.base, entries)[1]))


if __name__ == '__main__':
    main()
