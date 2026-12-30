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
  and both families (family.c on Windows, family_posix.c on Linux) make their decision through the
  header (not a copy of the old "unset = software" rule) and log the start fallback as a WARN, never
  as "software (chosen)" (with planted faults too).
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


# a log call in either family, at a level: family.c's s_host->log(...) or family_posix.c's say(...)
LOG = r'(?:s_host->log\(s_host, RA_LOG_{0}, "xbox", |say\(RA_LOG_{0}, )'
FAMILIES = ('family.c', 'family_posix.c')


def as_posix(text):
    """family.c's log calls as family_posix.c writes them (for the planted faults)"""
    return text.replace('s_host->log(s_host, RA_LOG_WARN, "xbox", ', 'say(RA_LOG_WARN, ').replace(
        's_host->log(s_host, RA_LOG_INFO, "xbox", ', 'say(RA_LOG_INFO, ')


def card_start_faults(family):
    """What is wrong with how a family (Windows' or Linux') tries the graphics card, a list of problems: with the Vulkan renderer it hands start_gpu to the
    decision, without it nothing; and start_gpu starts the card, says so when it can't, and has the pictures written back into the game's
    memory, where the window and the hub take them from."""
    problems = []
    choose = re.search(r'static void choose_renderer\(void\)\n\{\n(.*?)\n\}\n', family, re.S)
    if not choose or not re.search(r'#ifdef RECOMP_XBOX_VULKAN\s*const int got = xbox_renderer_pick\(getenv\("RECOMP_XBOX_GPU"\), start_gpu, NULL\);\s*'
                                   r'#else\s*const int got = xbox_renderer_pick\(getenv\("RECOMP_XBOX_GPU"\), NULL, NULL\);\s*#endif', choose.group(1)):
        problems.append('the graphics card is never tried')
    start = re.search(r'static int start_gpu\(void \*unused\)\n\{\n(.*?)\n\}\n', family, re.S)
    if not start or not re.fullmatch(r'\s*\(void\)unused;\s*if \(!nv2a_vk_start\([^;]*\)\) return 0;\s*nv2a_vk_write_back\(1\);\s*return 1;', start.group(1)):
        problems.append('start_gpu does not start the card, answer for it and turn on the way back into memory')
    return problems


CARD_START_FAULTS = [
    ('the card is never tried', 'xbox_renderer_pick(getenv("RECOMP_XBOX_GPU"), start_gpu, NULL)', 'xbox_renderer_pick(getenv("RECOMP_XBOX_GPU"), NULL, NULL)'),
    ('its pictures never reach the memory', '    nv2a_vk_write_back(1);\n', ''),
    ('a card that did not start counts as started', 'if (!nv2a_vk_start((uint8_t *)xbox_GetMemoryOffset())) return 0;', 'nv2a_vk_start((uint8_t *)xbox_GetMemoryOffset());'),
    ('a card that started counts as not started', '    nv2a_vk_write_back(1);\n    return 1;', '    nv2a_vk_write_back(1);\n    return 0;'),
]


def fallback_log_faults(family):
    """What is wrong with how a family's choose_renderer logs its decision (family.c logs with
    s_host->log(s_host, LEVEL, "xbox", ...), family_posix.c with say(LEVEL, ...)): a list of problems, empty when
    software chosen is an INFO "software (chosen)" only for XBOX_RENDERER_SOFTWARE_CHOSEN, the card an INFO
    only for XBOX_RENDERER_GPU, and everything else (the start fallback) a WARN saying the graphics card
    can't be used here, in both builds (with and without the Vulkan renderer)."""
    m = re.search(r'static void choose_renderer\(void\)\n\{\n(.*?)\n\}\n', family, re.S)
    if not m:
        return ['no choose_renderer in the family']
    body = m.group(1)
    problems = []
    # the two decisions that return early, each logged under its own value only
    chosen = (r'if \(got == XBOX_RENDERER_SOFTWARE_CHOSEN\) \{\s*'
              + LOG.format('INFO') + r'"renderer: software \(chosen\)"\);\s*return;\s*\}')
    if not re.search(chosen, body) or body.count('(chosen)') != 1:
        problems.append('"software (chosen)" is not logged for XBOX_RENDERER_SOFTWARE_CHOSEN alone')
    card = (r'if \(got == XBOX_RENDERER_GPU\) \{\s*'
            + LOG.format('INFO') + r'"renderer: graphics card \(Vulkan\)"\);\s*return;\s*\}')
    if not re.search(card, body):
        problems.append('the graphics card is not logged for XBOX_RENDERER_GPU alone')
    # what is left after the last early return: the fallback
    tail = body[body.rfind('return;') + len('return;'):]
    if tail.count("renderer: software, the graphics card can't be used here: ") != 2:
        problems.append('the fallback line is not there for both builds')
    if not re.search(LOG.format('WARN') + r'line\);\s*$', tail):
        problems.append('the fallback is not logged as a WARN at the end')
    if 'RA_LOG_INFO' in tail or '(chosen)' in tail:
        problems.append('the fallback is logged as a choice')
    return problems


