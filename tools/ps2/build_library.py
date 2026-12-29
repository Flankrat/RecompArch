#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Builds a PlayStation 2 program's own code library, for the console family (runtime/ps2/ps2_family.cpp). In the hub
tools/build_rom_code.py does it (tools/library_cores/core_ps2.py, with this file's generate and compile_all); this is the same by hand:

  1. ee_translate.py turns the program file into C++
  2. clang compiles that, with the few files of runtime/ps2 the translated code calls (what it can't do itself goes to the interpreter and
     the vector units), into one library that hands its code over through runtime/ps2/ps2_game.h

Like the player's kit it uses no C or C++ library: runtime/ps2/kit stands in for them.
The library holds the program itself, translated: it is for the player who owns it, not to publish.

Code that isn't in the program's file (runtime/ps2/found_code.h) comes from found_code.bin, which playing the game wrote: --found.

How large that is only the game knows, so the build must stand any size. The compiler keeps a whole file in memory, so files are filled by how much
is in them. As many are compiled at once as there are jobs AND memory: that is looked at again before each one starts. And found code that
can't be compiled is left out, with a line in the log; it is interpreted until a later build gets it done. Only the program itself has to work.

Usage:
  python tools/ps2/build_library.py PROGRAM.ELF OUT.dll|OUT.so [--found found_code.bin] [--work FOLDER] [--jobs N] [--clang PATH]
"""
import argparse
import ctypes
import hashlib
import os
import re
import shutil
import struct
import subprocess
import sys
import threading
import time
from concurrent.futures import ThreadPoolExecutor

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ROOT = os.path.dirname(TOOLS)
sys.path.insert(0, TOOLS)
sys.path.insert(0, os.path.join(TOOLS, "ps2"))
import ee_translate  # noqa: E402
import vu_translate  # noqa: E402
from mips import emit, flow  # noqa: E402

RUNTIME = ("ee_interp.cpp", "ee_vu.cpp", "vu.cpp", "kit/memory.cpp")  # what the translated code calls
FLAGS = ["-std=gnu++20", "-O2", "-w", "-fno-strict-aliasing", "-ffreestanding", "-nostdlibinc", "-nostdinc++", "-fno-exceptions", "-fno-rtti",
         "-fno-threadsafe-statics", "-fno-stack-protector"]
LIBRARY = """// written by tools/ps2/build_library.py
#include "ps2/ee_mips.h"
#include "ps2/ps2_game.h"
#include "ps2/vu_built.h"
@INCLUDES@
static const MipsPiece* const pieces[] = {@PIECES@};
@VU@
static const Ps2Library library = {PS2_LIBRARY_ABI, (uint32_t)sizeof(ee::State), sizeof pieces / sizeof *pieces, pieces, (uint32_t)sizeof(vu::Machine), @VU_COUNT@, @VU_LIST@};
#if defined(__x86_64__)
// The vector units' programs are built with AVX2 (every PC since about 2013). On another PC they are left out, and the units are stepped: slower, the same.
static bool HasAvx2()
{
    unsigned a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0u), "c"(0u));
    if (a < 7)
        return false;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1u), "c"(0u));
    if ((c >> 27 & 3) != 3) // (the system keeps these registers, and there is AVX)
        return false;
    __asm__ volatile("xgetbv" : "=a"(a), "=d"(d) : "c"(0u));
    if ((a & 6) != 6)
        return false;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(7u), "c"(0u));
    return b >> 5 & 1;
}
static const Ps2Library without = {PS2_LIBRARY_ABI, (uint32_t)sizeof(ee::State), sizeof pieces / sizeof *pieces, pieces, (uint32_t)sizeof(vu::Machine), 0, nullptr};
extern "C" const Ps2Library* ps2_library(void) { return !library.vu_count || HasAvx2() ? &library : &without; }
#else
extern "C" const Ps2Library* ps2_library(void) { return &library; }
#endif
"""
# Around a file of vector unit programs: four lanes of 64 bits at once (runtime/ps2/ee_wide.h), whatever the rest of the library is built for.
WIDE = ("""#if defined(__x86_64__)
#include <immintrin.h>
#ifndef __AVX2__
#define __AVX2__ 1
#endif
#pragma clang attribute push(__attribute__((target("avx2"))), apply_to = function)
#endif
""", """#if defined(__x86_64__)
#pragma clang attribute pop
#endif
""")
EXPORT = """// written by tools/ps2/build_library.py (in the hub: library.c, by tools/build_rom_code.py)
#include "ps2/ps2_game.h"
#if defined(_WIN32)
#define EXPORT extern "C" __declspec(dllexport)
#else
#define EXPORT extern "C" __attribute__((visibility("default")))
#endif
extern "C" const Ps2Library* ps2_library(void);
EXPORT const Ps2Library* recomp_ps2_game(uint32_t) { return ps2_library(); }
"""


FOUND_BLOCK = 64 << 10
# The vector units' bodies (vu_translate.py) are put into files by their pairs: a file is closed at a body whose name says so, and in any case at
# the most. So a body that is new changes one file, and the others needn't be compiled again.
VU_LEAST, VU_MOST, VU_CLOSES = 250, 900, 48
VU_PARTS = 4             # a file can be compiled in parts (vu_translate.write_bodies)
VU_TABLES = 4000         # blocks in one file of tables
VU_FAR_TOO_MANY = 250000  # pairs in different bodies, about 50 times a real game's. No limit for games: against a damaged file


def _found_blocks(data):
    """How many blocks, and where they begin; None when it isn't a found_code.bin."""
    if len(data) < 12 or data[:4] != b"PS2F" or struct.unpack_from("<I", data, 4)[0] not in (1, 2):
        return None
    return struct.unpack_from("<I", data, 8)[0], 12


