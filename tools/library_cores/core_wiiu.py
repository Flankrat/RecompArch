# SPDX-License-Identifier: GPL-3.0-or-later
"""The Wii U's build step in the hub: one library of the player's program (tools/cafe_library.py)."""
import os
import sys

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
if TOOLS not in sys.path:
    sys.path.insert(0, TOOLS)
import cafe_library                                     # noqa: E402


def build(job):
    """None, or a sentence for the player."""
    return cafe_library.build(job.rom, job.out, job.work, stamp=job.stamp, llvm=job.llvm, jobs=job.jobs, target=job.target, progress=job.progress)


# (recipes/ is in every build kit: named here too, a file would be in it twice)
CORE = {'build': build, 'files': ['tools/library_cores/core_wiiu.py', *(f for f in cafe_library.FILES if not f.startswith('recipes/'))]}
