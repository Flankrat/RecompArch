# SPDX-License-Identifier: GPL-3.0-or-later
"""The PlayStation 3 for tools/build_rom_code.py: a program file (.elf) becomes the library of its compiled code
(tools/ps3/build_game.py, runtime/ps3/ppu/ppu_library.h)."""
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
if str(ROOT / "tools" / "ps3") not in sys.path:
    sys.path.insert(0, str(ROOT / "tools" / "ps3"))


def build(job):
    """None, or a sentence that says what is wrong."""
    import build_game
    import ps3_program

    def progress(done, total, text):
        job.progress(1 if not total else 2, done, total, text)

    try:
        build_game.build(job.rom, job.out, job.work, job.llvm, job.jobs, job.target, stamp=job.stamp, progress=progress, missed=job.missed)
    except (build_game.Failed, ps3_program.NotReadable) as e:
        return str(e)
    return None


def files():
    """Everything the result depends on, but for runtime/cpu/game_dll_stack_probe.h (__chkstk): that one is the GameCube and
    Wii games' and in every kit for them (stage_build_kit.py; test_build_kit.py counts it there). If it ever changes what
    it does, kPpuLibraryVersion goes up, so that games are built again."""
    ours = [*(ROOT / "tools" / f"{n}.py" for n in ("build_game_dll", "blood_run", "blood_ps3")), *(ROOT / "tools" / "ps3" / f"{n}.py" for n in TOOLS),
            *(p for p in (ROOT / "runtime" / "ps3" / "ppu").rglob("*") if p.is_file() and p.name != "ppu_run.cpp")]
    return sorted(p.relative_to(ROOT).as_posix() for p in ours)


TOOLS = ("build_game", "ppu_isa", "ppu_translate", "ps3_program")
CORE = {"build": build, "files": files()}
