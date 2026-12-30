# SPDX-License-Identifier: GPL-3.0-or-later
"""The game library's variant (fma3 / plain / arm64): its part of the stamp (tools/code_stamp.py),
how tools/build_game_dll.py picks it (the processor's answer mocked), what --plan reports, the
former --fma3 refused, and tools/build_game_code.py passing --force-plain on and telling a
library of the other variant from one a build would make.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import argparse
import contextlib
import io
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, TOOLS)
import build_game_code  # noqa: E402
import build_game_dll as b  # noqa: E402
import code_stamp as cs  # noqa: E402

BASE = 'gen:1111222233334444 lib:5555666677778888'


def no_env(*names):
    """The environment without these variables (the switches the tests set themselves)."""
    return mock.patch.dict(os.environ, {k: v for k, v in os.environ.items() if k not in names}, clear=True)


SWITCHES = (b.FORCE_PLAIN_ENV, b.NO_FMA3_ENV, b.OLD_FMA3_ENV)


class StampPartTest(unittest.TestCase):
    def test_variant_part_round_trip(self):
        for v in ('fma3', 'plain', 'arm64'):
            stamp = cs.with_variant(BASE, v)
            self.assertRegex(stamp, '^' + BASE + f' cpu:{v}' + r'\.[0-9a-f]{8}$')
            self.assertEqual(cs.variant_of(stamp), v)
            self.assertTrue(cs.same_variant(stamp, stamp))

    def test_part_hashes_the_options(self):
        # "<variant>.<first 8 hex digits of sha1 over its options, one per line>"
        import hashlib
        for v in ('fma3', 'plain', 'arm64'):
            want = hashlib.sha1('\n'.join(cs.VARIANTS[v]).encode()).hexdigest()[:8]
            self.assertEqual(cs.variant_part(v), f'{v}.{want}')
        # other options for the same variant: another stamp
        before = cs.with_variant(BASE, 'fma3')
        with mock.patch.dict(cs.VARIANTS, {'fma3': ['-mfma', '-mavx2', '-ffp-contract=off', '-DPPC_GAME_DLL_FMA3']}):
            after = cs.with_variant(BASE, 'fma3')
        self.assertNotEqual(before, after)
        self.assertEqual(cs.variant_of(after), 'fma3')
        self.assertFalse(cs.same_variant(before, after))

    def test_unstamped_counts_as_plain(self):
        self.assertEqual(cs.variant_of(BASE), 'plain')
        self.assertEqual(cs.variant_of(''), 'plain')
        self.assertTrue(cs.same_variant(BASE, cs.with_variant(BASE, 'plain')))
        self.assertFalse(cs.same_variant(BASE, cs.with_variant(BASE, 'fma3')))

    def test_unknown_variant_refused(self):
        with self.assertRaises(ValueError):
            cs.with_variant(BASE, 'avx512')

    def test_variants_differ_only_in_their_part(self):
        a, p = cs.with_variant(BASE, 'fma3'), cs.with_variant(BASE, 'plain')
        self.assertNotEqual(a, p)
        self.assertEqual(a.rsplit(' ', 1)[0], p.rsplit(' ', 1)[0])

    def test_program_outdated_rule_ignores_the_variant(self):
        # runtime/cpu/game_dll.cpp GameDll_StampOutdated: every part the program expects must be
        # in the library's stamp. Its table has no variant, so neither variant is outdated
        # (a built-in game: the whole stamp; an experimental one: "gen:<tools>." and " lib:<..>")
        for v in ('fma3', 'plain'):
            lib = cs.with_variant(BASE, v)
            self.assertIn(BASE, lib)
            exp = cs.with_variant('gen:aaaa.bbbb lib:5555666677778888', v)
            for part in ('gen:aaaa.', ' lib:5555666677778888'):
                self.assertIn(part, exp)

    def test_program_table_has_no_variant(self):
        root = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, root)
        for rel, text in (('tools/recomp.py', 'x\n'), ('runtime/cpu/ppc_context.h', '\n'),
                          ('runtime/cpu/interp/FloatRules.h', '\n'), ('runtime/cpu/game_dll_support.cpp', '\n'),
                          ('runtime/cpu/game_dll_stack_probe.h', '\n'), ('recipes/gc/melee/recipe.json', '{}\n')):
            p = os.path.join(root, *rel.split('/'))
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p, 'w') as f:
                f.write(text)
        self.assertNotIn('cpu:', cs.cpp_table(root))

    def test_fma3_options(self):
        # the shared interface with ppc_context.h: the define and -mfma; other multiply-adds
        # stay unfused. The other variants add nothing (a plain library keeps its objects)
        self.assertEqual(sorted(cs.VARIANTS['fma3']), sorted(['-mfma', '-ffp-contract=off', '-DPPC_GAME_DLL_FMA3']))
        self.assertEqual(cs.VARIANTS['plain'], [])
        self.assertEqual(cs.VARIANTS['arm64'], [])

    def test_stamp_file_holds_the_variant(self):
        d = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, d)
        gen, objs, runtime = os.path.join(d, 'gen'), os.path.join(d, 'objs'), os.path.join(d, 'runtime')
        for f in cs.LIB_FILES:
            p = os.path.join(d, *f.split('/'))
            os.makedirs(os.path.dirname(p), exist_ok=True)
            open(p, 'w').close()
        os.makedirs(gen)
        os.makedirs(objs)
        b.write_stamp(gen, runtime, objs, 'fma3')
        self.assertEqual(cs.variant_of(b.built_stamp(objs)), 'fma3')
        b.write_stamp(gen, runtime, objs, 'plain')   # (switching variants rewrites it)
        self.assertEqual(cs.variant_of(b.built_stamp(objs)), 'plain')


class ChooseVariantTest(unittest.TestCase):
    """build_game_dll.choose_variant with the processor's answer mocked."""

    def choose(self, target, own='windows', answer=(True, None), forced=None, env=None):
        asked = []

        def ask():
            asked.append(1)
            return answer
        with no_env(*SWITCHES), mock.patch.dict(os.environ, env or {}), \
                mock.patch.object(b, 'own_target', return_value=own):
            variant, why = b.choose_variant(target, forced, ask)
        return variant, why, bool(asked)

    def test_cpu_with_fma3(self):
        self.assertEqual(self.choose('windows')[:2], ('fma3', 'this processor has FMA3'))
        self.assertEqual(self.choose('linux', own='linux')[0], 'fma3')

    def test_cpu_without_fma3(self):
        self.assertEqual(self.choose('windows', answer=(False, None))[:2], ('plain', 'this processor lacks FMA3'))

    def test_probe_failed(self):
        v, why, _ = self.choose('windows', answer=(None, 'clang crashed'))
        self.assertEqual(v, 'plain')
        self.assertIn('probe failed', why)
        self.assertIn('clang crashed', why)

    def test_forced_plain_wins(self):
        v, why, asked = self.choose('windows', forced='--force-plain')
        self.assertEqual(v, 'plain')
        self.assertIn('forced plain', why)
        self.assertFalse(asked)

    def test_other_target_is_plain(self):
        # a Linux library built on Windows, or anything built on a PC that isn't x86-64
        v, why, asked = self.choose('linux', own='windows')
        self.assertEqual(v, 'plain')
        self.assertIn('not for this PC', why)
        self.assertFalse(asked)
        self.assertEqual(self.choose('windows', own=None)[0], 'plain')

    def test_arm64(self):
        for target in ('android', 'macos'):
            v, _, asked = self.choose(target, forced='--force-plain')
            self.assertEqual(v, 'arm64')
            self.assertFalse(asked)

    def test_test_override_says_no(self):
        v, why, asked = self.choose('windows', env={b.NO_FMA3_ENV: '1'})
        self.assertEqual(v, 'plain')
        self.assertIn(b.NO_FMA3_ENV, why)
        self.assertFalse(asked)
        self.assertEqual(self.choose('windows', env={b.NO_FMA3_ENV: '0'})[0], 'fma3')   # (off)

    def test_own_target(self):
        with mock.patch('platform.machine', return_value='ARM64'):
            self.assertIsNone(b.own_target())
        with mock.patch('platform.machine', return_value='AMD64' if os.name == 'nt' else 'x86_64'):
            # (macOS: Apple silicon only, whose library has no variant to choose)
            self.assertEqual(b.own_target(), {'win32': 'windows', 'darwin': None}.get(sys.platform, 'linux'))