def read_found_vu(data):
    """[(unit, start, program memory, where jumps by a register went)]: the vector units' programs of a found_code.bin (runtime/ps2/found_code.h). [] when there are none or something is wrong."""
    head = _found_blocks(data)
    if not head or data[4] != 2 or (head[0] and not read_found(data)):
        return []
    at, out = head[1], []
    try:
        for _ in range(head[0]):
            at += 8 + struct.unpack_from("<I", data, at + 4)[0] * 4 + FOUND_BLOCK
        count, = struct.unpack_from("<I", data, at)
        at += 4
        for _ in range(count):
            unit, start, stretches, jumps = struct.unpack_from("<4I", data, at)
            if unit > 1 or not stretches or max(stretches, jumps) > vu_translate.SIZES[unit] // 8:
                return []
            spans = [struct.unpack_from("<2I", data, at + 16 + 8 * n) for n in range(stretches)]
            to = struct.unpack_from(f"<{jumps}I", data, at + 16 + 8 * stretches)
            at += 16 + 8 * stretches + 4 * jumps
            memory = bytearray(vu_translate.SIZES[unit])
            for address, size in spans:
                if address + size > len(memory) or at + size > len(data):
                    return []
                memory[address:address + size] = data[at:at + size]
                at += size
            out.append((unit, start, bytes(memory), to))
    except struct.error:
        return []
    return out


def vu_programs(found):
    """[vu_translate.Program]: each program that can be translated, once."""
    programs, seen, pairs = {}, set(), 0
    for unit, start, memory, jumps in read_found_vu(found):
        try:
            p = vu_translate.Program(memory, unit, start, jumps)
        except vu_translate.VuError:
            continue  # (it stays with the stepper)
        if p.key() in programs:
            continue
        programs[p.key()] = p
        for text, n in vu_translate.bodies([p]).items():
            if text not in seen:
                seen.add(text)
                pairs += n
        if pairs > VU_FAR_TOO_MANY:
            break
    return list(programs.values())


def vu_files(programs):
    """({file name: text}, [name of a vu::Library]): the programs' bodies, and their tables."""
    files, where, groups, group, size = {}, {}, [], [], 0
    for text, pairs in vu_translate.bodies(programs).items():
        if size + pairs > VU_MOST:
            groups.append(group)
            group, size = [], 0
        group.append(text)
        size += pairs
        if size >= VU_LEAST and int(hashlib.sha1(text.encode()).hexdigest(), 16) % VU_CLOSES == 0:
            groups.append(group)
            group, size = [], 0
    names = []
    for some in filter(None, [*groups, group]):
        name = f"vu_bodies_{hashlib.sha1(some[0].encode()).hexdigest()[:12]}"
        names.append(name)
        files[f"{name}.cpp"] = WIDE[0] + "\n".join(vu_translate.HEAD) + "\n" + vu_translate.write_bodies(some, name, VU_PARTS) + WIDE[1]
        where.update({text: f"&{name}[{n}]" for n, text in enumerate(some)})
    tables, some, blocks = [], [], 0
    for p in programs:
        some.append(p)
        blocks += len(p.blocks)
        if blocks >= VU_TABLES or p is programs[-1]:
            name = f"vu_programs{len(tables)}"
            used = sorted({where[text][1:].split("[")[0] for text in vu_translate.bodies(some)})
            files[f"{name}.cpp"] = WIDE[0] + "\n".join([*vu_translate.HEAD, *(f"extern const Body {n}[];" for n in used)]) + "\n" + vu_translate.write_library(some, name, where) + WIDE[1]
            tables.append(name)
            some, blocks = [], 0
    return files, tables


