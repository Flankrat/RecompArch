# Copyright 2008 Dolphin Emulator Project
# Copyright 2016 Dolphin Emulator Project
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Ported to Python for RecompArch from Dolphin (commit 44f6a70):
#   Source/Core/Core/PowerPC/SignatureDB/SignatureDB.cpp
#     HashSignatureDB::ComputeCodeChecksum -> checksum()
#     HashSignatureDB::Apply               -> apply()
#   Source/Core/Core/PowerPC/SignatureDB/DSYSignatureDB.cpp
#     DSYSignatureDB::Load                 -> read_dsy()
# Changes from Dolphin: Python instead of C++; the checksum takes the function's words instead
# of reading guest memory; the database is keyed by checksum and size, the first entry of a
# pair counts, and a short file is an error (Dolphin keys by checksum, the last entry counts);
# Apply writes the names into a functions.json (a "sig" field) instead of renaming symbols in
# Dolphin's symbol database, matches only functions of the entry's size and logs nothing;
# read_names() and the command line are RecompArch's own.
"""Name a program's functions with Dolphin's signature database.

  python tools/sigdb.py <main.dol> <functions.json> <database>

<functions.json> is the function list tools/analyze.py made for <main.dol> (a list of objects
with "start" and "end"). Every function whose code matches an entry of <database> gets that
entry's name in a "sig" field, and the file is written back. <database> is either

  * Dolphin's totaldb.dsy (or any file not ending in .txt): a 32-bit little-endian count,
    then per entry a 32-bit checksum, a 32-bit size and a 128-byte NUL-padded name. A function
    is named by the entry with its checksum() and its size (end - start, cut down to whole
    words); when several entries have both, the first one counts. Functions shorter than 16
    bytes are left alone, or
  * a name list (.txt, such as a recipe's sdk_names.txt): one "ADDRESS NAME" per line, the
    address in hex, split at the first space (the name is the rest of the line); blank lines
    and lines starting with # are skipped. Functions are matched by start address.

Existing "sig" fields of functions without a match stay. The file is written back with
json.dump's default layout. Exit 0 when done; 1 (file unchanged) when the database is missing
or malformed, main.dol can't be read (in both modes), a name list line has another form, or
(.dsy mode) any function, short ones included, lies partly outside main.dol. The summary line
goes to stdout, errors to stderr.

As a module: checksum(words) gives Dolphin's checksum of a function from its instruction words
(tools/layout_report.py uses it)."""
import json
import os
import struct
import sys

from dol import Dol


# Functions shorter than this (fewer than four instructions: stubs, a lone blr) are never
# named: their checksums are shared by too many unrelated functions.
MIN_SIZE = 16

# Which bits of an instruction besides the primary opcode go into the checksum, by primary
# opcode (Dolphin: the extended opcode, or for immediate and load/store forms the register
# fields; the immediate itself and branch targets never count).
_FIELD_MASK = [0] * 64
for _p in (7, 8, 10, 11, 12, 13, 14, 15, *range(32, 56)):
    _FIELD_MASK[_p] = 0x03FF0000
for _p in (19, 31, 63):
    _FIELD_MASK[_p] = 0x000007FF
# Paired-single (primary 4) sub-opcodes whose bits 21-25 are part of the opcode too
_PS_LONG_FORMS = (0, 8, 16, 21, 22)


def signature_bits(word):
    """The part of one instruction word that Dolphin's checksum keeps."""
    primary = word >> 26
    kept = (word & 0xFC000000) | (word & _FIELD_MASK[primary])
    if primary == 4 or primary == 59:
        # paired singles and single-precision floats: the low 6 bits always, bits 21-25 for
        # the forms that use them as opcode bits too
        low = word & 0x3F
        long_form = low in _PS_LONG_FORMS if primary == 4 else low < 16
        kept |= low | ((word & 0x7C0) if long_form else 0)
    return kept


