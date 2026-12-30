# SPDX-License-Identifier: GPL-3.0-or-later
"""What the checker runs (.github/ci/sweep.py) say in public: a test that fails beside a report of the serious kind, or that a signal
ended, is only counted. Its name and its log are in no output: the log, the result file, the table, the job's page.

  python -m unittest discover -s tools/tests -p test_sweep.py      (from the repo root)

All reports, tests and names here are made up; nothing is compiled.
"""
import contextlib
import io
import json
import os
import re
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
with mock.patch.object(sys, 'path', [str(ROOT / '.github' / 'ci'), *sys.path]):
    import sweep

FRAMES = '    #0 0x55d0 in Copy(char*) /src/runtime/%s.cpp:12:5\n    #1 0x55d1 in main /src/tools/%s/main.cpp:7:1\n'


def address(kind, access='', name='madeup'):
    return f'=================================================================\n==7==ERROR: AddressSanitizer: {kind}\n{access}' + FRAMES % (name, name)


WILD_WRITE = 'AddressSanitizer:DEADLYSIGNAL\n' + address('SEGV on unknown address 0x4141 (pc 0x55d0 bp 0x1 sp 0x2 T0)', '==7==The signal is caused by a WRITE memory access.\n')
WILD_READ = 'AddressSanitizer:DEADLYSIGNAL\n' + address('SEGV on unknown address 0x4141 (pc 0x55d0 bp 0x1 sp 0x2 T0)', '==7==The signal is caused by a READ memory access.\n')
BAD_JUMP = 'AddressSanitizer:DEADLYSIGNAL\n==7==ERROR: AddressSanitizer: SEGV on unknown address 0x4141 (pc 0x4141 bp 0x1 sp 0x2 T0)\n==7==Hint: PC is at a non-executable region.\n    #0 0x4141  (<unknown module>)\n'
OVERFLOW = address('heap-buffer-overflow on address 0x60 at pc 0x1 bp 0x2 sp 0x3', 'WRITE of size 4 at 0x60 thread T0\n')
OPEN_UB = '/src/runtime/%s.cpp:9:3: runtime error: signed integer overflow: 1 + 2 cannot be represented in type \'int\'\n'


def script(text='', code=0, report=''):
    """a test: writes `report` where the checker would, says `text`, ends with `code`"""
    where = '"$(p=${TSAN_OPTIONS#log_path=}; echo "${p%%:*}").7"'
    return (f"cat > {where} <<'END'\n{report}END\n" if report else '') + f"cat <<'END'\n{text}\nEND\nexit {code}\n"


