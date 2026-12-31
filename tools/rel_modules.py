# SPDX-License-Identifier: GPL-3.0-or-later
"""Recompiles code modules (.rel) wherever the game happens to load them.

  RECOMP_GAME=<game> python tools/rel_modules.py GAMEID     (tools/build_generated.py runs it)
  python tools/rel_modules.py --help

Many games load code from .rel files while running (Brawl: one per fighter, stage and menu,
126 in all) and put each wherever their memory allows, so the address changes from run to
run. tools/modules.py handles modules that always land at one place; this handles the rest,
with no memory dump and nothing to write down per game:

1. Each .rel is linked at a stand-in address (CANON_BASE): relocations against main.dol get
   their real values (main.dol never moves), the ones against the module itself get stand-in
   addresses, and the ones against other modules get placeholders.
2. The linked code is analysed like any module (functions, jump tables).
3. Every instruction whose value the game's OSLink fills in at load time (relocations
   against the module itself or another module) is listed in "dyn": the recompiled code
   reads that value from the instruction in memory while it runs (an address half from a
   lis/addi/ori or a load/store offset: "imm"; a branch into another module: "rel24"), so
   it is right wherever the modules are. Return addresses and jump-table cases are worked
   out from where the module really is (g_ppcModDelta, set by the runtime).
4. The hash the runtime checks the module in memory against leaves those words out
   ("masked"): it is the same before and after linking, at any address.

Which files: for another program on the disc (a .tgc, tools/regions.py Executable), the .rel
files on that .tgc's own disc and in its uncompressed RARC archives (tools/rarc.py). A module
file may be .rel, .rel.LZ (Nintendo LZ77, tools/lz.py; New Super Mario Bros. Wii) or .rel.szs
(Yaz0, tools/yaz0.py; Animal Crossing's foresta.rel.szs). Otherwise recipe.json
"relocatable_modules": a list of install folders (every .rel in them), or false for none.
Without it, every .rel file of the install that no "module" or "modules" entry names (those
load at one place: tools/modules.py). Also the modules inside the archives recipe.json
"module_archives" lists (Brawl .pac files, tools/brawl_arc.py), as "<archive>:<index>"
(named <archive>_<index>), and those inside the install's archives of modules (a .arc/.szs
with "rel" in its name, RARC or U8: Skyward Sword's files/rels.arc), as "<archive>:<path in
it>" (named after the file), each unless the same file is there loose. And, in a
game whose recipe names no module, any file with "rel" or "module" in its path that starts with
a module's header (unpacked first when it is LZ10/LZ11 or Yaz0), and any in a CRI .cvm archive
(unnamed_modules: how Super Paper Mario's files/rel/relF.bin and Zero Gravity's _MAIN.REL in
Image2.cvm are found on a disc without a recipe).

Wii .rso modules (the RSO library's, linked by symbol name: Metroid Prime Trilogy's game
code is ~150 of them, files/<game>/RSO/Production/*.rso) are done the same way
(link_canonical_rso): linked at the stand-in address, every value the game's RSO linker
fills in (relocations against the module's own sections and every import) read from memory
while the code runs, and those words left out of the hash. Each program gets the .rso files
whose static module (the selfile.sel next to them) is its own (rso_files: the .sel's
exported functions must be function starts in that program's code). The runtime has no
module list to read for them: it finds a linked .rso by its header in memory
(runtime/cpu/cpu.cpp RsoLookup), so their info.json "module" is RSO_MODULE_ID.

Writes out/<id>/relmods/<name>/image.bin, functions.json, info.json per module (skipped when
the file and this tool's version are unchanged) and out/<id>/relmods/index.json.
"""
import collections
import functools
import hashlib
import json
import os
import re
import struct
import sys

if __name__ == '__main__' and ('-h' in sys.argv or '--help' in sys.argv):
    print(__doc__)
    sys.exit(0)
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import analyze                                                    # noqa: E402
import brawl_arc                                                  # noqa: E402
import cvm                                                        # noqa: E402
import rarc                                                       # noqa: E402
import rel_link                                                   # noqa: E402
import tgc                                                        # noqa: E402
import yaz0                                                       # noqa: E402
import lz                                                         # noqa: E402
from pool import process_pool   # noqa: E402  (threads on Android, tools/pool.py)
from rel_link import (R_PPC_ADDR16, R_PPC_ADDR16_HA, R_PPC_ADDR16_HI, R_PPC_ADDR16_LO,   # noqa: E402
                      R_PPC_REL24, R_DOLPHIN_END, R_DOLPHIN_NOP, R_DOLPHIN_SECTION)

CANON_BASE = 0x81000000   # stand-in load address: within branch reach of main.dol (+-32 MiB)
PLACEHOLDER_CALL = 0x80004000   # stand-in target of a branch into another module (main.dol's start)
VERSION = 7               # bump when the output changes, so existing modules are redone (a new
                          # version of the finder, analyze.VERSION, does that by itself)
# what a damaged or cut-off file ends in, wherever it is read
READ_ERRORS = (OSError, ValueError, struct.error, IndexError, KeyError, MemoryError)
# info.json "module" of a .rso module (which has no module id): the runtime finds those by
# their header in memory, not in the OS's module list (runtime/cpu/ppc_context.h PPC_RSO_MODULE_ID)
RSO_MODULE_ID = 0x52534F00   # 'RSO\0'

IMM_TYPES = (R_PPC_ADDR16, R_PPC_ADDR16_LO, R_PPC_ADDR16_HI, R_PPC_ADDR16_HA)
RELATIVE_TYPES = (R_PPC_REL24, rel_link.R_PPC_REL14, rel_link.R_PPC_REL14_BRTAKEN, rel_link.R_PPC_REL14_BRNTAKEN)


def _check_section(index, off, size, executable, file_size):
    """Refuses a section no real module has: in a damaged file one could be gigabytes long. (One
    without a place in the file, off 0, is the .bss.)"""
    if off and off + size > file_size:
        raise ValueError(f'section {index} reaches past the end of the file')
    if executable and size and (not off or off % 4):
        raise ValueError(f'section {index} is code, but not at a place code can be')


