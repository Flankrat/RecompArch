# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of four small rules in tools/recomp.py and tools/code_stamp.py that no other test reaches,
because each sits inside a method that needs a whole analysed game:

  S01  recomp.py, a release's bindings by address: overrides, code patches and probes are keyed by
       the address their name has in that release. When two names have one address the LAST one in
       the list wins; a name the release has no address for is left out.
  S02  recomp.py, the HOME menu module's info: rso_info.json counts as present when the path
       exists (a file, an empty file, a directory, a link to a file), not when it is missing or a
       link that leads nowhere; without it self.rso is None and self.rso_funcs an empty list.
  S03  recomp.py, one function shared by several releases: the runtime override and the code-mod
       hooks of each member are collected, and the merged text is made (self.merge) only when
       every member is wrapped the same way (equal values, not the same objects); the first
       member's own objects are the ones used, hooks first and override second, and a merge
       result that is empty but not None still counts.
  S04  code_stamp.py, scan_overrides' pattern: PPC_OVERRIDE(name) with any white space around the
       name (tabs, new lines, no-break space), a name of any Unicode letters or digits, and no
       requirement of a word boundary before the macro.

Each rule is run on its own lines, cut out of the real source between two anchor lines (the cut
text is executed with stand-ins for the names it uses), so the test follows the code as it is
edited and fails with "anchor not found" when a comment it cuts at is changed or removed.

  python -m unittest discover -s tools/tests      (from the repo root)
  python tools/tests/test_release_maps.py
