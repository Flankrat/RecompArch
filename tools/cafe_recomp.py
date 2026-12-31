#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Recompiles a Wii U game: every function of its .rpx and .rpl files from PowerPC into C++.

  python tools/cafe_recomp.py <game.rpx | folder with the .rpx and its .rpl files> <output folder>
  python tools/cafe_recomp.py --help

The Wii U's processor is of the GameCube/Wii's family, so this is a MODE of their recompiler, not another
one: tools/ppc.py decodes, tools/analyze.py finds the functions and the switch tables, and
tools/recomp.py's FuncGen translates. EspressoGen below replaces only what three cores and an
operating system change (runtime/cpu/ppc_espresso.h explains each):
  lwarx / stwcx.             a real compare-and-swap
  sync lwsync isync eieio    real barriers (GameCube/Wii: nothing)
  jumps backwards            count instructions and let the scheduler in (GameCube/Wii: interrupts); a loop that
                             can only wait for another core takes more time each turn (only_waits)
  loads and stores           no test for hardware registers
  UPIR, UGQR0-7              the core's number; the quantization registers' user-mode names
None of the files a GameCube/Wii build uses is changed, so existing games' code and their stamps
(tools/code_stamp.py) stay as they are.

No recipe is needed to find a game's functions. A Wii U file says where code is: its exports, its
entry point, its symbols where it kept them, and above all its relocations, which mark every
place that holds a code address (callbacks, virtual tables, switch tables).

Written to the output folder:
  cafe_code.h, cafe_code_NNN.cpp   the functions
  cafe_tables.cpp                  address -> function, and the system functions wanted by name
  functions.json                   the functions found, per module
  report.json                      the link (tools/rpx.py) and what the analysis could not settle