class Public(unittest.TestCase):
    def sweep(self, check, tests, breaks=None):
        """runs these tests {name: script} as one part and makes the table: (all that is public, the part's result, its private folder)"""
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        base = Path(folder.name)
        (base / 'llvm').mkdir()
        (base / 'plan').mkdir()
        part = f'{check}-python'
        job = {'env': {}, 'matrix': {}, 'steps': [{'name': n, 'run': 'true'} for n in ('Configure', 'Build')]}
        (base / 'plan' / 'plan.json').write_text(json.dumps({
            'what': 'made up', 'jobs': {'linux': job}, 'left_out': [],
            'parts': [{'id': part, 'check': check, 'system': 'linux', 'kind': 'py', 'py': list(tests)}]}), 'utf-8')
        said, page = io.StringIO(), base / 'page.md'
        said.reconfigure = lambda **k: None
        with contextlib.ExitStack() as stack:
            stack.enter_context(contextlib.redirect_stdout(said))
            stack.enter_context(mock.patch.dict(os.environ, {'LLVM_BIN': str(base / 'llvm'), 'RUNNER_TEMP': str(base / 'tmp'), 'GITHUB_STEP_SUMMARY': str(page)}))
            stack.enter_context(mock.patch.object(sweep.parts.Part, 'python_script', lambda _, name: tests[name]))
            if breaks:
                stack.enter_context(mock.patch.object(sweep.Sweep, 'explained', side_effect=breaks))
            codes = []
            for args in (['run', str(base / 'plan'), part], ['table', str(base / 'plan'), str(base / 'plan')]):
                with mock.patch.object(sys, 'argv', ['sweep.py', *args]):
                    codes.append(sweep.main())
        self.assertEqual(codes, [1, 1])   # (each of these runs has a fault in it)
        result = (base / 'plan' / f'result-{part}.json').read_text('utf-8')
        public = '\n'.join([said.getvalue(), result, page.read_text('utf-8')])
        return public, json.loads(result), base / 'plan' / f'reports-{part}'

    def held(self, check, bad):
        """`bad` fails beside a test that passes and one that fails for an ordinary reason: only counted, and the others as ever"""
        public, result, private = self.sweep(check, {'test_suspect': bad, 'test_fine': script('fine'), 'test_plain': script('FAILED: PLAIN 1 is not 2', 1)})
        self.assertNotRegex(public, r'(?i)suspect|secret')
        # (nor may the one that is missing be found by what the others say)
        self.assertNotIn('test_fine', public)
        self.assertEqual(result['passed'], 1)
        self.assertIn('PLAIN 1 is not 2', public)
        self.assertIn(f'**{check}-python: one test failed, held back**', public)
        self.assertIn('3 run, 2 failed', public)
        self.assertEqual(json.loads((private / 'private.json').read_text('utf-8'))['held_tests'], ['test_suspect'])
        return result

    @unittest.skipIf(os.name == 'nt', 'the checker runs are for Linux')
    def test_a_failed_test_with_a_serious_report(self):
        for kind, report, code in (('write', WILD_WRITE, 1), ('read', WILD_READ, 1), ('jump', BAD_JUMP, 1), ('overflow', OVERFLOW, 1),
                                   ('only the first line', 'AddressSanitizer:DEADLYSIGNAL\n', 1), ('time', OVERFLOW, 'time')):
            with self.subTest(kind):
                bad = script('FAILED: SECRET is 5', 1, report.replace('madeup', 'secret'))
                if code == 'time':
                    bad = bad.replace('exit 1', 'sleep 60')
                with mock.patch.object(sweep, 'SECONDS', 2), mock.patch.object(sweep.Sweep.execute, '__defaults__', (None, 2)):
                    self.assertGreaterEqual(self.held('address', bad)['held'], 1)

    @unittest.skipIf(os.name == 'nt', 'the checker runs are for Linux')
    def test_a_crash_without_a_report(self):
        # (the thread checker writes none: handle_segv=0)
        for kind, bad in (('signal', 'echo SECRET; kill -SEGV $$'), ('child', script('SECRET\nsh: line 1: 12 Segmentation fault (core dumped)', 1)),
                          ('python', script('SECRET\nAssertionError: -11 != 0', 1)), ('tuple', script("SECRET\nAssertionError: Tuples differ: (-11, '') != (0, '')", 1)),
                          ('our own crash report', script('SECRET\n=== crash: SIGSEGV (invalid memory access) ===', 2))):
            with self.subTest(kind):
                self.assertEqual(self.held('thread', bad)['held'], 1)

    @unittest.skipIf(os.name == 'nt', 'the checker runs are for Linux')
    def test_other_reports_of_a_held_back_test(self):
        # an open fault right before the serious one would show the way to it
        result = self.held('address', script('SECRET', 1, OPEN_UB % 'secret' + OVERFLOW.replace('madeup', 'secret')))
        self.assertEqual((result['faults'], result['held']), ([], 2))

    @unittest.skipIf(os.name == 'nt', 'the checker runs are for Linux')
    def test_without_a_serious_report_all_is_named(self):
        public, result, _ = self.sweep('address', {'test_fine': script('fine', 0, OPEN_UB % 'x'), 'test_plain': script('FAILED: PLAIN 1 is not 2', 1)})
        self.assertRegex(public, r'ok .*test_fine')
        self.assertIn('| address | runtime error: signed integer overflow', public)
        self.assertIn('**address-python: test_plain** failed (1): `FAILED: PLAIN 1 is not 2`', public)
        self.assertEqual(result['held'], 0)

    @unittest.skipIf(os.name == 'nt', 'the checker runs are for Linux')
    def test_a_passed_test_with_a_serious_report(self):
        public, result, _ = self.sweep('address', {'test_fine': script('fine', 0, OVERFLOW)})
        self.assertNotIn('madeup', public)
        self.assertNotIn('held back**', public)
        self.assertEqual(result['held'], 1)

    @unittest.skipIf(os.name == 'nt', 'the checker runs are for Linux')
    def test_a_read_and_a_write_at_one_place(self):
        read = OVERFLOW.replace('WRITE of', 'READ of')
        for reports in (read + OVERFLOW, OVERFLOW + read):
            result = self.sweep('address', {'test_fine': script('fine', 0, reports)})[1]
            self.assertEqual((len(result['faults']), result['faults'][0]['count'], result['held']), (1, 1, 1))

    @unittest.skipIf(os.name == 'nt', 'the checker runs are for Linux')
    def test_when_the_script_itself_breaks_off(self):
        public, result, private = self.sweep('address', {'test_suspect': script('SECRET', 1, OVERFLOW.replace('madeup', 'secret'))}, OSError('cannot open suspect'))
        self.assertNotRegex(public, r'(?i)suspect|secret')
        self.assertRegex(public, r'sweep\.py itself broke off: OSError at sweep\.py:\d+')
        self.assertEqual((result['ok'], result['held']), (False, 1))
        self.assertIn('cannot open suspect', (private / 'broke_off.txt').read_text('utf-8'))

    @unittest.skipIf(not sys.platform.startswith('linux'), 'looks into /proc')
    def test_what_a_test_left_running_is_ended(self):
        # (GitHub names such programs in the public log when the job ends)
        with tempfile.TemporaryDirectory() as folder:
            pid = Path(folder) / 'pid'
            self.sweep('thread', {'test_suspect': f'setsid sleep 300 > /dev/null 2>&1 & echo $! > {pid}; exit 1'})
            stat = Path('/proc') / pid.read_text().strip() / 'stat'
            self.assertTrue(not stat.exists() or ') Z ' in stat.read_text())