"""
import os
import re
import tempfile
import textwrap
import unittest

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def read_source(name):
    with open(os.path.join(TOOLS, name), encoding='utf-8') as fp:
        return fp.read().replace('\r\n', '\n')


def cut(text, start_anchor, end_anchor):
    """The lines strictly between the first line holding start_anchor and the next line holding
    end_anchor, without their common indentation."""
    lines = text.split('\n')
    start = next((i for i, line in enumerate(lines) if start_anchor in line), None)
    if start is None:
        raise AssertionError(f'anchor not found: {start_anchor!r} (the code moved: update this test)')
    end = next((i for i in range(start + 1, len(lines)) if end_anchor in lines[i]), None)
    if end is None:
        raise AssertionError(f'anchor not found after {start_anchor!r}: {end_anchor!r}')
    return textwrap.dedent('\n'.join(lines[start + 1:end]))


def close_if(snippet, then_line, else_line):
    """A snippet that ends with the header of an `if` (and maybe its first body line): adds a
    body that records the branch taken."""
    return '\n'.join(snippet.rstrip('\n').split('\n') + ['    ' + then_line, 'else:', '    ' + else_line]) + '\n'


class Bag:
    pass


class BindingsByAddress(unittest.TestCase):
    """S01."""
    CODE = cut(read_source('recomp.py'), 'at = {name: a for name', 'self.stack_jumps')

    def run_code(self, at, overrides, patches, probes):
        obj = Bag()
        exec(self.CODE, {'self': obj, 'at': at, 'overrides': overrides, 'PATCHES': patches, 'PROBES': probes})
        return obj.overrides, obj.patches, obj.probes

    def test_last_name_at_an_address_wins(self):
        at = {'a': 0x80003000, 'b': 0x80003000, 'c': 0x80004000}
        ovr, pat, prb = self.run_code(at, ['a', 'b', 'c'], {'a': 'pa', 'b': 'pb'}, {'b': (1, 2), 'a': (3, 4)})
        self.assertEqual(ovr, {0x80003000: 'b', 0x80004000: 'c'})
        self.assertEqual(pat, {0x80003000: 'pb'})
        self.assertEqual(prb, {0x80003000: (3, 4)})

    def test_a_name_the_release_lacks_is_left_out(self):
        ovr, pat, prb = self.run_code({'a': 0x80003000}, ['x', 'a', 'x'], {'x': 'px'}, {'x': (0, 0), 'a': (1, 2)})
        self.assertEqual((ovr, pat, prb), ({0x80003000: 'a'}, {}, {0x80003000: (1, 2)}))

    def test_a_name_repeated_in_the_list_counts_once(self):
        ovr, _, _ = self.run_code({'a': 0x80003000}, ['a', 'a', 'a'], {}, {})
        self.assertEqual(ovr, {0x80003000: 'a'})

    def test_nothing_in_nothing_out(self):
        self.assertEqual(self.run_code({}, [], {}, {}), ({}, {}, {}))


class Region:
    def __init__(self, folder):
        self.folder, self.asked = folder, []

    def out(self, name):
        self.asked.append(name)
        return os.path.join(self.folder, name)


class ModuleInfoPresent(unittest.TestCase):
    """S02."""
    CODE = close_if(cut(read_source('recomp.py'), "# its functions after main.dol's", "with open(region.out('rso_info.json')"),
                    'TAKEN.append(1)', 'TAKEN.append(0)')

    def setUp(self):
        self.dir = tempfile.mkdtemp(prefix='release-maps-')
        self.addCleanup(lambda: __import__('shutil').rmtree(self.dir, ignore_errors=True))

    def folder(self, name):
        path = os.path.join(self.dir, name)
        os.mkdir(path)
        return path

    def taken(self, folder):
        obj, region, taken = Bag(), Region(folder), []
        exec(self.CODE, {'self': obj, 'region': region, 'os': os, 'TAKEN': taken})
        self.assertEqual(obj.rso_funcs, [])
        self.assertIsInstance(obj.rso_funcs, list)
        self.assertIsNone(obj.rso)
        self.assertEqual(region.asked[0], 'rso_info.json')
        return taken[0]

    def test_a_file_an_empty_file_and_a_folder_are_present(self):
        with_file = self.folder('file')
        with open(os.path.join(with_file, 'rso_info.json'), 'w') as fp:
            fp.write('{}')
        empty = self.folder('empty')
        open(os.path.join(empty, 'rso_info.json'), 'w').close()
        as_folder = self.folder('dir')
        os.mkdir(os.path.join(as_folder, 'rso_info.json'))
        self.assertEqual([self.taken(with_file), self.taken(empty), self.taken(as_folder)], [1, 1, 1])

    def test_missing_is_absent(self):
        self.assertEqual(self.taken(self.folder('missing')), 0)

    def test_links(self):
        target_folder = self.folder('target')
        target = os.path.join(target_folder, 'rso_info.json')
        open(target, 'w').close()
        good, broken = self.folder('goodlink'), self.folder('brokenlink')
        try:
            os.symlink(target, os.path.join(good, 'rso_info.json'))
            os.symlink(os.path.join(self.dir, 'nowhere'), os.path.join(broken, 'rso_info.json'))
        except (OSError, NotImplementedError):
            self.skipTest('no symbolic links here')
        self.assertEqual(self.taken(good), 1)
        self.assertEqual(self.taken(broken), 0)


class Rel:
    def __init__(self, hooks, overrides):
        self.hooks, self.overrides = hooks, overrides


class SharedFunction(unittest.TestCase):
    """S03."""
    CODE = close_if(cut(read_source('recomp.py'), '# what wraps the function in each release', 'if name in self.of_programs'),
                    'RESULT.append(("branch", hk, ovr))', 'RESULT.append(("else",))')

    def run_code(self, rels, members, merge_returns):
        calls, result, obj = [], [], Bag()
        obj.rels, obj.of_programs = rels, set()

        def merge(member_list, bodies, of_programs):
            self.assertIs(of_programs, False)
            calls.append((list(member_list), list(bodies)))
            return merge_returns
        obj.merge = merge
        env = {'self': obj, 'name': 'fn_80000100', 'members': members, 'bs': [f'body{i}' for i in range(len(members))], 'RESULT': result}
        exec(self.CODE, env)
        return calls, result, env['merged']

    MERGED = (frozenset({1}), ['entry'])

    def test_unwrapped_members_are_merged(self):
        calls, result, merged = self.run_code([Rel({}, {}), Rel({}, {})], [(0, 0x100), (1, 0x100)], self.MERGED)
        self.assertEqual(calls, [([(0, 0x100), (1, 0x100)], ['body0', 'body1'])])
        self.assertEqual(result, [('branch', None, None)])
        self.assertIs(merged, self.MERGED)

    def test_equal_wrapping_is_one_way_and_the_first_members_objects_are_used(self):
        # (equal, not the same: built at run time, as constant tuples would be one object)
        hook_a, hook_b = [((), tuple(['after']), None) for _ in range(2)]
        ovr_a, ovr_b = ''.join(['OS', 'Foo']), ''.join(['OS', 'Foo'])
        self.assertIsNot(hook_a, hook_b)
        self.assertIsNot(ovr_a, ovr_b)
        rels = [Rel({0x100: hook_a}, {0x100: ovr_a}), Rel({0x100: hook_b}, {0x100: ovr_b})]
        calls, result, _ = self.run_code(rels, [(0, 0x100), (1, 0x100)], self.MERGED)
        self.assertEqual(len(calls), 1)
        (kind, hk, ovr), = result
        self.assertEqual(kind, 'branch')
        self.assertIs(hk, hook_a)       # hooks come first, the override second
        self.assertIs(ovr, ovr_a)       # and the first member's own objects

    def test_different_wrapping_is_not_merged(self):
        rels = [Rel({0x100: ((), ('a',), None)}, {}), Rel({}, {0x100: 'OSFoo'})]
        calls, result, merged = self.run_code(rels, [(0, 0x100), (1, 0x100)], self.MERGED)
        self.assertEqual(calls, [])
        self.assertEqual(result, [('else',)])
        self.assertIsNone(merged)

    def test_a_hook_in_one_member_and_none_in_the_other_differ(self):
        rels = [Rel({0x100: ((), ('a',), None)}, {}), Rel({}, {})]
        calls, result, _ = self.run_code(rels, [(0, 0x100), (1, 0x100)], self.MERGED)
        self.assertEqual((calls, result), ([], [('else',)]))

    def test_the_same_way_twice_among_three_still_one_way_but_a_third_differs(self):
        same = ((), (), 'r1')
        rels = [Rel({0x100: same}, {}), Rel({0x100: same}, {}), Rel({0x100: ((), (), 'r2')}, {})]
        calls, result, _ = self.run_code(rels, [(0, 0x100), (1, 0x100), (2, 0x100)], self.MERGED)
        self.assertEqual((calls, result), ([], [('else',)]))

    def test_nothing_merged_when_the_merge_gives_none(self):
        calls, result, merged = self.run_code([Rel({}, {})], [(0, 0x100)], None)
        self.assertEqual(len(calls), 1)
        self.assertEqual(result, [('else',)])
        self.assertIsNone(merged)

    def test_an_empty_merge_result_still_counts(self):
        for empty in ((), 0, ''):
            calls, result, merged = self.run_code([Rel({}, {})], [(0, 0x100)], empty)
            self.assertEqual(result, [('branch', None, None)], repr(empty))
            self.assertEqual(merged, empty)


class OverrideScan(unittest.TestCase):
    """S04."""
    CODE = cut(read_source('code_stamp.py'), '"""The names the runtime overrides', 'kit = kit_files(root)')

    @classmethod
    def setUpClass(cls):
        env = {'re': re}
        exec(cls.CODE, env)
        cls.pattern, cls.found = env['pat'], env['found']

    def test_the_pattern_matches_the_macro_with_a_name(self):
        for text, want in [
            ('PPC_OVERRIDE(foo)', ['foo']),
            ('PPC_OVERRIDE( foo )', ['foo']),
            ('PPC_OVERRIDE(\tfoo\t)', ['foo']),
            ('PPC_OVERRIDE(\nfoo\n)', ['foo']),
            ('PPC_OVERRIDE(\r\n foo \x0b\x0c)', ['foo']),
            ('PPC_OVERRIDE(\u00a0nbsp\u00a0)', ['nbsp']),
            ('PPC_OVERRIDE(\u2003em\u3000)', ['em']),
            ('PPC_OVERRIDE(a) PPC_OVERRIDE(b)', ['a', 'b']),
            ('PPC_OVERRIDE(a)PPC_OVERRIDE(b)', ['a', 'b']),
            ('X_PPC_OVERRIDE(bar)', ['bar']),                # (no word boundary needed in front)
            ('\u00e9PPC_OVERRIDE(v)', ['v']),
            ('PPC_OVERRIDE(PPC_OVERRIDE(in))', ['in']),
            ('PPC_OVERRIDE(_x9)', ['_x9']),
            ('PPC_OVERRIDE(caf\u00e9)', ['caf\u00e9']),      # (names of any Unicode letters)
            ('PPC_OVERRIDE(\u540d\u524d)', ['\u540d\u524d']),
            ('PPC_OVERRIDE(\u0444\u0443\u043d\u043a)', ['\u0444\u0443\u043d\u043a']),
            ('PPC_OVERRIDE(\uff11\u0661)', ['\uff11\u0661']),
        ]:
            self.assertEqual(self.pattern.findall(text), want, repr(text))

    def test_the_pattern_leaves_out_what_is_not_the_macro_with_one_name(self):
        for text in ['PPC_OVERRIDE()', 'PPC_OVERRIDE( )', 'PPC_OVERRIDE(name other)', 'PPC_OVERRIDE (sp)',
                     'ppc_override(low)', 'PPC_OVERRIDE(a-b)', '']:
            self.assertEqual(self.pattern.findall(text), [], repr(text))

    def test_it_starts_with_an_empty_set(self):
        self.assertEqual(self.found, set())
        self.assertIsInstance(self.found, set)


if __name__ == '__main__':
    unittest.main()