def checksum(words):
    """Dolphin's DSY checksum of a function: only the opcode bits of each instruction count,
    so the same function compiled at another address (other branch offsets, other registers,
    other data addresses) has the same value. words: the instruction words, in order."""
    total = 0
    for word in words:
        # rotate the 32-bit total left by 17, then mix in this instruction
        total = ((total << 17) | (total >> 15)) & 0xFFFFFFFF
        total ^= signature_bits((word or 0) & 0xFFFFFFFF)
    return total


def read_dsy(path):
    """{(checksum, size): name} from a Dolphin .dsy file. An entry whose checksum and size an
    earlier entry already has is left out (the first one counts). A file shorter than its count
    says raises ValueError."""
    with open(path, 'rb') as fp:
        data = fp.read()
    if len(data) < 4:
        raise ValueError(f'{path}: not a signature database (no entry count)')
    entry = struct.Struct('<II128s')
    count = struct.unpack_from('<I', data, 0)[0]
    if 4 + count * entry.size > len(data):
        raise ValueError(f'{path}: {count} entries announced, the file holds fewer')
    table = {}
    for i in range(count):
        sumv, size, raw = entry.unpack_from(data, 4 + i * entry.size)
        # Dolphin keeps at most 127 characters of the name (the last byte is a NUL)
        table.setdefault((sumv, size), raw[:127].split(b'\0', 1)[0].decode('latin-1'))
    return table


def read_names(path):
    """{start address: name} from a name list: "ADDRESS NAME" per line, split at the first
    space (the name is the rest of the line as it is); blank lines and lines starting with #
    are skipped. A line of another form raises ValueError."""
    by_addr = {}
    with open(path, encoding='utf-8') as fp:
        for number, line in enumerate(fp, 1):
            line = line.rstrip('\n')
            if not line.strip() or line.startswith('#'):
                continue
            addr, sep, name = line.partition(' ')
            try:
                if not sep:
                    raise ValueError
                by_addr[int(addr, 16)] = name
            except ValueError:
                raise ValueError(f'{path}:{number}: expected "ADDRESS NAME"') from None
    return by_addr


def function_words(dol, f):
    """The whole instruction words of one function (a size that isn't a multiple of 4 is cut
    down to whole words); ValueError if part of it is outside the DOL."""
    words = []
    for k in range(max(0, (f['end'] - f['start']) // 4)):
        a = f['start'] + 4 * k
        w = dol.read32(a)
        if w is None:
            raise ValueError(f'function {f["start"]:08X}: {a:08X} is outside main.dol')
        words.append(w)
    return words


def apply(dol, funcs, db):
    """Set "sig" on every function of at least MIN_SIZE bytes whose checksum and size are in db
    ({(checksum, size): name}); returns how many were named. The size is that of the function's
    whole words. Every function's words are read, short ones too, so a function outside the DOL
    is an error whatever its size. (Dolphin's Apply renames on the checksum alone and only logs a
    size difference; here the size must match too.)"""
    named = 0
    for func in funcs:
        words = function_words(dol, func)
        size = 4 * len(words)
        if size < MIN_SIZE:
            continue
        name = db.get((checksum(words), size))
        if name is not None:
            func['sig'] = name
            named += 1
    return named


def apply_names(funcs, names):
    """Set "sig" on every function that starts at an address of names ({address: name})."""
    named = 0
    for func in funcs:
        name = names.get(func['start'])
        if name is not None:
            func['sig'] = name
            named += 1
    return named


def main(argv):
    if len(argv) != 3 or argv[0] in ('-h', '--help'):
        print(__doc__.strip())
        return 0 if argv[:1] in (['-h'], ['--help']) else 2
    dol_path, funcs_path, db_path = argv
    with open(funcs_path) as fp:
        funcs = json.load(fp)
    try:
        dol = Dol(dol_path)   # (read in both modes: a missing main.dol is an error either way)
        if db_path.endswith('.txt'):
            named = apply_names(funcs, read_names(db_path))
        else:
            named = apply(dol, funcs, read_dsy(db_path))
    except (OSError, ValueError) as e:
        print(f'sigdb: {e}', file=sys.stderr)
        return 1
    with open(funcs_path, 'w') as fp:
        json.dump(funcs, fp)
    print(f'sigdb: {named} of {len(funcs)} functions named from {os.path.basename(db_path)}')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
