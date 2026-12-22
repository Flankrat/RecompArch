#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Tells what a PlayStation 3 program needs, without running it: which system functions it asks for, which
programs for the SPUs (the small vector processors) it carries, and how much of its code the translator
finds ahead of time.

  survey.py PROGRAM.elf ... [--json] [--all-names]

Only plain ELF files. Protected files are refused; this tool can't open them and has no keys.

Where the layouts come from: the list of wanted functions (44 bytes per library), a module's description and
the process parameters (header type 0x60000002, number 1B434CEC) as PSL1GHT (MIT, commit 44970be) writes them,
in ppu/crt/lv2-sprx.S, ppu/sprx/common/exports.S and tools/prxgen.
"""
import argparse
import collections
import json
import pathlib
import struct
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import ppu_translate  # noqa: E402
import ps3_program  # noqa: E402

PROCESS_PARAMETERS, PARAMETERS_MAGIC = 0x60000002, 0x1B434CEC
SPU_MACHINE, LOCAL_STORE = 23, 256 * 1024


def read_names():
    """(library, number): name."""
    names = {}
    for line in pathlib.Path(__file__).with_name("import_names.txt").read_text(encoding="utf-8").splitlines():
        if line and not line.startswith("#"):
            library, number, name = line.split()
            names[library, int(number, 16)] = name
    return names


def text_at(program, address):
    out = b""
    while address and len(out) < 64:
        s = program.segment(address)
        o = address - s.address if s else 0
        if s is None or o >= len(s.data) or s.data[o] == 0:
            break
        out += s.data[o:o + 1]
        address += 1
    return out.decode("ascii", "replace")


def import_table(program):
    """Where the list of wanted libraries lies: (start, end), or None."""
    if program.is_module:  # the first segment's place names the module's own description
        first = program.headers[0]
        at = first[3] + (program.module_info - first[2])
        return program.u32(at + 0x2C), program.u32(at + 0x30)
    for kind, _, _, address, size, _ in program.headers:
        if kind == PROCESS_PARAMETERS and size >= 0x20 and program.u32(address + 4) == PARAMETERS_MAGIC:
            return program.u32(address + 0x18), program.u32(address + 0x1C)
    return None


def read_imports(program):
    """library: the numbers of the functions wanted from it."""
    table = import_table(program)
    found = collections.defaultdict(list)
    if not table or None in table:
        return found
    at, end = table
    budget = sum(len(s.data) for s in program.segments) // 4  # a file can't name more functions than it has room for
    while at + 0x2C <= end and len(found) < 1000 and budget > 0 and program.stored_words(at, 11):
        size = (program.u32(at) or 0) >> 24
        if size < 0x1C:
            break
        count = (program.u32(at + 4) or 0) & 0xFFFF
        library, numbers = text_at(program, program.u32(at + 0x10) or 0), program.u32(at + 0x14) or 0
        wanted = program.stored_words(numbers, min(count, budget))
        budget -= len(wanted) + 1
        found[library] += wanted
        at += size
    return found


def find_spu_programs(data):
    """Plain SPU programs stored whole inside the file: (offset, size, first instruction). The same rules
    as FindSpuPrograms in runtime/ps3/loader/ps3_file.cpp."""
    found, at = [], 0
    parts_left = len(data) // 32  # an entry takes 32 bytes: all programs of a file together can't have more
    while True:
        at = data.find(b"\x7fELF\x01\x02", at)
        if at < 0:
            return found
        end = None
        if at % 4 == 0 and at + 52 <= len(data) and struct.unpack_from(">HH", data, at + 16) == (2, SPU_MACHINE):
            parts, = struct.unpack_from(">H", data, at + 44)
            if parts <= parts_left:
                parts_left -= parts
                end = _spu_program_end(data, at)
        if end is None:
            at += 4 - at % 4
            continue
        found.append((at, end - at, struct.unpack_from(">I", data, at + 24)[0]))
        at = (end + 3) & ~3


def _spu_program_end(data, at):
    entry, table = struct.unpack_from(">II", data, at + 24)
    entry_size, count = struct.unpack_from(">HH", data, at + 42)
    if entry_size < 32 or count == 0 or at + table + count * entry_size > len(data):
        return None
    end, starts, loaded = at + table + count * entry_size, False, []
    for k in range(count):
        kind, offset, address, _, filesz, memsz = struct.unpack_from(">6I", data, at + table + k * entry_size)
        if filesz and at + offset + filesz > len(data):
            return None
        if kind == 1 and (filesz > memsz or address + memsz > LOCAL_STORE):
            return None
        if kind == 1 and address <= entry and entry + 4 <= address + filesz:
            starts = True
        if kind == 1 and memsz:
            loaded.append((address, address + memsz))
        if filesz:  # (a part without bytes in the file may name any place)
            end = max(end, at + offset + filesz)
    loaded.sort()
    if any(b[0] < a[1] for a, b in zip(loaded, loaded[1:])):
        return None
    return end if starts and entry % 4 == 0 else None


def spurs_parts(functions):
    """SPURS, the system's scheduler for SPU programs, has several ways of handing out work. Which ones a
    program uses decides how much of it has to be written first."""
    kinds = [("task sets", "task"), ("job chains", "job"), ("work loads", "workload"), ("event flags", "eventflag"), ("queues", "queue"),
             ("semaphores", "semaphore"), ("barriers", "barrier"), ("locked blocks", "lfqueue"), ("trace", "trace")]
    names = [n.lower() for n in functions if n]
    return [kind for kind, word in kinds if any(word in n for n in names)]


def survey(data, names):
    program = ps3_program.read_program(data)
    imports = {}
    for library, numbers in sorted(read_imports(program).items()):
        imports[library] = [{"number": f"{n:08X}", "name": names.get((library, n))} for n in numbers]
    finder = ppu_translate.Finder(program).find()
    spurs = imports.get("cellSpurs", [])
    return {
        "kind": "module" if program.is_module else "program",
        "imports": imports,
        "spu_programs": [{"offset": o, "size": s, "entry": e} for o, s, e in find_spu_programs(data)],
        "spurs": {"used": bool(spurs), "parts": spurs_parts(f["name"] for f in spurs)},
        "code": ppu_translate.summary(finder),
    }


def as_text(name, r, all_names):
    out = [f"{name} ({r['kind']})"]
    wanted = sum(len(v) for v in r["imports"].values())
    nameless = sum(1 for v in r["imports"].values() for f in v if not f["name"])
    out.append(f"  system functions: {wanted} from {len(r['imports'])} libraries, {nameless} without a known name")
    for library, functions in r["imports"].items():
        known = [f["name"] or f["number"] for f in functions]
        shown = known if all_names else known[:6]
        out.append(f"    {library} ({len(known)}): {', '.join(shown)}{' ...' if len(shown) < len(known) else ''}")
    out.append(f"  SPU programs inside: {len(r['spu_programs'])}, {sum(p['size'] for p in r['spu_programs'])} bytes")
    if r["spurs"]["used"]:
        out.append(f"  SPURS: {', '.join(r['spurs']['parts']) or 'only starting it'}")
    c = r["code"]
    out.append(f"  code: {c['functions']} functions, {c['instructions']} of {c['code_words']} words found ahead, {c['jump_tables']} jump tables, "
               f"{c['jumps_not_understood']} jumps not understood, {c['not_instructions']} words that aren't instructions")
    return "\n".join(out)


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument("programs", nargs="+", type=pathlib.Path)
    a.add_argument("--json", action="store_true")
    a.add_argument("--all-names", action="store_true", help="list every function, not the first few of each library")
    o = a.parse_args()
    names, results, failed = read_names(), {}, False
    for path in o.programs:
        try:
            results[path.name] = survey(path.read_bytes(), names)
        except ps3_program.NotReadable as e:
            failed = True
            print(f"{path.name}: {e}", file=sys.stderr)
    if o.json:
        print(json.dumps(results, indent=1))
    else:
        for name, r in results.items():
            print(as_text(name, r, o.all_names))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