class Lists(unittest.TestCase):
    def test_the_saturn_save_that_never_came(self):
        # tools/saturn_test/machine_test.cpp: the save must come by 1500 pictures; up to 1100 the slower console was not that far
        what = next(w for _, t, w, _ in sweep.EXPLAINED if t == 'recomparch_saturn_machine_test')
        for pictures in range(0, 1600):
            said = f'memory written without end: on the disk after 20 seconds ({pictures} pictures)'
            self.assertEqual(bool(re.fullmatch(what, said)), pictures <= 1100, said)

    def race(self, file, test, variable):
        stack = '    #0 {} /src/{}:9:1 (x+0x1)\n    #1 main /src/tools/{}/main.cpp:7:1 (x+0x2)\n\n'
        return ('WARNING: ThreadSanitizer: data race (pid=7)\n  Read of size 8 at 0x1 by thread T1:\n' + stack.format('Save()', file, test) +
                '  Previous write of size 8 at 0x1 by main thread:\n' + stack.format('main', f'tools/{test}/main.cpp', test) +
                f"  Location is global '{variable}' of size 8 at 0x1 (x+0x3)\n\nSUMMARY: ThreadSanitizer: data race\n")

    def test_only_the_tests_own_switches_are_excused(self):
        file, guard = 'runtime/platform/save_file.h', 'runtime/save_guard.cpp'
        for where, test, variable, known in ((file, 'saturn_test', 'g_saveFileFailClose', True), (guard, 'save_guard_test', 'g_saveGuardFailCopy', True),
                                             (file, 'saturn_test', 's_other', False), (guard, 'save_guard_test', 's_other', False),
                                             (file, 'nes_test', 'g_saveFileFailClose', False), (file, 'saturn_test', 'g_saveFileFailCloseToo', False)):
            report = sweep.sort_report('thread', self.race(where, test, variable), '/src')
            self.assertEqual((bool(report['known']), report['held']), (known, False), (where, test, variable))


if __name__ == '__main__':
    unittest.main()
