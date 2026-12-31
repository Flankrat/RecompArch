# SPDX-License-Identifier: GPL-3.0-or-later
"""Links a GameCube/Wii .rel module at build time, the way the game's OSLink does at run time.

  python tools/rel_link.py <module.rel> <base hex> <bss hex> [<main.dol>] [--verify <dump.bin>]
  python tools/rel_link.py --help

Games load .rel modules into memory and link them with the SDK's OSLink: section offsets
become addresses, and every relocation in the module's import table is applied against the
module itself or against main.dol (module 0). Where the module lands (base: the address of
the loaded file, i.e. of its header; bss: the block OSLink is given for its .bss) depends on
the game's memory use, so it is recorded once per release in the recipe; everything else
comes from the .rel itself. The result is the same linked code the game has in memory, so
it can be recompiled without a memory dump (see tools/modules.py, which build_generated.py
runs).

As a script: links the module and prints its sections and the FNV-1a 64 hash of the linked
executable range (what the runtime checks, runtime/cpu/cpu.cpp). --verify compares the
result with a MEM1 dump taken after the game linked it (RECOMP_DUMPMEM1, tools/rel_dump.py).
"""
import struct
import sys

R_PPC_ADDR32, R_PPC_ADDR24, R_PPC_ADDR16, R_PPC_ADDR16_LO, R_PPC_ADDR16_HI, R_PPC_ADDR16_HA = 1, 2, 3, 4, 5, 6
R_PPC_ADDR14, R_PPC_ADDR14_BRTAKEN, R_PPC_ADDR14_BRNTAKEN = 7, 8, 9
R_PPC_REL24, R_PPC_REL14, R_PPC_REL14_BRTAKEN, R_PPC_REL14_BRNTAKEN = 10, 11, 12, 13
R_DOLPHIN_NOP, R_DOLPHIN_SECTION, R_DOLPHIN_END = 201, 202, 203


class LinkedModule:
    """A linked module: section addresses and their contents after relocation."""

    def __init__(self, module_id, sections):
        self.id = module_id
        self.sections = sections   # [(index, addr, size, executable, bytearray or None for bss)]

    def code_range(self):
        """(begin, end, bytes) of the executable sections, which must be contiguous."""
        code = [(a, s, d) for _, a, s, x, d in self.sections if x and s]
        code.sort()
        begin, end = code[0][0], code[-1][0] + code[-1][1]
        img = bytearray(end - begin)
        for a, s, d in code:
            img[a - begin:a - begin + s] = d
        return begin, end, bytes(img)


SECTION_LIMIT = 256   # (a relocation names its section in one byte)


def check_sections(sections, file_size):
    """Refuses a section table no real module has, before anything is copied. sections: [(offset in the
    file, size)], offset 0 for one without a place in it (.bss). In a real file no two sections share
    bytes, so together they are no longer than the file; in a damaged or prepared one each of many
    could be the whole file, and copying them all would take gigabytes."""
    if len(sections) > SECTION_LIMIT:
        raise ValueError(f'{len(sections)} sections')
    if sum(size for off, size in sections if off) > file_size:
        raise ValueError('its sections are longer than the file')


def section_table(rel):
    """[(offset, size, executable)] of a .rel's sections, checked (check_sections)."""
    count, table = struct.unpack_from('>II', rel, 0x0C)
    if count > SECTION_LIMIT:
        raise ValueError(f'{count} sections')
    raw = [struct.unpack_from('>II', rel, table + 8 * i) for i in range(count)]
    check_sections([(off & ~1, size) for off, size in raw], len(rel))
    return [(off & ~1, size, bool(off & 1)) for off, size in raw]