def read_found(data):
    """[[(address, bytes, entries)]]: the blocks of a found_code.bin, the first version of each place, then the second, and so on. [] when it isn't one."""
    head = _found_blocks(data)
    if not head:
        return []
    count, at, versions, before = *head, [], {}
    for _ in range(count):
        if at + 8 > len(data):
            return []
        address, entries = struct.unpack_from("<II", data, at)
        body = at + 8 + entries * 4
        if address % FOUND_BLOCK or address + FOUND_BLOCK > ee_translate.RAM or entries > FOUND_BLOCK // 4 or body + FOUND_BLOCK > len(data):
            return []
        n = before.get(address, 0)
        before[address] = n + 1
        while len(versions) <= n:
            versions.append([])
        versions[n].append((address, data[body:body + FOUND_BLOCK], struct.unpack_from(f"<{entries}I", data, at + 8)))
        at = body + FOUND_BLOCK
    return versions


def generate(data, found=b""):
    """({file name: text}, facts): a program file's bytes as C++, with ps2_library(), which hands its pieces over. found: a found_code.bin's bytes."""
    files, facts = ee_translate.translate(data)
    names = ["main"]
    for n, blocks in enumerate(read_found(found)):
        pieces = []
        for address, code, _ in sorted(blocks):  # (blocks side by side become one piece: functions run over their edges)
            if pieces and pieces[-1][0] + len(pieces[-1][1]) == address:
                pieces[-1][1] += code
            else:
                pieces.append([address, bytearray(code)])
        prog = flow.Program(ee_translate.R5900, [flow.Piece(a, code) for a, code in pieces], sorted({e for b in blocks for e in b[2]})).find()
        if not prog.functions:
            continue
        names.append(f"found{n}")
        files.update(emit.write(prog, names[-1], bus="ps2/ee_mips.h", suffix=".cpp"))
        facts["functions found while playing"] = facts.get("functions found while playing", 0) + len(prog.functions)
    programs = vu_programs(found)
    more, parts = vu_files(programs)
    files.update(more)
    if programs:
        facts["vector unit programs found while playing"] = len(programs)
    vu = "\n".join(f"extern const vu::Library {n};" for n in parts)
    if parts:
        vu += "\nstatic const vu::Library* const vu_parts[] = {" + ", ".join(f"&{n}" for n in parts) + "};"
    def unless(name, text):  # (compile_all leaves a piece out that way)
        return text if name == "main" else f"\n#ifndef WITHOUT_{name}\n{text}\n#endif\n"
    text = LIBRARY.replace("@VU@\n", vu + "\n" if vu else "").replace("@VU_COUNT@", str(len(parts))).replace("@VU_LIST@", "vu_parts" if parts else "nullptr")
    text = text.replace("@INCLUDES@", "\n".join(unless(n, f'#include "{n}_functions.h"') for n in names)).replace("@PIECES@", " ".join(unless(n, f"&mips_piece_{n},") for n in names))
    return {**files, "library.cpp": text}, facts


def find_clang(given):
    """clang++ as a command: the one given, the project's pinned LLVM (RECOMP_LLVM, or its developer copy), or the one on the PATH."""
    if given:
        return [given]
    folders = [os.environ.get("RECOMP_LLVM", "")]
    try:
        import fetch_toolchain
        folders.append(fetch_toolchain.developer_dir(fetch_toolchain.default_cache(), fetch_toolchain.host_platform()))
    except (ImportError, AttributeError, OSError):
        pass
    ext = ".exe" if os.name == "nt" else ""
    for folder in filter(None, folders):
        for sub in ("bin", ""):
            path = os.path.join(folder, sub, "clang++" + ext)
            if os.path.isfile(path):
                return [path]
    path = shutil.which("clang++")
    return [path] if path else None


class _MemoryStatus(ctypes.Structure):  # Windows' MEMORYSTATUSEX
    _fields_ = [("size", ctypes.c_uint32), ("load", ctypes.c_uint32)] + [(n, ctypes.c_uint64) for n in ("all", "free", "all_paged", "free_paged", "all_virtual", "free_virtual", "more")]