# Faults in family.c's logging of the decision, each a (what, old, new) replacement
FALLBACK_LOG_FAULTS = [
    ('the fallback WARN line removed', '    s_host->log(s_host, RA_LOG_WARN, "xbox", line);\n', ''),
    ('the fallback logged as "software (chosen)"', 'if (got == XBOX_RENDERER_SOFTWARE_CHOSEN) {', 'if (got != XBOX_RENDERER_GPU) {'),
    ('the fallback logged as INFO', 's_host->log(s_host, RA_LOG_WARN, "xbox", line);', 's_host->log(s_host, RA_LOG_INFO, "xbox", line);'),
    ('the fallback says "chosen"', '"renderer: software, the graphics card can\'t be used here: %s"', '"renderer: software (chosen)%s"'),
    ('the card logged for every decision but software chosen', 'if (got == XBOX_RENDERER_GPU) {', 'if (got != XBOX_RENDERER_SOFTWARE_CHOSEN) {'),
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
        for name in FAMILIES:
            with self.subTest(family=name):
                self.family_uses_the_header(read(os.path.join(HOST, name)))

    def family_uses_the_header(self, family):
        self.assertIn('#include "xbox_renderer.h"', family)
        self.assertRegex(family, r'set_switch\("RECOMP_XBOX_GPU",\s*xbox_renderer_switch\(row_value\("renderer",\s*XBOX_RENDERER_DEFAULT\)\)')
        self.assertEqual(len(re.findall(r'xbox_renderer_pick\(getenv\("RECOMP_XBOX_GPU"\)', family)), 2,
                         'choose_renderer decides through xbox_renderer_pick (with and without Vulkan)')
        # family_start asks for the decision before the boot (with the picture hook set first)
        self.assertRegex(family, r'xbox_FramebufferSetPresentHook\(present_hook, 1\);\n    choose_renderer\(\);\n')
        # the old rule (unset = software) must not come back beside it
        self.assertNotIn('!want || atoi(want) <= 0', family)
        # the start fallback is logged as a warning, not as a choice
        self.assertEqual(fallback_log_faults(family), [])
        self.assertEqual(card_start_faults(family), [])

    def test_both_renderers_get_the_console_fixes(self):
        # (toolkit patches 0021 to 0029 act only with this switch: set before any renderer is chosen, so also when the
        # player picks software, when the card can't be used and in a build without the graphics-card renderer)
        for name in FAMILIES:
            with self.subTest(name):
                self.assertRegex(read(os.path.join(HOST, name)),
                                 r'static void choose_renderer\(void\)\n\{\n    char line\[256\];\n    nv2a_console_fixes = 1;')

    def test_fallback_log_faults_are_noticed(self):
        missed = []
        for name in FAMILIES:
            family = read(os.path.join(HOST, name))
            for what, old, new in FALLBACK_LOG_FAULTS:
                if name != 'family.c':
                    old, new = as_posix(old), as_posix(new)
                self.assertEqual(family.count(old), 1, 'fault %r: %r is not in %s once' % (what, old, name))
                if not fallback_log_faults(family.replace(old, new)):
                    missed.append('%s: %s' % (name, what))
        self.assertEqual(missed, [], 'planted faults the fallback log check did not notice')

    def test_card_start_faults_are_noticed(self):
        missed = []
        for name in FAMILIES:
            family = read(os.path.join(HOST, name))
            for what, old, new in CARD_START_FAULTS:
                self.assertEqual(family.count(old), 1, 'fault %r: %r is not in %s once' % (what, old, name))
                if not card_start_faults(family.replace(old, new)):
                    missed.append('%s: %s' % (name, what))
        self.assertEqual(missed, [], 'planted faults the check of the card did not notice')

    def test_settings_version_moves_software(self):
        config = read(os.path.join(REPO, 'runtime', 'config.cpp'))
        self.assertRegex(read(os.path.join(REPO, 'runtime', 'config.h')), r'int settingsVersion = 6;')
        self.assertIn('MoveXboxRendererToDefault(c)', config)   # (BringUpToDate: loading, and re-reading before a save)
        self.assertIn('MoveXboxRendererToDefault(s.below)', config)


if __name__ == '__main__':
    unittest.main()