def relocations(rel, table, table_size):
    """The relocations of a .rel's import table: (module it is against, section and place in it to
    change, type, section and offset it is against). Each import has a list of its own, so all lists
    together fit in the file; in a prepared one thousands of imports could name the same long list, and
    reading it for each of them would hardly end."""
    left = len(rel) // 8
    for k in range(table_size // 8):
        module, at = struct.unpack_from('>II', rel, table + 8 * k)
        section, place = 0, 0
        while True:
            if not left:
                raise ValueError('its relocation lists are longer than the file')
            left -= 1
            skip, kind, against, addend = struct.unpack_from('>HBBI', rel, at)
            at += 8
            place += skip
            if kind == R_DOLPHIN_END:
                break
            if kind == R_DOLPHIN_SECTION:
                section, place = against, 0
            elif kind != R_DOLPHIN_NOP:
                yield module, section, place, kind, against, addend


_WORD, _HALF = struct.Struct('>I'), struct.Struct('>H')
# the types that fill in a part of an instruction word: which bits
_PARTS = {R_PPC_ADDR24: 0x03FFFFFC, R_PPC_REL24: 0x03FFFFFC,
          **dict.fromkeys((R_PPC_ADDR14, R_PPC_ADDR14_BRTAKEN, R_PPC_ADDR14_BRNTAKEN,
                           R_PPC_REL14, R_PPC_REL14_BRTAKEN, R_PPC_REL14_BRNTAKEN), 0xFFFC)}
_RELATIVE = frozenset((R_PPC_REL24, R_PPC_REL14, R_PPC_REL14_BRTAKEN, R_PPC_REL14_BRNTAKEN))
_HALVES = frozenset((R_PPC_ADDR16, R_PPC_ADDR16_LO, R_PPC_ADDR16_HI, R_PPC_ADDR16_HA))


def apply_reloc(sec, pos, typ, S, P):
    """Applies one relocation of type `typ` at byte `pos` of section `sec` ([addr, size,
    exec, data]): S is the target address, P the address being patched."""
    _, size, _, data = sec
    if typ in _HALVES:
        if data is None or not 0 <= pos <= size - 2:
            raise ValueError(f'relocation outside its section at +{pos:#x}')
        if typ == R_PPC_ADDR16_HI:
            S >>= 16
        elif typ == R_PPC_ADDR16_HA:
            S = (S >> 16) + (1 if S & 0x8000 else 0)
        _HALF.pack_into(data, pos, S & 0xFFFF)
    elif typ in _PARTS or typ == R_PPC_ADDR32:
        if data is None or not 0 <= pos <= size - 4:
            raise ValueError(f'relocation outside its section at +{pos:#x}')
        if typ != R_PPC_ADDR32:
            part = _PARTS[typ]
            S = _WORD.unpack_from(data, pos)[0] & ~part | (S - P if typ in _RELATIVE else S) & part
        _WORD.pack_into(data, pos, S & 0xFFFFFFFF)
    elif typ != R_DOLPHIN_NOP:
        raise ValueError(f'unknown relocation type {typ}')


def verify(m, dump, dump_base):
    """Compares a linked module with a memory dump starting at dump_base; prints per
    section and returns 0 if the code matches (data may change once the game runs)."""
    ok = True
    for i, a, s, x, d in m.sections:
        if d is None or not s or a - dump_base + s > len(dump):
            continue
        mem = dump[a - dump_base:a - dump_base + s]
        diff = [o for o in range(0, s, 4) if mem[o:o + 4] != d[o:o + 4]]
        print(f'section {i}: {"identical" if not diff else f"{len(diff)} words differ, first at {a + diff[0]:08x}"}')
        ok &= not (x and diff)
    print('code matches the dump' if ok else 'CODE DIFFERS from the dump')
    return 0 if ok else 1


def link(rel, base, bss):
    """Links the .rel file `rel` (bytes) loaded at `base`, its .bss at `bss`."""
    (mod_id, _next, _prev, _nsec, _secoff, _name, _namesz, version, bss_size, _reloff, impoff,
     impsize) = struct.unpack_from('>12I', rel, 0)
    secs = []      # per section index: [addr, size, exec, data]
    addr = {}
    for i, (off, size, execu) in enumerate(section_table(rel)):
        if off:
            a = base + off
            data = bytearray(rel[off:off + size])
        elif size:   # the .bss: no file data, placed at `bss`
            a, data = bss, None
        else:
            a, data = 0, None
        secs.append([a, size, execu, data])
        addr[i] = a

    for k in range(impsize // 8):
        imp_id = struct.unpack_from('>I', rel, impoff + 8 * k)[0]
        if imp_id not in (0, mod_id):
            raise ValueError(f'module imports from module {imp_id}: linking against other modules is not supported')
    for imp_id, sec, pos, typ, rsec, addend in relocations(rel, impoff, impsize):
        # target: an absolute address in main.dol, or a section of the module itself
        S = addend if imp_id == 0 else (addr[rsec] + addend) & 0xFFFFFFFF
        apply_reloc(secs[sec], pos, typ, S, secs[sec][0] + pos)
    return LinkedModule(mod_id, [(i, a, s, x, d) for i, (a, s, x, d) in enumerate(secs)])


def fnv1a64(b):
    h = 0xCBF29CE484222325
    for x in b:
        h = ((h ^ x) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def main(argv):
    if len(argv) < 3 or '-h' in argv or '--help' in argv:
        print(__doc__)
        return 0
    rel = open(argv[0], 'rb').read()
    m = link(rel, int(argv[1], 16), int(argv[2], 16))
    for i, a, s, x, d in m.sections:
        if s:
            print(f'section {i}: {a:08x}+{s:x}{" code" if x else ""}{" bss" if d is None else ""}')
    begin, end, img = m.code_range()
    print(f'module {m.id}: code {begin:08x}-{end:08x}, hash {fnv1a64(img):016x}')
    if '--verify' in argv:
        return verify(m, open(argv[argv.index('--verify') + 1], 'rb').read(), 0x80000000)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
