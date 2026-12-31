# SPDX-License-Identifier: GPL-3.0-or-later
"""Turns a Dreamcast program into C: the build step for what the console loads first.

  python tools/dreamcast/program.py PROGRAM --out FOLDER [--base 8C010000] [--found REPORT ...] [--library]

PROGRAM is an ELF file, or the plain image as it lies in memory. FOLDER gets part_000.cpp, part_001.cpp ...
(about the same amount of code each, so they can be compiled at the same time) and program.cpp with the
list of the parts, runtime/dreamcast/dc_program.h. Files that would come out the same aren't written
again, and parts left over from an earlier, larger result are removed.

--library: the same text as .c files for a library of its own, which the player's PC builds without any C
library (tools/build_rom_code.py; the entry for it is CORE below).

--found takes the report of a run (DcMachine::NativeReport): where the interpreter had to begin is code
nothing in the image leads to, and becomes an entry this time. So a second build knows more than the first.
What runs have found is kept in FOLDER/entries.txt: once a place is compiled, no later report names it.
A wrong address costs a little space, never correctness: a piece runs only when the program goes to exactly
that place and memory holds exactly the bytes the piece was made from.
"""
import argparse
import os
import re
import struct
import sys

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
if TOOLS not in sys.path:
    sys.path.insert(0, TOOLS)
import blood_run                        # noqa: E402
import blood_superh                     # noqa: E402  (the slow part in Blood; falls back to what is here)
from superh import cgen, flow, isa      # noqa: E402

BASE = 0x8C010000
HEAD = '// Made by tools/dreamcast/program.py from the player\'s own copy. Not for passing on.\n'
PART_BYTES = 24 * 1024                  # of the program's code in one file
KEPT = 'entries.txt'
RAM_END = 0x8D000000
EXPORT = 'const DcGame* recomp_dc_game(uint32_t abi, const DcHostCalls* host)'


class BadFile(ValueError):
    """Not a program this console starts; the text says why."""


def image_of(data):
    """The plain image in a program file: an ELF's bytes from BASE on (gaps are zero), anything else as it is.
    runtime/dreamcast/dc_file.cpp does the same when the game starts."""
    if data[:4] != b'\x7fELF':
        if not data or len(data) > RAM_END - BASE:
            raise BadFile('the program is empty' if not data else 'the file is larger than the memory a program can have')
        return data
    if len(data) < 52 or data[4:6] != b'\x01\x01' or struct.unpack_from('<HH', data, 16) != (2, 42):
        raise BadFile('this ELF file is not a program for the SH-4 (little-endian)')
    entry, at = struct.unpack_from('<II', data, 24)
    size, count = struct.unpack_from('<HH', data, 42)
    if size < 32 or at + size * count > len(data):
        raise BadFile('this ELF file is damaged')
    if entry & 0x1FFFFFFF != BASE & 0x1FFFFFFF:
        raise BadFile(f'this program starts at {entry:08X}, not at {BASE:08X} as programs from a disc do')
    image, all_of_them = bytearray(), 0         # (parts that lie over each other could take for ever)
    for i in range(count):
        kind, offset, address, _, length = struct.unpack_from('<IIIII', data, at + size * i)
        if kind != 1 or not length:
            continue
        if offset + length > len(data):
            raise BadFile('this ELF file is damaged')
        to = (address & 0x1FFFFFFF) - (BASE & 0x1FFFFFFF)
        skip = min(length, max(0, -to))         # (the file's own headers can lie in front)
        to, piece = to + skip, data[offset + skip:offset + length]
        if not piece:
            continue
        all_of_them += length
        if to + len(piece) > RAM_END - BASE or all_of_them > RAM_END - BASE:
            raise BadFile('this program does not fit into the console\'s memory')
        image.extend(bytes(max(0, to + len(piece) - len(image))))
        image[to:to + len(piece)] = piece
    if not image:
        raise BadFile('there is no program in this ELF file')
    return bytes(image)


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
    made = blood_superh.find(image, [(image.base, image.data)], entries) if type(image) is Image else None
    if made is None:
        return _search(image, entries)
    if blood_run.checking():
        blood_superh.same_functions(_search(image, set(entries)), made)
    return made


def _search(image, entries):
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


def _parts(image, found):
    """[(how many functions, their text and table)], one for each file"""
    parts, size = [[]], 0
    for start, f in sorted(found.items()):
        if size >= PART_BYTES:
            parts.append([])
            size = 0
        parts[-1].append((f, f'f_{start:08X}', image.bytes(f.first, f.end)))
        size += f.end - f.first
    return [(len(pieces), ''.join(cgen.emit_function(f, name, cost='exact') + '\n' for f, name, _ in pieces) +
             cgen.emit_table(pieces, f'dc_pieces_{i:03}')) for i, pieces in enumerate(parts)]