class MainTest(unittest.TestCase):
    """build_game_dll.py's own options, run in this process with the compiler and the probe
    mocked: --plan's stamp names the variant a build would make, the log line says why."""

    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)
        self.gen = os.path.join(self.dir, 'generated', 'melee')
        os.makedirs(self.gen)
        with open(os.path.join(self.gen, 'sources.txt'), 'w') as f:
            f.write('ppc_recomp.0.cpp\n')
        open(os.path.join(self.gen, 'ppc_recomp.0.cpp'), 'w').close()
        self.out = os.path.join(self.dir, 'melee.dll')
        self.plan = os.path.join(self.dir, 'plan.json')

    def main(self, *extra, has=True, env=None):
        argv = ['build_game_dll.py', '--game', 'melee', '--out', self.out, '--generated', self.gen,
                '--target', 'windows', '--plan', self.plan, *extra]
        probe = mock.Mock(return_value=(has, None))
        log = io.StringIO()
        with no_env(*SWITCHES), mock.patch.dict(os.environ, env or {}), mock.patch.object(sys, 'argv', argv), \
                mock.patch.object(b, 'find_llvm', return_value=self.dir), \
                mock.patch.object(b, 'own_target', return_value='windows'), \
                mock.patch.object(b, 'probe_cpu', probe), contextlib.redirect_stdout(log):
            b.main()
        with open(self.plan) as f:
            return json.load(f), log.getvalue(), probe.called

    def test_plan_reports_fma3(self):
        plan, log, asked = self.main()
        self.assertTrue(asked)
        self.assertEqual(cs.variant_of(plan['stamp']), 'fma3')
        self.assertIn('code variant: fma3 (this processor has FMA3)', log)

    def test_plan_reports_plain(self):
        plan, log, _ = self.main(has=False)
        self.assertEqual(cs.variant_of(plan['stamp']), 'plain')
        self.assertIn('code variant: plain (this processor lacks FMA3)', log)

    def test_force_plain_option_and_variable(self):
        plan, log, asked = self.main('--force-plain')
        self.assertEqual(cs.variant_of(plan['stamp']), 'plain')
        self.assertIn('forced plain (--force-plain)', log)
        self.assertFalse(asked)
        plan, log, _ = self.main(env={b.FORCE_PLAIN_ENV: '1'})
        self.assertEqual(cs.variant_of(plan['stamp']), 'plain')
        self.assertIn(f'forced plain ({b.FORCE_PLAIN_ENV}=1)', log)

    def test_stamps_differ_only_in_variant(self):
        a, _, _ = self.main()
        p, _, _ = self.main('--force-plain')
        self.assertEqual(a['stamp'].rsplit(' cpu:', 1)[0], p['stamp'].rsplit(' cpu:', 1)[0])

    def test_old_variable_ignored_with_a_note(self):
        plan, log, _ = self.main(has=False, env={b.OLD_FMA3_ENV: '1'})
        self.assertEqual(cs.variant_of(plan['stamp']), 'plain')
        self.assertIn(f'{b.OLD_FMA3_ENV} is no longer read', log)

    def test_old_option_refused(self):
        r = subprocess.run([sys.executable, os.path.join(TOOLS, 'build_game_dll.py'), '--fma3'],
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 2)
        self.assertIn('--fma3 is gone', r.stderr)
        self.assertIn('--force-plain', r.stderr)

    def test_help_names_the_switches(self):
        r = subprocess.run([sys.executable, os.path.join(TOOLS, 'build_game_dll.py'), '--help'],
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 0)
        for text in ('--force-plain', b.FORCE_PLAIN_ENV, b.NO_FMA3_ENV):
            self.assertIn(text, r.stdout)
        self.assertNotIn('  --fma3', r.stdout)
        r = subprocess.run([sys.executable, os.path.join(TOOLS, 'build_game_code.py'), '--help'],
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 0)
        for text in ('--force-plain', b.FORCE_PLAIN_ENV, b.NO_FMA3_ENV, 'other PCs'):
            self.assertIn(text, r.stdout)