"""
import argparse
import contextlib
import json
import os
import re
import struct
import sys
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rpx                                              # noqa: E402
from recipes import all_games                           # noqa: E402
# (recomp.py is written for "the selected game" and wants one named when it is imported. What is
# used of it here, the translator, never looks at it. Splitting it now would change the stamp of every
# GameCube/Wii game; that waits until it changes for a reason of theirs.)
os.environ.setdefault('RECOMP_GAME', all_games()[0])
import blood_lift                                       # noqa: E402
import recomp                                           # noqa: E402
from analyze import functions_of                        # noqa: E402
from dol import Section                                 # noqa: E402
from ppc import decode                                  # noqa: E402
from rso import Image                                   # noqa: E402

FIRST_USER_QUANTIZATION_REGISTER_SPR = 896   # UGQR0; UGQR1-7 follow
CORE_NUMBER_SPR = 1007                       # UPIR
LINES_PER_FILE = 6000
LAST_CALL = re.compile(r'^(\s*)(fn_\w+)\(ctx, base\);\n\s*return;$', re.M)
LAST_SYSTEM_CALL = re.compile(r'^(\s*)imp_(\d+)_\w+\(ctx, base\);\n\s*return;$', re.M)
LAST_INDIRECT_CALL = re.compile(r'\bPPC_CALL_INDIRECT\(([^;\n]*)\);\s*return;')
CALL = re.compile(r'(ctx\.lr = ([^;\n]+);\n(\s*)(?:(?:fn|imp)_\w+\(ctx, base\)|PPC_CALL_INDIRECT\([^;\n]*\));)'
                  r'(?:\n\s*if \(ctx\.lr != \2\) return;)?')
ENTRY = re.compile(r'^(\s*)\[\[maybe_unused\]\] const uint32_t incoming_lr = ctx\.lr;$', re.M)
BCTR = 0x4C000420                            # bcctr's opcode bits, not linked
LIGHTWEIGHT_SYNC = 1                         # sync's L field: lwsync


LONGEST_WAIT = 12                            # instructions in a loop that is looked at
LOADS = {'lwz', 'lbz', 'lhz', 'lha'}
INDEXED_LOADS = {'lwzx', 'lbzx', 'lhzx', 'lhax', 'lwarx'}
NOT_SEEN = {'sync', 'isync', 'eieio', 'dcbst', 'dcbf', 'dcbt'}           # (they change nothing the loop itself sees)
FROM_RA = {'addi', 'addis'}                                              # rd from ra
FROM_RA_RB = {'add', 'subf'}                                             # rd from ra and rb
FROM_RS = {'ori', 'oris', 'xori', 'xoris', 'andi.', 'andis.', 'extsb', 'extsh', 'cntlzw', 'rlwinm'}      # ra from rs
FROM_RS_RB = {'and', 'or', 'xor', 'nor', 'andc', 'orc', 'nand', 'eqv'}   # ra from rs and rb
COMPARES = {'cmpi': False, 'cmpli': False, 'cmp': True, 'cmpl': True}    # with rb?


def only_waits(words, start, last):
    """Whether the loop from start to its jump back at last can only wait: it reads memory and compares,
    writes none, calls nothing, and begins every turn with what it began the one before with. Then only
    another core, or the system, can end it.

    words(address): the instruction there. The rule: no register (or condition field) that the loop
    writes is read before the turn has written it. So whatever a turn finds out depends on memory and on
    registers that stay as they are; a counter or a pointer that moves on is read first."""
    if not start < last <= start + 4 * (LONGEST_WAIT - 1):
        return False
    read_first, written, loads = set(), set(), False
    for address in range(start, last + 4, 4):
        word = words(address)
        if word is None:
            return False
        d = decode(word)
        base = [d.ra] if d.ra else []                 # (0 is the number 0 there)
        reads, writes = [], []
        if d.op in LOADS or d.op in INDEXED_LOADS:
            reads, writes, loads = base + ([d.rb] if d.op in INDEXED_LOADS else []), [d.rd], True
        elif d.op in NOT_SEEN or (d.op == 'ori' and d.rs == d.ra and d.uimm == 0):
            pass
        elif d.op in FROM_RA:
            reads, writes = base, [d.rd]
        elif d.op in FROM_RA_RB and not d.oe:
            reads, writes = [d.ra, d.rb], [d.rd]
        elif d.op in FROM_RS or d.op in FROM_RS_RB:
            reads, writes = [d.rs] + ([d.rb] if d.op in FROM_RS_RB else []), [d.ra]
        elif d.op in COMPARES:
            reads, writes = [d.ra] + ([d.rb] if COMPARES[d.op] else []), [('cr', d.crfd)]
        elif d.op == 'bc' and d.bo & 4 and not d.lk:  # (4: it doesn't count CTR down)
            to = recomp.FuncGen._branch_target(address, d)
            if address == last:
                if to != start:
                    return False
            elif start <= to <= last:
                return False                          # (only ways out: what lies on another way isn't looked at)
            reads = [] if d.bo & 16 else [('cr', d.bi // 4)]
        elif d.op == 'b' and address == last and not d.lk and recomp.FuncGen._branch_target(address, d) == start:
            pass
        else:
            return False
        if d.rc and d.op not in COMPARES:
            writes = writes + [('cr', 0)]
        read_first.update(r for r in reads if r not in written)
        written.update(writes)
    return loads and not read_first & written


class EspressoGen(recomp.FuncGen):
    """FuncGen for the Wii U: the instructions that mean something else with three cores."""

    def _translate_site(self, site):
        # (FuncGen looks its translators up in a table of its own methods, so replacements for
        # whole instructions are looked up here first)
        own = OWN_TRANSLATORS.get(site.decoded.op)
        return own(self, site) if own is not None else super()._translate_site(site)

    def _branch_target(self, address, decoded):
        """A branch that was too far away goes through a short jump (rpx.Linked.far_jumps): the
        recompiled code goes where that leads."""
        target = recomp.FuncGen._branch_target(address, decoded)
        return self.unit.far_jumps.get(target, target)

    def _jump_to_function_address(self, source, target):
        # (also when target is another function: a loop can be spread over several, and one of its
        # jumps goes backwards)
        if target > source:
            return super()._jump_to_function_address(source, target)
        inside = self._inside_function(target)
        lines = [f'goto {self._label(target)};'] if inside else self._tail_call_lines(target)
        waits = inside and only_waits(self._word_at, target, source)
        return [f'ESPRESSO_{"WAIT" if waits else "SPEND"}({(source - target) // 4 + 1 if inside else 1});'] + lines

    def find_lr_jumps(self):
        return frozenset()   # (needn't be found: ESPRESSO_CAME_BACK notices each where it happens)

    def _lowering_allowed(self):
        return False   # (no hardware registers to lower)

    # -- memory --

    def _access_path(self, kind, base_register, updates, generic_only=False):
        return 'fast'

    def _load_text(self, kind, path, address='ea'):
        if kind in ('f32', 'f64'):
            return f'espresso_ld{"f32" if kind == "f32" else "64"}(base, {address})'
        return super()._load_text(kind, path, address)

    def _store_line(self, kind, path, value, address='ea'):
        if kind in ('f32', 'f64'):
            return f'espresso_st{"f32" if kind == "f32" else "64"}(base, {address}, {value});'
        return super()._store_line(kind, path, value, address)

    # -- instructions --

    def _translate_reserved_access(self, site):
        decoded = site.decoded
        lines = [self._effective_address_line(site, True, False)]
        if decoded.op == 'lwarx':
            return lines + [f'ctx.r[{decoded.rd}] = espresso_lwarx(ctx, base, ea);'], True
        return lines + [f'espresso_stwcx(ctx, base, ea, ctx.r[{decoded.rs}]);'], True

    def _translate_barrier(self, site):
        op = site.decoded.op
        if op == 'isync':
            return ['ESPRESSO_ISYNC();'], True
        light = op == 'eieio' or (site.word >> 21) & 3 == LIGHTWEIGHT_SYNC
        return ['ESPRESSO_LWSYNC();' if light else 'ESPRESSO_SYNC();'], True

    def _translate_cache_line(self, site):
        """dcbz clears a line; dcbf, dcbst and the hints do nothing a program can see (the graphics
        side is told by GX2Invalidate, a system function)."""
        if site.decoded.op == 'dcbz':
            return [self._effective_address_line(site, True, False), 'espresso_dcbz(base, ea);'], True
        return [], True

    def _translate_user_register(self, site):
        decoded = site.decoded
        quantization = decoded.spr - FIRST_USER_QUANTIZATION_REGISTER_SPR
        if 0 <= quantization < 8:
            if decoded.op == 'mfspr':
                return [f'ctx.r[{decoded.rd}] = ctx.gqr[{quantization}];'], True
            return [f'ctx.gqr[{quantization}] = ctx.r[{decoded.rs}];'], True
        if decoded.op == 'mfspr' and decoded.spr == CORE_NUMBER_SPR:
            return [f'ctx.r[{decoded.rd}] = espresso(ctx).core;'], True
        return super()._translate_site(site)


def calls_that_look(text):
    """A function's C++ with a look after each call whether it came back here (ppc_espresso.h
    ESPRESSO_CAME_BACK)."""
    text, calls = CALL.subn(r'\1\n\3ESPRESSO_CAME_BACK(\2);', text)
    return ENTRY.sub(r'\g<0>\n\1const uint32_t entry_sp = ctx.r[1];', text) if calls else text


def jumps_without_stack(text):
    """A function's C++ with its last calls ("call, then return") made real jumps (ppc_espresso.h
    ESPRESSO_TAIL)."""
    text = LAST_CALL.sub(r'\1ESPRESSO_TAIL(\2);', text)
    text = LAST_SYSTEM_CALL.sub(r'\1ESPRESSO_TAIL(g_cafeImports[\2]);', text)
    return LAST_INDIRECT_CALL.sub(r'ESPRESSO_TAIL_INDIRECT(\1);', text)


@contextlib.contextmanager
def readable(what):
    """The analysis and the translator are made for sound programs. What a damaged one does to them
    comes out as a refusal, like the reader's own (rpx.RpxError)."""
    try:
        yield
    except (ValueError, LookupError, struct.error, RecursionError) as error:
        raise rpx.RpxError(f'{what}: damaged code ({type(error).__name__}: {error})') from error


