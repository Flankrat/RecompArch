# SPDX-License-Identifier: GPL-3.0-or-later
"""The lifter program (tools/blood/, tools/build_lifter.py): it writes exactly what the Python lifters write, and whatever is wrong
with it, the Python ones take over (tools/blood_run.py).

  python -m unittest discover -s tools/tests -p test_blood_lifters.py -v

Needs the program: python tools/build_lifter.py makes it; on GitHub's machines the test does that itself.
"""
import contextlib
import glob
import io
import os
import random
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.dirname(HERE)
ROOT = os.path.dirname(TOOLS)
sys.path.insert(0, TOOLS)
os.environ.setdefault('RECOMP_GAME', 'brawl')
import analyze                                          # noqa: E402
import blood_find                                       # noqa: E402
import blood_run                                        # noqa: E402
import build_lifter                                     # noqa: E402
import build_rom_code                                   # noqa: E402
import fetch_toolchain                                  # noqa: E402
from dol import Section                                 # noqa: E402
from rso import Image                                   # noqa: E402

PROGRAM = build_lifter.default_out(fetch_toolchain.host_platform())
COMPARISONS = sorted(glob.glob(os.path.join(TOOLS, 'blood', 'test_same*.py')))


def small_program():
    """Two functions, one calls the other."""
    words = [0x9421FFE0, 0x48000011, 0x38210020, 0x4E800020, 0, 0x38600001, 0x4E800020]
    return Image(Section('text', 0, 0, 0x80003100, b''.join(w.to_bytes(4, 'big') for w in words)), [])


@unittest.skipUnless(os.path.isfile(PROGRAM) or os.environ.get('GITHUB_ACTIONS'), 'make the program first: python tools/build_lifter.py')
class LifterTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        build_lifter.build(fetch_toolchain.host_platform(), PROGRAM, fetch_toolchain.default_cache())

    def test_the_same_as_python(self):
        self.assertTrue(COMPARISONS)
        for script in COMPARISONS:
            with self.subTest(os.path.basename(script)):
                run = subprocess.run([sys.executable, script, ROOT, PROGRAM, '--rounds', '30', '--seed', '77'], capture_output=True, text=True)
                self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    def test_finding_functions_with_and_without_progress_lines(self):
        want_lines, lines = [], []
        want = [f.to_json() for f in analyze.find_functions(small_program(), (), want_lines.append)[1]]
        with mock.patch.dict(os.environ, RECOMP_BLOOD='check', RECOMP_BLOOD_EXE=PROGRAM), mock.patch.object(blood_find, 'SMALLEST', 0):
            for log in (None, lines.append):
                with mock.patch.object(blood_find, 'find', wraps=blood_find.find) as find:
                    self.assertEqual([f.to_json() for f in analyze.functions_of(small_program(), (), log)], want)
                    find.assert_called_once()
        self.assertEqual(lines, want_lines)

    def test_a_program_made_for_other_python_files_is_not_used(self):
        with tempfile.TemporaryDirectory() as folder:
            kit = os.path.join(folder, 'tools')
            os.makedirs(os.path.join(kit, 'mips'))
            for name in ('blood_run.py', 'mips/semantics.py'):
                shutil.copyfile(os.path.join(TOOLS, *name.split('/')), os.path.join(kit, *name.split('/')))
            path = os.path.join(kit, 'mips', 'semantics.py')

            def used(**environment):
                return subprocess.run([sys.executable, os.path.join(kit, 'blood_run.py')], capture_output=True, text=True,
                                      env={**os.environ, 'RECOMP_BLOOD': '1', 'RECOMP_BLOOD_EXE': PROGRAM, **environment})
            self.assertIn(f'program: {PROGRAM}', used().stdout)
            with open(path, 'rb') as f:
                text = f.read()
            with open(path, 'wb') as f:
                f.write(text.replace(b'\n', b'\r\n'))
            self.assertIn(f'program: {PROGRAM}', used().stdout)
            with open(path, 'ab') as f:
                f.write(b'# changed\n')
            self.assertIn('program: None', used().stdout)
            self.assertIn('tools/mips/semantics.py changed since it was made', used().stderr)
            self.assertNotEqual(used(RECOMP_BLOOD='check').returncode, 0)

    def test_the_program_knows_every_file_its_result_depends_on(self):
        names = {word.partition(':')[2] for word in build_lifter.made_for().split()}
        self.assertLessEqual({'recomp.py', 'arm/isa.py', 'ps3/ppu_isa.py', '../runtime/ps3/ppu/ppu_isa.inc', 'blood_run.py'}, names)
        self.assertTrue(all(len(build_lifter.glob.glob(os.path.join(TOOLS, *p.split('/')))) for p in build_lifter.REFERENCES))

    def test_a_result_that_was_cut_off_is_noticed(self):
        with mock.patch.dict(os.environ, RECOMP_BLOOD='1', RECOMP_BLOOD_EXE=PROGRAM):
            dol, funcs = small_program(), [{'start': 0x80003100, 'end': 0x80003110}]
            made = {}
            real = open

            def opened(path, *mode):
                f = real(path, *mode)
                if os.path.basename(str(path)) == 'result.bin':
                    data = f.read()
                    made['size'] = len(data)
                    return io.BytesIO(data[:len(data) - made['cut']])
                return f
            job = blood_run.Job()
            job.u32(0x31534C52, 1, dol.sections[0].addr)
            job.blob(dol.sections[0].data)
            job.list([funcs[0]['start']])
            job.list([funcs[0]['end']])
            with mock.patch.object(blood_run, 'open', opened, create=True), contextlib.redirect_stderr(io.StringIO()) as said:
                made['cut'] = 0
                self.assertIsNotNone(blood_run.start('hwscan', job.data()))
                for made['cut'] in (1, 4, 12, 13, made['size']):
                    self.assertIsNone(blood_run.start('hwscan', job.data()), made['cut'])
            self.assertIn('a result that was cut off', said.getvalue())

    def test_no_room_for_the_job(self):
        with mock.patch.dict(os.environ, RECOMP_BLOOD='1', RECOMP_BLOOD_EXE=PROGRAM), contextlib.redirect_stderr(io.StringIO()):
            with mock.patch.object(tempfile, 'TemporaryDirectory', side_effect=OSError(28, 'No space left on device')):
                self.assertIsNone(blood_run.start('hwscan', b''))

    def test_damaged_jobs_are_refused(self):
        rng = random.Random(1)
        with tempfile.TemporaryDirectory() as folder:
            job, result = os.path.join(folder, 'job'), os.path.join(folder, 'result')
            for command in ('lift', 'hwscan', 'find'):
                for data in (b'', b'RLJ1', rng.randbytes(64), b'RLJ1' + b'\xff' * 64, b'RLF1' + b'\xff' * 64, b'RLS1' + b'\xff' * 64):
                    with open(job, 'wb') as f:
                        f.write(data)
                    run = subprocess.run([PROGRAM, command, job, result], capture_output=True, timeout=60)
                    self.assertNotEqual(run.returncode, 0, (command, data))
                    self.assertFalse(os.path.exists(result))


