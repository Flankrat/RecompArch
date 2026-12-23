# SPDX-License-Identifier: GPL-3.0-or-later
"""Guards the original Xbox core's toolkit patch 0041 (scan the whole lap at a ring wrap).

A title's Direct3D writes commands into a ring and moves PUT; at the ring's end it writes a JUMP after its
last commands and goes on at the start. The toolkit's default segment scan covered a wrap with "previous PUT
up to the highest PUT ever seen" and "lowest PUT ever seen up to this one", so whatever lay between the highest
PUT and the JUMP was never executed: Sonic Riders' save-select menu lost its info card's background, most of the
picture, every 283 frames (a black single frame, on both renderers; Dec 23 2026).

Two kinds of check:
- text: the patch is there, adds the pieces-of-a-kick code to the scan and calls it from the ack thread's
  segment-scan branch, and is not behind nv2a_console_fixes;
- behaviour: the code the patch adds is cut out of it, compiled with tools/tests/xbox_ring_wrap_harness.cpp
  (a writer filling a ring over several laps on top of an older lap's commands, kicking at irregular places)
  and run: every batch written comes out once, in order, none of the older lap's; where a JUMP-looking word
  is not the wrap (previous PUT inside a split inline array, a second wrap elsewhere, a JUMP out of the ring)
  the pieces are exactly the old guesses. Mixed laps (a top-level CALL and RETURN, a 1100-word non-increasing
  method of JUMP-looking words), kicks exactly at the JUMP's target, and a ring restarted higher up through GET
  (the lowest and highest PUT must start again there) are covered too. A second test plants known
  faults into the cut-out code one at a time and asserts the harness notices each.
The behaviour tests need a C++ compiler (tools/tests/cxx_compiler.py) and skip without one.

  python -m unittest discover -s tools/tests      (from the repo root)
  python tools/tests/test_xbox_ring_wrap_patch.py -v
"""
import os
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
PATCHES = os.path.join(REPO, 'cores', 'xbox', 'patches')
NAME = '0041-scan-the-whole-lap-at-a-ring-wrap.patch'
HARNESS = os.path.join(HERE, 'xbox_ring_wrap_harness.cpp')
sys.path.insert(0, HERE)
from cxx_compiler import find_cxx   # noqa: E402

CXX = find_cxx()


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


def ring_source(text):
    """The hunk that adds the pieces-of-a-kick code (found by what it holds)."""
    hits = [h for h in hunks(text) if 'int nv2a_pb_kick_segments(' in h]
    if len(hits) != 1:
        raise AssertionError('%s: %d hunks add nv2a_pb_kick_segments, want 1' % (NAME, len(hits)))
    return hits[0]


def run_harness(source, folder):
    """Compiles the harness with `source` as ring_funcs.inc in `folder` and runs it: (exit code, output)."""
    with open(os.path.join(folder, 'ring_funcs.inc'), 'w', encoding='utf-8') as f:
        f.write(source)
    exe = os.path.join(folder, 'harness.exe')
    build = subprocess.run([*CXX, '-std=c++17', '-O1', '-I', folder, '-o', exe, HARNESS],
                           capture_output=True, text=True)
    if build.returncode:
        return None, build.stdout + build.stderr
    run = subprocess.run([exe], capture_output=True, text=True, timeout=60)
    return run.returncode, run.stdout + run.stderr


