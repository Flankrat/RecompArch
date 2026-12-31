# SPDX-License-Identifier: GPL-3.0-or-later
"""The hub's build step for Nintendo 3DS programs (tools/build_rom_code.py finds it by its name): tools/build_n3ds_game.py
does the work."""
import contextlib
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import build_n3ds_game  # noqa: E402

STEPS = {'recompile': (1, "Reading the game's code"), 'compile': (2, 'Compiling'), 'link': (2, 'Putting it together')}


def build(job):
    """-> None, or a sentence for the player"""
    missed = build_n3ds_game.recompile.read_missed(job.missed) if job.missed else None
    try:
        with contextlib.nullcontext(job.rom) if isinstance(job.rom, bytes) else build_n3ds_game.unpack.opened(job.rom) as rom:
            build_n3ds_game.build(rom, job.out, job.work, job.llvm, job.jobs, missed, stamp=job.stamp,
                                  progress=lambda step, done, total: job.progress(STEPS[step][0], total if step == 'link' else done, total, STEPS[step][1]))
    except (build_n3ds_game.BuildError, OSError) as e:
        return str(e)
    return None


def files():
    """Every file the result depends on, but this one, which build_rom_code.py adds"""
    top = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..')
    out = ['tools/build_n3ds_game.py', 'tools/build_game_dll.py', 'tools/blood_arm.py', 'tools/blood_run.py', 'runtime/n3ds/n3ds_library.h',
           'runtime/n3ds/cpu/n3ds_code.h', 'runtime/n3ds/cpu/arm11_state.h', 'runtime/cpu/game_dll_stack_probe.h']
    out += [f'tools/n3ds/{n}.py' for n in ('unpack', 'recompile', 'modules')]
    for folder, endings in (('tools/arm', '.py'), ('runtime/arm', ('.h', '.cpp')), ('runtime/n3ds/library', '.cpp'), ('runtime/n3ds/library/freestanding', '')):
        out += [f'{folder}/{n}' for n in sorted(os.listdir(os.path.join(top, folder))) if n.endswith(endings) and os.path.isfile(os.path.join(top, folder, n))]
    return out


CORE = {'build': build, 'files': files()}
