#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Splits the tests of .github/workflows/ci.yml into parts that run side by side (.github/workflows/parts.yml).

  parts.py plan  FOLDER          what to test and how it is split; settings from the environment (below). Writes FOLDER/plan.json,
                                 FOLDER/tested.patch, and the jobs' matrix for GitHub
  parts.py checkout FOLDER       in a part's checkout of the base commit: makes it the planned tree, and checks that it is
  parts.py keys  FOLDER PART     ci.yml's own caches (key and path of each) for GitHub's cache action
  parts.py run   FOLDER PART     one part: set-up, configure, build, tests. Writes FOLDER/result-PART.json; exit 1 when something failed
  parts.py table FOLDER RESULTS  the table of all parts; exit 1 when one failed or anything was left out

Settings of plan (never part of a shell line):
  PARTS_MODE     quick: the named tests of one branch or commit. gate: everything, for pull requests merged with main
  PARTS_REF      quick: a branch or a commit of this repository
  PARTS_SYSTEMS  linux, windows or both (gate: also android; all is every system)
  PARTS_CPP      quick: names of C++ test programs (recomparch_config_test, or config_test)
  PARTS_PY       quick: names of Python tests (test_rpx, or rpx), or all
  PARTS_PRS      gate: 219=1f0c3e55 206=... merged onto main in this order; none: main as it is

