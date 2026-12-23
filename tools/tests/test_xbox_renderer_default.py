# SPDX-License-Identifier: GPL-3.0-or-later
"""Guards the original Xbox's default renderer: the graphics card (RecompArch's Vulkan renderer),
with the software rasteriser taking over by itself where the graphics card can't be used, and
still selectable (owner's decision, Dec 2026).

Three kinds of check:
- behaviour: cores/xbox/host/xbox_renderer.h (the decision family.c makes) is compiled into
  tools/tests/xbox_renderer_harness.cpp and run: the [xbox] renderer row's value -> the switch
  RECOMP_XBOX_GPU -> graphics card, software as chosen, or software because no usable card is there
  (or the build has no graphics-card renderer). A second test plants known faults into a copy of the
  header one at a time and asserts the harness notices each.
- text: the hub's row (xbox_settings.h) has the same default as the header, offers both choices,
  and family.c makes its decision through the header (not a copy of the old "unset = software" rule).
- the settings file's move from the old default (tools/config_test: settings_version 5) is tested by
  the C++ config test with the hub's build.
The behaviour tests need a C++ compiler (tools/tests/cxx_compiler.py) and skip without one.

  python -m unittest discover -s tools/tests      (from the repo root)
  python tools/tests/test_xbox_renderer_default.py -v
"""
import os
import re
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
HOST = os.path.join(REPO, 'cores', 'xbox', 'host')
HEADER = os.path.join(HOST, 'xbox_renderer.h')
HARNESS = os.path.join(HERE, 'xbox_renderer_harness.cpp')
sys.path.insert(0, HERE)
from cxx_compiler import find_cxx   # noqa: E402

CXX = find_cxx()


def read(path):
    with open(path, encoding='utf-8') as f:
        return f.read()


def run_harness(header_text, folder):
    """Compiles the harness against header_text (as xbox_renderer.h in folder) and runs it:
    (exit code, output); exit code None when it doesn't build."""
    with open(os.path.join(folder, 'xbox_renderer.h'), 'w', encoding='utf-8') as f:
        f.write(header_text)
    exe = os.path.join(folder, 'harness.exe')
    build = subprocess.run([*CXX, '-std=c++17', '-O1', '-I', folder, '-o', exe, HARNESS],
                           capture_output=True, text=True)
    if build.returncode:
        return None, build.stdout + build.stderr
    run = subprocess.run([exe], capture_output=True, text=True, timeout=60)
    return run.returncode, run.stdout + run.stderr


# Faults that bring back the old behaviour (or break the new one), each a (what, old, new)
# replacement in the header
FAULTS = [
    ('software is the default again', '#define XBOX_RENDERER_DEFAULT "gpu"', '#define XBOX_RENDERER_DEFAULT "software"'),
    ('unset switch means software (the old rule)', 'return !env || !*env || atoi(env) > 0;', 'return env && atoi(env) > 0;'),
    ('empty switch means software', 'return !env || !*env || atoi(env) > 0;', 'return !env || atoi(env) > 0;'),
    ('software row leaves the switch unset', 'strcmp(row, "software") == 0 ? "0" : "1"', 'strcmp(row, "software") == 0 ? NULL : "1"'),
    ('only "gpu" asks for the card', 'return row && strcmp(row, "software") == 0 ? "0" : "1";',
     'return row && strcmp(row, "gpu") == 0 ? "1" : "0";'),
    ('no fallback when the card does not start', 'if (start && start(arg)) return XBOX_RENDERER_GPU;',
     'if (!start || start(arg) || 1) return XBOX_RENDERER_GPU;'),
    ('the card is started although software was chosen',
     'if (!xbox_renderer_wants_gpu(env)) return XBOX_RENDERER_SOFTWARE_CHOSEN;',
     'if (!xbox_renderer_wants_gpu(env)) return start && start(arg) ? XBOX_RENDERER_SOFTWARE_CHOSEN : XBOX_RENDERER_SOFTWARE_CHOSEN;'),
    ('a fallback reported as a choice', 'return XBOX_RENDERER_SOFTWARE_FALLBACK;\n}', 'return XBOX_RENDERER_SOFTWARE_CHOSEN;\n}'),
]


@unittest.skipIf(CXX is None, 'no C++ compiler (tools/tests/cxx_compiler.py)')
class RendererChoiceBehaviour(unittest.TestCase):
    def test_header_decides_right(self):
        with tempfile.TemporaryDirectory() as d:
            code, out = run_harness(read(HEADER), d)
        self.assertIsNotNone(code, 'the harness does not build:\n' + out)
        self.assertEqual(code, 0, out)
        self.assertIn(' 0 failed', out)

    def test_planted_faults_are_noticed(self):
        text = read(HEADER)
        missed = []
        for what, old, new in FAULTS:
            self.assertEqual(text.count(old), 1, 'fault %r: %r is not in the header once' % (what, old))
            with tempfile.TemporaryDirectory() as d:
                code, out = run_harness(text.replace(old, new), d)
            if code == 0:
                missed.append(what)
        self.assertEqual(missed, [], 'planted faults the harness did not notice')


class RendererChoiceText(unittest.TestCase):
    def test_row_default_matches_header(self):
        header = read(HEADER)
        m = re.search(r'#define XBOX_RENDERER_DEFAULT "(\w+)"', header)
        self.assertIsNotNone(m)
        self.assertEqual(m.group(1), 'gpu')
        settings = read(os.path.join(HOST, 'xbox_settings.h'))
        row = re.search(r'\{\s*"renderer",[^}]*?RA_SETTING_CHOICE,\s*"(\w+)",\s*(?:/\*.*?\*/\s*)?((?:"[^"]*"\s*)+)', settings, re.S)
        self.assertIsNotNone(row, 'no renderer row in xbox_settings.h')
        self.assertEqual(row.group(1), m.group(1), "the hub's row and family.c must have the same default")
        choices = ''.join(re.findall(r'"([^"]*)"', row.group(2)))
        values = [c.split('=')[0] for c in choices.split('|')]
        self.assertEqual(sorted(values), ['gpu', 'software'], 'both renderers stay selectable')

    def test_family_uses_the_header(self):
        family = read(os.path.join(HOST, 'family.c'))
        self.assertIn('#include "xbox_renderer.h"', family)
        self.assertRegex(family, r'set_switch\("RECOMP_XBOX_GPU",\s*xbox_renderer_switch\(row_value\("renderer",\s*XBOX_RENDERER_DEFAULT\)\)')
        self.assertEqual(len(re.findall(r'xbox_renderer_pick\(getenv\("RECOMP_XBOX_GPU"\)', family)), 2,
                         'choose_renderer decides through xbox_renderer_pick (with and without Vulkan)')
        # the old rule (unset = software) must not come back beside it
        self.assertNotIn('!want || atoi(want) <= 0', family)

    def test_settings_version_moves_software(self):
        config = read(os.path.join(REPO, 'runtime', 'config.cpp'))
        self.assertRegex(read(os.path.join(REPO, 'runtime', 'config.h')), r'int settingsVersion = 5;')
        self.assertIn('MoveXboxRendererToDefault(c)', config)   # (BringUpToDate: loading, and re-reading before a save)
        self.assertIn('MoveXboxRendererToDefault(s.below)', config)


if __name__ == '__main__':
    unittest.main()
