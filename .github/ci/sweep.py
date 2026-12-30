#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The tests of every console on Linux, built with the compiler's checkers (.github/workflows/sweep.yml).

  sweep.py plan  FOLDER          what is tested, from the environment (below); writes FOLDER/plan.json and the jobs' matrix
  sweep.py run   FOLDER PART     one part: set-up, configure, build, tests, sorting. Writes FOLDER/result-PART.json; exit 1 for a new fault
  sweep.py table FOLDER RESULTS  the table of all parts and all faults; exit 1 when there is a new fault or a part has no result

Settings of plan:
  SWEEP_REF      a branch or commit of this repository (default: main)
  SWEEP_CHECKS   address (with undefined behaviour), thread, or both (default)
  SWEEP_PARTS    only these parts: hub small consoles n3ds program python (default: all)
  SWEEP_ONLY     only these tests: config_test save_file_test test_dreamcast ... (default: all of the parts)
At home: SWEEP_NO_SETUP=1 leaves out what installs packages.

What the tests are, and how they are split, comes from parts.py beside this file and from ci.yml. The checkers' flags go in through
CFLAGS, CXXFLAGS and LDFLAGS, so that the libraries built along have them too; the Python tests that build C++ get a compiler of the
same name that adds them (compiler()). Each report goes into a file of its own (log_path), also from programs a test starts itself, so
a test that passes can still have a fault. A checker goes on after a report where it can.

