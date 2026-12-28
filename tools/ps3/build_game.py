#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compiles a PlayStation 3 program's code into the library RecompArch loads (runtime/ps3/ppu/ppu_library.h).

  python tools/ps3/build_game.py PROGRAM.elf --out FOLDER/ps3_code.dll    (Linux: .so)
      [--work FOLDER]   the C++ and the objects (default: OUT.build), so that a second build only does what changed
      [--llvm FOLDER]   with clang and lld (default: as tools/build_game_dll.py finds it)
      [--jobs N]        compiles at the same time
      [--target windows|linux]
      [--missed FILE]   places that ran interpreted (missed_code.txt in the game's folder): they are compiled too

The program must be readable as it is (no locked .self). The compiler is the one all games' code is built with; it
needs no C or C++ library, only the headers in runtime/ps3/ppu. The library holds the program's code: it is for the
player who built it, not to be passed on.
"""
import argparse
import hashlib
import json
import os
import pathlib
import re
import subprocess
import sys
import time
import zlib
from concurrent.futures import ThreadPoolExecutor

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path[:0] = [str(HERE), str(HERE.parent)]
import build_game_dll as dll  # noqa: E402
import ppu_translate  # noqa: E402
import ps3_program  # noqa: E402

PPU = ROOT / "runtime" / "ps3" / "ppu"
LIBRARY = "ps3_code.dll" if os.name == "nt" else "ps3_code.so"
FLAGS = ["-std=c++20", "-O2", "-ffreestanding", "-nostdlibinc", "-nostdinc++", "-fno-exceptions", "-fno-rtti", "-fno-math-errno", "-ffp-contract=off",
         "-fno-strict-aliasing", "-fno-stack-protector", "-fno-threadsafe-statics", "-w"]


class Failed(Exception):
    pass


def read_missed(file):
    """The addresses in the list; no list, or a line that isn't one: nothing."""
    try:
        lines = pathlib.Path(file).read_text(encoding="ascii", errors="replace").split() if file else []
    except OSError:
        return []
    return sorted({int(w, 16) for w in lines if re.fullmatch(r"[0-9A-Fa-f]{1,8}", w)})


def build(program_file, out, work=None, llvm=None, jobs=None, target=None, stamp=None, progress=lambda done, total, text: None, missed=None):
    """Raises Failed or ps3_program.NotReadable. Returns ppu_translate.summary's numbers.
    stamp: a text the library exports as recomp_rom_stamp, by which the hub knows whether it is out of date.
    missed: a file with places that ran interpreted, a hexadecimal address on each line (ps3_family.cpp writes it)."""
    progress(0, 0, "Reading the game's code")
    out = pathlib.Path(out).resolve()
    work = pathlib.Path(work or str(out) + ".build").resolve()
    target = target or ("windows" if os.name == "nt" else "linux")
    generated, objects = work / "generated", work / "objects"
    objects.mkdir(parents=True, exist_ok=True)
    data = pathlib.Path(program_file).read_bytes()
    fresh = work / "fresh"
    found, files = ppu_translate.translate(ps3_program.read_program(data), fresh, more=read_missed(missed))
    (fresh / "ppu_program.cpp").write_text(f"#include <stdint.h>\n#include \"ppu_export.h\"\nextern const uint32_t g_program_size = {len(data)}u, g_program_crc = {zlib.crc32(data)}u;\n"
                                          + (f"PPU_EXPORT extern const char recomp_rom_stamp[];\nconst char recomp_rom_stamp[] = {json.dumps(stamp)};\n" if stamp else ""))
    # only what changed gets a new date, so only that is compiled again
    generated.mkdir(exist_ok=True)
    names = {p.name for p in fresh.iterdir()}
    for p in generated.iterdir():
        if p.name not in names:
            p.unlink()
    for p in fresh.iterdir():
        old = generated / p.name
        if old.exists() and old.read_bytes() == p.read_bytes():
            p.unlink()
        else:
            p.replace(old)
    fresh.rmdir()

    llvm = "" if os.environ.get("RECOMP_LLVM_DRIVER") else dll.find_llvm(llvm)
    command, clang = dll.tool(llvm, "clang")
    flags = [*FLAGS, *dll.TARGET[target], f"-I{PPU / 'kit'}", f"-I{PPU}"]
    signature = hashlib.sha1("\n".join([clang, *flags]).encode()).hexdigest()
    signature_file = objects / "flags.sha1"
    same_flags = signature_file.exists() and signature_file.read_text() == signature
    sources = [PPU / "ppu_library.cpp", generated / "ppu_program.cpp", *(generated / f.name for f in files)]

    def object_of(source):
        return str(objects / (source.name + ".o"))

    def compile_one(source):
        o = object_of(source)
        for attempt in range(3):  # (a compiler that crashed is tried again: build_game_dll.py)
            r = subprocess.run([*command, *flags, "-MD", "-MF", o + ".d", "-c", str(source), "-o", o], executable=clang, capture_output=True, text=True)
            if not dll.compiler_crashed(r.returncode, r.stderr) or attempt == 2:
                return source, r

    todo = [s for s in sources if not same_flags or dll.stale(str(s), object_of(s), object_of(s) + ".d")]
    todo.sort(key=lambda s: -s.stat().st_size)  # the largest first
    with ThreadPoolExecutor(max(1, jobs or os.cpu_count() or 4)) as pool:
        progress(0, len(todo), "Compiling the game's code")
        for done, (source, r) in enumerate(pool.map(compile_one, todo), 1):
            if r.returncode:
                raise Failed(f"{source}:\n{r.stderr[:3000]}")
            progress(done, len(todo), "Compiling the game's code")
    signature_file.write_text(signature)

    out.parent.mkdir(parents=True, exist_ok=True)
    new = pathlib.Path(str(out) + ".tmp")
    if target == "windows":
        command, linker = dll.tool(llvm, "lld-link")
        command += ["/dll", "/noentry", "/nodefaultlib", "/noimplib"]
    else:
        command, linker = dll.tool(llvm, "ld.lld")
        command += ["-shared", "-z", "defs", "-z", "now", *dll.LINK[target]]
    r = dll.run_linker([*command, *map(object_of, sources)], linker, str(new))
    if r.returncode:
        raise Failed("linking the code failed:\n" + (r.stdout + r.stderr)[:4000])
    dll.install(str(new), str(out))
    return ppu_translate.summary(found)


def main(arguments=None):
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument("program")
    a.add_argument("--out", required=True)
    a.add_argument("--work")
    a.add_argument("--llvm")
    a.add_argument("--jobs", type=int)
    a.add_argument("--target", choices=("windows", "linux"))
    a.add_argument("--missed")
    o = a.parse_args(arguments)
    start = time.time()
    try:
        numbers = build(o.program, o.out, o.work, o.llvm, o.jobs, o.target, missed=o.missed)
    except (Failed, ps3_program.NotReadable, OSError) as e:
        sys.exit(f"build_game: {e}")
    print(f"built {o.out} in {time.time() - start:.0f} s: {numbers}")


if __name__ == "__main__":
    main()
