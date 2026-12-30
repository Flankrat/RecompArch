# SPDX-License-Identifier: GPL-3.0-or-later
"""The build kit's own project files (tools/stage_build_kit.py): only what a player's PC compiles a game's
code with, no code that decrypts or handles keys, and a kit that still builds. The kit is staged into a
folder of its own and used from there, so a file that is missing in it fails here.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import contextlib
import io
import os
import re
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ROOT = os.path.dirname(TOOLS)
sys.path.insert(0, TOOLS)
import build_game_dll  # noqa: E402
import build_rom_code  # noqa: E402
import code_stamp  # noqa: E402
import stage_build_kit as kit  # noqa: E402


def read(rel, root=ROOT):
    with open(os.path.join(root, *rel.split('/')), encoding='utf-8', errors='replace') as f:
        return f.read()


def llvm_folder():
    try:
        llvm = build_game_dll.find_llvm(None)
    except SystemExit:
        return None
    linker = 'lld-link' if os.name == 'nt' else 'ld.lld'
    return llvm if all(os.path.exists(build_game_dll.tool(llvm, t)[1]) for t in ('clang', linker)) else None


LLVM = llvm_folder()


class NoKeyCodeTest(unittest.TestCase):
    def test_nothing_in_the_kit_decrypts_or_handles_keys(self):
        files = kit.kit_files()
        self.assertEqual([(rel, kit.key_code(rel, read(rel))) for rel in files if kit.key_code(rel, read(rel))], [])
        # said once more without key_code: the folder that has all of it, and the consoles that aren't in the program
        # (of a console's folder only what its entry in build_rom_code.CORES names, which its games are compiled with)
        listed = {f for c in build_rom_code.CORES.values() for f in c['files']}
        for rel in files:
            self.assertFalse(rel.startswith(('runtime/install/', 'runtime/update/', 'runtime/ios/')), rel)
            self.assertFalse(rel not in listed and rel.startswith((
                'runtime/psp/', 'runtime/ps2/', 'runtime/ps3/', 'runtime/vita/', 'runtime/cafe/', 'runtime/n3ds/', 'runtime/nds/',
                'runtime/saturn/', 'runtime/dreamcast/')), rel)

    def test_the_known_key_code_is_recognised(self):
        # the program's own decryption and key code, by what it does: under a name that says nothing, as a
        # new console's might come. (psp_sha1.cpp is a checksum only)
        there = [p for p in kit.tracked('runtime/install/psp_decrypt', 'runtime/install/psp_npdrm') if p.endswith(('.c', '.cpp', '.slots.inc'))]
        there += ['runtime/install/' + n for n in ('player_key.cpp', 'player_key.h', 'player_key_named.cpp', 'key_setup.cpp', 'wii_key.cpp',
                                                   'xex_plain.cpp', 'psp_plain.cpp', 'psp_save_crypt.cpp')]
        self.assertGreater(len(there), 15)
        self.assertEqual([p for p in there if not p.endswith('psp_sha1.cpp') and not kit.key_code('runtime/x/file.cpp', read(p))], [])
        self.assertEqual([p for p in there if not kit.key_code(p, '')], [p for p in there if p.endswith(('/bn.c', '/ec.c')) and not kit.key_code(p, '')])

    def test_what_a_game_is_compiled_with_is_this(self):
        # Pinned: a header that starts to include another one brings it into every player's kit. Look at the
        # new file, then add it here. (The small consoles' files are a list already, build_rom_code.CORES)
        listed = {f for c in build_rom_code.CORES.values() for f in c['files']}
        dsp = 'runtime/audio/dsp_lle/'
        self.assertEqual(sorted(f for f in kit.kit_files() if f.startswith('runtime/') and f not in listed), sorted({
            *(f'runtime/cpu/{n}' for n in ('cpu_fma3.h', 'game_dll_stack_probe.h', 'game_dll_support.cpp', 'hot_dll_support.cpp',
                                           'interp/FloatRules.h', 'ppc_context.h', 'recomp_hooks.h')),
            *(f'{dsp}aot/dll_shim/{n}' for n in ('Common/Assert.h', 'Common/CommonTypes.h', 'Common/Logging/Log.h', 'Core/DSP/DSPCore.h',
                                                 'dsp_dll_interp.h')),
            *(f'{dsp}Core/DSP/Interpreter/DSPInt{n}' for n in (
                'Arithmetic.inl', 'Branch.inl', 'CCUtil.h', 'ExtOps.inl', 'Helpers.inl', 'Inline.h', 'LoadStore.inl', 'Misc.inl',
                'Multiplier.inl', 'Tables.cpp', 'Util.h', 'erpreter.h')),
            dsp + 'aot/dsp_aot_view.h', dsp + 'Core/DSP/DSPCommon.h', dsp + 'Core/DSP/DSPCoreDefs.h', dsp + 'Core/DSP/DSPTables.cpp',
            'runtime/dolphin_game_flags.inc', 'runtime/family/family.h'} - listed))   # (a console may list one of these too)

    def test_a_name_or_a_text_is_enough(self):
        for rel in ('runtime/x/PrxDecrypter.cpp', 'runtime/x/npdrm.cpp', 'runtime/x/a.cpp.slots.inc', 'runtime/x/ps3_key_names.inc',
                    'runtime/x/n3ds_plain.cpp', 'runtime/x/ps3_aes.h', 'runtime/x/AES.c', 'runtime/x/player_key.h'):
            self.assertIsNotNone(kit.key_code(rel, ''), rel)
        self.assertIsNotNone(kit.key_code('runtime/x/reader.cpp', 'void f() { AES_cbc_decrypt(a, b); }'))
        self.assertIsNotNone(kit.key_code('runtime/x/reader.cpp', 'return Xex_Decrypt (data);'))
        for text in ('static const uint8_t s_box[256] = { 0x63, 0x7C, 0x77, 0x7B, 0xF2, 0x6B, 0x6F };', 'x = [82, 9, 106, 213, 48, 54, 165]',
                     'T0[] = { 0xc66363a5U, 0xf87c7c84U, 0xee777799U };', 'KEY_SLOT("made_up", k, 16)', 'if (PlayerKey_Have(k)) return;',
                     'int v = PspDecryptedSize;', 'x = _mm_aesdec_si128(x, k);', 'k = _mm_aeskeygenassist_si128(k, 1);',
                     'x = vaesdq_u8(x, k);', 'mbedtls_aes_crypt_cbc(&c, 0, n, iv, a, b);', 'aesdec xmm0, xmm1'):
            self.assertIsNotNone(kit.key_code('runtime/x/reader.cpp', text), text)
        self.assertIsNotNone(kit.key_code('tools/x.py', "import aes\ndata = aes.decrypt(key, data)"))
        self.assertIsNone(kit.key_code('tools/x.py', "print('the game is encrypted')  # decrypts nothing"))
        for rel in ('runtime/cpu/ppc_context.h', 'runtime/input/hotkeys.h', 'runtime/x/monkey.cpp'):
            self.assertIsNone(kit.key_code(rel, 'int plain, caesar, key; // the key of a table, never decrypted\n/* AES */ int x[] = { 1, 99, 124 };'), rel)

    def test_the_packaging_stops_at_one(self):
        # ways one could get in: put on the list, or included by a header a game is compiled with
        with tempfile.TemporaryDirectory() as dest:
            with mock.patch.object(kit, 'RUNTIME_READ', (*kit.RUNTIME_READ, 'runtime/install/wii_key.cpp')):
                with self.assertRaisesRegex(SystemExit, 'wii_key.cpp would be in the kit'):
                    kit.stage_project_files(dest)
            self.assertEqual(os.listdir(dest), [])
            more = (('runtime/install/xex_plain.cpp',), ('runtime',))
            with mock.patch.object(kit, 'RUNTIME_SOURCES', (*kit.RUNTIME_SOURCES, more)):
                with self.assertRaisesRegex(SystemExit, 'would be in the kit'):
                    kit.stage_project_files(dest)


class KitFilesTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        cls.addClassCleanup(tmp.cleanup)
        cls.dir = os.path.join(tmp.name, 'kit')
        with contextlib.redirect_stdout(io.StringIO()):
            try:
                cls.files = kit.stage_project_files(cls.dir)
            except SystemExit as e:   # (which would end the whole test run)
                raise AssertionError(e) from e
        # (before the other tests build in it)
        cls.there = {os.path.relpath(os.path.join(d, f), cls.dir).replace(os.sep, '/') for d, _, names in os.walk(cls.dir) for f in names}

    def run_kit(self, script, *args):
        env = {k: v for k, v in os.environ.items() if k not in ('RECOMP_WORK', 'RECOMP_LLVM_DRIVER')}
        r = subprocess.run([sys.executable, os.path.join(self.dir, 'tools', script), *args], capture_output=True, text=True,
                           cwd=self.dir, env=env)
        self.assertEqual(r.returncode, 0, f'{script}: {r.stdout[-2000:]}{r.stderr[-3000:]}')
        return r.stdout

    def test_what_is_there_is_what_is_listed(self):
        self.assertEqual(self.there - {code_stamp.KIT_LIST}, set(self.files))
        self.assertEqual(code_stamp.kit_files(self.dir), set(self.files))

    def test_same_stamps_as_the_program(self):
        # the program compares a library with the table made from the whole source: a kit that gave another
        # stamp would have every game built again and again
        self.assertEqual(code_stamp.scan_overrides(self.dir), code_stamp.scan_overrides(ROOT))
        self.assertGreater(len(code_stamp.scan_overrides(self.dir)), 50)
        self.assertEqual(code_stamp.cpp_table(self.dir), code_stamp.cpp_table(ROOT))
        for core in build_rom_code.CORES:
            self.assertEqual(build_rom_code.stamp(core, self.dir), build_rom_code.stamp(core))

    def test_every_script_starts(self):
        # (each imports what it needs, from the kit alone)
        scripts = [os.path.basename(f)[:-3] for f in self.files if re.fullmatch(r'tools/\w+\.py', f)]
        self.run_kit_code('import ' + ', '.join(scripts))
        for name in kit.PROGRAM_SCRIPTS:
            self.run_kit(name + '.py', '--help')

    def run_kit_code(self, code):
        r = subprocess.run([sys.executable, '-c', f'import sys; sys.path.insert(0, {os.path.join(self.dir, "tools")!r}); {code}'],
                           capture_output=True, text=True, cwd=self.dir, env={**os.environ, 'RECOMP_GAME': 'melee'})
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        return r.stdout

    def test_the_program_starts_only_scripts_of_the_kit(self):
        text = read('runtime/cpu/game_build.cpp')
        for name in set(re.findall(r'"tools" / "(\w+\.py)"', text)):
            self.assertIn('tools/' + name, self.files)

    def test_what_the_scripts_read_of_the_runtime(self):
        self.assertTrue(self.run_kit_code('import dsp_recomp as d; print([len(t) for t in d.load_tables()], len(d.flag_setters()))')
                        .startswith('[125, 25, 230]'))
        # (every data file a script's own text names, and the folder it looks for it in)
        for rel in code_stamp.GEN_DATA:
            self.assertIn(rel, self.files)
        named = set()
        for rel in self.files:
            if re.fullmatch(r'tools/\w+\.py', rel):
                named |= set(re.findall(r"'data', '([\w.]+)'", read(rel, self.dir)))
        self.assertGreater(len(named), 3)
        self.assertEqual({f'tools/data/{n}' for n in named} - set(self.files), set())

    def test_the_xbox_cores_family_header(self):
        # cores/x360 and cores/xbox look into runtime/family only: every header there that they include is in the kit
        headers = {os.path.basename(p): p for p in kit.tracked('runtime/family') if p.endswith('.h')}
        used = set()
        for rel in kit.tracked('cores/x360', 'cores/xbox', 'recipes/x360', 'recipes/xbox'):
            if rel.endswith(('.h', '.c', '.cpp', '.in')) and '/toolkit/' not in rel:
                used |= {headers[n] for n in re.findall(r'#\s*include\s*"([^"]+)"', read(rel)) if n in headers}
        self.assertIn('runtime/family/family.h', used)
        self.assertEqual(used - set(self.files), set())

    def test_an_older_kit_leaves_nothing_behind(self):
        with tempfile.TemporaryDirectory() as dest:
            for rel in ('runtime/install/old_decrypt.cpp', 'tools/recomp.py', 'mine/keep.txt'):
                os.makedirs(os.path.dirname(os.path.join(dest, rel)), exist_ok=True)
                with open(os.path.join(dest, rel), 'w') as f:
                    f.write('old')
            with open(os.path.join(dest, code_stamp.KIT_LIST), 'w') as f:
                f.write('runtime/install/old_decrypt.cpp\ntools/recomp.py\n../outside.txt\n')
            with contextlib.redirect_stdout(io.StringIO()):
                kit.stage_project_files(dest)
            self.assertFalse(os.path.exists(os.path.join(dest, 'runtime', 'install')))
            self.assertNotEqual(read('tools/recomp.py', dest), 'old')
            self.assertEqual(read('mine/keep.txt', dest), 'old')   # (not the kit's: a player's own)

    # ---- the kit builds: a GameCube / Wii game's library, a piece of one, recompiled DSP microcode, a hook
    @unittest.skipUnless(LLVM, 'no clang and lld here')
    def test_a_stand_in_game_library(self):
        for target, suffix in ((None, '.dll' if os.name == 'nt' else '.so'), ('android', '.so')):
            with self.subTest(target=target or 'this computer'):
                gen = os.path.join(self.dir, 'generated', f'stand_in_{target}')
                os.makedirs(os.path.join(gen, 'dsp'))
                with open(os.path.join(gen, 'ppc_regions.cpp'), 'w') as f:
                    f.write('#include "ppc_context.h"\n'
                            'extern "C" const PPCRegionCode* const g_ppcGameCodes[] = { nullptr };\n'
                            'extern "C" const PPCHostOverride g_ppcHostOverrides[] = { { nullptr, nullptr } };\n')
                with open(os.path.join(gen, 'hook.cpp'), 'w') as f:
                    f.write('#include "recomp_hooks.h"\nint stand_in_hook;\n')
                code = os.path.join(gen, 'ucode.bin')
                with open(code, 'wb') as f:   # (made up: nop, loads, an addition, halt)
                    f.write(bytes.fromhex('0000 0098 1234 0099 5678 4c00 0021 0021'.replace(' ', '')))
                self.run_kit('dsp_recomp.py', code, '--base', '0', '--name', 'made_up', '--out',
                             os.path.join(gen, 'dsp', 'ucode.cpp'))
                with open(os.path.join(gen, 'sources.txt'), 'w') as f:
                    f.write('ppc_regions.cpp\nhook.cpp\ndsp/ucode.cpp\n')
                with open(os.path.join(gen, 'stamp.txt'), 'w') as f:
                    f.write('0123456789abcdef\n')
                out = os.path.join(self.dir, 'game_code', f'stand_in_{target}{suffix}')
                self.run_kit('build_game_dll.py', '--game', 'stand_in', '--generated', gen, '--out', out, '--llvm', LLVM,
                             *(['--target', target] if target else []))
                with open(out, 'rb') as f:
                    data = f.read()
                self.assertIn(b'RecompGame_Init', data)
                self.assertIn(b'gen:0123456789abcdef lib:' + code_stamp.lib_part(ROOT).encode(), data)

    @unittest.skipUnless(LLVM, 'no clang and lld here')
    def test_a_piece_of_a_game(self):
        # (runtime/cpu/hot_dll_support.cpp, as tools/hot_entry.py builds it)
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as d:
            src, out = os.path.join(d, 'piece.cpp'), os.path.join(d, 'piece' + ('.dll' if os.name == 'nt' else '.so'))
            with open(src, 'w') as f:
                f.write('#include "ppc_context.h"\nstatic void fn(PPCContext&, uint8_t*) {}\n'
                        'extern "C" const PPCFunc g_ppcHotFunc = fn;\nextern "C" const uint32_t g_ppcHotCode[4] = { 0, 0, 0, 0 };\n'
                        'extern "C" const PPCHostOverride g_ppcHostOverrides[] = { { nullptr, nullptr } };\n')
            target = 'windows' if os.name == 'nt' else 'linux'
            self.run_kit_code(f'import hot_entry; hot_entry.build({src!r}, {out!r}, {d!r}, {target!r}, {LLVM!r})')
            self.assertGreater(os.path.getsize(out), 1000)

    # ---- the small consoles, with the test programs of their own tests
    @unittest.skipUnless(LLVM, 'no clang and lld here')
    def test_the_small_consoles(self):
        sys.path.insert(0, os.path.join(TOOLS, 'tests'))
        for folder in ('nes_test', 'nds_test'):
            sys.path.insert(0, os.path.join(TOOLS, folder))
        import make_code
        import make_machine
        import make_programs
        import test_build_rom_code as rom_test
        import test_md_recomp
        with open(os.path.join(TOOLS, 'nds_test', 'programs.inc'), encoding='utf-8') as f:
            nds = make_programs.rom('pic3d', *make_code.programs(f.read())['pic3d'])
        roms = {'core_gb': rom_test.program(), 'core_ps1': rom_test.playstation_program(), 'core_md': test_md_recomp.game(),
                'core_nes': make_machine.game(), 'core_nds': nds}
        # (made in a process of their own: some of these files have the same names as those above)
        for core, folder, program in (('core_gba', 'gba_test', 'family_programs.plain()'), ('core_snes', 'snes_test', 'make_family.family_game()[0]'),
                                      ('core_vb', 'vb_test', 'make_family.family_game()[0]'), ('core_saturn', 'saturn_test', 'random_sh2.program_file(3)')):
            r = subprocess.run([sys.executable, '-c', f'import sys; sys.path[:0] = sys.argv[1:]; import {program.split(".")[0]}; sys.stdout.buffer.write({program})',
                                os.path.join(TOOLS, folder), TOOLS], stdout=subprocess.PIPE, check=True)
            roms[core] = r.stdout
        # (a console that isn't here: its own test builds in the checkout, where build_rom_code.py stops when
        # its list, which is what the kit gets, lacks a header)
        for core, data in roms.items():
            if build_game_dll.host_target() not in build_rom_code.CORES[core].get('targets', (build_game_dll.host_target(),)):
                continue   # (the DS on macOS: its games play interpreted there)
            with self.subTest(core=core):
                rom = os.path.join(self.dir, core + '.bin')
                with open(rom, 'wb') as f:
                    f.write(data)
                out = os.path.join(self.dir, 'game_code', core + ('.dll' if os.name == 'nt' else '.so'))
                self.run_kit('build_rom_code.py', '--core', core, '--rom', rom, '--out', out, '--llvm', LLVM)
                with open(out, 'rb') as f:
                    self.assertIn(build_rom_code.stamp(core).encode(), f.read())

    @unittest.skipUnless(LLVM, 'no clang and lld here')
    def test_an_update_with_older_files(self):
        """The files of an update can be older than the objects a player's PC made before it. Nothing of the old version may be left in the
        new library: here a header says another word, with its old date."""
        sys.path.insert(0, os.path.join(TOOLS, 'tests'))
        import test_build_rom_code as rom_test
        rom, work = os.path.join(self.dir, 'update.bin'), os.path.join(self.dir, 'update')
        header = os.path.join(self.dir, 'runtime', 'retro', 'retro_abi.h')
        with open(rom, 'wb') as f:
            f.write(rom_test.program())
        with open(header, encoding='utf-8') as f:
            text = f.read()
        date = os.stat(header)

        def put(more):
            with open(header, 'w', encoding='utf-8', newline='\n') as f:
                f.write(text + more)
            os.utime(header, ns=(date.st_atime_ns, date.st_mtime_ns))
        self.addCleanup(put, '')
        for n, word in enumerate(('the first version', 'the second version')):
            put(f'#ifndef WORD\n#define WORD\nstatic const char s_word[] __attribute__((used)) = "{word}";\n#endif\n')
            out = os.path.join(self.dir, 'game_code', f'update{n}' + ('.dll' if os.name == 'nt' else '.so'))
            log = self.run_kit('build_rom_code.py', '--core', 'core_gb', '--rom', rom, '--out', out, '--work', work, '--llvm', LLVM)
            self.assertIn('compiling 3 of 3 files', log)
            with open(out, 'rb') as f:
                data = f.read()
            self.assertEqual([w in data for w in (b'the first version', b'the second version')], [n == 0, n == 1])


if __name__ == '__main__':
    unittest.main()