The repository is public and so are these logs. A report of the kind that could let a prepared file run code (memory written outside
its place, used after it was given back, a jump into nowhere) is only counted here, without the test's name or the place: whoever
maintains this repeats that part on a machine of their own, where the reports lie in FOLDER/reports-PART.
A test that fails beside such a report, or that a signal ended, is published only as HELD_TEST: no name, no log, no other report of it,
and the tests that passed are then only counted too, or the one that is missing would be the one. So don't start this at GitHub with
SWEEP_ONLY for a single test that is suspected of such a fault: the run's own page says which test was asked for.
"""
import collections
import json
import os
import re
import shutil
import signal
import sys
import time
import traceback
from pathlib import Path

import parts

CHECKS = {
    # (Left out of the undefined-behaviour checker: vptr needs run-time type information, which parts of the build turn off, and
    # function complains about C code that calls through a differently written type, harmless on every system we build for.)
    'address': ['-fsanitize=address,undefined', '-fno-sanitize=vptr,function', '-fsanitize-recover=all'],
    'thread': ['-fsanitize=thread'],
}
ALWAYS = ['-fno-omit-frame-pointer', '-g1']
GROUPS = {'hub': ['hub'], 'small': ['small'], 'consoles': ['wiiu', 'sony'], 'n3ds': ['n3ds'], 'program': ['program']}
# Steps that are not run, with the reason; every step of ci.yml is either run or named in the table
LEFT_OUT = [
    (r'xbox|x360|Xbox|ReXGlue', 'the Xbox cores are built by projects of their own, which these flags do not reach'),
    (r'^Standalone builds|^Stand-in|^Kinect driver', 'only looks whether something builds, no test runs'),
]
# What may be reported without being a fault: (checker, pattern in the report's first line, reason). Every line needs a reason.
OTHERS = r'/(_deps|mesen-\w+|blastem-\w+|ppsspp-[\w-]+|melonds|mednafen)/[^:]*:'    # emulators' own code that we build
KNOWN = [
    ('address', r'runtime error: left shift of', 'a number shifted so that its sign changes or bits fall off the top: C++20 says what comes out, and '
                                                 'clang does the same in C'),
    ('address', OTHERS + r'.*runtime error: (load of|store to) misaligned address', 'an emulator reads one number across a boundary: the processors '
                                                                                 'we build for (x86-64, ARM64) do that in hardware'),
    ('address', OTHERS + r'.*null pointer passed as argument', 'an emulator copies or fills nothing (length 0) at no place: nothing is touched'),
    ('address', OTHERS + r'.*applying non-zero offset', 'an emulator counts on from no place, only to compare the result: nothing is read there'),
    ('address', r'/sameboy-\w+/Core/display\.c:1203:.* out of bounds', "SameBoy counts a sprite's place out before it asks whether that is on the "
                                                                       'picture, and leaves when it is not: nothing is read or written there'),
    ('address', r'/mgba-src/src/gba/core\.c:726:.* not a valid value for type .bool', 'mGBA names a number it has not set, only to tell the compiler '
                                                                                      'that it may stay unused: nothing depends on it'),
    ('address', r'/Core/PCE/PceVdc\.cpp:\d+:.*index -\d+ out of bounds.*bool', 'Mesen adds the 32 places that lie left of the picture after the sprite\'s own '
                                                                               'place, which begins at -32: the sum is inside, at the right end too (1055 of 1056)'),
    ('address', r'/blastem-\w+/vdp\.c:\d+:.*index -1 out of bounds.*fifo_entry', 'BlastEm works the place out before it asks whether there is one, and uses it '
                                                                                'only then'),
    ('address', r'/xdelta3[\w-]*\.[ch]:.*member access within null pointer', 'xdelta3 works out where a list begins from a pointer to its first '
                                                                             'entry, also for an empty list: nothing is read there'),
    ('address', r"runtime/family/family_core\.cpp:\d+:.*load of value 42, which is not a valid value for type 'RaSettingType'", 'recomparch_family_test gives '
     'a kind of setting that does not exist (42), to see that it is refused'),
    ('address', r'xbox_renderer_harness\.cpp:', 'test_xbox_renderer_default plants this fault itself, to see that it is noticed'),
    ('thread', r'signal-unsafe call(.|\n)* (runtime/platform/linux/crash|tools/hub_pipe_test/main)\.cpp', 'the crash report is written inside the signal '
               'handler, with a watchdog beside it: accepted in crash.cpp, the process ends right after'),
    ('thread', r'data race(.|\n)*(tools/save_guard_test/(.|\n)*\nglobal g_saveGuardFailCopy$|tools/saturn_test/(.|\n)*\nglobal g_saveFileFailClose$)',
               'the test changes its own switch (a disk that refuses) while the program runs; the program never sets it'),
    ('thread', r'data race(.|\n)*runtime/ps1/ps1_(machine|reader)\.c', "Beetle PSX's disc reader: a sector is copied without a lock, and its number, read "
               'again after the copy, says whether it was being changed (cdromif.c explains it); the checker does not know that way'),
    ('thread', r'data race\n(\S*/cpu/ppc_(context|espresso)\.h:\d+( and )?)+\n', "two of the console's own threads at one address of the console's "
               'memory, as its program wants it: one load or store on the PC, as there'),
    ('thread', r'data race(.|\n)*OS(Uninterruptible|Acquire)SpinLock', "a Wii U thread asks whether a lock is its own already: only it can write its own "
               'name there, so any other answer is right whenever it is read'),
    ('thread', r'data race\n\S*(Core/CoreTiming\.cpp|Core/HLE/sceIo\.cpp):\d+ and families/psp/', "PPSSPP's file thread reads the console's time and the "
               'sign to end without a lock: both only decide when its loop looks again, and it is waited for before anything goes away'),
    ('thread', r'data race\n(?=.*families/psp/compiled\.cpp).*(\n.*)*DirectoryFileSystem::ReadFile|data race\n(?=.*families/psp/compiled\.cpp).*families/psp/'
               r'game_folder\.h', "PPSSPP's file thread puts a file into the console's memory while the console runs on, as its own drive does"),
    ('thread', r'data race\n(\S*tools/ps3_run/main\.cpp:\d+( and )?)+\n', "inside the graphics driver (Mesa's, software), which is not built with the checker: "
               'the checker does not see how its threads wait for each other'),
    ('thread', r'data race\n\S*invoke\.h:\d+ and families/psp/psp_base\.cpp:', "PPSSPP's start says that it is through without a lock: its thread is "
               'waited for before what it made is used'),
]
# Tests that fail with a checker and why that is no fault: (checker, test, what may fail in it, reason). Anything else that fails counts
EXPLAINED = [
    ('', 'test_ps2_vu_translate', r'test_two_builds_in_one', 'it counts the names in the compiled code, and the checker adds some'),
    ('address', 'test_cafe_game_calls', r'test_the_pc_has_no_file_handles_left', 'it uses up all file handles, and the checker needs one'),
    ('thread', 'recomparch_locked_test', r'\(locked games, \d+ checks, 1 failed\)', 'it counts memory that is given back with an operator delete of its own, '
     'and the checker has one too'),
    ('thread', 'recomparch_save_guard_test', r'Number\(game / "saves"\) == -1|!told\.empty\(\) && Number\(told\) >= 1|Number\(Copies\(game\) / "newest"\) == Number\(told\)|'
     r'NextStart\(game\)\.string\(\)\.find\("moved"\) != std::string::npos', 'its made-up game must crash within 0.35 s of a save\'s begin, and the slower '
     'program sees that begin too late'),
    ('thread', 'recomparch_ps1_family_test', r'and what there was of it is kept too \(slot \d\)', 'it wants one cut-off save beside the whole one, and the slower '
     'console leaves more of them in the 24 stops before'),
    ('thread', 'recomparch_saturn_machine_test', r'memory written without end: on the disk after 20 seconds \((\d{1,3}|10\d\d|1100) pictures\)',
     'it gives 30 s for 20 s of the console\'s time, which the slower console does not reach (more pictures than 1100: it did, and the save is missing)'),
    ('thread', 'test_dreamcast', r'test_machine', 'the console\'s own check has 300 s, too short for the slower program'),
    ('thread', 'test_dreamcast_family', 'time', 'it plays a console more than a hundred times: not through in the time a test has here'),
    ('', 'recomparch_nes_family_test', r'and did go on', 'it waits 2 s for the first save, too short for the slower program'),
]
# memory that is only read, or a number: the rest is held back
OPEN = re.compile(r'data race|lock-order-inversion|signal-unsafe|thread leak|destroy of a locked mutex|unlock of an unlocked|double lock|heap-use-after-free \(race\)|'
                  r'runtime error:|CHECK failed|out of memory|allocation-size-too-big|calloc-overflow|requested allocation size|'
                  r'unexpected memory mapping|failed to intercept', re.I)
HELD_UB = re.compile(r'out of bounds|insufficient space|unreachable|vtable|not a valid', re.I)
# What the log of a failed test says when a signal ended it or a program it started (Python's tests exit with 1 then, and the thread checker
# writes no report of a crash), or when a report went into the log itself. Rather too much than too little: this only decides what is public
CRASHED = re.compile(r"DEADLYSIGNAL|(Address|Thread|Memory|Leak|UndefinedBehavior)Sanitizer|: runtime error: |\bSIG(SEGV|BUS|ILL|FPE|ABRT|TRAP|SYS)\b|=== crash: |"
                     r"RecompArch crash report|Segmentation fault|Bus error|Illegal instruction|Floating.point exception|\bAborted\b|[Tt]race/breakpoint trap|"
                     r"Bad system call|core dumped|stack smashing|double free|free\(\): |malloc\(\): |realloc\(\): |munmap_chunk|corrupted (size|double-linked|top size|unsorted)|crashed or exited|"
                     r"^(?=.*(Error|returncode|exit|status|signal|code)).*(?<![\w.])(-([4-8]|11|31)|13[2-6]|139|159)(?![\w.])|^[-+ ]*-([4-8]|11|31)$", re.M)
HELD_TEST = 'one test failed, held back'
SECONDS = 2400


def names(text, allowed=None):
    found = [x for x in re.split(r'[\s,]+', text.strip()) if x]
    for x in found:
        if not parts.NAME.fullmatch(x) or allowed and x not in allowed:
            parts.stop(f'not a name that is known here: {x[:60]!r}')
    return found


def bare(name):
    return re.sub(r'^(recomparch_|test_)', '', name)


def plan(folder):
    ref = os.environ.get('SWEEP_REF', '').strip() or 'main'
    if not re.fullmatch(r'\w[\w./-]*', ref) or '..' in ref:
        parts.stop('not a branch or commit')
    commit = parts.git('rev-parse', '--verify', f'origin/{ref}^{{commit}}') if not re.fullmatch(r'[0-9a-f]{7,40}', ref) else parts.git('rev-parse', '--verify', ref + '^{commit}')
    parts.in_this_repository(commit)
    checks = os.environ.get('SWEEP_CHECKS') or 'both'
    checks = list(CHECKS) if checks == 'both' else names(checks, CHECKS)
    chosen = names(os.environ.get('SWEEP_PARTS', ''), [*GROUPS, 'python']) or [*GROUPS, 'python']
    only = {bare(x) for x in names(os.environ.get('SWEEP_ONLY', ''))}
    job = parts.jobs_of(commit)['linux']
    steps = [s for s in parts.split_steps(job)[3] if parts.wanted_step(s.get('if'), 'linux')]
    left, mine = [], collections.defaultdict(list)
    for s in steps:
        reason = next((why for pattern, why in LEFT_OUT if re.search(pattern, s['name'] + ' ' + s['run'].split('\n')[0])), None)
        if reason:
            left.append([s['name'], reason])
            continue
        group = parts.group_of_step(s)
        mine[next(p for p, g in GROUPS.items() if group in g)].append(s['name'])
    # Python tests that build C++ themselves
    files, built = parts.python_tests(commit)
    py = [f for f in files if f not in built and re.search(r'cxx_compiler|\bCXX\b', parts.git('show', f'{commit}:{parts.TESTS}/{f}.py'))]
    late = collections.defaultdict(list)
    for f in built:
        need = parts.PY_NEEDS.get(f, [f])
        if isinstance(need, list):
            late[next(p for p, g in GROUPS.items() if parts.group_of(need[0]) in g)].append(f)
    if only:
        mine = {p: [n for n in v if bare(n) in only] for p, v in mine.items()}
        late = {p: [n for n in v if bare(n) in only] for p, v in late.items()}
        py = [n for n in py if bare(n) in only]
        if missing := only - {bare(n) for v in [*mine.values(), *late.values(), py] for n in v}:
            parts.stop(f"no such test: {', '.join(sorted(missing))}")
    todo = []
    for check in checks:
        for p in chosen:
            row = {'id': f'{check}-{p}', 'check': check, 'system': 'linux', 'kind': 'py' if p == 'python' else 'cpp'}
            row.update({'py': py} if p == 'python' else {'steps': mine.get(p, []), 'py': late.get(p, [])})
            if row['py'] or row.get('steps'):
                todo.append(row)
    if not todo:
        parts.stop('nothing to test')
    folder.mkdir(parents=True, exist_ok=True)
    data = {'mode': 'sweep', 'what': f'{ref} ({commit[:10]})', 'commit': commit, 'jobs': {'linux': job}, 'parts': todo, 'left_out': left, 'ccache': 'none'}
    (folder / 'plan.json').write_text(json.dumps(data, indent=1), 'utf-8')
    if out := os.environ.get('GITHUB_OUTPUT'):
        with open(out, 'a', encoding='utf-8') as f:
            f.write(f"commit={commit}\nmatrix={json.dumps({'include': [{'id': p['id'], 'os': job['runner']} for p in todo]})}\n")
    for p in todo:
        print(p['id'] + ': ' + ', '.join(p.get('steps', []) + p['py']))


# ---- the reports ----
def reports_in(text):
    """one file can hold several reports"""
    cut = re.split(r'(?m)^(?=={2}\d+={2}ERROR: |WARNING: ThreadSanitizer|[^\n]{1,300}: runtime error: )', text)
    return [c for c in cut if re.match(r'==\d+==ERROR: |WARNING: ThreadSanitizer|[^\n]*: runtime error: ', c)]


def sort_report(check, text, root):
    """{key, title, place, held, known} of one report"""
    first = text.split('\n')[0]
    where = lambda x: re.sub(r'^.*?/(runtime|tools|cores|recipes|build)/', r'\1/', x.replace(root + '/', ''))
    frames = [(m[1], where(m[2])) for m in re.finditer(r'^\s+#\d+ (?:0x[0-9a-f]+ in )?(.+?) (/[^\s()]+?:\d+)(?::\d+)?(?= \(|$)', text, re.M)]
    ours = [f for f in frames if '/compiler-rt/' not in f[1] and not f[1].startswith('/')] or frames
    if m := re.match(r'(.*?:\d+):\d+: runtime error: (.*)', first):
        title, place = 'runtime error: ' + re.sub(r'0x[0-9a-f]+|-?\d+(\.\d+)?(e[+-]?\d+)?', 'N', m[2]), where(m[1])
        held = bool(HELD_UB.search(m[2]))
    else:
        m = re.search(r'(?:AddressSanitizer|ThreadSanitizer): ([^\n(]*)', first)
        title, place = m[1].strip() if m else first[:120], ours[0][1] if ours else '?'
        title = re.sub(r' on (unknown )?address.*| 0x[0-9a-f]+.*', '', title)
        if check == 'thread':   # (both sides of a race: the first frame of each stack)
            sides = []
            for part in re.split(r'\n\n', text)[:2]:
                seen = [where(x[1]) for x in re.finditer(r'^\s+#\d+ .+? (/[^\s()]+?:\d+)(?::\d+)?(?= \(|$)', part, re.M) if '/compiler-rt/' not in x[1]]
                sides.append(next((x for x in seen if not x.startswith('/')), seen[0] if seen else ''))
            place = ' and '.join(dict.fromkeys(sorted(filter(None, sides)))) or place
        # (only read, at a place in the code: a jump into nowhere has none)
        read = re.search(r'^READ of size|caused by a READ', text, re.M) and frames and not re.search(r'use-after|PC is at a non-executable', text)
        held = not (read or OPEN.search(first) and 'SEGV' not in first) or check == 'thread' and bool(re.search(r'use-after-free \(|use-after-free$|SEGV', first))
    shown = [f'{a[:120]} {b}' for a, b in ours[:8]]
    said = [first] if check == 'address' else [title, place]
    about = re.search(r"^\s*Location is (global) '([^'\n]+)'", text, re.M) if check == 'thread' else None   # (the variable a race is about)
    known = next((why for c, pattern, why in KNOWN if c == check and re.search(pattern, '\n'.join([*said, *shown, *([' '.join(about.groups())] if about else [])]))), None)
    # (the key tells apart what is treated differently: at one place there can be a read, which is public, and a write, which is not)
    key = f"{title} | {place}{' | held' if held else ''}{' | known' if known else ''}{' | ' + about[2] if about else ''}"
    return {'key': key, 'title': title[:200], 'place': place, 'held': held, 'known': known,
            'frames': shown}


class Sweep(parts.Part):
    def __init__(self, folder, name):
        super().__init__(folder, name)
        self.check, self.faults = self.part['check'], {}
        self.reports = folder / f'reports-{name}'
        self.reports.mkdir(exist_ok=True)
        self.flags = CHECKS[self.check] + ALWAYS
        self.kept = []   # the tests that are held back: their names stay in FOLDER/reports-PART

    def compiler(self):
        """a folder with the pinned compiler, whose clang and clang++ add the checker's flags, for the Python tests"""
        real, made = Path(self.env['LLVM_BIN']), self.tmp / 'checked' / 'bin'
        shutil.rmtree(made, ignore_errors=True)
        made.mkdir(parents=True)
        for f in real.iterdir():
            if f.name in ('clang', 'clang++'):
                # (not for game code, which stands alone, for other processors, or where only the text of the code is looked at)
                (made / f.name).write_text(f'''#!/bin/bash
for a in "$@"; do case "$a" in --target*|-target|-nostdlib*|-ffreestanding|-S|-E|-fsyntax-only|--version|-print*|--print*) exec '{f}' "$@";; esac; done
exec '{f}' {' '.join(self.flags)} "$@"
''')
                (made / f.name).chmod(0o755)
            else:
                (made / f.name).symlink_to(f)
        return str(made.parent)

    def reports_of(self, name):
        return self.reports / re.sub(r'\W+', '_', name)

    def checked(self, name, env):
        """the environment of one test: where its reports go"""
        folder = self.reports_of(name)
        folder.mkdir(exist_ok=True)
        common = f"log_path={folder}/r:symbolize=1:external_symbolizer_path={self.env['LLVM_BIN']}/llvm-symbolizer"
        # detect_leaks=0: a test program that ends without giving everything back harms nobody, and there are many
        # detect_stack_use_after_return=0: the runtime switches stacks itself (platform/linux/fiber.cpp). Not for the Python tests: the
        # Vita's console leaves a signal handler with siglongjmp, and without this the checker takes its own old marks on the stack for a
        # fault then (it says so itself: "False positive error reports may follow")
        # exitcode=0 (thread): the test's own result stays visible; the reports are counted from the files
        # handle_segv=0 (thread): a crash ends the program as without a checker, and doesn't pass because of exitcode=0
        return dict(env, ASAN_OPTIONS=common + ':detect_leaks=0:halt_on_error=0:allocator_may_return_null=1:detect_odr_violation=1' +
                    (':detect_stack_use_after_return=0' if self.part['kind'] == 'cpp' else ''),
                    UBSAN_OPTIONS=common + ':print_stacktrace=1', TSAN_OPTIONS=common + ':halt_on_error=0:exitcode=0:second_deadlock_stack=1:history_size=4:handle_segv=0:handle_sigbus=0')

    def execute(self, name, script, env=None, seconds=SECONDS):
        return super().execute(name, script, self.checked(name, env or self.env) if self.testing else env, seconds)

    testing = False

    def cpp(self):
        _, configure, _, tests = parts.split_steps(self.job)
        tests = {s['name']: s for s in tests}
        began = time.time()
        # (xz refuses a checker together with its command line tool's sandbox; only its library is built here)
        deps = self.root / 'cmake/mod_deps.cmake'
        deps.write_text(deps.read_text('utf-8').replace('-DXZ_NLS=OFF', '-DXZ_NLS=OFF -DXZ_SANDBOX=no'), 'utf-8')
        # (locked_test has an operator new of its own, and so has the thread checker: the test's counts)
        more = ' -Wl,--allow-multiple-definition' if self.check == 'thread' else ''
        # (detect_leaks=0: programs that are built and then used in the build itself may end untidily)
        checked = {'CFLAGS': ' '.join(self.flags), 'CXXFLAGS': ' '.join(self.flags), 'LDFLAGS': self.flags[0] + more, 'ASAN_OPTIONS': 'detect_leaks=0'}
        self.env.update(checked)
        # (RECOMP_HAVE_SANITIZERS=OFF: the few programs that bring checkers of their own get these instead)
        step = dict(configure, run=configure['run'].replace('-DRECOMP_BUILD_CORES=ON', '-DRECOMP_BUILD_CORES=OFF -DRECOMP_LIBRARIES_APART=ON -DRECOMP_HAVE_SANITIZERS=OFF'))
        if not self.in_a_row(step):
            return False
        # (a shared library that insists on having every name itself cannot be linked with a checker, whose names are in the program)
        ninja = self.root / 'build' / self.job['matrix']['preset'] / 'build.ninja'
        text = ninja.read_text('utf-8').replace('-Wl,--no-undefined', '')
        # (a program that hides the names of its libraries hides the checker's malloc too: the C library then takes its own, and the
        # checker's free doesn't know that memory. Our Saturn test's second program ended at once that way)
        text = re.sub(r'\nbuild [^\n]*: \w*EXECUTABLE_LINKER.*?(?=\nbuild |\Z)', lambda m: m[0].replace('-Wl,--exclude-libs,ALL', ''), text, flags=re.S)
        ninja.write_text(text, 'utf-8')
        self.phase('configure', began)
        began = time.time()
        self.targets()
        work = [(s, self.fill(tests[s]['run']), {k: self.fill(str(v)) for k, v in (tests[s].get('env') or {}).items()}) for s in self.part['steps']]
        want = [t for s in self.part['steps'] for t in parts.programs(tests[s]['run'])] + [t for f in self.part['py'] for t in parts.PY_NEEDS.get(f, [])]
        want += [x for t in want for x in parts.ALSO.get(t, [])]
        self.res['no_target'] = sorted({t for t in want if t not in self.known})
        good = self.build([t for t in want if t in self.known])
        for k in checked:
            del self.env[k]
        # (no report means something only where the checker is in: named in the table where it isn't)
        mark = b'__tsan_init' if self.check == 'thread' else b'__asan_init'
        self.res['unchecked'] = sorted(f.name for f in (self.root / 'out').iterdir()
                                       if f.is_file() and not f.is_symlink() and (d := f.read_bytes())[:4] == b'\x7fELF' and mark not in d)
        self.phase('build', began)
        return self.tests(work + [(f, self.python_script(f), {}) for f in self.part['py']]) and good

    def tests(self, work):
        began = time.time()
        self.env['RECOMP_LLVM'] = self.compiler()
        seconds = json.loads((parts.HERE / 'times.json').read_text('utf-8')).get('linux', {})
        work.sort(key=lambda w: -seconds.get(w[0], 1))
        if self.check == 'thread':   # (56 busy threads that all ask for one flag keep the checker's own lock from the one that wants to set it: for ever)
            work = [(n, re.sub(r'(out/recomparch_cafe_test)\b', r'\1 --load=2', s), e) for n, s, e in work]
        self.testing = True
        try:
            good = self.side_by_side(work)
        finally:
            self.testing = False
        self.phase('tests', began)
        return good

    def side_by_side(self, work):
        """as in parts.py, but a test that fails is not run again: what counts here are the reports. Nothing is said before all are
        through: only then it is known whether the ones that passed may be named"""
        print(f'{len(work)} tests, their results come at the end', flush=True)
        done = []
        with parts.cf.ThreadPoolExecutor(parts.AT_ONCE) as pool:
            try:
                jobs = {pool.submit(self.execute, n, s, dict(self.env, **e)): n for n, s, e in work}
                for f in parts.cf.as_completed(jobs):
                    done.append((jobs[f], *f.result()))
            except BaseException:   # (the job's time limit too: without this the pool would wait for its tests)
                pool.shutdown(wait=False, cancel_futures=True)
                self.end_tests()
                raise
        self.end_tests()
        good = all([self.explained(*d) for d in done if d[1] != 0])
        passed = [d for d in done if d[1] == 0]
        if self.kept and passed:
            self.res['passed'] = len(passed)
            print(f'ok   {len(passed)} tests, not named because of what is held back', flush=True)
        else:
            for d in passed:
                self.note(*d)
        return good

    def end_tests(self):
        """ends what tests left running: they write no reports later, and GitHub doesn't name them when it clears up after the job"""
        ours = re.compile(rb'(^|\0)TMPDIR=' + re.escape(os.fsencode(str(self.tmp))) + rb'/t\d+(\0|/|$)')
        for p in Path('/proc').glob('[0-9]*'):
            try:
                if ours.search((p / 'environ').read_bytes()):
                    os.kill(int(p.name), signal.SIGKILL)
            except OSError:   # (gone already, or somebody else's)
                pass

    def reported(self, name):
        """did the checker see something in this test that is held back, or a crash, or something that is no report?"""
        folder = self.reports_of(name)
        for file in folder.iterdir() if folder.is_dir() else []:
            text = self.report_text(file)
            found = [sort_report(self.check, t, str(self.root)) for t in reports_in(text)]
            if 'DEADLYSIGNAL' in text or text.strip() and not found or any(r['held'] and not r['known'] for r in found):
                return True
        return False

    @staticmethod
    def crashed(code, log):
        return isinstance(code, int) and (code < 0 or 128 < code <= 192) or bool(CRASHED.search(log.read_text('utf-8', 'replace')))

    def note(self, name, code, seconds, log, first=None, quiet=False):
        """every step that failed comes through here, so what must not be public is kept back here: its name, its log, its time"""
        if code == 0 or not (self.reported(name) or self.crashed(code, log)):
            return super().note(name, code, seconds, log, first, quiet)
        with self.lock:
            self.kept.append(name)
            self.res['steps'].append({'name': HELD_TEST, 'ok': False, 'exit': 'held back', 'seconds': 0})
            print(f'FAIL {HELD_TEST}', flush=True)
        return False

    def explained(self, name, code, seconds, log):
        """as note(); a test that fails only where EXPLAINED says so counts as passed, and is named in the table"""
        said = re.findall(r'^(?:FAIL|ERROR): (\S+)|^FAILED(?: line \d+:|:)? (?!\((?:failures|errors|skipped)=)(.*)', log.read_text('utf-8', 'replace'), re.M) if code == 1 else []
        why = [w for c, t, what, w in EXPLAINED if t == name and c in ('', self.check) and (said and all(re.fullmatch(what, a or b) for a, b in said) or code == 'time' and what == 'time')]
        # (a C++ test that ends with 1 did not crash itself, and some speak of the crashes they make on purpose; a Python test says 1 for all)
        if why and not self.reported(name) and not (name.startswith('test_') and self.crashed(code, log)):
            self.res.setdefault('explained', []).append([name, why[0]])
            code = 0
        return self.note(name, code, seconds, log)

    @staticmethod
    def report_text(file):
        # (three lines that only say what the checker leaves out after the Vita's jump out of a signal handler)
        return re.sub(r'(?m)^==\d+==WARNING: ASan is ignoring requested __asan_handle_no_return.*\n(False positive.*\n)?(For details see.*\n?)?', '',
                      file.read_text('utf-8', 'replace'))

    def collect(self, through):
        """sorts all reports. through=False: something broke off, so nobody looked yet at how the tests ended, and all is only counted"""
        kept, unread, silent = {self.reports_of(n).name for n in self.kept}, [], {self.reports_of(n).name for n in self.kept}
        for folder in sorted(x for x in self.reports.iterdir() if x.is_dir()):
            for file in sorted(folder.iterdir()):
                whole = self.report_text(file)
                found = reports_in(whole)
                if whole.strip() and not found:
                    unread.append(folder.name)
                for text in found:
                    r = sort_report(self.check, text, str(self.root))
                    row = self.faults.setdefault(r['key'], dict(r, count=0, tests=[]))
                    row['count'] += 1
                    if folder.name not in row['tests']:
                        row['tests'].append(folder.name)
        every = list(self.faults.values())
        (self.reports / 'sorted.json').write_text(json.dumps(every, indent=1), 'utf-8')
        (self.reports / 'private.json').write_text(json.dumps({'held_tests': self.kept, 'unread': unread}, indent=1), 'utf-8')
        # (public: what is open and also came from a test that isn't held back, and only with the names of such tests)
        public = [dict(f, tests=[t for t in f['tests'] if t not in kept]) for f in every if not f['held'] and through]
        self.res['faults'] = [f for f in public if f['tests']]
        shown = {f['key'] for f in self.res['faults']}
        counted = [f for f in every if not f['known'] and f['key'] not in shown]
        silent -= {t for f in counted for t in f['tests']}
        # (a test that is held back without a report of its own counts too: a crash under the thread checker)
        self.res['held'] = len(counted) + len(silent)
        if unread:
            self.res['unread'] = len(unread)

    def run(self):
        ready = through = False
        try:
            began, ready = time.time(), True
            for s in parts.split_steps(self.job)[0]:
                if ready and parts.wanted_step(s.get('if'), self.system) and not (os.environ.get('SWEEP_NO_SETUP') and 'apt-get' in s['run']):
                    if re.search(r'xbox|rexglue', s['run'] + s['name'], re.I) and 'apt-get' not in s['run']:
                        continue
                    ready = self.in_a_row(s, 3)
            self.phase('set-up', began)
            if ready:
                ready = self.cpp() if self.part['kind'] == 'cpp' else self.tests([(t, self.python_script(t), {}) for t in self.part['py']])
            through = True
        finally:
            self.collect(through)
            new = [f for f in self.res['faults'] if not f['known']]
            self.res.update(ended=time.time(), ok=through and ready and not new and not self.res['held'] and not self.res.get('unread'))
            (self.folder / f"result-{self.part['id']}.json").write_text(json.dumps(self.res, indent=1), 'utf-8')
        print(f"{self.part['id']}: {len(new)} faults, {self.res['held']} held back, {len(self.res['faults']) - len(new)} known; "
              f"tests {'all passed' if ready else 'FAILED'}")
        return 0 if self.res['ok'] else 1