def link_canonical(rel):
    """Links a .rel at CANON_BASE (its .bss right after the file). Returns (LinkedModule,
    dyn {code address: 'imm' | 'rel24'}, masked [code addresses], problems [str])."""
    (mod_id, _n, _p, _nsec, _secoff, _name, _ns, _ver, bss_size, _ro, impoff, impsize) = struct.unpack_from('>12I', rel, 0)
    base = CANON_BASE
    bss = (base + len(rel) + 31) & ~31
    secs, addr = [], {}
    for i, (off, size, execu) in enumerate(rel_link.section_table(rel)):
        _check_section(i, off, size, execu, len(rel))
        if off:
            a, data = base + off, bytearray(rel[off:off + size])
        elif size:
            a, data = bss, None
        else:
            a, data = 0, None
        secs.append([a, size, execu, data])
        addr[i] = a
    dyn, masked, problems, dol_calls, ext_refs = {}, set(), [], set(), set()
    for imp_id, sec, pos, typ, rsec, addend in rel_link.relocations(rel, impoff, impsize):
        P = secs[sec][0] + pos
        if imp_id == 0:
            S = addend                                   # main.dol: the real address
        elif imp_id == mod_id:
            S = (addr[rsec] + addend) & 0xFFFFFFFF       # itself: the stand-in address
        else:
            S = PLACEHOLDER_CALL if typ == R_PPC_REL24 else 0   # another module: placeholder
            if typ in (R_PPC_REL24, rel_link.R_PPC_ADDR32):
                ext_refs.add((imp_id, rsec, addend))   # a call or pointer into it
        rel_link.apply_reloc(secs[sec], pos, typ, S, P)
        if imp_id == 0 and typ == rel_link.R_PPC_ADDR32:
            dol_calls.add(addend)   # maybe a pointer to a main.dol function (a callback)
        if not secs[sec][2] or (imp_id == mod_id and typ == R_PPC_REL24):
            continue   # data, or a branch within the module: the same at any load address
        insn = P & ~3
        if imp_id == 0:
            # main.dol never moves: an absolute value is the same anywhere; a branch to it
            # is relative, so its word changes with the load address (left out of the
            # hash) but the target is known now (recompiled as a direct call)
            if typ in RELATIVE_TYPES:
                masked.add(insn)
                dol_calls.add(addend)
            continue
        masked.add(insn)
        if typ in IMM_TYPES and (P & 3) == 2:
            dyn[insn] = 'imm'
        elif typ == R_PPC_REL24 and imp_id != mod_id:
            dyn[insn] = 'rel24'
        else:
            problems.append(f'relocation type {typ} at {insn:08x} in code')
    m = rel_link.LinkedModule(mod_id, [(i, a, s, x, d) for i, (a, s, x, d) in enumerate(secs)])
    unrelocated_branches(m, masked, dyn)
    m.dol_calls = sorted(dol_calls)   # main.dol addresses its code branches to
    m.ext_refs = sorted(ext_refs)     # (module id, section, offset) it calls or points at
    return m, dyn, sorted(masked), problems


def unrelocated_branches(m, masked, dyn):
    """A branch out of the module that no relocation fills in was resolved when the module was
    built, for the one place the game always loads it (Brawl's menus call main.dol's memcpy
    like that): its target depends on where the module is, so it is worked out from the
    branch in memory when it runs, like a branch into another module (added to dyn)."""
    begin, end, _ = m.code_range()
    for _, a, s, x, d in m.sections:
        if not x or d is None:
            continue
        if s % 4:
            struct.unpack_from('>I', d, s & ~3)   # (a damaged file: refused, as every read past the end)
        for at, w in enumerate(struct.unpack_from(f'>{s // 4}I', d)):
            if w & 0xFC000002 != 0x48000000:
                continue
            place = a + 4 * at
            if place in masked:
                continue
            t = (place + ((w & 0x03FFFFFC) ^ 0x02000000) - 0x02000000) & 0xFFFFFFFF
            if not begin <= t < end:
                dyn[place] = 'rel24'


# ---- Wii .rso modules (the RSO library; Dolphin's Core/Debugger/RSO.h has the layout, and
# tools/rso_link.py links one at a fixed place). Header (big-endian, 0x58 bytes): next, prev
# (0 in the file), section count, section table offset, name offset, name size, version, .bss
# size, then bytes prolog/epilog/unresolved/.bss section, the prolog/epilog/unresolved
# offsets in their section, then (offset, size) of the internal relocations, the external
# ones, the exports (+ their name table) and the imports (+ theirs). Sections are (offset in
# the file, size); offset 0 with a size is the .bss. Relocations are 12 bytes: the offset of
# the spot from the start of the file, symbol << 8 | type, addend; an internal one's symbol
# is a section of the module, an external one's an import (resolved by name, from the
# static module's .sel or another .rso). Exports are (name offset, offset in its section,
# section, hash); imports (name offset, value, offset of its first external relocation).
# Once linked, the game's copy of the header holds addresses instead of offsets (a section
# table entry is where that section is; Metroid Prime Trilogy's RSO_ScriptWorldTeleporter
# at 80a185c0 had its table at 80a18618 = header + 0x58 and its code at 80a186d8): the
# runtime finds a linked module by that (cpu.cpp RsoLookup).

SHN_ABS = 0xFFF1   # a .sel export whose value is absolute (tools/rso_link.py)


def _cstr(b, o):
    return b[o:b.index(b'\0', o)].decode('ascii', 'replace')


def is_rso(data):
    """Whether bytes look like an unlinked .rso/.sel file: an empty link, a section table
    right after the 0x58-byte header and a version of 1."""
    if len(data) < 0x58:
        return False
    nxt, prv, nsec, secoff, _no, _ns, ver = struct.unpack_from('>7I', data, 0)
    return nxt == 0 and prv == 0 and 0 < nsec < 64 and secoff == 0x58 and ver == 1 and secoff + 8 * nsec <= len(data)