class CheckVariantTest(unittest.TestCase):
    """build_game_code.py --check: a library of the other variant is "changed"; the note for one
    variant's library names that library's whole stamp."""

    def plan(self, built, would):
        return {'compile': [], 'files': 3, 'flags_changed': False, 'stamp': cs.with_variant(BASE, would),
                'library_stamp': built}

    def test_same_variant_unchanged(self):
        for v in ('fma3', 'plain'):
            self.assertTrue(build_game_code.unchanged(self.plan(cs.with_variant(BASE, v), v)))

    def test_other_variant_changed(self):
        self.assertFalse(build_game_code.unchanged(self.plan(cs.with_variant(BASE, 'fma3'), 'plain')))
        self.assertFalse(build_game_code.unchanged(self.plan(cs.with_variant(BASE, 'plain'), 'fma3')))

    def test_same_variant_other_options_changed(self):
        # the same variant word, built when its options were different (another hash)
        old = BASE + ' cpu:fma3.00000000'
        self.assertEqual(cs.variant_of(old), 'fma3')
        self.assertFalse(build_game_code.unchanged(self.plan(old, 'fma3')))

    def test_library_from_before_variants_is_plain(self):
        self.assertTrue(build_game_code.unchanged(self.plan(BASE, 'plain')))
        self.assertFalse(build_game_code.unchanged(self.plan(BASE, 'fma3')))

    def test_verified_note_names_the_variant(self):
        d = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, d)
        out = os.path.join(d, 'melee.dll')
        built = cs.with_variant(BASE, 'fma3')
        build_game_code.write_verified(out, self.plan(built, 'fma3'))
        with open(out + '.verified', encoding='utf-8') as f:
            first = f.readline().strip()
        self.assertEqual(first, built)
        self.assertNotEqual(first, cs.with_variant(BASE, 'plain'))   # (game_dll.cpp compares it whole)