def emit(image, found, library=False):
    """{file name: text}"""
    kind = 'c' if library else 'cpp'
    parts = blood_superh.dreamcast(image, found, PART_BYTES) if type(image) is Image else None
    if parts is None:
        parts = _parts(image, found)
    elif blood_run.checking():
        blood_superh.same_texts([f'{n}\n{text}' for n, text in _parts(image, found)], [f'{n}\n{text}' for n, text in parts], 'part')
    files = {}
    for i, (count, text) in enumerate(parts):
        text = [HEAD, '#include "dreamcast/dc_program.h"\n\n', text, f'extern const DcProgramPart dc_part_{i:03};\n',
                # (C wants a number here, not a constant variable)
                f'const DcProgramPart dc_part_{i:03} = {{dc_pieces_{i:03}, {count if library else f"dc_pieces_{i:03}_count"}}};\n']
        files[f'part_{i:03}.{kind}'] = ''.join(text)
    names = [f'dc_part_{i:03}' for i in range(len(parts))]
    listed = ''.join(f'extern const DcProgramPart {n};\n' for n in names) + ('static ' if library else '')
    listed += 'const DcProgramPart* const dc_program[] = {' + ', '.join('&' + n for n in names) + '};\n'
    last = GAME.replace('COUNT', str(len(names))) if library else f'const unsigned dc_program_parts = {len(names)};\n'
    files[f'program.{kind}'] = HEAD + '#include "dreamcast/dc_program.h"\n\n' + listed + last
    return files


# What a library has beside its parts. (_fltused: Windows' linker asks for it in anything with floating point)
GAME = '''static const DcGame game = {DC_GAME_ABI, sizeof(ShCpu), dc_program, COUNT};
const DcHostCalls* dc_host;
#ifdef _WIN32
int _fltused = 1;
#endif
const DcGame* dc_game(uint32_t abi, const DcHostCalls* host)
{
    if (abi != DC_GAME_ABI || !host || host->size != sizeof *host || host->cpu_size != sizeof(ShCpu)) return 0;
    dc_host = host;
    return &game;
}
'''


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
        if re.fullmatch(r'part_\d{3,}\.(c|cpp)', name) and name not in files:
            os.remove(os.path.join(folder, name))
    return changed


def build(data, folder, base=BASE, entries=(), library=False):
    """The whole step. Returns (functions, lines about the result)."""
    image = Image(data, base)
    entries, kept = set(entries), os.path.join(folder, KEPT)
    if os.path.exists(kept):
        with open(kept, encoding='utf-8') as f:
            entries |= found_in(f.read())
    entries = {a for a in entries if base <= a < image.end and not a & 1}
    found = functions(image, {base, *entries})
    files = emit(image, found, library)
    if entries:
        files[KEPT] = ''.join(f'start {a:08X}\n' for a in sorted(entries))
    changed = write(folder, files)
    unknown = sum(len(f.unknown) for f in found.values())
    return found, [f'{len(found)} functions, {flow.coverage(found, base, image.end)} of {len(data)} bytes are code that is compiled',
                   f'{unknown} jumps and calls go to an address only a run can tell',
                   f'{len(files)} files, {changed} of them new or changed']


def recompile(rom, out_dir, missed):
    """tools/build_rom_code.py's step: the game's file -> the .c files. missed: the list of what earlier sessions had to
    interpret (runtime/dreamcast/dc_family.cpp writes it in a report's form), or None."""
    entries = set()
    if missed:
        with open(missed, encoding='utf-8', errors='replace') as f:
            entries = found_in(f.read())
    try:
        _, lines = build(image_of(rom), out_dir, entries=entries, library=True)
    except BadFile as e:
        raise OSError(str(e)) from e
    print('\n'.join(lines), flush=True)
    return sorted(os.path.join(out_dir, n) for n in os.listdir(out_dir) if re.fullmatch(r'(part_\d{3,}|program)\.c', n))


# This console's entry for tools/build_rom_code.py's CORES. The flags: the SH-4's sums must not be merged or moved (sh_fpu.h),
# and the headers a game's code wants of a C library are the two in runtime/dreamcast/kit.
_RUNTIME = os.path.join(os.path.dirname(TOOLS), 'runtime')
CORE = {
    'recompile': recompile,
    'header': 'dreamcast/dc_program.h',
    'export': EXPORT + ' { return dc_game(abi, host); }',
    'declare': '',
    'flags': ('-DDC_GAME_LIBRARY', '-I' + os.path.join(_RUNTIME, 'dreamcast', 'kit'), '-ffp-contract=off', '-fno-rounding-math',
              '-fno-math-errno', '-fsigned-char'),
    'files': ('tools/dreamcast/program.py', 'tools/blood_run.py', 'tools/blood_superh.py',
              *(f'tools/superh/{n}.py' for n in ('__init__', 'isa', 'flow', 'cgen')),
              *(f'runtime/dreamcast/{n}.h' for n in ('dc_program', 'dc_bus', 'kit/string', 'kit/math')),
              'runtime/superh/sh_state.h', 'runtime/superh/sh_fpu.h'),
}


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('program')
    p.add_argument('--out', required=True, help='folder for the C++ files')
    p.add_argument('--base', type=lambda x: int(x, 16), default=BASE, help='where the image lies in memory (hex)')
    p.add_argument('--found', action='append', default=[], help="a run's report")
    p.add_argument('--library', action='store_true', help='.c files for a library of their own')
    a = p.parse_args(argv)
    entries = set()
    for path in a.found:
        with open(path, encoding='utf-8', errors='replace') as f:
            entries |= found_in(f.read())
    with open(a.program, 'rb') as f:
        data = f.read()
    try:
        print('\n'.join(build(image_of(data), a.out, a.base, entries, a.library)[1]))
    except BadFile as e:
        p.error(str(e))


if __name__ == '__main__':
    main()