# Faults that bring the lost commands back (or read stale ones), each a (what, old, new) replacement.
FAULTS = [
    ('always the old guesses', 'PB_KICK_MAX\n        && t <= r->put_lo && (!r->wrap_to',
     'PB_KICK_MAX && 0\n        && t <= r->put_lo && (!r->wrap_to'),
    ('first piece ends at the highest PUT', 'seg[n][0] = last_put, seg[n][1] = j, n++;',
     'seg[n][0] = last_put, seg[n][1] = r->put_hi, n++;'),
    ('second piece starts at the lowest PUT', 'seg[n][0] = t, seg[n][1] = put, n++;',
     'seg[n][0] = r->put_lo, seg[n][1] = put, n++;'),
    ('method parameters read as commands', 'at += ((w >> 18) & 0x7FFu) * 4u;', '(void)0;'),
    ('count field cut to 10 bits', 'at += ((w >> 18) & 0x7FFu) * 4u;', 'at += ((w >> 18) & 0x3FFu) * 4u;'),
    ('non-increasing methods not stepped over', '(w & 0x00030003u) == 0u', '(w & 0xE0030003u) == 0u'),
    ('old-style JUMP not seen', 'if ((w & 0xE0000003u) == 0x20000000u) {', 'if (0) {'),
    ('a CALL taken as the JUMP', 'if ((w & 3u) == 1u) {', 'if ((w & 3u) == 1u || (w & 3u) == 2u) {'),
    ('a kick at the JUMP target refused (t < put)', 't <= put && put - t <= PB_KICK_MAX\n        && t <= r->put_lo',
     't < put && put - t <= PB_KICK_MAX\n        && t <= r->put_lo'),
    ('restart: the piece from the previous PUT', 'seg[0][0] = get, seg[0][1] = put;', 'seg[0][0] = last_put, seg[0][1] = put;'),
    ('GET seen only on a wrap', 'if (get_moved) {                           /* the title restarted the ring */',
     'if (get_moved && put < last_put) {'),
    ('any JUMP target taken (not at or below the lowest PUT)', '&& t <= r->put_lo && (!r->wrap_to', '&& (!r->wrap_to'),
    ('a second wrap may go anywhere', '&& (!r->wrap_to || t == r->wrap_to)', ''),
    ('last wrap target kept over a restart', 'r->wrap_to = 0;', '(void)0;'),
    ('bounds kept over a restart', 'r->put_lo = get < put ? get : put;\n        r->put_hi = put;', '(void)0;'),
]


class RingWrapPatchTest(unittest.TestCase):
    def setUp(self):
        path = os.path.join(PATCHES, NAME)
        self.assertTrue(os.path.exists(path), NAME + ' is missing: commands are lost at ring wraps')
        with open(path, encoding='utf-8') as f:
            self.text = f.read()

    def test_changes_the_scan_and_the_ack_thread(self):
        self.assertIn('+++ b/src/kernel/nv2a_pb_scan.c', self.text)
        self.assertIn('+++ b/src/kernel/xbox_memory_layout.c', self.text)
        added = '\n'.join(l[1:] for l in self.text.splitlines() if l.startswith('+') and not l.startswith('+++'))
        self.assertIn('void nv2a_pb_scan_kick(', added)
        self.assertIn('nv2a_pb_scan_kick(last_put', added)       # the ack thread calls it
        self.assertNotIn('nv2a_console_fixes', added)          # every renderer, every setting

    def test_old_guesses_are_gone_from_the_ack_thread(self):
        removed = '\n'.join(l[1:] for l in self.text.splitlines() if l.startswith('-') and not l.startswith('---'))
        self.assertIn('put_hi   & 0x0FFFFFFFu', removed)

    @unittest.skipUnless(CXX, 'no C++ compiler')
    def test_behaviour(self):
        with tempfile.TemporaryDirectory() as tmp:
            code, out = run_harness(ring_source(self.text), tmp)
        self.assertEqual(code, 0, out)
        self.assertIn('PASSED', out)

    @unittest.skipUnless(CXX, 'no C++ compiler')
    def test_planted_faults_are_caught(self):
        src = ring_source(self.text)
        for what, old, new in FAULTS:
            with self.subTest(fault=what):
                self.assertEqual(src.count(old), 1, 'fault %r: %r not found once' % (what, old))
                with tempfile.TemporaryDirectory() as tmp:
                    code, out = run_harness(src.replace(old, new), tmp)
                self.assertIsNotNone(code, 'fault %r does not build: %s' % (what, out))
                self.assertNotEqual(code, 0, 'fault %r not caught:\n%s' % (what, out))


if __name__ == '__main__':
    unittest.main()