OWN_TRANSLATORS = {
    'lwarx': EspressoGen._translate_reserved_access, 'stwcx.': EspressoGen._translate_reserved_access,
    'sync': EspressoGen._translate_barrier, 'isync': EspressoGen._translate_barrier,
    'eieio': EspressoGen._translate_barrier,
    'dcbz': EspressoGen._translate_cache_line, 'dcbf': EspressoGen._translate_cache_line,
    'dcbi': EspressoGen._translate_cache_line,
    'mfspr': EspressoGen._translate_user_register, 'mtspr': EspressoGen._translate_user_register,
}


def whole_words(data, is_code):
    """(One to three bytes at the end of a code section are no instruction.)"""
    return bytes(data[:len(data) & ~3] if is_code else data)


class ModuleImage(Image):
    """One linked module as the analysis sees it: its code sections and its data."""

    def __init__(self, placed):
        text, data = [], []
        for section in placed.module.sections:
            if section.index in placed.addresses and section.type not in (rpx.SHT_RPL_IMPORTS, rpx.SHT_RPL_EXPORTS):
                (text if section.is_code else data).append(
                    Section('text' if section.is_code else 'data', section.index, None,
                            placed.addresses[section.index], whole_words(placed.images[section.index], section.is_code)))
        if not text:
            text = [Section('text', 0, None, placed.code[0], b'')]
        super().__init__(text[0], data)
        self.text = sorted(text, key=lambda s: s.addr)
        self.sections = self.text + data
        self.entry = placed.entry


