# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/recomp.py's shortcuts give what the long way gives: what a generated file calls and how big its functions are
(noted while it is put together) is what a search of the finished file finds, bodies as the Blood program hands them
over (blood_lift.LazyEntries) make the same files as lists of entries, Unwinders answers as find_unwinders does, and
a module function's linker-filled addresses are its own. Made-up code only.

  python tools/tests/test_writing_code.py
"""
import os
import random
import re
import struct
import sys
import tempfile
import types
import unittest
import unittest.mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
os.environ.setdefault('RECOMP_GAME', 'melee')   # game_config needs a game to import
import blood_lift   # noqa: E402
import recomp       # noqa: E402
from dol import Section   # noqa: E402


def lazy(entries, labels):
    """Entries as blood_lift reads them out of the program's result."""
    text, table = '', []
    for i, entry in enumerate(entries):
        label = f'loc_{4 * (i - 1):X}:\n' if i in labels else ''
        text += label + (entry + '\n' if entry else '')
        table += [len(label), len(entry)]
    return blood_lift.LazyEntries(text, tuple(table))


class Release:
    """What Generator.write and share_modules ask of a release."""
    def __init__(self, index, ns, modules):
        self.index, self.region = index, types.SimpleNamespace(game_id=ns.upper(), name=ns, ns=ns)
        self.mods = [types.SimpleNamespace(name=name, idx=k) for k, name in enumerate(modules)]
        self.overrides, self.hooks, self.names, self.hook_files, self.return_points = {}, {}, {}, [], set()


class Generator(recomp.Generator):
    def write_release(self, release, host_names, body_names, out):
        out(f'{release.region.ns}/ppc_func_mapping.cpp', repr((host_names, body_names)))


def program(seed, releases, as_lists=False, return_points=False):
    """A generator with made-up bodies: main.dol functions with partners in every release, and one module's."""
    rng = random.Random(seed)
    rels = [Release(k, ns, ['m']) for k, ns in enumerate(('raaa01', 'rbbb01', 'rcccc01')[:releases])]   # (one longer: its names too)
    g, bodies, per = Generator(rels), [{} for _ in rels], []
    count = rng.choice((3, 40))
    for i in range(count):
        a = 0x80003100 + 0x400 * i
        here = {k: a + 0x10 * k for k in range(releases) if k == 0 or rng.random() < .9}
        g.groups.append((f'fn_{a:08X}', here))
        per += [(k, key, f'fn_{a:08X}', None) for k, key in here.items()]
    for k, r in enumerate(rels):
        for i in range(count):
            a = 0x81000000 + 0x100 * i
            g.groups.append((f'fn_{r.region.ns}_rm_m_{a:08X}', {k: (0, a)}))
            per.append((k, (0, a), f'fn_{r.region.ns}_rm_m_{a:08X}', i))
    for k, key, name, module in per:
        rels[k].names[key] = name
    for k, key, name, module in per:
        same = random.Random(f'{seed} {key if module is not None else name}')    # (nearly the same code in every release)
        lines = [f'\tPPC_COUNT_CALL(0x{key if module is None else key[1]:X}u);']
        for _ in range(same.choice((1, 3, 30))):
            callee = same.randrange(count)
            lines.append(same.choice((
                '', '\tctx.r[3].u32 = 1;\n\tctx.r[4].u32 = 2;', '\tctx.r[3].u32 = 0x80001000u;',
                f'\tfn_{0x80003100 + 0x400 * callee:08X}(ctx, base);',
                f'\tfn_{rels[k].region.ns}_rm_m_{0x81000000 + 0x100 * callee:08X}(ctx, base);',
                '\tovr_GameStackJump(ctx, base);', '\tPPC_STACK_SWITCH(record);', '\tmy_ovr_GXInit(1); not_fn_80003100(2);',
                f'\t// xfn_80003100, fn_12, {"far" * 20}')))
        if rng.random() < .1:
            lines[-1] = '\tctx.r[5].u32 = 7;'
        lines.append('')
        labels = frozenset(i for i in range(1, len(lines)) if same.random() < .2)
        bodies[k][key] = recomp.Body(same.choice((None, 'OSInit', 'fn_80003500 calls\nPPC_GEN_FUNC(x)')), labels,
                                     lines if as_lists else lazy(lines, labels))
        if same.random() < .1:
            rels[k].overrides[key] = same.choice(('GXInit', 'OSInit'))
        if same.random() < .1:
            rels[k].hooks[key] = (('before_it',), (), same.choice((None, 'instead_of_it')))
        if return_points and module is None and same.random() < .5:
            rels[k].return_points.add(key + 4 * same.randrange(len(lines)))
    if return_points:       # (with modules the generator can't have return points)
        g.groups = [x for x in g.groups if '_m_' not in x[0]]
    return g, bodies


