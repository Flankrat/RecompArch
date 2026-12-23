# SPDX-License-Identifier: GPL-3.0-or-later
"""Guards the original Xbox core's toolkit patch 0025 (blend skinned vertices).

Without it the fixed-function path transforms a skinned batch (SET_SKIN_MODE, method 0x0328) as if it
were rigid, and Direct3D's composite matrix holds only the projection for such a batch: Sonic Riders'
characters lose their bodies and the backs of their heads (owner's report, Dec 23 2026).

Two kinds of check:
- text: the patch is there, changes the executor, reaches both places a fixed-function vertex is made
  (its position and its lighting), and is not switched off behind a setting that the default
  (software) renderer never sets;
- behaviour: the code the patch adds is cut out of it, compiled against a stub of the executor's state
  (tools/tests/xbox_skinning_harness.cpp) and run: matrix count per mode, the implicit last weight of
  the odd modes, translation in the position but not in the normal, the blended position really
  reaching the composite matrix (w = sum of the weights) and the lights, rigid batches untouched,
  unreadable weights refused. A second test plants known faults into the cut-out code one at a time
  and asserts the harness notices each, so the harness can't quietly stop checking.
The behaviour tests need a C++ compiler (tools/tests/cxx_compiler.py) and skip without one. The patch
itself is applied by every build (cores/xbox/CMakeLists.txt stops when a patch doesn't apply;
tools/tests/test_fetch_cores.py covers the fetch).

  python -m unittest discover -s tools/tests      (from the repo root)
  python tools/tests/test_xbox_skinning_patch.py -v
"""
import os
import re
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
PATCHES = os.path.join(REPO, 'cores', 'xbox', 'patches')
NAME = '0025-blend-skinned-vertices.patch'
HARNESS = os.path.join(HERE, 'xbox_skinning_harness.cpp')
sys.path.insert(0, HERE)
from cxx_compiler import find_cxx   # noqa: E402

CXX = find_cxx()


def added_lines(text):
    """The lines a unified diff adds, without their '+' (file headers left out)."""
    return [l[1:] for l in text.splitlines() if l.startswith('+') and not l.startswith('+++')]


def hunks(text):
    """The added lines of each hunk of a unified diff, one string per hunk."""
    out, cur = [], None
    for l in text.splitlines():
        if l.startswith('@@'):
            cur = []
            out.append(cur)
        elif cur is not None and l.startswith('+') and not l.startswith('+++'):
            cur.append(l[1:])
    return ['\n'.join(h) + '\n' for h in out]


def skin_sources(text):
    """The patch's added code for the harness: {file name: text}. Each piece is found by what it
    holds, so a moved hunk still works; a missing piece fails the test."""
    want = {'skin_funcs.inc': 'static int skin_matrices(void)',
            'skin_lit.inc': 'skin_vertex(index, pos, nrm,',
            'skin_ffp.inc': 'skin_vertex(index, in,'}
    found = {}
    for name, mark in want.items():
        hits = [h for h in hunks(text) if mark in h]
        if len(hits) != 1:
            raise AssertionError('%s: %d hunks hold %r, want 1' % (NAME, len(hits), mark))
        found[name] = hits[0]
    return found


def run_harness(sources, folder):
    """Compiles the harness against `sources` in `folder` and runs it: (exit code, output)."""
    for name, body in sources.items():
        with open(os.path.join(folder, name), 'w', encoding='utf-8') as f:
            f.write(body)
    exe = os.path.join(folder, 'harness.exe')
    build = subprocess.run([*CXX, '-std=c++17', '-O1', '-I', folder, '-o', exe, HARNESS],
                           capture_output=True, text=True)
    if build.returncode:
        return None, build.stdout + build.stderr
    run = subprocess.run([exe], capture_output=True, text=True, timeout=60)
    return run.returncode, run.stdout + run.stderr


# Faults that bring the missing bodies (or wrong ones) back, each a (what, old, new) replacement in the
# cut-out code. Reviews of PR #158 (reviews/158-read.md, 158-hands.md) planted these by hand.
FAULTS = [
    ('wrong matrix count', 'skin_funcs.inc', '(int)(mode + 1) / 2 + 1', '(int)mode / 2 + 1'),
    ('implicit weight in the wrong modes (& 2)', 'skin_funcs.inc', '(s_reg[0x0328 / 4] & 1)',
     '(s_reg[0x0328 / 4] & 2)'),
    ('odd and even modes swapped', 'skin_funcs.inc', '(s_reg[0x0328 / 4] & 1)',
     '!(s_reg[0x0328 / 4] & 1)'),
    ('weights not made up to 1', 'skin_funcs.inc', '? rest : w[i]', '? w[i] : w[i]'),
    ('bone translation dropped', 'skin_funcs.inc', '+ m[4 * k + 2] * pos[2] + m[4 * k + 3]',
     '+ m[4 * k + 2] * pos[2]'),
    ('wrong bone matrix', 'skin_funcs.inc', '(0x0480 + 0x40 * i) / 4', '(0x0480 + 0x40 * (i / 2)) / 4'),
    ('normals not blended', 'skin_funcs.inc', 'n[k] += wi *', 'n[k] += 0.0f *'),
    ('skinning in mode 0', 'skin_funcs.inc', 'mode >= 1 && mode <= 6', 'mode <= 6'),
    ('skinning without weights', 'skin_funcs.inc', 'mode <= 6 && s_gpu.attr[1].size', 'mode <= 6 || s_gpu.attr[1].size'),
    ('unreadable weights accepted', 'skin_funcs.inc', 'return 0;', '(void)0;'),
    ('blended position unused', 'skin_ffp.inc', 'in[0] = e[0]; in[1] = e[1]; in[2] = e[2];', ''),
    ('w forced to 1', 'skin_ffp.inc', 'in[3] = ws;', 'in[3] = 1.0f;'),
    ('lights get no blended normal', 'skin_lit.inc', 'skin_vertex(index, pos, nrm, e, n,',
     'skin_vertex(index, pos, nrm, e, NULL,'),
]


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
        self.assertIn('s_gpu.attr[1]', self.added)
        # one model-view matrix per bone, 0x40 bytes apart from 0x0480
        self.assertIn('0x0480 + 0x40 * i', self.added)

    def test_blends_position_and_lighting(self):
        # ffp_vertex (where the vertex lands) and lit_color (its normal for the lights) both blend
        skin_sources(self.text)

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

    @unittest.skipUnless(CXX, 'needs a C++ compiler (tools/tests/cxx_compiler.py)')
    def test_blends_the_right_numbers(self):
        with tempfile.TemporaryDirectory() as tmp:
            code, out = run_harness(skin_sources(self.text), tmp)
        self.assertIsNotNone(code, 'the harness did not build:\n' + out)
        self.assertEqual(code, 0, out)
        self.assertIn('checks passed', out)

    @unittest.skipUnless(CXX, 'needs a C++ compiler (tools/tests/cxx_compiler.py)')
    def test_the_harness_notices_planted_faults(self):
        sources = skin_sources(self.text)
        for what, name, old, new in FAULTS:
            with self.subTest(fault=what):
                self.assertIn(old, sources[name], 'planted fault %r no longer fits the patch' % what)
                bad = dict(sources)
                bad[name] = sources[name].replace(old, new, 1)
                with tempfile.TemporaryDirectory() as tmp:
                    code, out = run_harness(bad, tmp)
                self.assertIsNotNone(code, 'the harness did not build with %r:\n%s' % (what, out))
                self.assertNotEqual(code, 0, 'the harness missed the planted fault %r:\n%s' % (what, out))


if __name__ == '__main__':
    unittest.main()