def free_memory():
    """Bytes that programs can still have now, or None when the system doesn't say."""
    try:
        if os.name == "nt":
            m = _MemoryStatus(size=ctypes.sizeof(_MemoryStatus))
            return min(m.free, m.free_paged) if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(m)) else None
        with open("/proc/meminfo", encoding="ascii") as f:
            return next(int(line.split()[1]) * 1024 for line in f if line.startswith("MemAvailable:"))
    except (OSError, StopIteration, ValueError, AttributeError):
        return None


class Turns:
    """Who may start now: one always, another as long as its memory is there. free: a function, asked before each start."""
    SPARE = 512 << 20  # stays free for whatever else runs on the PC
    GROWS = 4          # seconds after its start in which a compile's memory isn't seen in the system's number yet

    def __init__(self, free=free_memory, clock=time.monotonic):
        self.free, self.clock, self.running, self.changed, self.most = free, clock, {}, threading.Condition(), 0

    def fits(self, need):
        there = self.free()
        coming = sum(n for since, n in self.running.values() if self.clock() - since < self.GROWS)
        return there is None or there - coming >= need + self.SPARE

    def begin(self, who, need):
        with self.changed:
            while self.running and not self.fits(need):
                self.changed.wait(0.25)
            self.running[who] = (self.clock(), need)
            self.most = max(self.most, len(self.running))

    def end(self, who):
        with self.changed:
            del self.running[who]
            self.changed.notify_all()


def memory_for(source):
    """About what the compiler needs for a file, from its length (measured: the bodies are short texts that become much)."""
    return (100 << 20) + (420 if optional(source) == "vu" else 40) * os.path.getsize(source)


def optional(source):
    """The part of the library a file belongs to that it can do without, or None."""
    name = os.path.basename(source)
    return "vu" if name.startswith("vu_bodies_") else re.match(r"found\d+(?=_)", name)[0] if re.match(r"found\d+_", name) else None