def files_of(g, bodies, folder, per_file):
    if len(g.rels) > 1:
        g.share_modules(bodies)
    with unittest.mock.patch.object(recomp, 'REGIONS', [r.region for r in g.rels]), unittest.mock.patch('builtins.print'):
        g.write(bodies, folder, per_file)
    found = {}
    for where, _, names in os.walk(folder):
        for n in names:
            with open(os.path.join(where, n), encoding='utf-8', newline='') as f:
                found[os.path.relpath(os.path.join(where, n), folder).replace(os.sep, '/')] = f.read()
    return found


class Files(unittest.TestCase):
    def check(self, files):
        """The generated files against a search of their finished text."""
        declared = re.findall(r'PPC_HOST_OVERRIDE\(ovr_(\w+)\)', files['ppc_recomp.h'])
        hooks = re.findall(r'^extern "C" void (\w+)\(', files['ppc_recomp.h'], re.M)
        decls = files['ppc_recomp.h'].split(f'namespace {recomp.NS} {{\n', 1)[1].splitlines(True)[:-1]
        cost = {}
        for name, text in files.items():
            if not re.fullmatch(r'ppc_recomp\.\w+\.cpp', name):
                continue
            head, _, rest = text.partition(f'\nnamespace {recomp.NS} {{\n\n')
            body, _, code = rest.partition('\n\n') if not rest.startswith('\n') else ('', '', rest[1:])
            body += '\n' if body else ''
            code = code[:-len(f'}}   // namespace {recomp.NS}\n')]
            called = set(re.findall(r'\bfn_\w+', code))
            self.assertEqual(body, ''.join(d for d in decls if called & set(re.findall(r'PPC_GEN_FUNC\((\w+)\)', d))), name)
            ovrs = set(re.findall(r'\bovr_(\w+)', body + code)) & set(declared)
            if 'PPC_STACK_SWITCH(' in code:
                ovrs.add('GameStackSwitch')
            want = [f'PPC_HOST_OVERRIDE(ovr_{n});\n' for n in sorted(ovrs)]
            want += [f'extern "C" void {n}(PPCContext& ctx, uint8_t* base);\n' for n in sorted(hooks) if re.search(rf'\b{n}\b', body + code)]
            self.assertEqual(head, '#include "ppc_recomp_base.h"\n\n' + ''.join(want), name)
            starts = [m.start() for m in re.finditer(r'^PPC_GEN_FUNC\(', code, re.M)] + [len(code)]
            cost[name] = sum((b - a) ** 2 for a, b in zip(starts, starts[1:]))
        order = [n for n in files['sources.txt'].split() if n in cost]
        self.assertEqual(sorted(order), sorted(cost))
        self.assertEqual([cost[n] for n in order], sorted(cost.values(), reverse=True))
        return len(cost)

    def test_noted_is_what_a_search_finds(self):
        several = 0
        for seed in range(24):
            with tempfile.TemporaryDirectory() as folder:
                g, bodies = program(seed, 1 + seed % 3, return_points=seed % 4 == 3)
                files = files_of(g, bodies, os.path.join(folder, 'a'), 200)
                several += self.check(files) > 2
                g, bodies = program(seed, 1 + seed % 3, as_lists=True, return_points=seed % 4 == 3)
                self.assertEqual(files_of(g, bodies, os.path.join(folder, 'b'), 200), files, f'seed {seed}')
        self.assertGreater(several, 5)

    def test_huge_functions_are_not_optimized(self):
        entries, labels = ['\tint a;'] + ['\ta++;'] * 40, frozenset((3,))
        with unittest.mock.patch.object(recomp.Generator, 'HUGE_FUNCTION', 30):
            for some in entries, lazy(entries, labels):
                pieces, start = recomp.Generator.func_pieces('fn_80003100', 'a name', labels, some)
                text = ''.join(pieces)
                self.assertEqual(text.index('PPC_GEN_FUNC('), start)
                self.assertTrue(text.startswith('#if defined(__clang__)\n#pragma clang optimize off\n#endif\n// a name\n'))
                self.assertTrue(text.endswith('}\n#if defined(__clang__)\n#pragma clang optimize on\n#endif\n'))

    def test_unchanged_files_are_left_alone(self):
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, 'deep', 'a.cpp')
            self.assertTrue(recomp.write_if_changed(path, 'one\n'))
            os.utime(path, (1, 1))
            self.assertFalse(recomp.write_if_changed(path, ['on', 'e\n']))
            self.assertEqual(os.path.getmtime(path), 1)
            for other in 'two\n', 'one\r\n', '\u00e9\n', '':
                self.assertTrue(recomp.write_if_changed(path, other))
                with open(path, 'rb') as f:
                    self.assertEqual(f.read(), other.encode())