def table(folder, where):
    p = json.loads((folder / 'plan.json').read_text('utf-8'))
    results = {r['id']: r for f in Path(where).rglob('result-*.json') for r in [json.loads(f.read_text('utf-8'))]}
    good, rows, lines, faults = True, [], [], {}
    for part in p['parts']:
        r = results.get(part['id'])
        good = good and bool(r) and r['ok']
        if not r:
            rows.append(f"| {part['id']} | **NO RESULT** (see its page) | | | |")
            continue
        tests = [s for s in r['steps'] if s['name'] != 'Build']
        kept = [s for s in r['steps'] if s['name'] == HELD_TEST]
        bad = [s for s in r['steps'] if not s['ok']]
        rows.append(f"| {part['id']} | {len(tests) + r.get('passed', 0)} run, {len([s for s in tests if not s['ok']])} failed | {len([f for f in r['faults'] if not f['known']])} | "
                    f"{r['held']} | {(r['ended'] - r['started']) / 60:.0f} |")
        lines += [f"- **{part['id']}: {s['name']}** failed ({s['exit']}): `{(s.get('why') or ['?'])[0].replace('`', chr(39))}`" for s in bad if s not in kept]
        lines += [f"- **{part['id']}: {HELD_TEST}**" for _ in kept]
        lines += [f"- {part['id']}: the build has no {', '.join(r['no_target'])}"] if r.get('no_target') else []
        lines += [f"- {part['id']}: built without the checker: {', '.join(r['unchecked'])}"] if r.get('unchecked') else []
        lines += [f"- {part['id']}: what the checker said is no report ({r['unread']} times), look at it in private"] if r.get('unread') else []
        lines += [f"- {part['id']}: {a} fails with the checker, no fault: {b}" for a, b in r.get('explained', [])]
        for f in r['faults']:
            row = faults.setdefault((part['check'], f['key']), dict(f, check=part['check'], count=0, tests=[]))
            row['count'] += f['count']
            row['tests'] += [t for t in f['tests'] if t not in row['tests']]
    clean = lambda x: str(x).replace('|', '/').replace('`', "'")
    text = [f"## Checkers: {p['what']}", '', '| Part | Tests | Faults | Held back | Minutes |', '|---|---|---|---|---|', *rows, '', *lines, '']
    for known in (False, True):
        some = [f for f in faults.values() if bool(f['known']) == known]
        if some:
            text += [f"### {'Known, with the reason' if known else 'Faults'} ({len(some)})", '', '| Checker | What | Where | Tests | Times |' + (' Reason |' if known else ''), '|---|---|---|---|---|' + ('---|' if known else '')]
            text += [f"| {f['check']} | {clean(f['title'])} | {clean(f['place'])} | {clean(', '.join(f['tests'][:4]))}{' ...' if len(f['tests']) > 4 else ''} | {f['count']} |" +
                     (f" {clean(f['known'])} |" if known else '') for f in sorted(some, key=lambda f: (f['check'], f['title'], f['place']))] + ['']
    text += ['Held back: only counted here, repeat that part on your own machine (sweep.py explains it).', '', '### Not run', ''] + [f'- {a}: {b}' for a, b in p['left_out']]
    text = '\n'.join(text) + '\n'
    print(text)
    if out := os.environ.get('GITHUB_STEP_SUMMARY'):
        with open(out, 'a', encoding='utf-8') as f:
            f.write(text[:900_000])
    (folder / 'summary.json').write_text(json.dumps({'ok': good, 'what': p['what'], 'results': results}, indent=1), 'utf-8')
    return 0 if good else 1


def main():
    sys.stdout.reconfigure(encoding='utf-8', errors='replace')
    args = sys.argv[1:]
    todo = {'plan': (1, plan), 'run': (2, lambda f, n: Sweep(f, n).run()), 'table': (2, table)}
    if not args or args[0] not in todo or len(args) != 1 + todo[args[0]][0]:
        print(__doc__)
        return 0 if args in ([], ['--help'], ['-h']) else 2
    try:
        return todo[args[0]][1](Path(args[1]).resolve(), *args[2:]) or 0
    except BaseException as x:
        if args[0] != 'run' or isinstance(x, SystemExit):
            raise
        # (what broke could hold a test's name or a report's text, so only the kind of error and the lines of these scripts are public)
        lines = ', '.join(f'{Path(f.filename).name}:{f.lineno}' for f in traceback.extract_tb(x.__traceback__))
        print(f'::error::sweep.py itself broke off: {type(x).__name__} at {lines}', flush=True)
        private = Path(args[1]).resolve() / f'reports-{args[2]}'
        if private.is_dir():
            (private / 'broke_off.txt').write_text(traceback.format_exc(), 'utf-8')
        return 1


if __name__ == '__main__':
    sys.exit(main())
