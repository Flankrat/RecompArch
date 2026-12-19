# SPDX-License-Identifier: GPL-3.0-or-later
"""Finds where a game links its .rel module, from a memory dump: the values for the recipe.

  RECOMP_GAME=<game> python tools/rel_dump.py GAMEID      (tools/build_generated.py runs it
                                                          when out/<id>/mem1_dump.bin exists)
  python tools/rel_dump.py --help

Some games keep most of their code in .rel modules that they load and link at run time
(Zero Gravity: _MAIN.REL inside a CRI .cvm archive), so the code is not in main.dol and
would otherwise run in the interpreter. Like tools/rso.py does for Black Knight's HOME menu
module, this works from a memory dump taken after the game linked its modules, where the
code is already relocated to its final addresses. Normally this is done once, by whoever
adds a release: it prints the recipe's "module" entry (base, bss, code_hash), after which
every build links the module from the disc itself (tools/modules.py, no dump needed). It
also still writes the recompiler's input from the dump, for trying a module out:

  1. run the game once with RECOMP_DUMPMEM1=1: on the first call into code that isn't
     recompiled, the runtime writes MEM1 (24 MiB) to mem1_dump.bin next to the exe;
  2. copy it to out/<game ID>/mem1_dump.bin and run tools/build_generated.py.

The SDK keeps every linked module in a list starting at 0x800030C8 (first) / 0x800030CC
(last); each entry is the module's own header (OSModuleInfo: id, next, prev, numSections,
sectionInfo, ...), whose section table OSLink has turned into absolute addresses (bit 0 =
executable). The script follows that list and collects the module's executable sections
(one code range only, so they have to be adjacent), analyses the functions in them the usual
way, and produces the files tools/rso.py also produces, under out/<id>/ (tools/recomp.py
consumes them):

  rso_image.bin       code of the linked module
  rso_info.json       JSON object: "text" (load address), "size" (bytes), "hash" (FNV-1a 64 of
                      the code) and "data" (list of [addr, size] pairs)
  rso_functions.json  list of functions, laid out like functions.json

The recompiled module is used at run time only when the code found in memory produces the same
hash (runtime/cpu/cpu.cpp); if it does not, the interpreter keeps executing it. A game that
places the module elsewhere (another load order, different memory use) therefore still behaves
correctly.
"""
import json
import os
import struct
import sys

if __name__ == '__main__' and ('-h' in sys.argv or '--help' in sys.argv):
    print(__doc__)
    sys.exit(0)
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from modules import write_module, find_module_file, save_entry     # noqa: E402
from regions import by_id                                         # noqa: E402
from rso import fnv1a64                                           # noqa: E402

MEM1 = 0x80000000          # the dump starts at this address
MODULE_LIST = 0x800030C8   # __OSModuleInfoList: first, last


def modules(mem):
    """[(id, header address, [(addr, size, executable)])] for every linked module."""
    def r32(a):
        return struct.unpack_from('>I', mem, a - MEM1)[0]

    out = []
    m, seen = r32(MODULE_LIST), set()
    while m and m not in seen and MEM1 <= m < MEM1 + len(mem):
        seen.add(m)
        mod_id, nxt, _prev, nsec, secinfo = struct.unpack_from('>5I', mem, m - MEM1)
        secs = []
        for i in range(nsec):
            off, size = struct.unpack_from('>II', mem, secinfo - MEM1 + 8 * i)
            secs.append((off & ~1, size, bool(off & 1)))   # every index, empty ones too
        out.append((mod_id, m, secs))
        m = nxt
    return out


def main():
    region = by_id(sys.argv[1])
    mem = open(region.dump('mem1_dump.bin'), 'rb').read()
    mods = modules(mem)
    if not mods:
        # code the game loaded its own way (NFS Underground's, at 80A20824), not an SDK
        # module: nothing to recompile from it, and the build goes on (it stays interpreted)
        print('no linked module in the dump (code the game loaded without the SDK, or a dump '
              'taken before it linked one): nothing to recompile from it')
        return
    for mod_id, hdr, secs in mods:
        print(f'module {mod_id} at {hdr:08x}: ' + ', '.join(f'{a:08x}+{s:x}{"x" if x else ""}' for a, s, x in secs if a and s))
    if len(mods) > 1:
        print('note: only the first module is recompiled (the runtime has one module slot)')
    mod_id, hdr, secs_all = mods[0]
    secs = [(a, s, x) for a, s, x in secs_all if a and s]
    code = sorted((a, s) for a, s, x in secs if x)
    if not code:
        sys.exit(f'module {mod_id} has no executable section')
    begin, end = code[0][0], code[-1][0] + code[-1][1]
    gaps = sum(b - (a + s) for (a, s), (b, _) in zip(code, code[1:]))
    if gaps > 0x100:
        sys.exit(f'module {mod_id}: executable sections are not contiguous ({gaps:#x} bytes apart)')
    img = mem[begin - MEM1:end - MEM1]
    data = [(a, mem[a - MEM1:a - MEM1 + s]) for a, s, x in secs if not x and a - MEM1 + s <= len(mem)]
    print(f'module {mod_id}: code {begin:08x}-{end:08x} ({len(img):,} bytes)')

    # the recipe entry: base = the module header (OSLink takes the loaded file), bss = the
    # .bss section's block (header byte 0x33: its section index)
    bss_sec = mem[hdr - MEM1 + 0x33]
    bss = secs_all[bss_sec][0] if bss_sec < len(secs_all) else 0
    code_hash = f'{fnv1a64(img):016x}'
    found, compression = find_module_file(region, hdr, bss, code_hash, mod_id=mod_id, code_size=len(img))
    if found:
        entry = {'file': found, 'base': f'{hdr:08X}', 'bss': f'{bss:08X}', 'code_hash': code_hash}
        if compression:
            entry['compression'] = compression
        save_entry(region, entry)
    else:
        print('recipe.json, this release: "module": { "file": "<path in the install>", '
              f'"base": "{hdr:08X}", "bss": "{bss:08X}", "code_hash": "{code_hash}" }}  (no file in the install '
              'links to this code: entry not saved)')
    write_module(region, begin, img, data,
                 {'module': mod_id, 'source': 'mem1_dump.bin'})


if __name__ == '__main__':
    main()
