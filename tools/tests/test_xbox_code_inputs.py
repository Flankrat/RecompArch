# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for tools/xbox_code_inputs.py: after an update, an Xbox / Xbox 360 game is built again exactly
when something it was built from changed. A made-up kit, and a made-up Ninja that answers `-t deps`,
`-t inputs` and `-t query` as the real one does; no compiler or game is needed.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import json
import os
import shutil
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import xbox_code_inputs as xi   # noqa: E402


class InputsTest(unittest.TestCase):
    def setUp(self):
        self.dir = os.path.realpath(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.dir)
        self.kit = os.path.join(self.dir, 'hub')
        self.work = os.path.join(self.kit, 'games', 'G', 'build')
        self.bld = os.path.join(self.work, 'x-build')
        self.gen = os.path.join(self.work, 'gen')
        self.out = os.path.join(self.kit, 'games', 'G', 'game_code', 'g.dll')
        self.w('cores/x/host.c', 'host')
        self.w('cores/x/CMakeLists.txt', 'cmake')
        self.w('cores/x/patches/0001.patch', 'patch')
        self.w('sdk/include/a.h', 'a')
        self.w('sdk/include/unused.h', 'unused')
        self.w('sdk/lib/rt.lib', 'lib')
        self.w('recipes/x/g/recipe.json', '{}')
        self.w('recipes/x/g/hooks/hook.cpp', 'hook')
        self.w('recipes/x/other/recipe.json', '{}')
        self.w('tools/clang', 'clang 1')
        self.w('sdk/bin/codegen', 'gen 1')
        self.w('games/G/build/gen/g0.c', 'code 0')
        self.w('games/G/build/gen/g1.c', 'code 1')
        self.w('games/G/build/gen/note.stamp', 'n')
        self.w('games/G/build/x-build/host.o', 'o')
        self.w('games/G/build/x-build/g0.o', 'o')
        self.w('games/G/build/x-build/g1.o', 'o')
        self.w('games/G/game_code/g.dll', 'library')
        self.configure, self.kit_stamp = ['cmake', '-DA=1'], 'kit-1'
        self.addCleanup(mock.patch.stopall)
        mock.patch.object(xi.Inputs, '_ninja', self.ninja).start()
        self.ninja_works = self.cmake_listed = True

    def p(self, rel):
        return os.path.join(self.kit, *rel.split('/'))

    def w(self, rel, text):
        os.makedirs(os.path.dirname(self.p(rel)), exist_ok=True)
        with open(self.p(rel), 'w', encoding='utf-8') as f:
            f.write(text)

    def ninja(self, *args):
        if not self.ninja_works:
            return None
        up = lambda rel: os.path.relpath(self.p(rel), self.bld).replace('\\', '/')
        if args == ('deps',):
            out = []
            for o, ds in (('host.o', ['cores/x/host.c', 'sdk/include/a.h']),
                          ('g0.o', ['games/G/build/gen/g0.c', 'sdk/include/a.h', 'recipes/x/g/hooks']), ('g1.o', ['games/G/build/gen/g1.c'])):
                if os.path.exists(os.path.join(self.bld, o)):
                    out += [f'{o}: #deps {len(ds)}, deps mtime 1 (VALID)'] + ['    ' + up(d) for d in ds] + ['']
            return out
        if args == ('query', 'build.ninja'):
            return ['build.ninja:', '  input: RERUN_CMAKE', '    CMakeFiles/cmake.verify_globs', '    | CMakeCache.txt',
                    '    | ' + (up('cores/x/CMakeLists.txt') if self.cmake_listed else 'other.cmake'), '    || order-only', '  outputs:',
                    '    ' + up('sdk/include/unused.h')]
        self.assertEqual(args, ('inputs', 'all'))   # (which doesn't name CMake's files: the real one leaves them out)
        return [up('sdk/lib/rt.lib'), 'g0.o', 'a-target-that-is-no-file']

    def inputs(self):
        return xi.Inputs(root=self.kit, work=self.work, bld=self.bld, gen_dir=self.gen, out=self.out, ninja='ninja',
                         env={}, configure=self.configure, kit=self.kit_stamp, install=self.p('games/G/game'),
                         cmake_file=self.p('cores/x/CMakeLists.txt'),
                         own_files=[self.p('recipes/x/g/recipe.json')], toolchain=[self.p('tools/clang')],
                         name_roots=[(self.p('cores/x'), ('patches',), ()), (self.p('sdk/include'), (), ('.h',))],
                         source_files=[self.p('sdk/bin/codegen')], generated_skip=('note.stamp',))

    def check(self, regenerate=None):
        def no():
            self.fail('the code was made again without need')
        return self.inputs().check(regenerate or no)

    def built(self):
        self.assertTrue(self.inputs().record())
        self.kit_stamp = 'kit-2'

    # ---- the check
    def test_nothing_it_reads_changed(self):
        self.built()
        self.w('sdk/include/unused.h', 'other')           # a header this game never opened
        self.w('recipes/x/other/recipe.json', '{"a": 1}')  # another game's recipe
        self.w('cores/x/patches/0002.patch', 'patch')      # the toolkit's patches aren't sources of a game
        self.w('games/G/build/gen/note.stamp', 'n2')
        self.assertEqual(self.check()[:2], (True, 0))
        with open(self.inputs().path, encoding='utf-8') as f:
            self.assertEqual(json.load(f)['kit'], 'kit-2')

    def test_everything_it_reads_counts(self):
        for rel, files in (('sdk/include/a.h', 2), ('cores/x/host.c', 1), ('sdk/lib/rt.lib', 1), ('cores/x/CMakeLists.txt', 1),
                           ('recipes/x/g/recipe.json', 1), ('recipes/x/g/hooks/hook.cpp', 1), ('tools/clang', 3), ('games/G/game_code/g.dll', 3)):
            with open(self.p(rel), encoding='utf-8') as f:
                before = f.read()
            self.kit_stamp = 'kit-1'
            self.built()
            self.w(rel, before + ' changed')
            self.assertEqual(self.check()[:2], (False, files), rel)
            self.w(rel, before)
            self.assertTrue(self.check()[0], rel)

    def test_missing_file_new_header_or_other_setup(self):
        self.built()
        self.w('sdk/include/sub/a.h', 'a')
        self.assertFalse(self.check()[0])
        os.remove(self.p('sdk/include/sub/a.h'))
        self.assertTrue(self.check()[0])
        self.configure = ['cmake', '-DA=2']
        self.assertFalse(self.check()[0])
        self.configure = ['cmake', '-DA=1']
        os.remove(self.p('sdk/lib/rt.lib'))
        self.assertFalse(self.check()[0])

    def test_changed_generator_is_compared_by_its_code(self):
        self.built()
        self.w('sdk/bin/codegen', 'gen 2')
        self.assertEqual(self.check(lambda: True)[:2], (True, 0))   # the same code: noted ...
        self.assertTrue(self.check()[0])                            # ... and not made again
        self.w('sdk/bin/codegen', 'gen 3')
        self.assertFalse(self.check(lambda: False)[0])

        def other():
            self.w('games/G/build/gen/g1.c', 'code 1, better')
            return True
        self.assertEqual(self.check(other)[:2], (False, 1))
        self.assertFalse(self.check()[0] if self.inputs().source == self.inputs().load()['source'] else self.check(lambda: True)[0])

    def test_unknown_means_build(self):
        self.assertFalse(self.check()[0])            # never recorded (an older version's build)
        self.ninja_works = False
        self.assertFalse(self.inputs().record())     # an older Ninja: no record
        self.assertFalse(self.check()[0])
        self.ninja_works, self.cmake_listed = True, False
        self.assertFalse(self.inputs().record())     # an answer without the core's own CMakeLists.txt
        self.cmake_listed = True
        self.built()
        with open(self.inputs().path, 'w', encoding='utf-8') as f:
            f.write('{"version": 1, ')
        self.assertFalse(self.check()[0])

    # ---- the rebuild
    def before(self):
        asked = []
        self.inputs().before_build(lambda: asked.append('code'), lambda: asked.append('setup'))
        return asked

    def objects(self):
        return sorted(n for n in os.listdir(self.bld)) if os.path.isdir(self.bld) else None

    def test_outdated_objects_go_whatever_their_time(self):
        # (an update's files are older than objects built after it was packaged: Ninja would keep them)
        self.built()
        self.w('sdk/include/a.h', 'a, newer')
        os.utime(self.p('sdk/include/a.h'), (1, 1))
        self.assertEqual(self.before(), [])
        self.assertEqual(self.objects(), ['g1.o'])

    def test_generator_and_cmake_files_run_their_steps_again(self):
        self.built()
        self.w('sdk/bin/codegen', 'gen 2')
        self.w('cores/x/CMakeLists.txt', 'cmake 2')
        self.assertEqual(self.before(), ['code', 'setup'])
        self.assertEqual(self.objects(), ['g0.o', 'g1.o', 'host.o'])

    def test_changed_recipe_is_set_up_again(self):
        # (CMake reads recipe.json, Ninja doesn't know: without the setup the old settings would stay)
        self.built()
        self.w('recipes/x/g/recipe.json', '{"program_settings": ["a=1"]}')
        self.assertFalse(self.check()[0])
        self.assertEqual(self.before(), ['setup'])
        self.assertEqual(self.objects(), ['g0.o', 'g1.o', 'host.o'])

    def test_back_to_the_version_before_makes_the_code_again(self):
        self.built()
        self.w('sdk/bin/codegen', 'gen 2')

        def other():
            self.w('games/G/build/gen/g1.c', 'code 1 of gen 2')
            return True
        self.assertFalse(self.check(other)[0])          # looked at, not built ...
        self.w('sdk/bin/codegen', 'gen 1')              # ... and the version before is put back
        self.assertFalse(self.check()[0])
        self.assertEqual(self.before(), ['code'])

    def test_missing_generated_file(self):
        self.built()
        os.remove(self.p('games/G/build/gen/g1.c'))
        self.assertFalse(self.check()[0])
        self.assertEqual(self.before(), ['code'])

    def test_header_that_comes_or_goes_starts_afresh(self):
        for change in (lambda: self.w('sdk/include/sub/a.h', 'a'), lambda: os.remove(self.p('sdk/include/sub/a.h'))):
            for o in ('host.o', 'g0.o', 'g1.o'):
                self.w('games/G/build/x-build/' + o, 'o')
            self.kit_stamp = 'kit-1'
            self.built()
            change()
            self.before()
            self.assertIsNone(self.objects())

    def test_nothing_outside_the_work_folder_is_removed(self):
        self.built()
        outside = self.p('cores/x/host.c')
        self.w('sdk/include/a.h', 'a, newer')
        with mock.patch.object(xi.Inputs, 'deps', return_value={outside: [self.p('sdk/include/a.h')]}):
            self.before()
        self.assertTrue(os.path.exists(outside))

    def test_unfinished_record_is_no_answer(self):
        self.built()
        record = self.inputs().load()
        record['complete'] = False
        self.inputs().save(record)
        self.assertFalse(self.check()[0])

    def test_moved_hub(self):
        self.built()
        moved = os.path.join(self.dir, 'moved')
        shutil.move(self.kit, moved)
        self.kit, self.work = moved, os.path.join(moved, 'games', 'G', 'build')
        self.bld, self.gen = os.path.join(self.work, 'x-build'), os.path.join(self.work, 'gen')
        self.out = os.path.join(moved, 'games', 'G', 'game_code', 'g.dll')
        self.assertTrue(self.check()[0])                 # (kit files are known by their place in the kit)
        self.w('sdk/include/a.h', 'a, newer')
        self.assertFalse(self.check()[0])

    def test_other_compiler_or_unknown_folder_starts_afresh(self):
        self.built()
        self.w('tools/clang', 'clang 2')
        self.before()
        self.assertIsNone(self.objects())
        self.w('games/G/build/x-build/host.o', 'o')
        os.remove(self.inputs().path)
        self.before()
        self.assertIsNone(self.objects())

    def test_a_stopped_build_goes_on_with_its_own_kit_only(self):
        shutil.rmtree(self.bld)
        self.before()                                   # a first build starts, and is stopped
        self.w('games/G/build/x-build/host.o', 'o')
        self.assertFalse(self.check()[0])
        self.assertEqual(self.before(), [])
        self.assertEqual(self.objects(), ['host.o'])
        self.kit_stamp = 'kit-2'                        # an update comes in between
        self.before()
        self.assertIsNone(self.objects())


if __name__ == '__main__':
    unittest.main()