class PassOnTest(unittest.TestCase):
    """build_game_code.py hands --force-plain to both build_game_dll.py runs (plan and build)."""

    def args(self, force):
        return argparse.Namespace(game='melee', out=os.path.join(tempfile.gettempdir(), 'melee.dll'), jobs=None,
                                  work=None, force_plain=force, progress=None, status=None)

    def test_plan_passes_it(self):
        for force in (True, False):
            seen = []
            build = build_game_code.Build(self.args(force), {})
            with mock.patch.object(build, 'run', side_effect=lambda args, what: seen.append(args) or False):
                self.assertIsNone(build.plan())
            self.assertEqual('--force-plain' in seen[0], force)

    def test_build_passes_it(self):
        for force in (True, False):
            seen = []

            class Proc:
                stdout = iter(())

                def __init__(self, args, **kw):
                    seen.append(args)

                def wait(self):
                    return 0
            build = build_game_code.Build(self.args(force), {})
            with mock.patch.object(build_game_code.subprocess, 'Popen', Proc), \
                    contextlib.redirect_stdout(io.StringIO()):
                self.assertTrue(build.compile())
            self.assertEqual('--force-plain' in seen[0], force)


class ProbeTest(unittest.TestCase):
    """The real probe on this PC, when it is an x86-64 one with a clang the build finds: it
    answers (yes or no) rather than failing, and the answer is the same on the second run (the
    probe library is then only loaded)."""

    def test_probe_answers(self):
        target = b.own_target()
        if not target:
            self.skipTest('not an x86-64 PC')
        try:
            with contextlib.redirect_stderr(io.StringIO()):
                llvm = b.find_llvm(None)
        except SystemExit:
            self.skipTest('no clang found')
        # the probe links with lld beside that clang (build_probe); a PC with clang but no lld
        # there (Ubuntu's lld-15 package: only ld.lld-15) can't build it, which is not the probe's fault
        linker = 'lld-link' if target == 'windows' else 'ld.lld'
        if not os.environ.get('RECOMP_LLVM_DRIVER') and not os.path.exists(os.path.join(llvm, b.exe(linker))):
            self.skipTest(f'no {linker} beside clang in {llvm}')
        objs = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, objs, True)
        runtime = os.path.join(os.path.dirname(TOOLS), 'runtime')
        first = b.probe_cpu(llvm, target, runtime, objs)
        self.assertIn(first[0], (True, False), first[1])
        self.assertEqual(b.probe_cpu(llvm, target, runtime, objs), first)
        self.assertEqual(len([f for f in os.listdir(objs) if f.startswith('cpu_probe-')]), 1)   # (no leftovers)


if __name__ == '__main__':
    unittest.main()