class CafeProgram:
    """A linked game with its functions found; what EspressoGen needs of a unit."""

    def __init__(self, linked):
        self.linked, self.far_jumps, self.dyn = linked, linked.far_jumps, linked.dyn
        self.dol = self          # (FuncGen reads the program through unit.dol.read32)
        self.overrides, self.probes, self.patches = {}, {}, {}
        self.images, self.functions = [], []
        for placed in linked.modules:
            with readable(placed.name):
                self.images.append(ModuleImage(placed))
                self.functions.append(self._analyse(placed, self.images[-1]))
        self.sections = [section for image in self.images for section in image.text]   # (tools/blood_lift.py: the code)
        self.names = {f['start']: f'fn_{f["start"]:08X}' for functions in self.functions for f in functions}
        # a system function is called by name, through the table the runtime fills in
        for imported in linked.imported_functions.values():
            self.names[imported.address] = 'imp_' + ''.join(
                c if c.isalnum() and c.isascii() else '_' for c in f'{imported.number}_{imported.library}_{imported.name}')

    def read32(self, address):
        for image in self.images:
            section = image.section_at(address)
            if section is not None:
                return struct.unpack_from('>I', section.data, address - section.addr)[0] if address + 4 <= section.end else None
        return None

    def is_func(self, address):
        return address in self.names

    def fname(self, address):
        return self.names[address]

    def _analyse(self, placed, image):
        """The functions of one module. Every address the file itself calls code is a start, except
        those only a data word holds: they may be a switch's cases, so the ones a recognised
        table explains are left out."""
        def inside(addresses):
            return {a for a in addresses if a % 4 == 0 and image.is_text(a)}
        seeds = inside(set(placed.functions.values()) - {None}) | inside(self.linked.code_references)
        names = {}
        for symbols in placed.module.symbols.values():
            for symbol in symbols:
                if symbol.kind == rpx.STT_FUNC and symbol.section in placed.addresses:
                    section = placed.module.sections[symbol.section]
                    if section.is_code and section.holds(symbol.value):
                        address = placed.address_of(symbol.value)
                        seeds.add(address)
                        names[address] = symbol.name
        for name, address in placed.functions.items():
            names.setdefault(address, name)
        functions = functions_of(image, sorted(seeds))
        cases = {case for f in functions for table in f.switch_tables.values() for case in table}
        starts = {f.start for f in functions}
        pointed = inside(self.linked.code_pointers) - cases - starts
        if pointed:
            functions = functions_of(image, sorted(seeds | pointed))
        found = []
        for f in functions:
            f.symbol_name = names.get(f.start)
            found.append(f.to_json())
            self._add_tables_of_distances(image, found[-1])
        return found

    @staticmethod
    def _add_tables_of_distances(image, function):
        """The switches whose table holds how far each case is from the table (GCC's, position
        independent: lwzx case, table, number; add; mtctr; bctr). Such a table can be named far from
        its switch, before a loop. Taking one too many changes nothing: the switch is made over the
        addresses themselves, and one that isn't among them goes through the runtime."""
        start, end = function['start'], function['end']
        section = image.section_at(start)
        words = struct.unpack_from(f'>{(end - start) // 4}I', section.data, start - section.addr)
        if not any(w & 0xFC0007FF == BCTR for w in words):
            return   # (no jump through CTR: nothing to look for, and decoding every word takes long)
        code = {address: decode(image.read32(address)) for address in range(start, end, 4)}
        for site, last in code.items():
            if last.op != 'bcctr' or last.lk or str(site) in function.get('jt', {}):
                continue
            before = [code.get(site - 4 * k) for k in range(1, 4)]
            if None in before or [d.op for d in before] != ['mtspr', 'add', 'lwzx'] or before[2].rd not in (before[1].ra, before[1].rb):
                continue
            table = before[1].rb if before[1].ra == before[2].rd else before[1].ra
            cases = set()
            for address, low in code.items():
                if low.op != 'addi' or low.rd != table:
                    continue
                high = next((code[a] for a in range(address - 4, max(start, address - 64) - 4, -4)
                             if code[a].op == 'addis' and code[a].rd == low.ra), None)
                if high is None or high.ra:
                    continue
                at = where = ((high.uimm << 16) + low.simm) & 0xFFFFFFFF
                while image.section_at(at) is not None and (distance := image.read32(at)) is not None:
                    case = (where + distance) & 0xFFFFFFFF
                    if case & 3 or not start <= case < end:
                        break
                    cases.add(case)
                    at += 4
            if cases:
                function.setdefault('jt', {})[str(site)] = sorted(cases)

    def summary(self):
        """How much is settled: the share of the code words inside functions, words that are no
        instruction, and jumps through a register whose table was not recognised."""
        words = covered = strange = 0
        open_jumps, illegal = [], {}     # (illegal: a word seen before isn't decoded again)
        for image, functions in zip(self.images, self.functions):
            words += sum(1 for section in image.text for word in image.words(section) if word)
            for f in functions:
                section = image.section_at(f['start'])
                for number, word in enumerate(struct.unpack_from(f">{(f['end'] - f['start']) // 4}I", section.data, f['start'] - section.addr)):
                    covered += word != 0
                    if word not in illegal:
                        illegal[word] = decode(word).op == 'illegal'
                    strange += illegal[word]
                    if word & 0xFC0007FF == BCTR and str(f['start'] + 4 * number) not in f.get('jt', {}):
                        open_jumps.append(f['start'] + 4 * number)
        return {'functions': sum(map(len, self.functions)), 'code_words': words, 'in_functions': covered,
                'not_instructions': strange, 'jumps_through_a_register': open_jumps}


