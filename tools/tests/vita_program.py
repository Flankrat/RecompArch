# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes a .vpk from a C program of ours, for tests of the whole way a player's file goes (test_vita_family.py). No file of the console or of
its makers is used: the program is compiled by clang, and what the console's loader wants to know about it is put together here (the layout is
tools/vita/module.py's, which reads it).

The C program:
    SYSTEM(name, ...)   at a line's start: a function of the system, a naked one of the words MARK, its number among these lines (from 0), 0, 0
    module_space        a constant array that begins with "MODULESPACE" and has room for the tables
"""
import os
import re
import struct
import subprocess
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE]
from test_arm_v7_programs import read_elf  # noqa: E402
from test_vita_module import ET_SCE_EXEC, PT_LOAD, make_elf, make_self, make_sfo, survey  # noqa: E402

MARK = 0xE7F5A5F0           # (no instruction a compiler writes)
START = 0x935CD196


class NoCompiler(Exception):
    """This clang can't build for ARM"""


def build(cxx, source, out, options='-mthumb -O2'):
    """-> [(address, bytes, code?, constant?)] and the entry"""
    cc = [c for c in cxx if c != '--driver-mode=g++'] + ['-x', 'c']
    elf = out + '.elf'
    r = subprocess.run([*cc, '--target=armv7a-none-eabihf', '-mcpu=cortex-a9', '-mfpu=neon', '-ffreestanding', '-nostdlib', '-fuse-ld=lld', '-w', *options.split(), source,
                        '-Wl,--image-base=0x81000000,-e,start,-z,separate-code', '-o', elf], capture_output=True, text=True, errors='replace')
    if r.returncode and re.search(r'unable to create target|No available targets|invalid linker|unknown target', r.stderr):
        raise NoCompiler
    if r.returncode:
        raise AssertionError(r.stderr[-3000:])
    entry, parts = read_elf(elf)
    return parts, entry


def package(cxx, source, path, files=(), title='Test', title_id='TEST00001', options='-mthumb -O2', secrecy=2, room=0x40000):
    """Writes the .vpk. files: {name in it: bytes}. room: zeroed memory behind the program's data. secrecy: 2 not encrypted, 1 says it is"""
    parts, entry = build(cxx, source, path, options)
    parts = [(a, bytearray(b), x, c) for a, b, x, c in parts if b or not c]
    with open(source, encoding='utf-8') as f:
        names = re.findall(r'^SYSTEM\((\w+)', f.read(), re.M)
    numbers = {f.name: nid for nid, f in survey.load_table().items()}
    stubs = [0] * len(names)
    for address, data, code, _ in parts:
        for at in range(0, len(data) - 15, 4) if code else ():
            mark, n = struct.unpack_from('<II', data, at)
            if mark == MARK:
                stubs[n] = address + at
    home = next(n for n, p in enumerate(parts) if b'MODULESPACE' in p[1])
    address, data = parts[home][0], parts[home][1]
    at = data.index(b'MODULESPACE')
    base = address + at             # of the tables; places inside the module's own description count from its segment's start
    n = len(names)
    exports, imports, nids, places, start, text = 0x60, 0x80, 0x100, 0x100 + 4 * n, 0x100 + 8 * n, 0x110 + 8 * n
    table = bytearray(text + 16)
    struct.pack_into('<HH27sB11I', table, 0, 0, 0x101, title_id.lower().encode(), 0, 0, at + exports, at + exports + 0x20, at + imports, at + imports + 0x34, 0x1234, 0, 0, 0, 0xFFFFFFFF, 0xFFFFFFFF)
    struct.pack_into('<4H6I', table, exports, 0x20, 0, 0x8000, 1, 0, 0, 0, 0, base + start, base + start + 4)
    struct.pack_into('<II', table, start, START, entry)
    struct.pack_into('<6H10I', table, imports, 0x34, 1, 0, n, 0, 0, 0, 0x7777, 0, 0, 0, 0, 0, 0, 0, 0)
    struct.pack_into('<I', table, imports + 0x14, base + text)
    struct.pack_into('<II', table, imports + 0x1C, base + nids, base + places)
    table[text:text + 7] = b'TestLib'
    for i, name in enumerate(names):
        struct.pack_into('<I', table, nids + 4 * i, numbers[name])
        struct.pack_into('<I', table, places + 4 * i, stubs[i])
    data[at:at + len(table)] = table
    segments = [(PT_LOAD, a, 5 if x else 4 if c else 6, len(b) + (0 if c or x else room), bytes(b)) for a, b, x, c in parts]
    program = make_self(make_elf(segments, home << 30 | at, ET_SCE_EXEC), packed=True, secrecy=secrecy)
    with zipfile.ZipFile(path, 'w', zipfile.ZIP_DEFLATED) as z:
        z.writestr('eboot.bin', program)
        z.writestr('sce_sys/param.sfo', make_sfo(APP_VER='01.00', TITLE=title, TITLE_ID=title_id))
        for name, body in dict(files).items():
            z.writestr(name, body)
    return path