Nothing about the tests is written down here: the steps, their order and their arguments come from the tested tree's own ci.yml, the
Python tests from its tools/tests, the programs from its build. A name decides which part a target or a step belongs to (GROUPS); what
no pattern takes belongs to `hub`. So a new test or program always has a part, and `table` fails if one was built or run by none.
A part that ran no test counts as failed.
A test that fails is repeated alone, twice at most. If it passes then it counts as passed, and the table names it all the same.
"""
import concurrent.futures as cf
import hashlib
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import threading
import time
import urllib.request
from pathlib import Path

WIN = os.name == 'nt'
HERE = Path(__file__).resolve().parent
TESTS = 'tools/tests'
NAME = re.compile(r'[a-z0-9_]+')

# which group a target or a test step belongs to: the first pattern found in its name
GROUPS = [
    ('xbox', r'xbox|x360|rexglue|\bcores?\b|core_x'),
    ('n3ds', r'n3ds|azahar'),
    ('wiiu', r'wiiu|cafe'),
    ('sony', r'psp|ps1|ps2|ps3|vita|playstation'),
    ('small', r'(^|[_/ ])(gb|gba|nes|snes|m6502|m68k|z80|spc700|w65816|v810|vb|sega|md|genesis|v30mz|ws|pce|dc|nds|smooth4|retro|rom)([_ ,.]|$)|saturn|dreamcast'),
    # (the program itself and what only makes sense beside it; the hub's test programs need none of it)
    ('program', r'(?-i:\bRecompArch(?!_))|^(Standalone|Stand-in|Start-up)|kinect|motion|camera|update_test'),
    ('hub', r''),
]
# the parts of each system: groups that share a machine, and on how many machines the Python tests run
PARTS = {'windows': {'n3ds-xbox': ['n3ds', 'xbox'], 'program': ['program'], 'hub': ['hub'], 'consoles': ['wiiu', 'sony'], 'small': ['small']},
         'linux': {'n3ds-xbox': ['n3ds', 'xbox'], 'program': ['program'], 'hub': ['hub'], 'consoles': ['wiiu', 'sony'], 'small': ['small']}}
PY_MACHINES = {'windows': 3, 'linux': 2}
PY_SECONDS = 420      # quick: a machine for about every so many seconds of Python tests
AT_ONCE = 2           # tests side by side on one machine (4 processors)
# programs of the Xbox cores are made by projects of their own; what a test loads without the build knowing
TARGET_OF = [(r'recomparch_x360_\w+', 'core_x360'), (r'recomparch_xbox_\w+', 'core_xbox')]
ALSO = {'recomparch_motion_test': ['recomparch_kinect']}
# Python tests that skip themselves without a built program: that program, or the step of ci.yml that runs them
PY_NEEDS = {'test_patches': ['recomparch_patch'], 'test_ps3_system': ['recomparch_ps3_card_run'], 'test_psp_console': 'PSP console test'}
KNOWN_USES = ('actions/checkout', 'actions/setup-python', 'actions/cache', 'actions/setup-java', 'ilammy/msvc-dev-cmd')
CACHES = 6            # as many as parts.yml has places for
# only GitHub's standard machines, which cost nothing for a public repository
RUNNERS = re.compile(r'ubuntu-\d\d\.\d\d|windows-20\d\d')
CCACHE = {'linux': ('ccache-4.14.3-linux-x86_64-musl-static.tar.gz', 'e4583fd653b794a480b9915358679a75cdd7a7010dd865eaf4cbdc61e665a3f0'),
          'windows': ('ccache-4.14.3-windows-x86_64.zip', 'c845c3d65be81954c75659145a522a793a27586bf940c5dcfe18af33fa1a67dd')}

# Put before a script that installs Ubuntu's packages. All of them together come in 10 to 30 seconds, but now and then the nearest server
# (azure.archive.ubuntu.com) sends 100 kB a second, to new connections too, and the step takes over 20 minutes (run 52466824754). So the
# packages are fetched first, for a minute at most; then again without that server, from the others of the machine's own list, going on
# with what is there already. Only fetching has a time limit: nothing is ever stopped while it installs. apt checks every package's
# signature and checksum, whichever server it came from. The last line is the step's own command, without a limit.
PACKAGES = r'''sudo() {
  if [ "$1 $2" != "apt-get install" ]; then command sudo "$@"; return; fi
  shift 2
  if ! command sudo timeout -k 10 60 apt-get install --download-only "$@"; then
    echo "The packages did not come within a minute; once more, from another server"
    if grep -v '//azure\.' /etc/apt/apt-mirrors.txt | grep -q '^http'; then command sudo sed -i '\,//azure\.,d' /etc/apt/apt-mirrors.txt; fi
    command sudo timeout -k 10 300 apt-get install --download-only "$@" || true
  fi
  command sudo apt-get install "$@"
}
'''


def stop(text):
    print(f'::error::{text}')
    raise SystemExit(2)


def git(*args, env=None):
    r = subprocess.run(['git', *args], capture_output=True, text=True, encoding='utf-8', errors='replace', env=env)
    if r.returncode:
        stop(f"git {' '.join(args)[:150]}: {r.stderr.strip()[-400:]}")
    return r.stdout.strip()


def group_of(name):
    # (out/recomparch_wiiu_key_test.exe and the target recomparch_wiiu_key_test are the same)
    name = re.sub(r'\.exe$', '', name.replace('\\', '/').rsplit('/out/', 1)[-1])
    return next(g for g, pattern in GROUPS if re.search(pattern, name, re.I))


def programs(text):
    """the programs a step starts or looks at: targets of the build"""
    found = re.findall(r'\b(recomparch_\w+)|\bout/(RecompArch(?:-Updater)?)\b', text)
    return list(dict.fromkeys(a or b for a, b in found))


def group_of_step(step):
    named = programs(step['run'])
    return group_of(named[0] if named else step['name'])


# ---- the plan ----
def names(text, prefix, what):
    res = []
    for n in re.split(r'[\s,]+', text.strip()):
        if not n:
            continue
        if not NAME.fullmatch(n):
            stop(f'not a name of a {what}: {n[:60]!r} (small letters, digits and _ only)')
        res.append(n if n.startswith(prefix) else prefix + n)
    return list(dict.fromkeys(res))


def in_this_repository(commit):
    """is it on a branch here? (a fork's commits can be fetched by their number too, but nobody has read those)"""
    if not git('branch', '--remotes', '--contains', commit):
        stop(f'{commit[:10]} is on no branch of this repository')


def merged(prs):
    """main and the pull requests, merged as tools of ours do it: (main, commit, [what was merged])"""
    base = at = git('rev-parse', 'refs/remotes/origin/main')
    done = []
    env = dict(os.environ)
    for who in ('AUTHOR', 'COMMITTER'):
        env[f'GIT_{who}_NAME'], env[f'GIT_{who}_EMAIL'] = 'gate', 'gate@localhost'
    for x in re.split(r'[\s,]+', prs.strip()):
        if not x:
            continue
        m = re.fullmatch(r'#?(\d{1,6})=([0-9a-f]{8,40})', x)
        if not m:
            stop(f'not understood: {x[:60]!r} (wanted: 219=<its head, 8 digits or more>)')
        git('fetch', '--quiet', 'origin', f'refs/pull/{m[1]}/head')
        head = git('rev-parse', 'FETCH_HEAD')
        if not head.startswith(m[2]):
            stop(f"#{m[1]}'s head is {head[:10]}, not {m[2]}")
        in_this_repository(head)
        r = subprocess.run(['git', 'merge-tree', '--write-tree', '--name-only', '--no-messages', at, head], capture_output=True, text=True)
        rows = r.stdout.split('\n')
        if r.returncode == 1:
            stop(f"#{m[1]} conflicts with main or the ones before it: {', '.join(x for x in rows[1:] if x)[:300]}")
        if r.returncode:
            stop('git merge-tree: ' + r.stderr.strip()[-300:])
        at = git('commit-tree', rows[0], '-p', at, '-p', head, '-m', f'gate: #{m[1]}', env=env)
        done.append(f'#{m[1]} {head[:10]}')
    return base, at, done


def jobs_of(commit):
    """ci.yml's jobs of the tested tree, by system"""
    import yaml
    res = {}
    for name, job in yaml.safe_load(git('show', f'{commit}:.github/workflows/ci.yml'))['jobs'].items():
        for m in job.get('strategy', {}).get('matrix', {}).get('include') or [{}]:
            system = 'android' if name == 'android' else str(m.get('os', '')).split('-')[0].replace('ubuntu', 'linux')
            if system not in ('linux', 'windows', 'android') or system in res:
                stop(f'ci.yml has a job that this gate does not know: {name} {m}')
            runner = m.get('os', job['runs-on'])
            if not RUNNERS.fullmatch(runner):
                stop(f"{runner} is not one of GitHub's standard machines")
            for s in job['steps']:
                s.setdefault('name', s.get('uses') or s['run'].strip().splitlines()[0][:60])
                if 'uses' in s and s['uses'].split('@')[0] not in KNOWN_USES:
                    stop(f"ci.yml uses {s['uses']}, which parts.yml does not know: add it there")
            res[system] = {'runner': runner, 'matrix': m, 'env': job.get('env', {}), 'steps': job['steps']}
    return res


def split_steps(job):
    """(set-up steps, configure, build, test steps); the Python tests are taken out, they have machines of their own"""
    runs = [s for s in job['steps'] if 'run' in s]
    build = next(i for i, s in enumerate(runs) if s['name'].lower() == 'build')
    configure = next(i for i, s in enumerate(runs) if s['name'].lower() == 'configure')
    return [s for s in runs[:configure] if 'unittest discover' not in s['run']], runs[configure], runs[build], runs[build + 1:]


def share(items, machines, seconds):
    """items over machines, the longest first, each to the machine with the least to do"""
    bins = [[] for _ in range(machines)]
    for x in sorted(items, key=lambda x: (-seconds(x), x)):
        min(bins, key=lambda b: sum(map(seconds, b)) + len(b)).append(x)
    return [sorted(b) for b in bins if b]


def python_tests(commit):
    """(all test files, those that need a program from the build)"""
    files = [f[len(TESTS) + 1:-3] for f in git('ls-tree', '--name-only', commit, TESTS + '/').splitlines() if re.search(r'/test\w*\.py$', f)]
    return files, [f for f in files if 'is not built' in git('show', f'{commit}:{TESTS}/{f}.py') or f in PY_NEEDS]


def wanted_step(cond, system):
    m = re.fullmatch(r"\s*runner\.os\s*==\s*'(\w+)'\s*", cond or '')
    return not cond or bool(m) and m[1].lower() == system


def plan(folder):
    env = os.environ
    mode, systems = env.get('PARTS_MODE'), env.get('PARTS_SYSTEMS', 'both')
    if mode not in ('quick', 'gate') or systems not in ('linux', 'windows', 'both', 'all', 'android'):
        stop('PARTS_MODE or PARTS_SYSTEMS is wrong')
    systems = {'both': ['windows', 'linux'], 'all': ['windows', 'linux', 'android']}.get(systems, [systems])
    main = git('rev-parse', 'refs/remotes/origin/main')
    if mode == 'gate':
        base, commit, what = merged(env.get('PARTS_PRS', ''))
        what = f"main {base[:10]}" + ''.join(f' + {x}' for x in what)
    else:
        ref = env.get('PARTS_REF', '').strip()
        if not re.fullmatch(r'[\w][\w./-]*', ref) or '..' in ref:
            stop(f'not a branch or commit: {ref[:60]!r}')
        r = subprocess.run(['git', 'rev-parse', '--verify', '--quiet', f'refs/remotes/origin/{ref}^{{commit}}'], capture_output=True, text=True)
        if r.returncode and not re.fullmatch(r'[0-9a-f]{7,40}', ref):
            stop(f'{ref} is no branch of this repository')
        base = commit = r.stdout.strip() or git('rev-parse', '--verify', ref + '^{commit}')
        in_this_repository(commit)
        what = f'{ref} ({commit[:10]})'
    cpp, py = names(env.get('PARTS_CPP', ''), 'recomparch_', 'C++ test'), names(env.get('PARTS_PY', ''), 'test_', 'Python test')
    if mode == 'quick' and not cpp and not py:
        stop('name at least one C++ test or Python test')
    jobs = jobs_of(commit)
    files, built = python_tests(commit)
    if unknown := [t for t in py if t != 'test_all' and t not in files]:
        stop(f"no such Python test in {commit[:10]}: {', '.join(unknown)}")
    known = json.loads((HERE / 'times.json').read_text('utf-8'))
    parts = []
    for system in systems:
        job, times = jobs[system], known.get(system, {})
        second = lambda t: times.get(t, 1)
        if system == 'android':
            parts.append({'system': system, 'part': system, 'kind': 'android', 'minutes': 17})
            continue
        _, _, _, tests = split_steps(job)
        tests = [s for s in tests if wanted_step(s.get('if'), system)]
        if mode == 'gate':
            early = [f for f in files if f not in built]
            for part, groups in PARTS[system].items():
                mine = [s['name'] for s in tests if group_of_step(s) in groups]
                late = [f for f in built if isinstance(PY_NEEDS.get(f, []), list) and group_of(PY_NEEDS.get(f, [f])[0]) in groups]
                parts.append({'system': system, 'part': part, 'kind': 'cpp', 'groups': groups, 'steps': mine, 'py': late,
                              'minutes': known['parts'].get(f'{system}-{part}', 20)})
            machines = PY_MACHINES[system]
        else:
            early, chosen = files if py == ['test_all'] else py, {}
            late = [f for f in early if f in PY_NEEDS] if py != ['test_all'] else []
            early = [f for f in early if f not in late]
            for f in late:
                need = PY_NEEDS[f]
                if isinstance(need, str):   # (a step of ci.yml runs it, with the settings it needs)
                    step = next((s for s in tests if s['name'] == need), None) or stop(f'ci.yml has no step {need} any more')
                    chosen.setdefault(group_of_step(step), []).append({'step': need, 'targets': []})
                else:
                    chosen.setdefault(group_of(need[0]), []).append({'py': f, 'targets': need})
            for n in cpp:
                step = next((s for s in tests if n in programs(s['run'])), None)
                line = None
                if step and all(re.match(r'\s*(#|out/|$)', x) for x in step['run'].splitlines()):
                    # (a step of several programs, one in each line: only the wanted one)
                    line = next(x for x in step['run'].splitlines() if n in programs(x.split('#')[0]))
                chosen.setdefault(group_of(n), []).append({'step': step['name'] if step else n, 'line': line or (None if step else f'out/{n}'), 'targets': [n]})
            for g, items in chosen.items():
                parts.append({'system': system, 'part': g, 'kind': 'cpp', 'groups': [], 'items': items, 'minutes': 10})
            machines = max(1, min(4, round(sum(map(second, early)) / AT_ONCE / PY_SECONDS)))
        for i, some in enumerate(share(early, machines, second), 1):
            total = sum(map(second, some))
            parts.append({'system': system, 'part': f'python-{i}', 'kind': 'py', 'py': some,
                          'minutes': round(4 + max(total / AT_ONCE, max(map(second, some))) / 60)})
    # the longest first: with more parts than free machines, the last to start should be a short one
    parts.sort(key=lambda p: -p['minutes'])
    for p in parts:
        p['id'] = p['system'] if p['kind'] == 'android' else f"{p['system']}-{p['part']}"
    folder.mkdir(parents=True, exist_ok=True)
    diff = subprocess.run(['git', 'diff', '--binary', '--full-index', '--no-renames', base, commit], capture_output=True, check=True).stdout
    (folder / 'tested.patch').write_bytes(diff)
    # The compiler's cache: only main itself, compiled anew, is ever put into it, and only quick reads it. A gate never takes
    # an object from a cache, whatever a cache may do wrong.
    fresh = env.get('PARTS_FRESH') == 'true'
    ccache = 'read' if mode == 'quick' and not fresh else 'write' if mode == 'gate' and commit == main else 'none'
    data = {'mode': mode, 'what': what, 'base': base, 'commit': commit, 'tree': git('rev-parse', commit + '^{tree}'), 'main': commit == main,
            'ccache': ccache, 'jobs': jobs, 'parts': parts, 'python': [f for f in files if not isinstance(PY_NEEDS.get(f), str)], 'systems': systems}
    (folder / 'plan.json').write_text(json.dumps(data, indent=1), 'utf-8')
    matrix = {'include': [{'id': p['id'], 'system': p['system'], 'kind': p['kind'], 'os': jobs[p['system']]['runner'],
                           'group': '-'.join(p.get('groups') or [p['part']])} for p in parts]}
    if out := env.get('GITHUB_OUTPUT'):
        with open(out, 'a', encoding='utf-8') as f:
            f.write(f"matrix={json.dumps(matrix)}\nbase={base}\nmain={'true' if commit == main else 'false'}\nccache={ccache}\n")
    print(f"{what}: {len(parts)} parts, compiler cache: {ccache}")
    for p in parts:
        print(f"  about {p['minutes']:3} min  {p['id']:20} " + ', '.join(p.get('steps') or p.get('py') or [i.get('py') or i['step'] for i in p.get('items', [])])[:300])


# ---- one part ----
def checkout(folder):
    p = json.loads((folder / 'plan.json').read_text('utf-8'))
    if git('rev-parse', 'HEAD') != p['base']:
        stop('not the planned base')
    patch = folder / 'tested.patch'
    if patch.stat().st_size:
        # (into an index of its own; then git itself changes the files, line ends and removed files included)
        env = dict(os.environ, GIT_INDEX_FILE=str(folder / 'index'), **{f'GIT_{w}_{k}': 'gate' for w in ('AUTHOR', 'COMMITTER') for k in ('NAME', 'EMAIL')})
        git('read-tree', 'HEAD', env=env)
        git('apply', '--cached', '--whitespace=nowarn', str(patch), env=env)
        c = git('commit-tree', git('write-tree', env=env), '-p', 'HEAD', '-m', p['what'], env=env)
        git('checkout', '--quiet', '--force', '--detach', c)
    if git('rev-parse', 'HEAD^{tree}') != p['tree'] or git('status', '--porcelain'):
        stop(f"this is not the planned tree {p['tree'][:10]}")
    print(f"{p['what']}: tree {p['tree'][:10]}")


class Part:
    def __init__(self, folder, name):
        self.folder, self.plan = folder, json.loads((folder / 'plan.json').read_text('utf-8'))
        self.part = next(p for p in self.plan['parts'] if p['id'] == name)
        self.system, self.root = self.part['system'], Path.cwd()
        self.job = self.plan['jobs'][self.system]
        self.tmp = Path(os.environ.get('RUNNER_TEMP') or folder) / 'parts'
        self.logs = folder / f'logs-{name}'
        for d in (self.tmp, self.logs):
            d.mkdir(parents=True, exist_ok=True)
        self.outputs, self.lock, self.n = {}, threading.Lock(), 0
        self.env = dict(os.environ)
        self.res = {'id': name, 'kind': self.part['kind'], 'started': time.time(), 'ok': False, 'phases': {}, 'steps': [], 'left_out': []}
        for k, v in self.job['env'].items():
            self.env[k] = self.fill(str(v))
        self.bash = r'C:\Program Files\Git\bin\bash.exe' if WIN else '/bin/bash'

    # what ci.yml writes as ${{ ... }}
    def value(self, x):
        x = x.strip()
        if m := re.fullmatch(r'steps\.([\w-]+)\.outputs\.([\w-]+)', x):
            return self.outputs.get(m[1], {}).get(m[2], '')
        if x.startswith('matrix.'):
            return str(self.job['matrix'][x[7:]])
        fixed = {'runner.os': 'Windows' if WIN else 'Linux', 'github.workspace': str(self.root), 'runner.temp': str(self.tmp)}
        if x not in fixed:
            stop(f'ci.yml says something that parts.py does not know: {x}')
        return fixed[x]

    def fill(self, text):
        return re.sub(r'\$\{\{(.*?)\}\}', lambda m: self.value(m[1]), text)

    def execute(self, name, script, env=None, seconds=2700):
        """a script with bash, as GitHub starts it, into a log of its own: (exit code or 'time', seconds, log)"""
        with self.lock:
            self.n += 1
            n = self.n
        log = self.logs / f"{n:03}_{re.sub(r'[^A-Za-z0-9]+', '_', name)[:60]}.log"
        file, own = self.tmp / f'step{n}.sh', self.tmp / f't{n}'
        if 'sudo apt-get install' in script:
            script = PACKAGES + script
        file.write_bytes(script.encode())
        own.mkdir(exist_ok=True)   # (a temporary folder of its own: programs that share one can break each other)
        env = dict(env or self.env, TMPDIR=str(own), TEMP=str(own), TMP=str(own))
        began = time.time()
        with open(log, 'wb') as out:
            p = subprocess.Popen([self.bash, '--noprofile', '--norc', '-eo', 'pipefail', str(file).replace('\\', '/')], env=env, stdin=subprocess.DEVNULL,
                                 stdout=out, stderr=subprocess.STDOUT, **({} if WIN else {'start_new_session': True}))
            try:
                code = p.wait(seconds)
            except subprocess.TimeoutExpired:
                code = 'time'
                if WIN:
                    subprocess.run(['taskkill', '/T', '/F', '/PID', str(p.pid)], capture_output=True)
                else:
                    os.killpg(p.pid, signal.SIGKILL)
                p.wait()
        shutil.rmtree(own, ignore_errors=True)
        return code, time.time() - began, log

    def note(self, name, code, seconds, log, first=None, quiet=False):
        """writes one step down; the end of its log goes to the job's page when it failed"""
        text = log.read_text('utf-8', 'replace')
        row = {'name': name, 'ok': code == 0, 'exit': code, 'seconds': round(seconds, 1)}
        if m := re.findall(r'^Ran (\d+) tests?', text, re.M):
            row['count'] = int(m[-1])
            row['skipped'] = [f'{a}: {b[:160]}' for a, b in re.findall(r"^(\w+) .*\.\.\. skipped ['\"](.*)['\"]$", text, re.M)]
        if first:   # (it failed, then passed when it ran alone)
            row['failed_first'] = self.why(first)
        if code != 0:
            row['why'], row['tail'] = self.why(log), text.splitlines()[-40:]
        with self.lock:
            if not quiet or code != 0:
                self.res['steps'].append(row)
            print(f"{'ok  ' if code == 0 else 'FAIL'} {seconds:7.1f} s  {name}" + ('  (FAILED at first, passed alone)' if first else ''), flush=True)
            if code != 0:
                print(f"::error title={name}::{(row['why'] or ['?'])[0][:300]}")
                print('::group::the end of its log', *text.splitlines()[-120:], '::endgroup::', sep='\n', flush=True)
        return code == 0

    @staticmethod
    def why(log):
        lines = [x.strip() for x in log.read_text('utf-8', 'replace').splitlines() if x.strip()]
        bad = [x for x in lines if re.search(r'\berror\b|FAILED|\bFAIL|Error:|wrong', x)]
        return [x[:240] for x in (bad[:6] or lines[-6:])]

    def in_a_row(self, step, tries=1):
        """a set-up step: what it writes to GITHUB_ENV and GITHUB_OUTPUT counts for the ones after it"""
        files = {k: self.tmp / k for k in ('GITHUB_ENV', 'GITHUB_OUTPUT')}
        for t in range(tries):
            for f in files.values():
                f.write_text('')
            env = dict(self.env, **{k: self.fill(str(v)) for k, v in (step.get('env') or {}).items()}, **{k: str(f).replace('\\', '/') for k, f in files.items()})
            code, seconds, log = self.execute(step['name'], self.fill(step['run']), env, 5400)
            if code == 0:
                break
            time.sleep(20 if t + 1 < tries else 0)
        for k, into in (('GITHUB_ENV', self.env), ('GITHUB_OUTPUT', self.outputs.setdefault(step.get('id', ''), {}))):
            for m in re.finditer(r'^([\w-]+)<<(\S+)\n(.*?)\n\2$|^([\w-]+)=([^\n]*)$', files[k].read_text('utf-8'), re.S | re.M):
                into[m[1] or m[4]] = m[3] if m[1] else m[5]
        return self.note(step['name'], code, seconds, log, quiet=True)

    def keys(self):
        """the caches of ci.yml's job, with the very keys and paths ci.yml gives them"""
        for s in self.job['steps']:
            if 'run' in s and s.get('id') and wanted_step(s.get('if'), self.runs_on()) and not self.in_a_row(s):
                raise SystemExit(1)
        res = []
        for s in self.job['steps']:
            if s.get('uses', '').startswith('actions/cache@') and wanted_step(s.get('if'), self.runs_on()):
                res.append((self.fill(s['with']['key']), self.fill(s['with']['path'])))
        if len(res) > CACHES:
            stop(f'ci.yml has {len(res)} caches, parts.yml places for {CACHES}')
        with open(os.environ['GITHUB_OUTPUT'], 'a', encoding='utf-8') as f:
            for i, (key, path) in enumerate(res, 1):
                f.write(f'key{i}={key}\npath{i}<<END_OF_PATHS\n{path}\nEND_OF_PATHS\n')
                print(key)

    def runs_on(self):
        return 'linux' if self.system == 'android' else self.system

    def phase(self, name, began):
        self.res['phases'][name] = round(time.time() - began)
        print(f"---- {name}: {self.res['phases'][name]} s", flush=True)

    # ---- the compiler's cache ----
    def ccache(self):
        how = self.plan['ccache']
        if how == 'none' or self.part['kind'] != 'cpp':
            return
        name, want = CCACHE[self.system]
        url = f"https://github.com/ccache/ccache/releases/download/v{name.split('-')[1]}/{name}"
        for t in range(4):
            try:
                data = urllib.request.urlopen(url, timeout=60).read()
                break
            except OSError as x:
                print(f'::warning::ccache: {x}')
                time.sleep(10)
        else:
            return   # (slower, not wrong)
        if hashlib.sha256(data).hexdigest() != want:
            stop(f'{name} is not the file it should be')
        (self.tmp / name).write_bytes(data)
        shutil.unpack_archive(self.tmp / name, self.tmp / 'ccache', **({} if WIN else {'filter': 'data'}))
        exe = next((self.tmp / 'ccache').rglob('ccache.exe' if WIN else 'ccache'))
        # The compiler is known by its content, no difference is forgiven (no "sloppiness"), and paths count as they are: every
        # machine builds in the same folder.
        self.env.update(CMAKE_C_COMPILER_LAUNCHER=exe.as_posix(), CMAKE_CXX_COMPILER_LAUNCHER=exe.as_posix(), CCACHE_COMPILERCHECK='content',
                        CCACHE_MAXSIZE='700M', CCACHE_DIR=os.environ.get('PARTS_CCACHE_DIR') or str(self.folder / 'ccache'))
        if how == 'write':
            self.env['CCACHE_RECACHE'] = '1'   # (everything is compiled; the results are only put in)
        self.ccache_exe = exe

    # ---- building ----
    def targets(self):
        """the targets `all` stands for, from CMake's own build.ninja: {target: group}"""
        folder = self.root / 'build' / self.job['matrix']['preset']
        text = (folder / 'build.ninja').read_text('utf-8').replace('$\n', '')
        rows = re.findall(r'^build all: phony (.*)$', text, re.M)
        if len(rows) != 1:
            stop('build.ninja has no single target `all`')
        # (Ninja writes a blank or a colon in a name as "$ " and "$:")
        found = [re.sub(r'\$(.)', r'\1', x) for x in re.findall(r'(?:\$.|[^\s$|])+', rows[0].split(' | ')[0].split(' || ')[0])]
        self.known = {re.sub(r'\$(.)', r'\1', x) for row in re.findall(r'^build ((?:\$.|[^:$])+):', text, re.M) for x in re.findall(r'(?:\$.|[^\s$|])+', row)}
        return {t: group_of(t) for t in found}

    def build(self, targets):
        """the targets; a download that failed is tried again, and one that can't be compiled doesn't keep the others from it"""
        targets = list(dict.fromkeys(targets))
        (self.folder / 'targets.txt').write_text('\n'.join(targets), 'utf-8')
        script = f"cmake --build --preset {self.job['matrix']['preset']} --target " + ' '.join(f"'{t}'" for t in targets) + ' -- -k 0'
        for t in range(3):
            code, seconds, log = self.execute(f'Build {t + 1}', script, seconds=6000)
            if code == 0 or code == 'time':
                break
            print(f'::warning::the build failed (try {t + 1})', flush=True)
            time.sleep(20)
        return self.note('Build', code, seconds, log)

    def python_script(self, test):
        return f'python -m unittest discover -s {TESTS} -p {test}.py -v'

    def cpp(self):
        _, configure, _, tests = split_steps(self.job)
        tests = {s['name']: s for s in tests}
        began = time.time()
        self.ccache()
        # (the consoles' libraries are other parts' work: cmake/library_consoles.cmake. Without this the program waits for them all)
        step = dict(configure, run=configure['run'].replace('-DRECOMP_BUILD_CORES=ON', '-DRECOMP_BUILD_CORES=ON -DRECOMP_LIBRARIES_APART=ON'))
        if not self.in_a_row(step):
            return False
        self.phase('configure', began)
        began = time.time()
        every = self.targets()
        items = self.part.get('items')
        if items is None:   # gate: everything of these groups
            mine = [t for t, g in every.items() if g in self.part['groups']]
            items = [{'step': s, 'targets': [t for t in programs(tests[s]['run']) if t in self.known]} for s in self.part['steps']] + \
                    [{'py': f, 'targets': PY_NEEDS.get(f, [])} for f in self.part['py']]
            self.res['targets'] = {'all': len(every), 'mine': len(mine), 'every': hashlib.sha256('\n'.join(sorted(every)).encode()).hexdigest()}
        else:
            mine = []
        for i in items:
            for t in i['targets'] + [x for t in i['targets'] for x in ALSO.get(t, [])]:
                mine.append(next((to for pattern, to in TARGET_OF if re.fullmatch(pattern, t)), t))
        if unknown := [t for t in mine if t not in self.known]:
            self.res['steps'].append({'name': 'targets', 'ok': False, 'exit': 1, 'seconds': 0, 'why': [f"the build has no {', '.join(unknown)}"], 'tail': []})
            mine = [t for t in mine if t in self.known]
        good = self.build(mine) if mine else True
        self.phase('build', began)
        if hasattr(self, 'ccache_exe'):
            subprocess.run([str(self.ccache_exe), '--show-stats'], env=self.env)
        began, work, last = time.time(), [], []
        for i in items:
            if 'py' in i:
                work.append((i['py'], self.python_script(i['py']), {}))
                continue
            s = tests.get(i['step'], {})
            script = i.get('line') or s['run']
            row = (i['step'] if not i.get('line') else programs(i['line'])[0], self.fill(script), {k: self.fill(str(v)) for k, v in (s.get('env') or {}).items()})
            # (a step that builds the program anew or installs something runs alone, after the others)
            (last if re.search(r'-DRECOMP_GAMES=|apt-get', script) else work).append(row)
        seconds = json.loads((HERE / 'times.json').read_text('utf-8')).get(self.system, {})
        work.sort(key=lambda w: -seconds.get(w[0], 1))
        good = self.side_by_side(work) and good
        for name, script, env in last:
            if '-DRECOMP_GAMES=' in script:   # each game's own program: only that program, not every test again with it
                script = re.sub(r'(cmake --build --preset [\w-]+)(?=;)', r'\1 --target RecompArch', script)
            good = self.note(name, *self.execute(name, script, dict(self.env, **env), 5400)) and good
        self.phase('tests', began)
        return good

    def side_by_side(self, work):
        """[(name, script, environment)]; what fails runs again, alone"""
        good, again = True, []
        with cf.ThreadPoolExecutor(AT_ONCE) as pool:
            jobs = {pool.submit(self.execute, n, s, dict(self.env, **e)): (n, s, e) for n, s, e in work}
            for f in cf.as_completed(jobs):
                name, script, env = jobs[f]
                code, seconds, log = f.result()
                if code == 0:
                    self.note(name, code, seconds, log)
                else:
                    print(f'     {seconds:7.1f} s  {name}: failed, runs again alone at the end', flush=True)
                    again.append((name, script, env, log))
        for name, script, env, first in again:
            for _ in range(2):
                code, seconds, log = self.execute(name, script, dict(self.env, **env))
                if code == 0:
                    break
            good = self.note(name, code, seconds, log, first if code == 0 else None) and good
        return good

    def android(self):
        began = time.time()
        for s in self.job['steps']:
            if 'run' in s:
                if not self.in_a_row(s):
                    return False
                self.res['steps'].append({'name': s['name'], 'ok': True, 'exit': 0, 'seconds': round(time.time() - began, 1)})
                began = time.time()
        return True

    def run(self):
        try:
            if self.part['kind'] == 'android':
                good = self.android()
            else:
                began = time.time()
                good = True
                for s in split_steps(self.job)[0]:
                    if good and wanted_step(s.get('if'), self.system):
                        good = self.in_a_row(s, 3)   # (package servers and downloads fail now and then)
                self.phase('set-up', began)
                if good and self.part['kind'] == 'py':
                    began = time.time()
                    good = self.side_by_side([(t, self.python_script(t), {}) for t in self.part['py']])
                    self.phase('tests', began)
                elif good:
                    good = self.cpp()
            if good and all(s['name'] == 'Build' for s in self.res['steps']):   # (nothing failed because nothing ran)
                self.res['steps'].append({'name': 'no test ran', 'ok': False, 'exit': 1, 'seconds': 0, 'why': ['this part ran no test at all'], 'tail': []})
            self.res['ok'] = good and all(s['ok'] for s in self.res['steps'])
        finally:
            self.res['ended'] = time.time()
            (self.folder / f"result-{self.part['id']}.json").write_text(json.dumps(self.res, indent=1), 'utf-8')
        print(f"{self.part['id']}: {'passed' if self.res['ok'] else 'FAILED'} in {(self.res['ended'] - self.res['started']) / 60:.1f} min")
        return 0 if self.res['ok'] else 1


# ---- the table ----
def missing(p, results):
    """gate: what no part has done"""
    res = []
    for system in p['systems']:
        if system == 'android':
            continue
        mine = [r for i, r in results.items() if i.startswith(system + '-')]
        ran = [s['name'] for r in mine for s in r['steps']]
        steps = [s['name'] for s in split_steps(p['jobs'][system])[3] if wanted_step(s.get('if'), system)]
        res += [f'{system}: {n} ran {ran.count(n)} times' for n in steps + p['python'] if ran.count(n) != steps.count(n) + p['python'].count(n)]
        builds = [r['targets'] for r in mine if 'targets' in r]
        if len({b['every'] for b in builds}) != 1:
            res.append(f'{system}: the parts did not have the same list of targets')
        elif sum(b['mine'] for b in builds) != builds[0]['all']:
            res.append(f"{system}: {sum(b['mine'] for b in builds)} of {builds[0]['all']} targets were built")
    return res


def table(folder, where):
    p = json.loads((folder / 'plan.json').read_text('utf-8'))
    results = {r['id']: r for f in Path(where).rglob('result-*.json') for r in [json.loads(f.read_text('utf-8'))]}
    rows, notes, good = [], [], True
    for part in p['parts']:
        r = results.get(part['id'])
        if not r:
            rows.append(f"| {part['id']} | **NO RESULT** (see its page) | | |")
            good = False
            continue
        bad = [s for s in r['steps'] if not s['ok']]
        good = good and r['ok']
        tests = [s for s in r['steps'] if s['name'] != 'Build']
        rows.append(f"| {part['id']} | {'passed' if r['ok'] else '**FAILED**: ' + ', '.join(s['name'] for s in bad)} | {len(tests) - len([s for s in bad if s['name'] != 'Build'])} of {len(tests)} | "
                    f"{(r['ended'] - r['started']) / 60:.1f} ({', '.join(f'{k} {v / 60:.1f}' for k, v in r['phases'].items())}) |")
        for s in bad:
            notes.append(f"- **{part['id']}: {s['name']}**: `{(s.get('why') or ['?'])[0].replace('`', chr(39))}`")
        for s in r['steps']:
            if s.get('failed_first'):
                notes.append(f"- {part['id']}: {s['name']} FAILED at first and passed alone, find out why: `{s['failed_first'][0].replace('`', chr(39))}`")
            for x in s.get('skipped') or []:
                notes.append(f"- {part['id']}: {s['name']} skipped {x.replace('|', '/')}")
    if p['mode'] == 'gate' and len(results) == len(p['parts']):
        left = missing(p, results)
        good = good and not left
        notes = [f'- **LEFT OUT: {x}**' for x in left] + notes
    minutes = sum(r['ended'] - r['started'] for r in results.values()) / 60
    text = '\n'.join([f"## {'Passed' if good else 'FAILED'}: {p['what']}", '', f"Tree `{p['tree']}`; {len(p['parts'])} parts, {minutes:.0f} machine minutes; "
                      f"compiler cache: {p['ccache']}", '', '| Part | Result | Tests | Minutes |', '|---|---|---|---|', *rows, '', *notes, ''])
    print(text)
    if out := os.environ.get('GITHUB_STEP_SUMMARY'):
        with open(out, 'a', encoding='utf-8') as f:
            f.write(text[:900_000])
    (folder / 'summary.json').write_text(json.dumps({'ok': good, 'what': p['what'], 'tree': p['tree'], 'mode': p['mode'], 'results': results, 'notes': notes,
                                                    'parts': [x['id'] for x in p['parts']]}, indent=1), 'utf-8')
    return 0 if good else 1


def main():
    sys.stdout.reconfigure(encoding='utf-8', errors='replace')
    args = sys.argv[1:]
    todo = {'plan': (1, plan), 'checkout': (1, checkout), 'keys': (2, lambda f, n: Part(f, n).keys()), 'run': (2, lambda f, n: Part(f, n).run()), 'table': (2, table)}
    if not args or args[0] not in todo or len(args) != 1 + todo[args[0]][0]:
        print(__doc__)
        return 0 if args in ([], ['--help'], ['-h']) else 2
    return todo[args[0]][1](Path(args[1]).resolve(), *args[2:]) or 0


if __name__ == '__main__':
    sys.exit(main())