# in a library of its own (tools/build_cafe_game.py): what the program asks it for. The two empty tables are
# those of a GameCube/Wii game's releases, which runtime/cpu/game_dll_support.cpp wants to see.
LIBRARY_TABLES = '''#ifdef PPC_GAME_DLL
extern "C" const PPCHostOverride g_ppcHostOverrides[] = { { nullptr, nullptr } };
extern "C" const PPCRegionCode* const g_ppcGameCodes[] = { nullptr };
#ifdef _WIN32
extern "C" __declspec(dllexport)
#else
extern "C" __attribute__((visibility("default")))
#endif
const CafeGameTables* CafeGame_Tables()
{
    static const CafeGameTables tables = { CAFE_GAME_TABLES_VERSION, sizeof(CafeGameTables), g_cafeFunctions, g_cafeFunctionCount,
                                           g_cafeImportCount, g_cafeImportNames, g_cafeImports, &g_cafeMissing };
    return &tables;
}
#endif
'''


def generate(program):
    """The C++ files: {name: text}."""
    declarations, files, lines, chunk = [], {}, 0, []
    def translate(f):
        with readable(f'the function at {f["start"]:08X}'):
            return EspressoGen(program, f).gen()

    head = '// SPDX-License-Identifier: GPL-3.0-or-later\n// Made by tools/cafe_recomp.py from the player\'s game; not to be shared\n'

    def close_file():
        nonlocal chunk, lines
        if chunk:
            files[f'cafe_code_{len(files):03}.cpp'] = f'{head}#include "cafe_code.h"\nnamespace cafe {{\n{"".join(chunk)}}}\n'
        chunk, lines = [], 0

    everything = [f for functions in program.functions for f in functions]
    settings = (False, False, False, False, False, False, recomp.STACK_FORWARD)   # (FuncGen's; a CafeProgram sets none)
    bodies = blood_lift.espresso_bodies(program, everything, translate, recomp.Body, recomp.display_name, settings)
    for f, body in zip(everything, bodies):
        name = program.fname(f['start'])
        text = jumps_without_stack(calls_that_look(recomp.Generator.func_text(name, body.name, body.labels, body.entries)))
        declarations.append(f'PPC_GEN_FUNC({name});\n')
        chunk.append(text)
        lines += text.count('\n')
        if lines > LINES_PER_FILE:
            close_file()
    close_file()
    imports = sorted(program.linked.imported_functions.values())
    calls = [f'PPC_FORCEINLINE PPC_GEN_FUNC({program.fname(i.address)}) {{ g_cafeImports[{i.number}](ctx, base); }}\n'
             for i in imports]
    files['cafe_code.h'] = (f'{head}#pragma once\n#include "ppc_espresso.h"\nnamespace cafe {{\n'
                            f'{"".join(calls)}{"".join(declarations)}}}\n')
    table = ''.join(f'\t{{ 0x{f["start"]:08X}u, cafe::{program.fname(f["start"])} }},\n'
                    for f in sorted(everything, key=lambda f: f['start']))
    names = ''.join(f'\t{{ {recomp.c_str(i.library)}, {recomp.c_str(i.name)}, 0x{i.address:08X}u }},\n' for i in imports)
    files['cafe_tables.cpp'] = (
        f'{head}#include "cafe_code.h"\n'
        f'extern "C" const PPCFuncMapping g_cafeFunctions[] = {{\n{table}\t{{ 0, nullptr }}\n}};\n'
        f'extern "C" const uint32_t g_cafeFunctionCount = {len(everything)};\n'
        f'extern "C" const CafeImport g_cafeImportNames[] = {{\n{names}\t{{ nullptr, nullptr, 0 }}\n}};\n'
        f'extern "C" const uint32_t g_cafeImportCount = {len(imports)};\n'
        # until the runtime puts its own function there, each says which one it is
        f'extern "C" void (*g_cafeMissing)(PPCContext&, uint8_t*, uint32_t) = nullptr;\n'
        f'template <uint32_t number> static void Missing(PPCContext& __restrict ctx, uint8_t* __restrict base) {{ g_cafeMissing(ctx, base, number); }}\n'
        f'extern "C" PPCFunc g_cafeImports[{len(imports) + 1}] = {{ {"".join(f"Missing<{i.number}>, " for i in imports)}nullptr }};\n'
        + LIBRARY_TABLES)
    return files