class FallbackTest(unittest.TestCase):
    """Without the program, or with a broken one, the Python lifters do the work."""

    def functions(self, **environment):
        out = io.StringIO()
        with mock.patch.dict(os.environ, environment), mock.patch.object(blood_find, 'SMALLEST', 0), contextlib.redirect_stderr(out):
            return [f.to_json() for f in analyze.functions_of(small_program())], out.getvalue()

    def setUp(self):
        self.want = [f.to_json() for f in analyze.find_functions(small_program())[1]]
        self.assertEqual(len(self.want), 2)

    def test_switched_off_or_missing(self):
        self.assertEqual(self.functions(RECOMP_BLOOD='0'), (self.want, ''))
        self.assertEqual(self.functions(RECOMP_BLOOD_EXE=os.path.join(HERE, 'no such program')), (self.want, ''))

    def test_a_program_that_fails(self):
        with tempfile.TemporaryDirectory() as folder:
            bad = os.path.join(folder, 'bad.exe')
            with open(bad, 'wb') as f:
                f.write(b'this is no program')
            os.chmod(bad, os.stat(bad).st_mode | stat.S_IXUSR)
            got, said = self.functions(RECOMP_BLOOD='1', RECOMP_BLOOD_EXE=bad)
        self.assertEqual(got, self.want)
        self.assertIn('the Python one does the work', said)

    def test_a_result_that_is_none(self):
        for result in (b'', b'RLG1', b'something else', b'RLG1' + bytes(20), b'RLG1' + b'\x07\0\0\0' * 40, None):
            with mock.patch.object(blood_run, 'program', return_value='made up'), mock.patch.object(blood_run, 'start', return_value=result):
                self.assertEqual(self.functions(RECOMP_BLOOD='1')[0], self.want, result)

    def test_check_mode_notices_a_difference(self):
        wrong = [analyze.AnalysedFunction(0x80003100, 0x80003110, {})]
        with mock.patch.object(blood_run, 'program', return_value='made up'), mock.patch.object(blood_find, 'find', return_value=wrong):
            with self.assertRaises(SystemExit):
                self.functions(RECOMP_BLOOD='check')

    def test_every_consoles_list_of_files_names_the_bridges_it_needs(self):
        # (a player's kit holds what the lists name: a bridge left out stops the build there)
        for core, entry in build_rom_code.CORES.items():
            files = set(entry['files'])
            for name in sorted(files):
                if name.endswith('.py'):
                    with open(os.path.join(ROOT, *name.split('/')), encoding='utf-8') as f:
                        needs = re.findall(r'^ *import (blood_\w+)', f.read(), re.M)
                    with self.subTest(core=core, file=name):
                        self.assertLessEqual({f'tools/{n}.py' for n in needs}, files)


if __name__ == '__main__':
    unittest.main()
