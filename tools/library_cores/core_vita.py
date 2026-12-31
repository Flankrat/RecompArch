# SPDX-License-Identifier: GPL-3.0-or-later
"""The hub's build step for PlayStation Vita programs (tools/build_rom_code.py finds it by its name): tools/build_vita_game.py
does the work."""
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import build_vita_game  # noqa: E402

STEPS = {'recompile': (1, "Reading the game's code"), 'compile': (2, 'Compiling'), 'link': (2, 'Putting it together')}


def build(job):
    """-> None, or a sentence for the player"""
    try:
        build_vita_game.build(job.rom, job.out, job.work, job.llvm, job.jobs, job.missed, stamp=job.stamp,
                              progress=lambda step, done, total: job.progress(STEPS[step][0], total if step == 'link' else done, total, STEPS[step][1]))
    except (build_vita_game.BuildError, OSError) as e:
        return str(e)
    return None


ARM = ('emit_functions', 'flow', 'isa', 'neon', 'semantics', 'text', 'thumb2', 'unwind', 'v5te', 'v6k', 'v7a')
# (glue.cpp also takes in runtime/cpu/game_dll_stack_probe.h: that one is in every kit already, for the GameCube's games)
CORE = {
    'build': build,
    'files': ('tools/build_vita_game.py', 'tools/build_game_dll.py', 'tools/blood_arm.py', 'tools/blood_run.py', 'tools/vita/system_functions.txt',
              *(f'tools/vita/{n}.py' for n in ('container', 'module', 'recompile', 'relocations', 'survey')), *(f'tools/arm/{n}.py' for n in ARM),
              'runtime/vita/vita_library.h', 'runtime/vita/vita_game.h', 'runtime/vita/cpu/vita_code.h', 'runtime/vita/library/glue.cpp',
              *(f'runtime/vita/library/freestanding/{n}' for n in ('cstddef', 'cstdint', 'cstring', 'string.h', 'type_traits', 'vector')),
              *(f'runtime/arm/arm_{n}' for n in ('functions.h', 'neon_ops.h', 'ops.h', 'state.h', 'v5te.h', 'v6_media.h', 'v7.h', 'vfp.h', 'vfp.cpp', 'vfp_host.h'))),
}
