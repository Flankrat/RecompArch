# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/code_stamp.py: what a game code library's stamp covers (and what it doesn't), on a
made-up source tree; and build_game_dll.py's stamp file."""
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), '..'))
import build_game_dll  # noqa: E402
import code_stamp as cs  # noqa: E402


class CodeStampTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = self.tmp.name
        # a tiny tree like the repository's (or the build kit's)
        self.write('tools/recomp.py', 'print(1)\n')
        self.write('runtime/cpu/ppc_context.h', '// header\n')
        self.write('runtime/cpu/interp/FloatRules.h', '// rules\n')
        self.write('runtime/cpu/game_dll_support.cpp', '// support\n')
        self.write('runtime/cpu/game_dll_stack_probe.h', '// probe\n')
        self.write('runtime/ui/thing.cpp', 'PPC_OVERRIDE(OSReport) { }\n')
        self.write('recipes/wii/brawl/recipe.json', '{}\n')
        self.write('recipes/wii/brawl/symbols/main.txt', 'a\n')
        self.write('recipes/gc/melee/recipe.json', '{}\n')

    def tearDown(self):
        self.tmp.cleanup()

    def write(self, rel, text, newline=None):
        p = os.path.join(self.root, *rel.split('/'))
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, 'w', newline=newline) as f:
            f.write(text)
        return p

    def stamp(self, game='brawl'):
        return cs.stamp(game, self.root)

    def test_format_and_stable(self):
        s = self.stamp()
        self.assertRegex(s, r'^gen:[0-9a-f]{16} lib:[0-9a-f]{16}$')
        self.assertEqual(s, self.stamp())

    def test_generator_and_recipe_change_gen(self):
        before = self.stamp()
        self.write('tools/recomp.py', 'print(2)\n')
        self.assertNotEqual(self.stamp(), before)
        before = self.stamp()
        self.write('recipes/wii/brawl/symbols/main.txt', 'b\n')   # a file in a subfolder counts
        self.assertNotEqual(self.stamp(), before)

    def test_files_only_the_launcher_reads_dont_count(self):
        before = self.stamp()
        for name in ('files_rsbe01.inc', 'releases.inc', 'mod_regions.inc', 'layout_rsbe01.txt'):
            self.write(f'recipes/wii/brawl/{name}', 'x\n')
            self.assertEqual(self.stamp(), before, name)
        self.write('recipes/wii/brawl/game_addrs.inc', 'x\n')
        self.assertNotEqual(self.stamp(), before)

    def test_other_games_recipe_doesnt_count(self):
        before = self.stamp()
        self.write('recipes/gc/melee/recipe.json', '{"x": 1}\n')
        self.assertEqual(self.stamp(), before)

    def test_override_names_count_not_their_code(self):
        before = self.stamp()
        self.write('runtime/ui/thing.cpp', 'PPC_OVERRIDE(OSReport) { return; }\n')   # same name
        self.assertEqual(self.stamp(), before)
        self.write('runtime/ui/other.cpp', 'PPC_OVERRIDE(OSPanic) { }\n')            # a new one
        self.assertNotEqual(self.stamp(), before)

    def test_runtime_header_changes_lib(self):
        gen, lib = cs.gen_part('brawl', self.root), cs.lib_part(self.root)
        self.write('runtime/cpu/ppc_context.h', '// header 2\n')
        self.assertEqual(cs.gen_part('brawl', self.root), gen)
        self.assertNotEqual(cs.lib_part(self.root), lib)
        # the floating-point rules the header includes count too
        lib = cs.lib_part(self.root)
        self.write('runtime/cpu/interp/FloatRules.h', '// rules 2\n')
        self.assertEqual(cs.gen_part('brawl', self.root), gen)
        self.assertNotEqual(cs.lib_part(self.root), lib)
        # and the library's own __chkstk (a library built without it must be built again)
        lib = cs.lib_part(self.root)
        self.write('runtime/cpu/game_dll_stack_probe.h', '// probe 2\n')
        self.assertEqual(cs.gen_part('brawl', self.root), gen)
        self.assertNotEqual(cs.lib_part(self.root), lib)

    def test_line_endings_dont_matter(self):
        before = self.stamp()
        self.write('tools/recomp.py', 'print(1)\r\n', newline='')
        self.assertEqual(self.stamp(), before)

    def test_kit_list_ignores_leftovers(self):
        # a kit staged over an older one (an update): files it no longer has stay behind
        listed = ['tools/recomp.py', 'runtime/cpu/ppc_context.h', 'runtime/cpu/interp/FloatRules.h',
                  'runtime/cpu/game_dll_support.cpp', 'runtime/cpu/game_dll_stack_probe.h',
                  'runtime/ui/thing.cpp', 'recipes/wii/brawl/recipe.json', 'recipes/wii/brawl/symbols/main.txt',
                  'recipes/gc/melee/recipe.json']
        self.write(cs.KIT_LIST, '\n'.join(listed) + '\n')
        before = self.stamp()
        self.write('tools/old_tool.py', 'gone\n')
        self.write('runtime/old.cpp', 'PPC_OVERRIDE(OSFatal) { }\n')
        self.write('recipes/wii/brawl/old_notes.txt', 'x\n')
        self.assertEqual(self.stamp(), before)
        self.assertNotIn('OSFatal', cs.scan_overrides(self.root))
        self.write('tools/recomp.py', 'print(3)\n')                  # a listed file still counts
        self.assertNotEqual(self.stamp(), before)

    def test_cpp_table_lists_every_recipe(self):
        text = cs.cpp_table(self.root)
        self.assertIn(f'{{ "brawl", "{self.stamp()}" }}', text)
        self.assertIn(f'{{ "melee", "{self.stamp("melee")}" }}', text)
        self.assertIn('{ nullptr, nullptr }', text)

    def test_gen_part_round_trip_and_missing(self):
        gen = os.path.join(self.root, 'generated', 'brawl')
        os.makedirs(gen)
        self.assertEqual(cs.read_gen(gen), cs.NONE)   # generated before stamps
        cs.write_gen('brawl', gen, self.root)
        self.assertEqual(cs.read_gen(gen), cs.gen_part('brawl', self.root))

    def test_library_stamp_matches_program(self):
        # what build_game_dll.py compiles in is what the program's table holds, then the variant
        gen = os.path.join(self.root, 'generated', 'brawl')
        objs = os.path.join(self.root, 'objs')
        os.makedirs(gen)
        os.makedirs(objs)
        cs.write_gen('brawl', gen, self.root)
        path = build_game_dll.write_stamp(gen, os.path.join(self.root, 'runtime'), objs, 'plain')
        with open(path) as f:
            self.assertIn(f'"{cs.with_variant(self.stamp(), "plain")}"', f.read())
        # unchanged: not rewritten (it would compile again)
        t = os.path.getmtime(path)
        os.utime(path, (t - 100, t - 100))
        build_game_dll.write_stamp(gen, os.path.join(self.root, 'runtime'), objs, 'plain')
        self.assertEqual(os.path.getmtime(path), t - 100)


