"""Prepare the HOME menu module (hbm_part.rso) for static recompilation.

The game links the module at boot with OSLink, so its relocated code sits at a fixed
MEM2 address. hbm_part.rso is the same file in every release, but where it is loaded
and the main.dol addresses it is linked against are not, so each release needs its own
MEM2 dump taken after linking: RECOMP_DUMPMEM2=1 writes mem2_dump.bin next to the exe on
the first call into MEM2 code; copy it to out/<game ID>/mem2_dump.bin. This finds the
module in it, runs the normal function analysis over its text and writes, to out/<id>/:

  rso_image.bin       relocated text section
  rso_info.json       {"text": addr, "size": n, "hash": fnv1a64, "data": [[addr, size], ...]}
  rso_functions.json  function list (same format as functions.json)

  python tools/rso.py GAMEID      (tools/build_generated.py runs it when there is a dump)

It also prints the release's "module" entry for recipe.json (base, bss, stubs, code_hash):
with that, every build links the module from the disc itself (tools/modules.py,
tools/rso_link.py) and the dump is no longer needed.
"""
import json
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from dol import Section          # noqa: E402
from analyze import Analyzer, cross_targets, data_code_pointers   # noqa: E402

DUMP_BASE = 0x90000000


def fnv1a64(b):
    h = 0xCBF29CE484222325
    for x in b:
        h = ((h ^ x) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


class Image:
    """Minimal Dol-like view (what Analyzer needs) over the linked module."""

    def __init__(self, text, data):
        self.sections = [text] + data
        self.text = [text]
        self.data = data
        self.entry = text.addr

    def section_at(self, addr):
        for s in self.sections:
            if s.addr <= addr < s.end:
                return s
        return None

    def is_text(self, addr):
        s = self.section_at(addr)
        return s is not None and s.kind == 'text'

    def read32(self, addr):
        s = self.section_at(addr)
        if s is None:
            return None
        return struct.unpack_from('>I', s.data, addr - s.addr)[0]

    def words(self, sec):
        n = sec.size // 4
        return struct.unpack(f'>{n}I', sec.data[:n * 4])


def print_recipe_entry(region, rso, mem, load_base, img):
    """Works out where the game put the .bss and the jump stubs, and prints the recipe entry."""
    import rso_link

    def r16(a):
        return struct.unpack_from('>H', mem, a - DUMP_BASE)[0]

    nsec, secoff = struct.unpack_from('>II', rso, 8)
    bss_index = next(i for i in range(nsec) if struct.unpack_from('>II', rso, secoff + 8 * i)[0] == 0
                     and struct.unpack_from('>II', rso, secoff + 8 * i)[1])
    int_off, int_size, ext_off, ext_size = struct.unpack_from('>IIII', rso, 0x30)
    rels = [struct.unpack_from('>III', rso, int_off + 12 * k) for k in range(int_size // 12)]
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
    # (here, not at the top: Image and fnv1a64 are used by tools that run without RECOMP_GAME,
    # tools/layout_report.py from tools/new_game.py --local)
    from regions import by_id
    region = by_id(sys.argv[1])
    if not region.rso():
        # code in MEM2 from a release with no HOME menu module in its recipe (Metroid Prime 3,
        # Super Mario Galaxy): nothing to recompile from the dump. The install's .rso files are
        # recompiled for any load address instead (tools/rel_modules.py rso_files: Metroid
        # Prime Trilogy's code at 9016f0c4 is RSO_rhbm.rso's prolog, its HOME menu)
        print(f'{region.game_id}: no HOME menu .rso in the recipe: nothing to recompile from mem2_dump.bin '
              '(.rso files are recompiled for any load address: tools/rel_modules.py)')
        return
    rso = open(region.rso(), 'rb').read()
    mem = open(region.dump('mem2_dump.bin'), 'rb').read()
    nsec, secoff = struct.unpack_from('>II', rso, 8)
    secs = [struct.unpack_from('>II', rso, secoff + 8 * i) for i in range(nsec)]
    text_off, text_size = secs[1]
    # locate the linked module: relocations only touch a few words, so match a run
    probe = rso[text_off + 0x2800:text_off + 0x2820]
    i = mem.find(probe)
    if i < 0:
        sys.exit('module text not found in the dump')
    text_addr = DUMP_BASE + i - 0x2800
    load_base = text_addr - text_off
    print(f'module loaded at {load_base:08x}, text {text_addr:08x}+{text_size:x}')
    img = mem[text_addr - DUMP_BASE:text_addr - DUMP_BASE + text_size]
    text = Section('text', 1, 0, text_addr, img)
    data = []
    for idx, (off, size) in enumerate(secs[2:], start=2):
        if off and size and load_base + off + size - DUMP_BASE <= len(mem):
            a = load_base + off
            data.append(Section('data', idx, 0, a, mem[a - DUMP_BASE:a - DUMP_BASE + size]))

    view = Image(text, data)
    an = Analyzer(view, [text_addr])
    funcs = an.run()
    jt = {t for f in funcs for ts in f.jumptables.values() for t in ts}
    an.starts |= data_code_pointers(an, jt) - an.starts
    while True:
        funcs = an.run()
        extra = cross_targets(an, funcs) - an.starts
        if not extra:
            break
        an.starts |= extra
    funcs = [f for f in funcs if text_addr <= f.start < text_addr + text_size]
    print(f'{len(funcs)} functions')
    print_recipe_entry(region, rso, mem, load_base, img)
    open(region.out('rso_image.bin'), 'wb').write(img)
    json.dump([f.to_json() for f in funcs], open(region.out('rso_functions.json'), 'w'))
    json.dump({'text': text_addr, 'size': text_size, 'hash': fnv1a64(img),
               'data': [[s.addr, s.size] for s in data]},
              open(region.out('rso_info.json'), 'w'))


if __name__ == '__main__':
    main()
