# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for the original Xbox core's own kernel functions (cores/xbox/kernel/): the list of exports,
the functions of ours and their sets agree with each other, and STATUS.md is up to date.

  python -m unittest discover -s tools/tests      (from the repo root)
  python tools/tests/test_xbox_kernel.py --write  writes STATUS.md anew
"""
import glob
import hashlib
import importlib.util
import os
import re
import sys
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
KERNEL = os.path.join(ROOT, 'cores', 'xbox', 'kernel')
STATUS = os.path.join(KERNEL, 'STATUS.md')
# of the lines between "xk_numbers[] = {" and "};", as made from nxdk's list at the commit the file names
NUMBERS_SHA256 = 'ece5e0da7456e706acc49105d24f0a9b0c12fb7bfd167e441f3d60a0e1603281'


def read(*parts):
    with open(os.path.join(*parts), encoding='utf-8') as f:
        return f.read()


def block(text, start):
    i = text.index(start) + len(start)
    return text[i:text.index('};', i)]


def no_comments(text):
    return re.sub(r'/\*.*?\*/', '', text, flags=re.S)


def numbers():
    """{number: (name, kind, bytes)}"""
    rows = re.findall(r'\{\s*(\d+), XK_(\w+),\s*(\d+), "(\w+)"\}', block(read(KERNEL, 'xk_numbers.c'), 'xk_numbers[] = {'))
    return {int(n): (name, kind.lower(), int(size)) for n, kind, size, name in rows}


def defaults(seam):
    return [int(n) for n in re.findall(r'\d+', no_comments(block(seam, 's_default_ours[] = {'))) if n != '0']


def sets(seam):
    return [(name, [int(n) for n in re.findall(r'\d+', body) if n != '0'])
            for name, body in re.findall(r'\{ "([^"]+)", \{([^}]*)\}', no_comments(block_sets(seam)))]


def block_sets(seam):
    i = seam.index('} s_sets[] = {')
    return seam[i:seam.index('\n};', i)]


def groups(data=False):
    """{group: [(number, bytes, name)]} from the function tables of xk_group*.c, or {group: [(number, name)]}
    from their tables of data exports (whose sizes the program's self-test checks)"""
    out = {}
    for path in sorted(glob.glob(os.path.join(KERNEL, 'xk_group*.c'))):
        group, text = os.path.basename(path)[:-2], no_comments(read(path))
        start = f"{group}{'_data' if data else ''}[] = {{"
        if start not in text:
            continue
        table = text[text.index(start) + len(start):]
        table = table[:table.index('\n};')]
        if data:
            rows = [(int(n), name) for n, name in re.findall(r'\{\s*(\d+)\s*,[^"{}]*,\s*"(\w+)"\s*,\s*\w+\s*\}', table)]
        else:
            rows = [(int(n), int(size), name) for n, size, name in
                    re.findall(r'\{\s*(\d+)\s*,\s*(\d+)\s*,\s*"(\w+)"\s*,\s*\w+\s*\}', table)]
        assert len(rows) == table.count('{'), f'{path}: a line of the table the test cannot read'
        out[group] = rows
    return out


def status():
    listed, seam = numbers(), read(KERNEL, 'xk_seam.c')
    ours, there = set(defaults(seam)), {n: g for g, rows in groups().items() for n, _, _ in rows}
    data = {n: g for g, rows in groups(data=True).items() for n, _ in rows}
    functions = [n for n in listed if listed[n][1] != 'data']
    out = ["# RecompArch's own kernel functions for the original Xbox", '',
           'Made by `python tools/tests/test_xbox_kernel.py --write` from `xk_seam.c`, `xk_numbers.c` and the',
           "groups' tables; a tools test fails when it is out of date. How the choice works: `xk_seam.h`.", '',
           f"The console's kernel has {len(listed)} exports, {len(functions)} of them functions. RecompArch has "
           f'{len(there)} functions and {len(data)} data exports of its own;',
           f"{len(ours)} are used by default. All others are xboxrecomp's.", '']
    there.update(data)
    if there:
        out += ['| Number | Name | Bytes | Table | Default |', '|---|---|---|---|---|']
        out += [f"| {n} | {listed[n][0]} | {'data' if n in data else listed[n][2]} | {there[n]} | {'ours' if n in ours else 'xboxrecomp'} |"
                for n in sorted(there)]
        out.append('')
    out += ['These change over only together:', '']
    out += [f"- {name}: {', '.join(map(str, members))}" for name, members in sets(seam)]
    return '\n'.join(out) + '\n'


class XboxKernelTest(unittest.TestCase):
    def test_the_list_is_nxdks(self):
        """not edited by hand, and its names are those the program reader shows"""
        text = block(read(KERNEL, 'xk_numbers.c'), 'xk_numbers[] = {')
        self.assertEqual(hashlib.sha256(text.encode()).hexdigest(), NUMBERS_SHA256)
        spec = importlib.util.spec_from_file_location('kernel_exports', os.path.join(
            ROOT, 'cores', 'xbox', 'toolkit', 'tools', 'xbe_parser', 'kernel_exports.py'))
        exports = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(exports)
        self.assertEqual({n: v[0] for n, v in numbers().items()}, exports.KERNEL_EXPORTS)
        self.assertIn(f'xk_numbers_count = {len(exports.KERNEL_EXPORTS)};', read(KERNEL, 'xk_numbers.c'))

    def test_our_functions_match_the_list(self):
        listed, seen = numbers(), set()
        seam = read(KERNEL, 'xk_seam.c')
        for group, rows in groups().items():
            self.assertTrue(rows, f'{group}.c has no table the test can read')
            self.assertIn(f'XK_GROUP({group})', no_comments(seam))
            for n, size, name in rows:
                self.assertEqual((name, size), (listed[n][0], listed[n][2]), f'{group}: {n}')
                self.assertNotEqual(listed[n][1], 'data')
                self.assertNotIn(n, seen, 'one function in two tables')
                seen.add(n)
        for group, rows in groups(data=True).items():
            self.assertTrue(rows, f'{group}.c has a table of data exports the test can read')
            self.assertIn(f'XK_GROUP_DATA({group})', no_comments(seam))
            for n, name in rows:
                self.assertEqual((name, 'data'), listed[n][:2], f'{group}: {n}')
                self.assertNotIn(n, seen, 'one export in two tables')
                seen.add(n)
        self.assertLessEqual(set(defaults(seam)), seen, 'a default without a function of ours')

    def test_no_set_is_split(self):
        seam, listed = read(KERNEL, 'xk_seam.c'), numbers()
        ours, in_sets = set(defaults(seam)), []
        self.assertGreaterEqual(len(sets(seam)), 5)
        for name, members in sets(seam):
            self.assertLessEqual(set(members), set(listed), name)
            self.assertLess(len(members), 40, f'{name}: no room for the closing 0')
            self.assertIn(len(ours & set(members)), (0, len(members)), f'{name}: half of it would be ours')
            in_sets += members
        self.assertEqual(len(in_sets), len(set(in_sets)), 'one function in two sets')

    def test_no_thread_of_ours_by_default(self):
        """The thread that writes our functions' lines is started by xk_seam_choose, when it has made a number ours, and by nobody else: a game that
        asks for none of them gets no thread more."""
        seam = no_comments(read(KERNEL, 'xk_seam.c'))
        self.assertEqual(len(re.findall(r'\bring_start\(\)', seam)), 1)
        choose = re.search(r'\nint xk_seam_choose\(const char \*\w+\)\n\{\n(.*?)\n\}\n', seam, re.S)
        self.assertIsNotNone(choose)
        self.assertRegex(choose.group(1), r'for \(i = 0; i < XK_NUMBERS && !s_ours\[i\]; i\+\+\) \{\}\s*if \(i < XK_NUMBERS\) ring_start\(\);\s*return ok;$')

    def test_status_is_up_to_date(self):
        self.assertEqual(read(STATUS), status(), 'run: python tools/tests/test_xbox_kernel.py --write')

    def test_both_systems_let_our_functions_finish(self):
        """family.c (Windows) and family_posix.c (Linux) are twins that no compiler compares: a call only one
        of them makes would be missing on the other system without a word"""
        host = os.path.join(ROOT, 'cores', 'xbox', 'host')
        for name in ('family.c', 'family_posix.c'):
            with self.subTest(family=name):
                text = no_comments(read(host, name))
                body = {f: re.search(r'\n(?:static )?[\w ]+[ *]' + f + r'\([^)]*\)\n\{\n(.*?)\n\}\n', text, re.S).group(1)
                        for f in ('last_words', 'family_start', 'family_stop')}
                # a game that ends itself: what is said last, told before the game runs
                self.assertRegex(body['last_words'], r'ra_xbox_boot_icall_dump\(\);\s*log_drain\(\);')
                self.assertRegex(body['family_start'], r'(?s)xk_host_on_end\(last_words\);.*ra_xbox_boot_run\(')
                # a game the player stops: our functions' lines, before the log is emptied
                self.assertRegex(body['family_stop'], r'xk_host_finish\(\);\s*log_drain\(\);')
        # a crash: the lines that still wait come before it (one function prints it on both systems)
        boot = no_comments(read(host, 'boot.c'))
        self.assertRegex(boot, r'static void print_crash\([^)]*\)\s*\{\s*xk_seam_flush\(\);')
        self.assertEqual(boot.count('[CRASH] Access violation'), 1)
        self.assertEqual(len(re.findall(r'\n +print_crash\(', boot)), 2)

    def test_the_games_library_is_loaded_into_the_right_scope(self):
        """(what each scope does: tools/library_console_test) the program asks by the game's core, for every game"""
        main = read(ROOT, 'runtime', 'main.cpp')
        self.assertRegex(main, r'FamilyHost_LoadLibrary\(External_FamilyPath\(info\), External_CoreDir\(info\), why, '
                               r'FamilyLibrary_Global\(info\.core\)\);')
        self.assertNotRegex(read(ROOT, 'runtime', 'family', 'family_host.h'), r'bool global\s*=', 'no caller may leave it out')


if __name__ == '__main__':
    if sys.argv[1:] == ['--write']:
        with open(STATUS, 'w', encoding='utf-8', newline='\n') as out_file:
            out_file.write(status())
    else:
        unittest.main()
