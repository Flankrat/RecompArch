# SPDX-License-Identifier: GPL-3.0-or-later
"""Guards the original Xbox core's toolkit patch 0025 (blend skinned vertices).

Without it the fixed-function path transforms a skinned batch (SET_SKIN_MODE, method 0x0328) as if it
were rigid, and Direct3D's composite matrix holds only the projection for such a batch: Sonic Riders'
characters lose their bodies and the backs of their heads (owner's report, Dec 23 2026). These tests
check that the patch is there, reaches both places a fixed-function vertex is made (its position and
its lighting), and is not switched off behind a setting that the default (software) renderer never
sets. The C itself is compiled and applied by every build (cores/xbox/CMakeLists.txt stops when a
patch doesn't apply; tools/tests/test_fetch_cores.py covers the fetch).

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import re
import unittest

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PATCHES = os.path.join(REPO, 'cores', 'xbox', 'patches')
NAME = '0025-blend-skinned-vertices.patch'


def added_lines(text):
    """The lines a unified diff adds, without their '+' (file headers left out)."""
    return [l[1:] for l in text.splitlines() if l.startswith('+') and not l.startswith('+++')]


class SkinningPatchTest(unittest.TestCase):
    def setUp(self):
        path = os.path.join(PATCHES, NAME)
        self.assertTrue(os.path.exists(path), NAME + ' is missing: skinned characters lose their bodies')
        with open(path, encoding='utf-8') as f:
            self.text = f.read()
        self.added = '\n'.join(added_lines(self.text))

    def test_changes_the_executor(self):
        # the fixed-function vertex path both renderers draw from
        self.assertIn('+++ b/src/kernel/nv2a_pb_exec.c', self.text)

    def test_reads_the_skin_mode_and_the_weights(self):
        # SET_SKIN_MODE is method 0x0328; modes 1..6 = 2G, 2, 3G, 3, 4G, 4; weights are attribute 1
        self.assertIn('s_reg[0x0328 / 4]', self.added)
        self.assertIn('mode >= 1 && mode <= 6', self.added)
        self.assertIn('s_gpu.attr[1]', self.added)
        # one model-view matrix per bone, 0x40 bytes apart from 0x0480
        self.assertIn('0x0480 + 0x40 * i', self.added)

    def test_blends_position_and_lighting(self):
        # ffp_vertex (where the vertex lands) and lit_color (its normal for the lights) both blend
        self.assertIn('skin_vertex(index, in, NULL, e, NULL)', self.added)
        self.assertIn('skin_vertex(index, pos, nrm, e, n)', self.added)

    def test_not_behind_a_switch_the_default_renderer_leaves_off(self):
        # PR #101 carried this patch behind nv2a_console_fixes, which only its patch 0021 defines and
        # only its graphics-card renderer set: with the software renderer the bodies stayed missing.
        # A gate is only acceptable where 0021 exists AND the host sets it for both renderers.
        gated = re.search(r'return\s+nv2a_console_fixes\s*&&', self.added) is not None
        if gated:
            has_0021 = any(n.startswith('0021-') for n in os.listdir(PATCHES))
            host = os.path.join(REPO, 'cores', 'xbox', 'host', 'family.c')
            with open(host, encoding='utf-8') as f:
                host_sets_it = re.search(r'^\s*nv2a_console_fixes\s*=\s*1\s*;', f.read(), re.M) is not None
            self.assertTrue(has_0021 and host_sets_it,
                            'skinning is gated on nv2a_console_fixes, which the software renderer never sets')


if __name__ == '__main__':
    unittest.main()
