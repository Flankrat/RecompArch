# SPDX-License-Identifier: GPL-3.0-or-later
"""A whole PSP module (psp/programs.c, written for this test) from its file to the numbers it hands out:
read and placed by tools/psp/prx.py, its code found by tools/psp/program.py and tools/mips, compiled, then
loaded at two addresses. The numbers must be those of the same C on the PC, and nothing may be left for
an interpreter. The module has what every PSP program has: relocations, a jump table, function
pointers in data, float and vector code, and system functions behind stubs.

The pinned LLVM has no MIPS target on every system, so the compiled modules are kept in psp/programs.zip, made with
  python tools/tests/test_psp_programs.py --make      (needs a clang with MIPS support and ld.lld)
Where such a clang is found, freshly compiled ones are tested too.
"""
import os
import struct
import subprocess
import sys
import tempfile
import unittest
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.dirname(HERE)]
from test_psp_vfpu import CXX                    # noqa: E402
from test_psp_blocks import compile_c, write     # noqa: E402
from test_mips_programs import linker, loaded_bytes  # noqa: E402
import psp_prx_builder as made_up                # noqa: E402
from mips import emit                            # noqa: E402
from psp import program, prx                     # noqa: E402

# (the PSP has MIPS II and a float unit for single precision)
FOR_PSP = ['--target=mipsel-none-elf', '-march=mips2', '-mabi=32', '-msingle-float', '-mno-abicalls', '-fno-pic', '-G0', '-ffreestanding',
           '-fno-builtin', '-fno-math-errno', '-ffp-contract=off', '-mno-check-zero-division', '-Wno-everything', '-c']
LEVELS = ('-O0', '-O2', '-Os')
KEPT = os.path.join(HERE, 'psp', 'programs.zip')
SOURCE = os.path.join(HERE, 'psp', 'programs.c')
LAYOUT = '''SECTIONS { . = 0; .info : { *(.info) } .text : { *(.text*) stubs_start = .; *(.stubs) } _gp = 0x8000;
 .data : { *(.rodata*) *(.data*) *(.sdata*) *(.sbss*) *(.bss*) *(COMMON) }
 /DISCARD/ : { *(.reginfo) *(.MIPS*) *(.pdr) *(.comment) *(.note*) *(.gnu*) } }'''


def as_prx(elf):
    """A PSP module file from the linker's output at address 0, with its relocations in the PSP's table."""
    base, image = loaded_bytes(elf)
    assert base == 0
    with open(elf, 'rb') as f:
        d = f.read()
    entry, _phoff, shoff = struct.unpack_from('<3I', d, 24)
    size, count = struct.unpack_from('<2H', d, 46)
    relocs = []
    for n in range(count):
        _name, kind, _flags, _addr, offset, length = struct.unpack_from('<6I', d, shoff + n * size)
        if kind == 9:       # the linker's own list: the same type numbers as the PSP's
            for at, info in struct.iter_unpack('<2I', d[offset:offset + length]):
                if info & 255 in (prx.R_32, prx.R_26, prx.R_HI16, prx.R_LO16):
                    relocs.append((0, at, info & 255, 0, None))
                else:
                    assert info & 255 == 10, info & 255       # (a branch: it moves with its target)
    return made_up.build([(0, image, 7)], info_at=(0, 0), relocs=made_up.table(relocs), entry=entry)


def compile_all():
    """{optimization level: module file}, or None without a compiler for them."""
    if not CXX or not linker():
        return None
    out = {}
    with tempfile.TemporaryDirectory() as tmp:
        path = os.path.join(tmp, 'x')
        with open(path + '.ld', 'w') as f:
            f.write(LAYOUT)
        for level in LEVELS:
            for command in ([*CXX, '-x', 'c', *FOR_PSP, level, SOURCE, '-o', path + '.o'],
                            [linker(), '-T', path + '.ld', '--emit-relocs', '-e', '_start', path + '.o', '-o', path]):
                r = subprocess.run(command, capture_output=True, text=True)
                if r.returncode:
                    if '--make' in sys.argv:
                        print(r.stderr)
                    return None
            out[level] = as_prx(path)
    return out


def make():
    made = compile_all()
    if made is None:
        sys.exit('no clang with MIPS support and ld.lld')
    with zipfile.ZipFile(KEPT, 'w', zipfile.ZIP_DEFLATED) as z:
        for name, data in made.items():
            z.writestr(zipfile.ZipInfo(name[1:], (2026, 12, 22, 0, 0, 0)), data, zipfile.ZIP_DEFLATED)
    print(KEPT, os.path.getsize(KEPT), 'bytes')


@unittest.skipUnless(CXX, 'no C++ compiler')
class Programs(unittest.TestCase):
    def test_same_numbers_as_on_the_pc(self):
        with zipfile.ZipFile(KEPT) as z:
            sets = {'kept': {'-' + n: z.read(n) for n in z.namelist()}}
        fresh = compile_all()
        if fresh:
            sets['fresh'] = fresh
        with tempfile.TemporaryDirectory() as tmp:
            pc, exe = os.path.join(tmp, 'pc.exe'), os.path.join(tmp, 'module.exe')
            subprocess.run([*CXX, '-x', 'c', '-w', '-O1', '-ffp-contract=off', SOURCE, '-o', pc], check=True)
            want = subprocess.run([pc], capture_output=True, text=True, check=True).stdout.split()
            self.assertGreater(len(want), 40)
            for made, modules in sets.items():
                for level, data in modules.items():
                    m = prx.load(data)
                    self.assertEqual((m.problems, m.name, len(m.imports)), ([], 'tester', 3))
                    prog = program.find(m)
                    files = emit.write(prog, bus='psp_bus.h', check='taken')
                    compile_c([*write(tmp, files), os.path.join(HERE, 'psp', 'run_program.c')], exe)
                    for base in (prx.DEFAULT_BASE, 0x08823400, 0x0881FF00):
                        with self.subTest(made=made, level=level, base=f'{base:08X}'):
                            there = prx.load(data, base)
                            with open(os.path.join(tmp, 'image'), 'wb') as f:
                                f.write(there.image)
                            r = subprocess.run([exe, os.path.join(tmp, 'image'), f'{there.start:x}', f'{there.entry:x}', f'{there.start - m.start & 0xFFFFFFFF:x}'],
                                               capture_output=True, text=True)
                            self.assertEqual(r.returncode, 0, r.stdout[-300:])
                            self.assertEqual(r.stdout.split('\n')[:-2], want)


if __name__ == '__main__':
    if '--make' in sys.argv:
        make()
    else:
        unittest.main()
