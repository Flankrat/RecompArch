"""Recompiler inputs for a HOME menu module, taken from a MEM2 memory dump.

  RECOMP_GAME=<game> python tools/rso.py GAMEID

A game with a HOME menu module (recipe.json "home_menu_rso", an .rso file) links it into MEM2
while it runs. Given a dump of MEM2 taken after that link (mem2_dump.bin, see
regions.Region.dump), this finds the linked code in the dump, runs the function analysis over
it and writes three files to out/<id>/:

  rso_image.bin       the linked code exactly as it sits in memory
  rso_functions.json  the functions found: a JSON list of {"start", "end", ...} objects
  rso_info.json       {"text": code address, "size": code size, "hash": FNV-1a 64 of the
                      code (an integer), "data": [[address, size], ...] per data section}

It also saves the release's module entry (load base, .bss, jump stubs, code hash), so later
builds link the module from the disc without a dump. tools/build_generated.py runs this
when a dump is there and the release has no module entry yet.
"""
import json
import os
import struct
import sys

# make the sibling tools importable when this file is run from another folder
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from dol import Section                                            # noqa: E402
from analyze import Analyzer, cross_targets, data_code_pointers    # noqa: E402

# guest address of the first byte of a MEM2 dump
DUMP_BASE = 0x90000000