def image(linked):
    """cafe_image.bin: what the runtime puts into memory, and the names it may be asked for
    (runtime/cafe/cafe_loader.cpp reads it). Big-endian numbers; a text is its length and its bytes. At the
    end the CRC-32 of all of it: a damaged file is refused, not played."""
    out = bytearray()

    def put(*values):
        for v in values:
            if isinstance(v, str):
                data = v.encode()
                out.extend(struct.pack('>I', len(data)) + data)
            else:
                out.extend(struct.pack('>I', v))
    put(0x5243494D, 2, linked.sda_base, linked.sda2_base,
        max(rpx.align_up(p.tables[1], rpx.PAGE) for p in linked.modules), len(linked.modules))
    for p in linked.modules:
        tls = [s for s in p.module.sections if s.flags & rpx.SHF_TLS and s.index in p.addresses]
        start = min((p.addresses[s.index] for s in tls), default=0)
        end = max((p.addresses[s.index] + s.size for s in tls), default=0)
        put(p.name, p.entry, *p.code, *p.data, *p.tables, int(p.floating), start, end - start)
    segments = [(0xFFFFFFFF, rpx.STUB_BASE, bytes(linked.low_code))] if linked.low_code else []
    for number, p in enumerate(linked.modules):
        segments += [(number, address, bytes(p.images[index])) for index, address in sorted(p.addresses.items())]
    put(len(segments))
    for number, address, data in segments:
        stored = data.rstrip(b'\0')      # (the rest of it is zeros: often most of a game's data)
        put(number, address, len(data), len(stored))
        out.extend(stored)
    put(len(linked.imported_data))
    for item in sorted(linked.imported_data.values()):
        put(item.library, item.name, item.address)
    exports = [(number, is_data, name, address) for number, p in enumerate(linked.modules)
               for is_data, table in ((0, p.functions), (1, p.data_items)) for name, address in sorted(table.items()) if address]
    put(len(exports))
    for export in exports:
        put(*export)
    put(zlib.crc32(out))
    return bytes(out)