class Program:
    def __init__(self, words, at):
        self.sections = [Section('text', 0, 0, at, struct.pack(f'>{len(words)}I', *words))]

    def read32(self, a):
        s = self.sections[0]
        return struct.unpack_from('>I', s.data, a - s.addr)[0] if s.addr <= a < s.end else None


class Questions(unittest.TestCase):
    def test_unwinders(self):
        yes = 0
        for seed in range(60):
            rng, base = random.Random(seed), 0x80003100
            count = rng.choice((1, 5, 40))
            starts = [base + 16 * i for i in range(count)]
            on_r1 = lambda op, rest: op << 26 | 1 << 21 | 1 << 16 | rest
            word = lambda a: rng.choice((
                on_r1(14, 16), on_r1(14, 0xFFF0), on_r1(37, 0xFFF0), on_r1(31, 183 << 1),      # (pops a frame, makes one: three ways)
                *(19 << 26 | 20 << 21 | xo << 1 for xo in (16, 528, 50)), *[24 << 26] * 3,
                18 << 26 | (rng.choice(starts) - a) & 0x03FFFFFC | (rng.random() < .1),
                16 << 26 | 12 << 21 | (rng.choice(starts) - a) & 0xFFFC, 18 << 26 | rng.choice(starts) & 0x03FFFFFC | 2))
            dol = Program([word(base + 4 * i) for i in range(4 * count)], base)
            funcs = [{'start': a, 'end': a + rng.choice((16, 16, 16, 8))} for a in starts]
            funcs[-1]['end'] += rng.choice((0, 32))      # (past the program's end)
            besides = {a: 'OSLoadContext' for a in starts if rng.random() < .1}
            for through in False, True:
                want = recomp.find_unwinders(dol, funcs, through) - set(besides)
                asked = recomp.Unwinders(dol, funcs, through, besides)
                order = rng.sample(starts, count) + [base + 4, 0]
                self.assertEqual({a for a in order if a in asked}, want, f'seed {seed}')
                yes += len(want)
        self.assertGreater(yes, 100)

    def test_unwinders_at_the_end_of_a_long_way(self):
        base, count = 0x80003100, 300
        dol = Program([18 << 26 | 4] * (count - 2) + [0x38210010, 0x4E800020], base)     # (each goes on into the next)
        funcs = [{'start': base + 4 * i, 'end': base + 4 * i + 4} for i in range(count - 2)] + [{'start': base + 4 * (count - 2), 'end': base + 4 * count}]
        asked = recomp.Unwinders(dol, funcs)
        self.assertEqual({f['start'] for f in funcs if f['start'] in asked}, recomp.find_unwinders(dol, funcs))
        self.assertIn(base, asked)

    def test_linker_filled_of_one_function(self):
        base = 0x81000000
        unit = types.SimpleNamespace(dol=Program([0x60000000] * 64, base), overrides={}, probes={}, patches={},
                                     patch_sites={base + 0x24}, dyn={base + 4 * i: 'imm' for i in range(0, 64, 3)})
        for start, end in (base, base + 0x100), (base + 0x20, base + 0x34), (base + 0x20, base + 0x20):
            gen = recomp.FuncGen(unit, {'start': start, 'end': end})
            sites = {base + 0x24} - unit.dyn.keys()
            self.assertEqual(gen._lr_jump_skip(), {a for a in unit.dyn.keys() | sites if start <= a < end})

    def test_in_main(self):
        release = recomp.Release.__new__(recomp.Release)
        for seed in range(30):
            rng = random.Random(seed)
            release.main_funcs = [(a, a + rng.randrange(40)) for a in (rng.randrange(200) for _ in range(rng.choice((0, 1, 9))))]
            inside = release._in_main()
            for a in range(-1, 260):
                self.assertEqual(inside(a), any(s <= a < e for s, e in release.main_funcs), (seed, a))

    def test_staged_json_is_read_once(self):
        with tempfile.TemporaryDirectory() as folder:
            for text, want in (None, {}), ('{"mods": [1]}', {'mods': [1]}):
                release = recomp.Release.__new__(recomp.Release)
                release.region = types.SimpleNamespace(out=lambda *names: os.path.join(folder, names[-1]))
                if text:
                    with open(os.path.join(folder, 'staged.json'), 'w', encoding='utf-8') as f:
                        f.write(text)
                self.assertEqual(release.staged_info(), want)
                self.assertIs(release.staged_info(), release.staged_info())


if __name__ == '__main__':
    unittest.main()