def rso_tables(rso):
    """The parts of a .rso: {'sections': [(offset, size)], 'code': its code section (the
    prolog's), 'entries': [prolog, epilog, unresolved] as (section, offset), 'internal' /
    'external': [(offset in the file, symbol, type, addend)], 'exports': [(name, section,
    offset)], 'imports': [name]}."""
    nsec, secoff = struct.unpack_from('>II', rso, 8)
    psec, esec, usec, _bsec = rso[0x20:0x24]
    prolog, epilog, unres = struct.unpack_from('>3I', rso, 0x24)
    io, isz, eo, esz, xo, xsz, xn, mo, msz, mn = struct.unpack_from('>10I', rso, 0x30)
    rels = lambda o, n: [(at, info >> 8, info & 0xFF, add) for at, info, add in      # noqa: E731
                         (struct.unpack_from('>III', rso, o + 12 * k) for k in range(n // 12))]
    exports = []
    for k in range(xsz // 16):
        n, off, sec, _h = struct.unpack_from('>IIII', rso, xo + 16 * k)
        exports.append((_cstr(rso, xn + n), sec, off))
    imports = [_cstr(rso, mn + struct.unpack_from('>I', rso, mo + 12 * k)[0]) for k in range(msz // 12)]
    return {'sections': [struct.unpack_from('>II', rso, secoff + 8 * i) for i in range(nsec)], 'code': psec,
            'entries': [(psec, prolog), (esec, epilog), (usec, unres)],
            'internal': rels(io, isz), 'external': rels(eo, esz), 'exports': exports, 'imports': imports}


def link_canonical_rso(rso, static=None):
    """Links a .rso at CANON_BASE (its .bss right after the file), like link_canonical does a
    .rel. static: {name: main.dol address} of the functions the static module (.sel) exports,
    or None: an import found there is linked to it (the analysis then sees the real callee),
    any other import to a placeholder; either way the game's linker fills it in at run time,
    so the word is masked and read from memory (an import may also be another .rso's, or the
    module's own "unresolved" function while that one isn't loaded). Returns (LinkedModule,
    dyn, masked, problems) like link_canonical; the LinkedModule also has dol_calls (main.dol
    functions it calls or points at), imports (names it calls or points at), entries (the
    stand-in addresses of its prolog/epilog/unresolved functions and exported functions:
    called from outside, so function starts) and exports ({name: stand-in address})."""
    t = rso_tables(rso)
    base = CANON_BASE
    bss = (base + len(rso) + 31) & ~31
    secs = []
    rel_link.check_sections([(off & ~1, size) for off, size in t['sections']], len(rso))
    for i, (off, size) in enumerate(t['sections']):
        execu = i == t['code']   # (an .rso marks no section executable: its code is the prolog's)
        off &= ~1
        _check_section(i, off, size, execu, len(rso))
        if off:
            secs.append([base + off, size, execu, bytearray(rso[off:off + size])])
        elif size:
            secs.append([bss, size, False, None])
        else:
            secs.append([0, 0, False, None])

    def locate(at):
        for i, (a, size, _, data) in enumerate(secs):
            if data is not None and a <= base + at < a + size:
                return i, base + at - a
        raise ValueError(f'relocation at file offset {at:x} is outside the module')

    dyn, masked, problems, dol_calls, imported = {}, set(), [], set(), set()
    static = static or {}
    for external, table in ((False, t['internal']), (True, t['external'])):
        for at, sym, typ, add in table:
            sec, pos = locate(at)
            P = secs[sec][0] + pos
            if external:
                name = t['imports'][sym] if sym < len(t['imports']) else ''
                target = static.get(name)
                if target is not None and typ in (R_PPC_REL24, rel_link.R_PPC_ADDR32):
                    dol_calls.add(target)   # a main.dol function it calls or points at
                elif typ in (R_PPC_REL24, rel_link.R_PPC_ADDR32):
                    imported.add(name)      # another module's (or a main.dol data symbol)
                S = ((target if target is not None else PLACEHOLDER_CALL if typ == R_PPC_REL24 else 0) + add) & 0xFFFFFFFF
            else:
                if sym >= len(secs):
                    problems.append(f'relocation against section {sym} at {P:08x}')
                    continue
                S = (secs[sym][0] + add) & 0xFFFFFFFF
            rel_link.apply_reloc(secs[sec], pos, typ, S, P)
            if not secs[sec][2]:
                continue   # data: the code reads it from memory anyway
            insn = P & ~3
            # a branch within the module (between its own sections, which keep their places
            # relative to each other: only the .bss is elsewhere): the same at any address
            if not external and typ in RELATIVE_TYPES and secs[sym][3] is not None:
                continue
            masked.add(insn)
            if typ in IMM_TYPES and (P & 3) == 2:
                dyn[insn] = 'imm'
            elif typ == R_PPC_REL24:
                dyn[insn] = 'rel24'   # (an import: whatever the linker made it, read when it runs)
            elif typ == rel_link.R_PPC_ADDR32:
                pass   # a pointer kept in the code: masked; the code reads it from memory
            else:
                problems.append(f'relocation type {typ} at {insn:08x} in code')
    m = rel_link.LinkedModule(RSO_MODULE_ID, [(i, a, s, x, d) for i, (a, s, x, d) in enumerate(secs)])
    unrelocated_branches(m, masked, dyn)
    m.dol_calls = sorted(dol_calls)
    m.ext_refs = []                      # (a .rel's (module id, section, offset) references)
    m.imports = sorted(imported)
    m.exports = {n: secs[s][0] + o for n, s, o in t['exports'] if s < len(secs) and secs[s][2]}
    m.entries = sorted({secs[s][0] + o for s, o in t['entries'] if s < len(secs) and secs[s][2]} | set(m.exports.values()))
    return m, dyn, sorted(masked), problems


def sel_text_exports(sel, dol):
    """The functions a static module (.sel) exports, as {name: main.dol address}, if `dol`
    (a program's main.dol bytes) is the program it describes, else None. A .sel names its
    sections by the program's ELF section numbers, not the DOL's, so which DOL text section
    its biggest group of exports is in (.text) is worked out: the one where nearly all of them
    land on a function start (a stack frame or mflr, or right after a blr/bctr/b or padding).
    Only those are returned (data exports aren't needed: the code reads those from memory)."""
    if not is_rso(sel):
        return None
    off, size, names = struct.unpack_from('>III', sel, 0x40)
    groups = {}
    for k in range(size // 16):
        n, value, sec, _h = struct.unpack_from('>IIII', sel, off + 16 * k)
        if sec != SHN_ABS:
            groups.setdefault(sec, []).append((_cstr(sel, names + n), value))
    if not groups:
        return None
    sec, exports = max(groups.items(), key=lambda kv: len(kv[1]))
    if len(exports) < 3:
        return None
    offs = struct.unpack_from('>7I', dol, 0)
    addrs = struct.unpack_from('>7I', dol, 0x48)
    sizes = struct.unpack_from('>7I', dol, 0x90)

    def starts_function(o, v):
        w = struct.unpack_from('>I', dol, o + v)[0]
        prev = struct.unpack_from('>I', dol, o + v - 4)[0] if v >= 4 else 0
        return ((w >> 16) == 0x9421 or w == 0x7C0802A6 or prev in (0, 0x4E800020, 0x4E800420)
                or ((prev >> 26) == 18 and not prev & 1))
    # (the compiler's register save/restore entries, _savegpr_14 .. _restfpr_31, start in the
    # middle of one routine: not counted)
    counted = [(n, v) for n, v in exports if not n.startswith(('_savegpr', '_restgpr', '_savefpr', '_restfpr'))]
    for o, a, s in zip(offs, addrs, sizes):
        if not s:
            continue
        inside = [(n, v) for n, v in exports if v < s and not v & 3]
        good = sum(starts_function(o, v) for n, v in counted if v < s and not v & 3)
        if len(inside) == len(exports) and good >= 0.9 * len(counted):
            return {n: a + v for n, v in exports}
    return None


def masked_hash(img, begin, masked):
    """FNV-1a 64 of the code with the words the game's linker fills in zeroed (as the runtime
    computes it on the module in memory)."""
    b = bytearray(img)
    for a in masked:
        b[a - begin:a - begin + 4] = b'\0\0\0\0'
    return rel_link.fnv1a64(b)


@functools.lru_cache(maxsize=2)
def _disc_archive(full):
    """The files of a RARC/U8 archive of the install (kept: Skyward Sword's rels.arc, 12 MB, is
    read once for all the modules in it)."""
    with open(full, 'rb') as fp:
        return rarc.files(fp.read())


def disc_archive_files(root, have):
    """The .rel files inside the install's archives of modules, as "<archive>:<path in it>",
    leaving out any that is the same file as one in `have` (loose .rel paths). An archive of
    modules is a .arc/.szs file with "rel" in its name (Skyward Sword's files/rels.arc, a U8
    archive; The Wind Waker's RELS.arc, a RARC one): the many model and stage archives of a
    disc are passed over without being read."""
    same = None   # (the files' digests: worked out when there is something to compare them with)
    out = []
    for folder, _, names in os.walk(root):
        for n in sorted(names):
            low = n.lower()
            if 'rel' not in low or not low.endswith(('.arc', '.szs')):
                continue
            full = os.path.join(folder, n)
            with open(full, 'rb') as fp:
                if not rarc.is_archive(fp.read(4)):
                    continue
            try:
                members = _disc_archive(full)
            except READ_ERRORS as e:
                _note(e)
                continue   # (not an archive after all)
            rel = os.path.relpath(full, root).replace(os.sep, '/')
            for m, data in sorted(members.items()):
                if not is_rel_name(m.rsplit('/', 1)[-1]):
                    continue
                if same is None:
                    same = _digests(root, have)
                try:
                    if same and hashlib.sha1(_unpack(m, data)).digest() in same:
                        continue
                except READ_ERRORS:
                    pass   # (damaged: build says so)
                out.append(f'{rel}:{m}')
    return sorted(out)


def _unpack(name, data):
    """A module file's bytes as the game links them (LZ / Yaz0 decompressed)."""
    # (LZ in a file of another name, unnamed_modules: when only its unpacked start is a module's)
    if yaz0.is_yaz0(data):
        unpack = yaz0.decompress
    elif lz.is_lz(data) and (name.lower().endswith('.lz') or not is_rel_header(data[:HEAD])
                             and is_rel_header(_unpacked_head(data[:4 * HEAD]))):
        unpack = lz.decompress
    else:
        return data
    if _unpacked_size(data) > MODULE_SIZE_LIMIT:
        raise ValueError(f'it says it unpacks to {_unpacked_size(data):,} bytes')
    return unpack(data)


def _unpacked_size(data):
    """How long an LZ10/LZ11 or Yaz0 file says it is when unpacked."""
    if yaz0.is_yaz0(data):
        return struct.unpack_from('>I', data, 4)[0]
    return int.from_bytes(data[1:4], 'little') or struct.unpack_from('<I', data, 4)[0]


HEAD = 0x200   # enough of a file for a module's header and section table


def _unpacked_head(head):
    """The unpacked start of an LZ10/LZ11 or Yaz0 file, from its first bytes; b'' if it isn't one."""
    try:
        if lz.is_lz(head):
            return lz.decompress(head, HEAD // 4)
        if yaz0.is_yaz0(head):
            return yaz0.decompress(head[:4] + struct.pack('>I', min(HEAD // 4, struct.unpack_from('>I', head, 4)[0])) + head[8:])
    except (ValueError, IndexError, struct.error):
        pass
    return b''


def is_rel_header(head, size=None):
    """Whether bytes are the start of a .rel as it is on the disc (OSModuleHeader): not linked to
    others yet, version 1-3 with the section table right behind the header, sane sections of which
    the code is one, and the tables inside the file (size, when known)."""
    if len(head) < 0x4C:
        return False
    mod_id, following, previous, count, table, _, _, version, _, relocations, imports, imports_size = \
        struct.unpack_from('>12I', head, 0)
    if (following or previous or version not in (1, 2, 3) or table != {1: 0x40, 2: 0x48, 3: 0x4C}[version]
            or not 1 < count <= 64 or not 0 < mod_id < 1 << 20 or imports_size % 8 or not imports_size):
        return False
    if size is not None and not (table < relocations <= size and table < imports <= size - imports_size):
        return False
    shown = min(count, (len(head) - table) // 8)
    sections = [struct.unpack_from('>II', head, table + 8 * i) for i in range(shown)]
    if size is not None and any(off & ~1 and (off & ~1) + n > size for off, n in sections):
        return False
    return any(off & 1 and n for off, n in sections)


def unnamed_modules(root, have, cache=None):
    """The install's code modules that aren't in a file named .rel (install-relative paths,
    "<archive>.cvm:<name>" inside a CRI archive), leaving out copies of those in `have`. Only files
    in a CRI archive or with "rel" or "module" as a word of their path are looked at, and of those
    only the first bytes: reading a little of every file of 110 installed games took 17 minutes
    and found no module anywhere else. (One that is somewhere else is saved while the game runs:
    runtime/cpu/cpu.cpp PPC_OVERRIDE(Link).) cache: a file that keeps the answer while the install
    has the same files with the same sizes."""
    listing, found = [], []
    for folder, dirs, names in os.walk(root):
        dirs.sort()
        for n in sorted(names):
            full = os.path.join(folder, n)
            listing.append((os.path.relpath(full, root).replace(os.sep, '/'), os.path.getsize(full)))
    key = hashlib.sha1(json.dumps([UNNAMED_VERSION, listing]).encode()).hexdigest()
    saved = _saved_modules(cache, key)
    if saved is not None:
        return _without_copies(root, saved, have)
    for path, size in listing:
        name = path.rsplit('/', 1)[-1]
        if not name.lower().endswith('.cvm') and not MODULE_WORDS.search(path.lower()):
            continue
        if size < 0x80 or size > MODULE_SIZE_LIMIT and not name.lower().endswith('.cvm') \
                or is_rel_name(name) or name.lower().endswith('.rso'):
            continue
        full = os.path.join(root, *path.split('/'))
        try:
            if name.lower().endswith('.cvm'):
                with open(full, 'rb') as fp:
                    for inner, (off, inner_size) in sorted(cvm.files(full).items()):
                        fp.seek(off)
                        if inner_size <= MODULE_SIZE_LIMIT and _holds_module(fp.read(4 * HEAD), inner_size):
                            found.append(f'{path}:{inner}')
                continue
            with open(full, 'rb') as fp:
                if _holds_module(fp.read(4 * HEAD), size):
                    found.append(path)
        except READ_ERRORS as e:
            _note(e)
            continue
    if cache:
        os.makedirs(os.path.dirname(cache), exist_ok=True)
        _write_json(cache, {'key': key, 'found': found})
    return _without_copies(root, found, have)


def _write_json(path, value):
    """Writes under another name first: a build that is stopped here leaves no half a file."""
    unfinished = f'{path}.{os.getpid()}.tmp'
    with open(unfinished, 'w', encoding='utf-8') as fp:
        json.dump(value, fp)
    os.replace(unfinished, path)


def _read_json(path):
    """What a file this tool wrote holds; None when it isn't there or can't be used (cut off)."""
    try:
        with open(path, encoding='utf-8') as fp:
            return json.load(fp)
    except (OSError, ValueError, RecursionError):
        return None


def _saved_modules(cache, key):
    """What unnamed_modules kept in the file `cache` for this key; None when there is nothing for
    it or the file can't be used (cut off, damaged): then the install is looked through again."""
    saved = _read_json(cache) if cache else None
    if not isinstance(saved, dict) or saved.get('key') != key:
        return None
    found = saved.get('found')
    return found if isinstance(found, list) and all(isinstance(p, str) for p in found) else None


UNNAMED_VERSION = 1               # raised when what counts as a module changes
MODULE_WORDS = re.compile(r'(?<![a-z])(rels?|modules?)(?![a-z])')
MODULE_SIZE_LIMIT = 32 << 20      # (no console memory holds a bigger one)


def _holds_module(head, size):
    if is_rel_header(head, size):
        return True
    unpacked = _unpacked_head(head)
    return bool(unpacked) and _unpacked_size(head) <= MODULE_SIZE_LIMIT and is_rel_header(unpacked, _unpacked_size(head))


def _digest(root, path):
    """The SHA-1 of a module file's contents, None when it can't be read or unpacked."""
    try:
        return hashlib.sha1(read_file(root, path)).digest()
    except READ_ERRORS as e:
        _note(e)
        return None


_unread = []   # why files of the install could not be read, in this process (wanted: such an answer isn't kept)


def _note(error):
    if isinstance(error, (OSError, MemoryError)):
        _unread.append(error)


def _digests(root, paths):
    """What the readable ones of these files hold (build says which can't be read)."""
    return {_digest(root, p) for p in paths} - {None}


def _without_copies(root, found, have):
    if not found:
        return []
    same = _digests(root, have) | {None}   # (an unnamed file that can't be read isn't a module)
    return [p for p in found if _digest(root, p) not in same]


def read_file(root, path):
    """A module's bytes: an install-relative path, "<archive>.pac:<index>" for one inside a
    Brawl archive (tools/brawl_arc.py), or "<program>.tgc><path>" for one on a .tgc's own disc
    (tools/tgc.py: the Wind Waker demo's on Zelda: Collector's Edition). Yaz0-compressed
    files (those demo modules) are decompressed: the game decompresses them before it links
    them, so the module in memory is the decompressed one."""
    if '>' in path:
        container, inner = path.split('>', 1)
        inner, _, member = inner.partition(':')
        data = _tgc_file(os.path.join(root, *container.split('/')), inner)
        if member:   # in a RARC archive there (tools/rarc.py)
            data = rarc.files(data)[member]
    else:
        name, _, inner = path.partition(':')
        if inner and name.lower().endswith('.cvm'):
            data = cvm.read(os.path.join(root, *name.split('/')), inner)
        elif inner and not inner.isdigit():   # a file in a RARC/U8 archive on the disc
            data = _disc_archive(os.path.join(root, *name.split('/')))[inner]
        else:
            data = open(os.path.join(root, *name.split('/')), 'rb').read()
            data = brawl_arc.read(data, int(inner)) if inner else data
    # (New Super Mario Bros. Wii's rels/*.rel.LZ: tools/lz.py; Yaz0: tools/yaz0.py)
    return _unpack(path, data)


def archived_files(root, have):
    """The modules inside the recipe's "module_archives" (install-relative .pac paths) that this
    install has, as "<archive>:<index>", leaving out any that is the same file as one in
    `have` (loose .rel paths): Project+ keeps its Syringe loader's core in common2.pac, next to
    copies of modules it also has as files."""
    from game_config import CONFIG
    archives = CONFIG.get('module_archives') or []
    if not archives:
        return []
    same = _digests(root, have)
    out = []
    for arc in archives:
        full = os.path.join(root, *arc.split('/'))
        if not os.path.exists(full):
            continue
        try:
            with open(full, 'rb') as fp:
                members = list(brawl_arc.entries(fp.read()))
        except READ_ERRORS as e:
            _note(e)
            continue   # (damaged)
        for index, _, data in members:
            if brawl_arc.rel_id(data) is not None and hashlib.sha1(data).digest() not in same:
                out.append(f'{arc}:{index}')
    return out


# The scripts that say which files are modules: what they found before one of them changed is not used
FINDERS = ('brawl_arc.py', 'cvm.py', 'lz.py', 'rarc.py', 'regions.py', 'rel_modules.py', 'tgc.py', 'yaz0.py')


def wanted(region):
    """(wanted_files, rso_files) of a region. A build asks three times, in different programs (tools/stage.py, this one
    and the coverage report), and looking into the disc's archives takes seconds: out/<id>/wanted_modules.json keeps the
    answer for the same files (names, sizes, dates), recipe and scripts."""
    root = region.data_dir()
    if not root:
        return _wanted(region)
    key, cache = _wanted_key(region, root), region.out('wanted_modules.json')
    saved = _read_json(cache)
    if isinstance(saved, dict) and saved.get('key') == key:
        return saved['files'], [tuple(p) for p in saved['rsos']]
    before = len(_unread)
    files, rsos = _wanted(region)
    if len(_unread) == before:   # (else a file another program had open would be left out until the install changes)
        os.makedirs(os.path.dirname(cache), exist_ok=True)
        _write_json(cache, {'key': key, 'files': files, 'rsos': rsos})
    return files, rsos


def _wanted_key(region, root):
    """What wanted's answer depends on, as a hash."""
    from game_config import CONFIG
    from regions import Executable
    program = isinstance(region, Executable)
    main_ = region.parent if program else region
    h = hashlib.sha256(json.dumps([
        region.game_id, os.path.relpath(region.source_file() or root, root) if program else None,
        [CONFIG.get(k) for k in ('relocatable_modules', 'module_archives', 'home_menu_rso')],
        main_.module(), main_.recipe_modules()], sort_keys=True).encode())
    for name in FINDERS:
        script = os.path.join(os.path.dirname(os.path.abspath(__file__)), name)
        if os.path.isfile(script):
            with open(script, 'rb') as fp:
                h.update(hashlib.sha256(fp.read()).digest())
    h.update('\n'.join(sorted(_listing(root, ''))).encode('utf-8', 'surrogatepass'))
    return h.hexdigest()


def _listing(folder, place):
    """The files of a folder and those in it, a line each: path, size, date."""
    with os.scandir(folder) as entries:
        for e in entries:
            if e.is_dir(follow_symlinks=False):
                yield from _listing(e.path, f'{place}{e.name}/')
            else:
                try:
                    seen = e.stat()
                    yield f'{place}{e.name}|{seen.st_size}|{seen.st_mtime_ns}'
                except OSError:
                    yield f'{place}{e.name}|-'   # (a link to nothing)


def wanted_files(region):
    """Install-relative paths of the .rel files to recompile this way (see the module doc),
    then the modules inside the recipe's "module_archives". For another program on the disc
    (tools/regions.py Executable): the .rel files on its .tgc's own disc (the recipe's
    settings are the release's main program's)."""
    return wanted(region)[0]


def _wanted(region):
    """wanted, looked up in the install."""
    from regions import Executable
    # (and this program's .rso modules, rso_files)
    linked_by_name = rso_files(region)
    rsos = [p for p, _ in linked_by_name]
    if isinstance(region, Executable):
        return program_files(region) + rsos, linked_by_name
    from game_config import CONFIG
    found = loose_files(region)
    if found is None:
        return rsos, linked_by_name
    found = found + archived_files(region.data_dir(), found) + disc_archive_files(region.data_dir(), found)
    # (a recipe that says which module the game links and where, tools/modules.py, knows better:
    # Super Paper Mario's disc has a second one it never links)
    if isinstance(CONFIG.get('relocatable_modules'), list) or region.module() or region.recipe_modules():
        return found + rsos, linked_by_name
    return found + unnamed_modules(region.data_dir(), found, region.out('unnamed_modules.json')) + rsos, linked_by_name


def program_dol(region):
    """The program's main.dol bytes as installed (another program's: read from its file on
    the disc, tools/tgc.py), or None."""
    from regions import Executable
    if isinstance(region, Executable):
        src = region.source_file()
        return tgc.program_of(src) if src else None
    path = region.base_dol()
    return open(path, 'rb').read() if os.path.exists(path) else None


@functools.lru_cache(maxsize=16)
def _sel_exports_cached(sel_path, dol_sha):
    """sel_text_exports of an install's .sel for the program with this main.dol (cached:
    every module of a folder shares its .sel)."""
    return sel_text_exports(open(sel_path, 'rb').read(), _DOLS[dol_sha])


_DOLS = {}   # main.dol bytes by their sha1 (for _sel_exports_cached)


def static_exports(sel_path, dol):
    """{name: main.dol address} of the functions the .sel at sel_path (a full path) exports,
    if it is the static module of the program `dol` (bytes), else None."""
    sha = hashlib.sha1(dol).hexdigest()
    _DOLS[sha] = dol
    return _sel_exports_cached(sel_path, sha)


def rso_files(region):
    """The .rso modules this program links, as [(install-relative path, its .sel's
    install-relative path or None)]: every .rso of the install that the recipe doesn't
    already link at one place ("home_menu_rso", a "module"/"modules" entry: tools/rso.py,
    tools/modules.py), in a folder whose .sel (the static module: what the program exports to
    its modules) is this program's (static_exports). A folder without a .sel goes with the
    release's main program. Metroid Prime Trilogy's menu program (main.dol, rs5fe_p.dol) gets
    files/fe/RSO/Production/, its Metroid Prime 2 (rs5mp2_p.dol) files/MP2/RSO/Production/."""
    from game_config import CONFIG
    from regions import Executable
    root = region.data_dir()
    if not root or CONFIG.get('relocatable_modules') is False:
        return []
    named = {(CONFIG.get('home_menu_rso') or '').lower()}
    main = region.parent if isinstance(region, Executable) else region
    for e in ([main.module()] if main.module() else []) + main.recipe_modules():
        if e and e.get('file'):
            named.add(e['file'].split(':')[0].lower())
    dol = None
    out = []
    for folder, dirs, names in os.walk(root):
        dirs.sort()
        rsos = sorted(n for n in names if n.lower().endswith('.rso') and (rel_path(root, folder, n)).lower() not in named)
        if not rsos:
            continue
        rel = rel_path(root, folder, '')
        sels = sorted(n for n in names if n.lower().endswith('.sel'))
        if not sels:
            if not isinstance(region, Executable):
                out += [(rel + n, None) for n in rsos]
            continue
        if dol is None:
            dol = program_dol(region) or b''
        # each module's static module: the .sel that exports the most of its imports (a
        # folder may hold several: Black Knight's files/ has BLACKKNIGHT.sel for hbm_part.rso
        # and RVL_DefaultD.sel for the debug hbm_partD.rso); it must be this program's
        exported = {s: sel_names(open(os.path.join(folder, s), 'rb').read()) for s in sels}
        for n in rsos:
            data = read_file(root, rel + n)
            try:
                imports = set(rso_tables(data)['imports']) if is_rso(data) else None
            except (ValueError, struct.error, IndexError):
                imports = None
            if imports is None:
                continue   # (not an .rso file after all)
            best = max(sels, key=lambda s: (len(imports & exported[s]), -sels.index(s)))
            if dol and static_exports(os.path.join(folder, best), dol):
                out.append((rel + n, rel + best))
    return out


def rel_path(root, folder, name):
    """An install-relative path ("" for the install itself, a folder ends with "/")."""
    rel = os.path.relpath(folder, root).replace(os.sep, '/')
    rel = '' if rel == '.' else rel + '/'
    return rel + name


def sel_names(sel):
    """The names a static module (.sel) exports, or an empty set if it isn't one."""
    if not is_rso(sel):
        return set()
    off, size, names = struct.unpack_from('>III', sel, 0x40)
    return {_cstr(sel, names + struct.unpack_from('>I', sel, off + 16 * k)[0]) for k in range(size // 16)}


@functools.lru_cache(maxsize=4)
def _tgc_file(path, inner):
    """A file of a .tgc's own disc (kept: RELS.arc is read once for all the modules in it)."""
    return tgc.read_file(path, inner)


def _rarc_rels(path, inner, off, size):
    """The .rel files in an archive on a .tgc's own disc, if it is an uncompressed RARC
    archive whose names include ".rel" (looked at from its header and names alone: the many
    model and stage archives are passed over without being read whole), else []."""
    with open(path, 'rb') as fp:
        fp.seek(off)
        head = fp.read(0x40)
        if size < 0x40 or not rarc.is_rarc(head):
            return []
        str_size, str_off = struct.unpack_from('>2I', head, 0x30)
        fp.seek(off + 0x20 + str_off)
        if b'.rel\0' not in fp.read(min(str_size, size)):
            return []
    return sorted(p for p in rarc.files(_tgc_file(path, inner)) if p.lower().endswith('.rel'))


def program_files(region):
    """The .rel files on the own disc of another program's .tgc, as "<.tgc path>><path>"
    (install-relative), and those in its RARC archives, as "<.tgc path>><archive>:<path>": the
    modules that program links while it runs (the Wind Waker demo on Zelda: Collector's Edition
    has 234 in rels/ and 180 in RELS.arc, all Yaz0-compressed). A program in a .dol or .elf
    shares the release's disc and has none of its own."""
    src = region.source_file()
    if not src:
        return []
    container = os.path.relpath(src, region.data_dir()).replace(os.sep, '/')
    own = tgc.files(src)
    out = [f'{container}>{p}' for p in sorted(own) if p.lower().endswith('.rel')]
    for p, (off, size) in sorted(own.items()):
        if p.lower().endswith('.arc'):
            out += [f'{container}>{p}:{m}' for m in _rarc_rels(src, p, off, size)]
    return out


def loose_files(region):
    """The .rel files of wanted_files (None: the recipe turns these modules off)."""
    from game_config import CONFIG
    root = region.data_dir()
    setting = CONFIG.get('relocatable_modules')
    if setting is False:
        return None
    found = []
    if isinstance(setting, list):
        for folder in setting:
            full = os.path.join(root, *folder.split('/'))
            found += [f'{folder}/{n}' for n in sorted(os.listdir(full)) if is_rel_name(n)]
        return found
    # default: every .rel file no "module"/"modules" entry names
    named = set()
    for e in ([region.module()] if region.module() else []) + region.recipe_modules():
        if e and e.get('file'):
            named.add(e['file'].split(':')[0].lower())
    for folder, _, names in os.walk(root):
        for n in sorted(names):
            if is_rel_name(n):
                p = os.path.relpath(os.path.join(folder, n), root).replace(os.sep, '/')
                if p.lower() not in named:
                    found.append(p)
    return sorted(found)


def is_rel_name(name):
    """A code module's file name: .rel, .rel.LZ (Nintendo LZ77-compressed, tools/lz.py) or
    .rel.szs (Yaz0-compressed, tools/yaz0.py: Animal Crossing's whole game is foresta.rel.szs,
    which its own loader decompresses and links)."""
    n = name.lower()
    return n.endswith('.rel') or n.endswith('.rel.lz') or n.endswith('.rel.szs')


def _strip_packing(name):
    """A module file's name without its compression suffix (.LZ, .szs): foresta.rel.szs ->
    foresta.rel."""
    low = name.lower()
    for ext in ('.lz', '.szs'):
        if low.endswith('.rel' + ext):
            return name[:-len(ext)]
    return name


# Names that are devices on Windows in every folder, whatever ending follows ("NUL.x"). (Its ¹ ² ³
# count as digits here.)
DEVICE_NAME = re.compile(r'(con|prn|aux|nul|conin\$|conout\$|(com|lpt)[0-9\u00b9\u00b2\u00b3]) *(\.|$)', re.IGNORECASE)
NAME_LENGTH = 100   # (a folder's name can have 255 bytes, and paths on Windows end at 260 letters)


def _folder_name(name):
    """name as one plain folder name on every system: a disc archive's own names can hold anything.
    Two different names may become the same: module_names keeps those apart."""
    name = re.sub(r'[<>:"/\\|?*\x00-\x1f]', '_', name)
    if not name.strip('. '):
        return '_'
    if len(name) > NAME_LENGTH:
        name = f'{name[:NAME_LENGTH - 17]}_{hashlib.sha1(name.encode("utf-8", "surrogatepass")).hexdigest()[:16]}'
    # Windows drops blanks and dots at the end: "A " would be the folder "A"
    name = re.sub(r'[. ]+$', lambda end: '_' * len(end[0]), name)
    return '_' + name if DEVICE_NAME.match(name) else name


def cname(path):
    """A module's name: its file name without .rel (made unique with its folder if needed);
    one inside an archive: the archive's name and its index (common2_18)."""
    if '>' in path:   # on a .tgc's own disc (in an archive there): its own name
        return _folder_name(os.path.splitext(os.path.basename(path.split('>', 1)[1].split(':')[-1]))[0])
    name, _, inner = path.partition(':')
    if inner and not inner.isdigit():   # in a disc archive: its own name
        return _folder_name(os.path.splitext(os.path.basename(_strip_packing(inner)))[0])
    stem = os.path.splitext(os.path.basename(_strip_packing(name)))[0]
    return _folder_name(f'{stem}_{inner}' if inner else stem)


def long_name(path):
    """The name with the folders in it, for two modules whose cname is the same."""
    if '>' in path:
        return _folder_name(path.split('>', 1)[1].rsplit('.', 1)[0].replace('/', '_').replace(':', '_').replace('.', '_'))
    name, _, inner = path.partition(':')
    stem = _strip_packing(name).rsplit('.', 1)[0].replace('/', '_')
    if inner and not inner.isdigit():   # in a disc archive: the archive's and its own path
        inner = _strip_packing(inner).rsplit('.', 1)[0].replace('/', '_').replace('.', '_')
    return _folder_name(f'{stem}_{inner}' if inner else stem)


def link_any(path, data, static=None):
    """link_canonical for a .rel, link_canonical_rso (with the static module's exports) for
    a .rso."""
    if path.lower().endswith('.rso'):
        if not is_rso(data):
            raise ValueError('not an .rso file')
        return link_canonical_rso(data, static)
    return link_canonical(data)


def build(job):
    """Worker: link, analyse and write one module. job = (game id, install path, file, outdir,
    baked, seeds, fn_names, static): baked = [(stand-in address, bytes hex)], Gecko writes into
    its code (tools/stage.py "module_baked"), applied to the code that is recompiled (the hash
    stays the original's: the code in memory is the unchanged module); seeds = stand-in
    addresses other modules call or point at, or a decompilation's function starts; fn_names =
    {stand-in address hex: name} from the decompilation (tools/dtk_symbols.py); static = for a
    .rso, {name: main.dol address} of its static module's functions (static_exports) or None."""
    game_id, root, path, outdir, baked, seeds, fn_names, static = job
    from regions import by_id
    from modules import write_module
    try:
        rel = read_file(root, path)
    except READ_ERRORS as e:
        return path, f'not read ({e}); it will be interpreted', -1
    sha = hashlib.sha1(rel).hexdigest()
    # what changes the output besides the file: the Gecko writes, the addresses other
    # modules call and the decompilation's symbols (function starts, names); for a .rso the
    # static module's exports (the callees the analysis sees)
    baked_sha = (hashlib.sha1(json.dumps([baked, seeds, fn_names]).encode()).hexdigest()
                 if baked or seeds or fn_names else '')
    if static:
        baked_sha += hashlib.sha1(json.dumps(sorted(static.items())).encode()).hexdigest()[:16]
    info_path = os.path.join(outdir, 'info.json')
    cur = _read_json(info_path)
    if isinstance(cur, dict) and cur.get('file_sha1') == sha and cur.get('version') == VERSION \
            and cur.get('analysis') == analyze.VERSION and cur.get('baked_sha1', '') == baked_sha:
        return path, 'up to date', 0
    try:
        m, dyn, masked, problems = link_any(path, rel, static)
        begin, end, img = m.code_range()
    except READ_ERRORS as e:
        return path, f'not linked ({e}); it will be interpreted', -1
    # Words the code list changes are left out of the hash too: the code list may write them
    # into the module in memory before the runtime first checks it (a code list writing
    # sora_melee while it loads), and the recompiled code already has the change.
    for a, data in baked or ():
        for w in range(a & ~3, a + max(4, len(data) // 2), 4):
            if begin <= w < end and w not in masked:
                masked.append(w)
    # Between two code sections (Project+'s sora_menu_title_sunset has a second one after its
    # data) the game keeps the data sections, which the image has as zeros and which change
    # while it runs: left out of the hash, or the module never matches
    code = [(a, a + s) for _, a, s, x, d in m.sections if x and s]
    if len(code) > 1:
        in_code = lambda w: any(s <= w < e for s, e in code)
        masked_set = set(masked)
        masked += [w for w in range(begin, end, 4) if not in_code(w) and w not in masked_set]
    masked.sort()
    hash_ = masked_hash(img, begin, masked)
    if baked:
        b = bytearray(img)
        for a, data in baked:
            data = bytes.fromhex(data)
            if data and begin <= a and a + len(data) <= end:
                b[a - begin:a - begin + len(data)] = data
                # the instructions it replaces don't read a linked value any more
                for w in range(a & ~3, a + len(data), 4):
                    dyn.pop(w, None)
        img = bytes(b)
    data = [(a, bytes(d)) for _, a, s, x, d in m.sections if s and not x and d is not None]
    extra = {'module': m.id, 'name': cname(path), 'file': path, 'file_sha1': sha, 'version': VERSION,
             'relocatable': True, 'masked_hash': hash_, 'baked_sha1': baked_sha, 'baked': len(baked or []),
             'masked': masked, 'dyn': {f'{a:08x}': k for a, k in sorted(dyn.items())}, 'problems': problems,
             'dol_calls': m.dol_calls}
    import contextlib
    import io
    with contextlib.redirect_stdout(io.StringIO()):   # write_module prints the function count
        write_module(by_id(game_id), begin, img, data, extra, outdir, seeds or ())
    funcs = json.load(open(os.path.join(outdir, 'functions.json')))
    if fn_names:
        # the decompilation's names (tools/dtk_symbols.py)
        for f in funcs:
            n = fn_names.get(f'{f["start"]:08x}')
            if n:
                f['name'] = n
        _write_json(os.path.join(outdir, 'functions.json'), funcs)
    nfun = len(funcs)
    return path, f'{len(img):,} bytes of code, {nfun} functions, {len(dyn)} values filled in at load time' + \
        (f', {len(problems)} unsupported relocations' if problems else ''), nfun


def _is_named_module(path):
    """Whether a path of wanted_files is one of a file whose name says it is a module (or a recipe
    does), and not one unnamed_modules found."""
    name, _, inner = path.partition(':')
    if '>' in path or inner.isdigit():
        return True
    if name.lower().endswith('.cvm'):
        return False
    last = (inner or name).rsplit('/', 1)[-1]
    return is_rel_name(last) or last.lower().endswith('.rso')


def module_names(files):
    """The out/<id>/relmods/ folder name of each file of wanted_files: its name, or with its
    folder in it when two folders have a file of that name. No two get the same one, also when
    only capitals (one folder on Windows) or signs (one C identifier, tools/recomp.py) differ:
    then a number made of the path follows.

    A file whose name says it is a module is named as if there were no others: recipes and code
    lists call modules by these names. Each name depends on the install's files alone, so it stays
    the same from build to build."""
    def key(name):
        return ''.join(c if c.isalnum() else '_' for c in name).lower()

    names, taken = {}, set()
    named = [p for p in files if _is_named_module(p)]
    for group in named, [p for p in files if not _is_named_module(p)]:
        many = collections.Counter(cname(p) for p in group)
        for p in sorted(group):
            plain = cname(p)
            if many[plain] > 1 or group is not named and key(plain) in taken:
                plain = long_name(p)
            name, length = plain, 8
            while key(name) in taken:
                name = f'{plain}_{hashlib.sha1(p.encode("utf-8", "surrogatepass")).hexdigest()[:length]}'
                length += 8
            taken.add(key(name))
            names[p] = name
    return [names[p] for p in files]


Outline = collections.namedtuple('Outline', 'id code range dol_calls ext_refs entries symbols')


def outline(job):
    """Worker: what the other modules and main.dol need to know of a module (None: it can't be read or linked, build says
    why): its number, {code section: its stand-in address}, where its code begins and ends, the main.dol addresses and
    other modules' places it calls or points at, the functions others call by name, and a decompilation's symbols."""
    root, path, static = job
    try:
        data = read_file(root, path)
        m = link_any(path, data, static)[0]
    except READ_ERRORS:
        return None
    import dtk_symbols
    return Outline(m.id, {i: a for i, a, _, x, _ in m.sections if x}, m.code_range()[:2], m.dol_calls, m.ext_refs,
                   getattr(m, 'entries', ()), dtk_symbols.module_symbols(cname(path), data))


def _jobs(region, files, names, baked, entries, statics, pool):
    """What build needs for each file. A module's function starts are partly known from the others only, so all of them
    are linked once for that (outline), side by side."""
    root = region.data_dir()
    linked = {p: m for p, m in zip(files, pool.imap(outline, [(root, p, statics.get(p)) for p in files])) if m}
    refs = {}
    for m in linked.values():
        for mid, sec, off in m.ext_refs:
            refs.setdefault(mid, set()).add((sec, off))
    # The game itself may also reach a module by a fixed address, as if it were main.dol's
    # (Brawl's menus call sora_melee, which always lands at the same place, that way): those
    # targets, in a module whose usual address the recipe gives ("module_addresses")
    from game_config import CONFIG
    usual = {k: int(v, 16) for k, v in (CONFIG.get('module_addresses') or {}).items()}
    fixed = sorted({a for m in linked.values() for a in m.dol_calls})
    seeds, fn_names = {}, {}
    name_of = dict(zip(files, names))
    for p, m in linked.items():
        secs = m.code
        s = {secs[sec] + off for sec, off in refs.get(m.id, ()) if sec in secs}
        # a decompilation's symbols for this exact file (recipe "symbols"): its function
        # starts (.text: the module's code section) and names
        text = min(secs.values()) if secs else None
        for sec, off, _, nm in m.symbols:
            if sec == '.text' and text is not None:
                s.add(text + off)
                if nm:
                    fn_names.setdefault(p, {})[text + off] = nm
        lo = usual.get(name_of[p])
        if lo is not None:
            begin, end = m.range
            s |= {a - lo + begin for a in fixed if lo <= a < lo + (end - begin)}
        # where other code enters it mid-function (a plugin calling the rest of a function it
        # hooked; tools/patch_sites.py module_entries)
        s |= entries.get(name_of[p], set())
        # a .rso's prolog/epilog/unresolved functions and the functions it exports (other
        # code calls them through the header or by name)
        s |= set(m.entries)
        seeds[p] = sorted(s)
    return [(region.game_id, root, p, region.out('relmods', n), baked.get(n), seeds.get(p),
             {f'{a:08x}': v for a, v in fn_names.get(p, {}).items()}, statics.get(p))
            for p, n in zip(files, names)]


def main():
    from regions import by_id
    region = by_id(sys.argv[1])
    files, by_name = wanted(region)
    names = module_names(files)
    root = region.data_dir()
    # Gecko writes into the modules' code (tools/stage.py, run first by build_generated.py)
    staged = region.out('staging', 'staged.json')
    baked = {}
    if os.path.exists(staged):
        st = json.load(open(staged))
        for e in st.get('module_baked', []):
            baked.setdefault(e['module'], []).append((int(e['addr'], 16), e['bytes']))
        # inserted assembly: its hook word is only left out of the hash (no bytes to apply)
        for e in st.get('module_inserted', []):
            baked.setdefault(e['module'], []).append((int(e['addr'], 16), ''))
        # writes inside an if-block (compiled both ways, tools/recomp.py): each word only left
        # out of the hash (empty bytes: nothing applied)
        for e in st.get('module_switched', []):
            for k in range(0, len(e['bytes']) // 2, 4):
                baked.setdefault(e['module'], []).append((int(e['addr'], 16) + k, ''))
    # instructions a plugin loader patches while playing (tools/patch_sites.py): the code
    # checks them itself, so they are left out of the hash too (the patched module still
    # counts as the recompiled one)
    import patch_sites
    for mod, addrs in patch_sites.load(region).items():
        for a in sorted(addrs) if mod else ():
            baked.setdefault(mod, []).append((a, ''))
    # and the words code lists keep data in (recipe "module_data")
    for mod, addrs in patch_sites.module_data().items():
        for a in sorted(addrs):
            baked.setdefault(mod, []).append((a, ''))
    entries = patch_sites.module_entries(region)
    # the addresses modules call or point at in other modules (module id, section, offset):
    # function starts there, which its own analysis can't see (nothing in it calls them)
    # (a .rso links against its static module's exports: {path: {name: main.dol address}})
    statics = {}
    rsos = dict(by_name) if any(p.lower().endswith('.rso') for p in files) else {}
    if any(rsos.values()):
        dol = program_dol(region)
        for p, sel in rsos.items():
            statics[p] = static_exports(os.path.join(root, *sel.split('/')), dol) if sel and dol else None
    usable = set()
    if files:
        # (the same workers for both rounds: starting them takes a while on Windows)
        with process_pool(max(1, min(len(files), (os.cpu_count() or 2) - 1))) as pool:
            for path, what, functions in pool.imap(build, _jobs(region, files, names, baked, entries, statics, pool)):
                if functions >= 0:
                    usable.add(path)
                print(f'{region.game_id}: {path}: {what}')
    if not files and not os.path.exists(region.out('relmods')):
        return   # a game without such modules: nothing to write
    os.makedirs(region.out('relmods'), exist_ok=True)
    # the list the recompiler reads (modules that didn't link are left out, also when an earlier
    # build could still link the file of that name)
    ok = [n for p, n in zip(files, names) if p in usable]
    with open(region.out('relmods', 'index.json'), 'w') as fp:
        json.dump(ok, fp)
    # the main.dol addresses the modules branch to or point at: function starts for the
    # analysis of main.dol (tools/analyze.py; some are only ever reached from modules).
    # Rewritten only when it changes, so build_generated.py reanalyses only then.
    calls = sorted({a for n in ok for a in json.load(open(region.out('relmods', n, 'info.json'))).get('dol_calls', [])})
    path = region.out('relmods', 'dol_calls.json')
    if _read_json(path) != calls:
        with open(path, 'w') as fp:
            json.dump(calls, fp)
    print(f'{region.game_id}: {len(ok)} modules recompiled for any load address')


if __name__ == '__main__':
    main()