def main(arguments=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('game', help='the .rpx file, or the folder it is in')
    parser.add_argument('output', help='folder for the C++ (made if needed)')
    options = parser.parse_args(arguments)
    try:
        linked = rpx.link_folder(options.game)
    except (rpx.RpxError, OSError) as error:
        sys.exit(f'cafe_recomp: {error}')
    try:
        program = CafeProgram(linked)
        files, summary = generate(program), program.summary()
    except rpx.RpxError as error:
        sys.exit(f'cafe_recomp: {error}')
    os.makedirs(options.output, exist_ok=True)
    for stale in os.listdir(options.output):
        if stale.startswith('cafe_code_') and stale.endswith('.cpp') and stale not in files:
            os.remove(os.path.join(options.output, stale))
    files['functions.json'] = json.dumps({p.name: f for p, f in zip(linked.modules, program.functions)}, indent=1)
    files['report.json'] = json.dumps({**linked.report(), 'analysis': summary}, indent=1)
    for name, text in files.items():
        recomp.write_if_changed(os.path.join(options.output, name), text)
    with open(os.path.join(options.output, 'cafe_image.bin'), 'wb') as out:
        out.write(image(linked))
    print(f"{summary['functions']} functions; {summary['in_functions']} of {summary['code_words']} code words in them; "
          f"{summary['not_instructions']} words are no instruction; {len(summary['jumps_through_a_register'])} jumps "
          f"through a register without a known table; {len(linked.imported_functions)} system functions")


if __name__ == '__main__':
    main()