def fnv1a64(b):
    """64-bit FNV-1a hash of the byte string b, as an int."""
    h = 0xCBF29CE484222325                                  # offset basis
    for c in b:
        # xor in the byte, then multiply by the prime, kept to 64 bits
        h = ((h ^ c) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


class Image:
    """What the analysis needs of a program, for a linked module: one code section (text)
    and its data sections (data, a list of Section); lookups work as Dol's do."""

    def __init__(self, text, data):
        self.sections = [text] + list(data)
        self.text = [text]
        self.data = data
        # the module has no entry point of its own: its code start stands in
        self.entry = text.addr

    def section_at(self, addr):
        """The first section that holds addr, or None."""
        for s in self.sections:
            if s.addr <= addr < s.end:
                return s
        return None

    def is_text(self, addr):
        """Whether addr lies in the code section."""
        s = self.section_at(addr)
        return s is not None and s.kind == 'text'

    def read32(self, addr):
        """The big-endian word at addr, or None when no section holds addr."""
        s = self.section_at(addr)
        if s is None:
            return None
        return struct.unpack_from('>I', s.data, addr - s.addr)[0]

    def words(self, sec):
        """Every whole big-endian word of sec's data, as a tuple."""
        return struct.unpack_from(f'>{sec.size // 4}I', sec.data, 0)


def print_recipe_entry(region, rso, mem, load_base, img):
    """Works out where the game put the .bss and the jump stubs, and prints the recipe entry."""
    import rso_link

    def r16(a):
        return struct.unpack_from('>H', mem, a - DUMP_BASE)[0]

    # section count and where the section table starts, from the module header
    nsec, secoff = struct.unpack_from('>II', rso, 8)
    bss_index = next(i for i in range(nsec) if struct.unpack_from('>II', rso, secoff + 8 * i)[0] == 0
                     and struct.unpack_from('>II', rso, secoff + 8 * i)[1])
    # relocation table header (the external table's two words are not used here)
    int_off, int_size = struct.unpack_from('>II', rso, 0x30)
    ext_off, ext_size = struct.unpack_from('>II', rso, 0x38)
    rels = []
    for pos in range(int_off, int_off + int_size - int_size % 12, 12):
        rels.append(struct.unpack_from('>III', rso, pos))
    # the .bss: a lis/addi (HA/LO) pair pointing into it, read back from memory
    bss = None
    for (at, info, add), (at2, info2, add2) in zip(rels, rels[1:]):
        if info == (bss_index << 8 | 6) and info2 == (bss_index << 8 | 4) and add == add2:
            lo = r16(load_base + at2)
            bss = ((r16(load_base + at) << 16) + (lo - 0x10000 if lo & 0x8000 else lo) - add) & 0xFFFFFFFF
            break
    # the stubs: where the first call to an import goes, minus its export's place in the table
    exports = rso_link.sel_exports(open(region.sel(), 'rb').read(), open(region.base_dol(), 'rb').read())
    imp_off, _imp_size, imp_names = struct.unpack_from('>III', rso, 0x4C)
    stubs = None
    for k in range(ext_size // 12):
        at, info, add = struct.unpack_from('>III', rso, ext_off + 12 * k)
        if info & 0xFF == 10:   # R_PPC_REL24
            w = struct.unpack_from('>I', mem, load_base + at - DUMP_BASE)[0]
            li = w & 0x03FFFFFC
            target = (load_base + at + (li - 0x04000000 if li & 0x02000000 else li)) & 0xFFFFFFFF
            name_off = struct.unpack_from('>I', rso, imp_off + 12 * (info >> 8))[0]
            name = rso[imp_names + name_off:rso.index(b'\0', imp_names + name_off)].decode()
            stubs = target - rso_link.STUB_SIZE * exports[name][1]
            break
    code_hash = f'{fnv1a64(img):016x}'
    if bss is None or stubs is None:
        print(f'could not work out the .bss or stub block from the dump (bss {bss}, stubs {stubs}): entry not saved')
        return
    from modules import save_entry
    from game_config import CONFIG
    save_entry(region, {'file': CONFIG['home_menu_rso'], 'base': f'{load_base:08X}', 'bss': f'{bss:08X}',
                        'stubs': f'{stubs:08X}', 'code_hash': code_hash})


def main():
    # (regions needs a selected game, so it is imported here and not at the top: Image and
    # fnv1a64 are used by tools that run without one)
    from regions import by_id
    region = by_id(sys.argv[1])
    if not region.rso():
        print(f'{region.game_id}: the recipe names no HOME menu module, so the dump has nothing to '
              'recompile here (.rso files are recompiled for any load address by tools/rel_modules.py)')
        return
    with open(region.rso(), 'rb') as fp:
        rso = fp.read()
    with open(region.dump('mem2_dump.bin'), 'rb') as fp:
        mem = fp.read()

    # section table: count and offset at byte 8, 8-byte entries (offset, size); 1 is the code
    nsec, secoff = struct.unpack_from('>II', rso, 8)
    text_off, text_size = struct.unpack_from('>II', rso, secoff + 8 * 1)

    # find the linked code in the dump by a 32-byte stretch that linking leaves alone
    probe = rso[text_off + 0x2800:text_off + 0x2800 + 32]
    i = mem.find(probe)
    if i < 0:
        sys.exit(f'{region.game_id}: the module\'s code was not found in the MEM2 dump')
    text_addr = DUMP_BASE + i - 0x2800
    load_base = text_addr - text_off
    print(f'module loaded at {load_base:08X}, code {text_addr:08X} size {text_size:X}')

    # the linked code as it is in memory
    image = mem[text_addr - DUMP_BASE:text_addr - DUMP_BASE + text_size]
    text = Section('text', 1, 0, text_addr, image)

    # data sections that have file contents and lie wholly inside the dump
    data = []
    for k in range(2, nsec):
        off, size = struct.unpack_from('>II', rso, secoff + 8 * k)
        if not off or not size:
            continue
        addr = load_base + off
        if addr + size - DUMP_BASE > len(mem):
            continue
        data.append(Section('data', k, 0, addr, mem[addr - DUMP_BASE:addr - DUMP_BASE + size]))

    # function analysis: a first sweep, then pointers found in data, then split points
    # between functions until nothing new appears
    an = Analyzer(Image(text, data), [text_addr])
    funcs = an.run()
    jt_targets = {t for f in funcs for ts in f.jumptables.values() for t in ts}
    an.starts |= data_code_pointers(an, jt_targets) - an.starts
    while True:
        funcs = an.run()
        extra = cross_targets(an, funcs) - an.starts
        if not extra:
            break
        an.starts |= extra
    # keep only functions that start in the module's code
    funcs = [f for f in funcs if text_addr <= f.start < text_addr + text_size]
    print(f'{len(funcs)} functions found')

    print_recipe_entry(region, rso, mem, load_base, image)

    os.makedirs(region.out(), exist_ok=True)
    with open(region.out('rso_image.bin'), 'wb') as fp:
        fp.write(image)
    with open(region.out('rso_functions.json'), 'w') as fp:
        json.dump([f.to_json() for f in funcs], fp)
    with open(region.out('rso_info.json'), 'w') as fp:
        json.dump({'text': text_addr, 'size': text_size, 'hash': fnv1a64(image),
                   'data': [[s.addr, s.size] for s in data]}, fp)


if __name__ == '__main__':
    main()