def compile_all(sources, objs, command, jobs, version="", say=print, progress=lambda done, total: None, turns=None, run=subprocess.run):
    """(objects, None), or (None, what went wrong). sources: library.cpp among them. command(source): the compiler with its options, without -c and -o.
    What is there and up to date in the folder objs is kept, so a build that was stopped goes on where it was. version: what the console's files are
    now (the stamp); of another version nothing is kept. Times alone don't say it: an update may bring files that are older than the player's objects."""
    import build_game_dll as dll
    os.makedirs(objs, exist_ok=True)
    turns = turns or Turns()
    signature = hashlib.sha1("\n".join([version, *command("")]).encode()).hexdigest()
    noted = os.path.join(objs, "flags.sha1")
    try:
        with open(noted, encoding="ascii") as f:
            same = f.read() == signature
    except OSError:
        same = False
    if not same:  # (from now on: an object that is there was compiled this way)
        for n in os.listdir(objs):
            if n.endswith((".o", ".d")):
                os.remove(os.path.join(objs, n))
        with open(noted, "w", encoding="ascii") as f:
            f.write(signature)

    def obj_of(source):
        return os.path.join(objs, os.path.basename(source) + ".o")

    def once(source, extra=()):
        obj = obj_of(source)
        turns.begin(source, memory_for(source))
        try:
            for attempt in range(3):  # (a compiler that crashed is tried again: build_game_dll.py)
                r = run([*command(source), *extra, "-MD", "-MF", obj + ".d", "-c", source, "-o", obj + ".new"], capture_output=True, text=True, errors="replace")
                if not dll.compiler_crashed(r.returncode, r.stderr) or attempt == 2:
                    break
        finally:
            turns.end(source)
        if r.returncode == 0:
            os.replace(obj + ".new", obj)  # (never half of one)
        return r

    def forget(source):  # so that the next build tries again to do it properly
        for end in ("", ".d", ".new"):
            if os.path.exists(obj_of(source) + end) and (end or optional(source) != "vu"):
                os.remove(obj_of(source) + end)

    def one(source, extra=()):
        """(whether there is an object, what the compiler said)"""
        r = once(source, extra)
        if r.returncode == 0 or not optional(source):
            return r.returncode == 0, r.stderr
        why = (r.stderr.strip().split("\n") or [""])[0][:300] or f"it ended with {r.returncode}"
        # Smaller: half of a file's bodies, then none; what the main processor runs with less work on it.
        half = (1 << VU_PARTS // 2) - 1
        ways = [([f"-DVU_PARTS={half}"], "half of it"), ([f"-DVU_PARTS={half << VU_PARTS // 2}"], "half of it"), (["-DVU_PARTS=0"], "all of it")] if optional(source) == "vu" else [(["-O1"], "")]
        for more, what in ways:
            if once(source, more).returncode == 0:
                say(f"{os.path.basename(source)}: the compiler couldn't do it at once ({why}). " + (f"Left out until the next build, and interpreted: {what}" if what else "It worked with -O1"))
                forget(source)
                return True, ""
        forget(source)
        say(f"{os.path.basename(source)}: the compiler couldn't do it ({why})")
        return False, r.stderr

    last = [s for s in sources if os.path.basename(s) == "library.cpp"]
    rest = sorted((s for s in sources if s not in last), key=os.path.getsize, reverse=True)
    todo = [s for s in rest if dll.stale(s, obj_of(s), obj_of(s) + ".d")]
    say(f"compiling {len(todo)} of {len(rest)} files")
    progress(0, len(todo) + 1)
    bad, wrong = set(), []
    with ThreadPoolExecutor(max(1, jobs)) as pool:
        for n, (source, (good, text)) in enumerate(zip(todo, pool.map(one, todo)), 1):
            progress(n, len(todo) + 1)
            if good:
                continue
            if optional(source) in (None, "vu"):
                wrong.append(f"{source}:\n{text[:3000] or 'the compiler ended without a word'}")
            else:
                bad.add(optional(source))
    if wrong:
        return None, f"{len(wrong)} files failed to compile\n" + "\n".join(wrong[:3])
    for piece in sorted(bad):
        say(f"{piece}: left out until the next build, and interpreted")
    for s in last:
        good, text = one(s, [f"-DWITHOUT_{piece}" for piece in sorted(bad)])
        if not good:
            return None, text[:3000]
    progress(len(todo) + 1, len(todo) + 1)
    if turns.most < min(jobs, len(todo)):
        say(f"at most {turns.most} files at once, for the memory that was free")
    return [obj_of(s) for s in sources if optional(s) not in bad], None


def build(program, out, work, jobs, clang, found=None):
    """None when it worked, else what went wrong."""
    with open(program, "rb") as f:
        data = f.read()
    more = b""
    if found:
        with open(found, "rb") as f:
            more = f.read()
    try:
        files, facts = generate(data, more)
    except ee_translate.ElfError as e:
        return str(e)
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)
    files["export.cpp"] = EXPORT
    for name, text in files.items():
        with open(os.path.join(work, name), "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
    print(", ".join(f"{v} {k}" for k, v in facts.items()), flush=True)
    sources = [os.path.join(work, n) for n in files if n.endswith(".cpp")]
    sources += [os.path.join(ROOT, "runtime", "ps2", n) for n in RUNTIME]
    flags = [*FLAGS, "-I", os.path.join(ROOT, "runtime"), "-I", os.path.join(ROOT, "runtime", "mips"),
             "-I", os.path.join(ROOT, "runtime", "ps2", "kit"), "-I", work]
    if os.name != "nt":
        flags += ["-fPIC", "-fvisibility=hidden"]
    objects, problem = compile_all(sources, os.path.join(work, "objs"), lambda source: [*clang, *flags], jobs)
    if problem:
        return problem
    fresh = out + ".new"  # (a library that is in use, or half written, is never left in its place)
    link = ["-nostdlib", *(["-Wl,/noentry"] if os.name == "nt" else ["-Wl,-z,defs"])]
    r = subprocess.run([*clang, "-shared", *objects, *link, "-o", fresh], capture_output=True, text=True)
    if r.returncode:
        return r.stderr[-3000:] or f"the linker ended with {r.returncode}"
    os.replace(fresh, out)
    return None


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("program")
    ap.add_argument("out")
    ap.add_argument("--found", help="found_code.bin, written by playing the game")
    ap.add_argument("--work", help="a folder for the build's own files, emptied first (default: OUT.build)")
    ap.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 2) // 2))
    ap.add_argument("--clang", help="the clang++ to use")
    a = ap.parse_args()
    clang = find_clang(a.clang)
    if not clang:
        print("no clang++ was found", file=sys.stderr)
        return 1
    out = os.path.abspath(a.out)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    try:
        problem = build(a.program, out, os.path.abspath(a.work or a.out + ".build"), a.jobs, clang, a.found)
    except OSError as e:
        problem = str(e)
    if problem:
        print(f"{a.program}: {problem}", file=sys.stderr)
        return 1
    print(f"built {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