class GeneratorInputsTest(CodeStampTest):
    """The stamp covers what the generator uses (its scripts, followed through their imports and
    the scripts they run, and the data files they read) and nothing else."""

    def setUp(self):
        super().setUp()
        # a generator that imports one script, which imports another inside a function and runs
        # a third by file name; and scripts the generator never uses
        self.write('tools/build_generated.py', 'import recomp\nfrom stage import x\n')
        self.write('tools/stage.py', 'def f():\n    import patches\n    run(os.path.join(T, "game_addrs.py"))\n')
        self.write('tools/patches.py', 'p\n')
        self.write('tools/game_addrs.py', 'g\n')
        self.write('tools/make_update_files.py', 'import recomp\n')   # uses the generator's, not used by it
        self.write('tools/sentry_symbols.py', 's\n')

    def test_followed_scripts(self):
        self.assertEqual(cs.generator_scripts(self.root),
                         ['tools/build_generated.py', 'tools/game_addrs.py', 'tools/patches.py',
                          'tools/recomp.py', 'tools/stage.py'])
        for rel in ('tools/patches.py', 'tools/game_addrs.py', 'tools/stage.py'):
            before = self.stamp()
            self.write(rel, 'changed\n' + rel)
            self.assertNotEqual(self.stamp(), before, rel)

    def test_unused_scripts_dont_count(self):
        before = self.stamp()
        self.write('tools/make_update_files.py', 'import recomp\nprint(2)\n')
        self.write('tools/sentry_symbols.py', 's2\n')
        self.write('tools/new_tool.py', 'n\n')
        self.assertEqual(self.stamp(), before)
        self.assertEqual(cs.tools_part(self.root), cs.tools_part(self.root))

    def test_data_files_count(self):
        for rel in cs.GEN_DATA:
            before, star = self.stamp(), cs.tools_part(self.root)
            self.write(rel, '{"new": 1}\n')   # appearing counts too
            self.assertNotEqual(self.stamp(), before, rel)
            self.assertNotEqual(cs.tools_part(self.root), star, rel)
            before = self.stamp()
            self.write(rel, '{"new": 2}\n')
            self.assertNotEqual(self.stamp(), before, rel)

    def test_data_paths_are_the_ones_the_scripts_read(self):
        # the real scripts still read these files (a renamed file would silently stop counting)
        tools = os.path.join(os.path.dirname(__file__), '..')
        text = ''
        for f in os.listdir(tools):
            if f.endswith('.py') and f != 'code_stamp.py':
                with open(os.path.join(tools, f), encoding='utf-8') as fp:
                    text += fp.read()
        for rel in cs.GEN_DATA:
            self.assertIn(os.path.basename(rel), text, rel)

    def test_real_generator_closure(self):
        # in the repository: the generator and its main parts are in, packaging and the updater out
        repo = os.path.join(os.path.dirname(__file__), '..', '..')
        got = cs.generator_scripts(repo)
        for rel in ('tools/build_generated.py', 'tools/recomp.py', 'tools/analyze.py', 'tools/stage.py',
                    'tools/sdk_find.py', 'tools/code_stamp.py'):
            self.assertIn(rel, got)
        for rel in ('tools/make_update_files.py', 'tools/sentry_symbols.py', 'tools/stage_build_kit.py',
                    'tools/fetch_toolchain.py', 'tools/build_game_dll.py'):
            self.assertNotIn(rel, got)


if __name__ == '__main__':
    unittest.main()
