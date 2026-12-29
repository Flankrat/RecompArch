# SPDX-License-Identifier: GPL-3.0-or-later
"""Runs our own Xbox 360 test program (make_program.py --auto) without a window or a graphics card, and reads in its
log what it says: the game code the console's core made of it, its system calls, its sound and its save.

  python tools/x360_test/check.py <RecompArch_X360Test program> <folder with default.xex> [--log <file>]
                                  [--play <recomparch_x360_play>]

The program is what the Xbox 360 core builds when game/OWNTEST_X360/default.xex is there (cores/x360/game.cmake).
Three runs with one folder for the saves: none yet; the first one's save read again; that save cut off in between.
With --play also the console family's library next to it, which the hub plays: cores/x360/selftest/family_play.cpp is
its host, with two controllers that are plugged, unplugged and pressed.
Exit code 0 when everything was as it should be.
"""
import argparse
import glob
import shutil
import os
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import make_program   # noqa: E402

LIMIT = 120   # seconds for one run: it ends by itself after 240 pictures, four seconds


def run(program, game, folder):
    """(exit code, the program's own lines, the whole log) of one run"""
    env = dict(os.environ, RECOMP_MUTE='1')
    command = [os.path.abspath(program), f'--title.game_root={os.path.abspath(game)}', '--gpu.driver=null', '--ui.driver=recomparch-headless',
               '--ui.fullscreen=false', '--log.level=info', '--log.console=true', f'--app.user_root={folder}/user', f'--app.cache_root={folder}/cache',
               f'--app.log_root={folder}/logs', f'--app.config_file={folder}/none.toml']
    for old in glob.glob(f'{folder}/logs/*'):
        os.remove(old)
    try:
        done = subprocess.run(command, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=LIMIT, cwd=folder)
        code, text = done.returncode, done.stdout
    except subprocess.TimeoutExpired as e:
        code, text = f'still running after {LIMIT} s', e.stdout or b''
    text = text.decode('utf-8', 'replace')
    for path in glob.glob(f'{folder}/logs/*'):   # (Windows: a program with a window has no console)
        with open(path, encoding='utf-8', errors='replace') as f:
            text += f.read()
    lines = []
    for line in re.findall(r'owntest: (.*)', text):
        if line.strip() not in lines:            # (a line can be in the console's part and in the file's)
            lines.append(line.strip())
    return code, lines, text


def look(name, want, got, tests):
    wrong = [text for text, ok in tests if not ok]
    code, lines, _ = got
    if code != 0:
        wrong.insert(0, f'exit code {code}')
    at = 0
    for line in want:            # (in this order, others may be between them)
        try:
            at = lines.index(line, at) + 1
        except ValueError:
            wrong.append(f'no line "{line}" (in its place)')
    print(f'{name}: ' + ('ok' if not wrong else 'WRONG: ' + '; '.join(wrong)))
    return not wrong


STORIES = ('two', 'second', 'gap', 'moved', 'keyboard', 'away')   # recomparch_x360_play's


def play(host, program, story):
    """The library as the hub plays it: (whether all went well, what the host said)"""
    base = os.path.splitext(os.path.abspath(program))[0]
    library = next((p for p in (f'{base}/recomparch_x360.dll', f'{base}_family/recomparch_x360.so') if os.path.exists(p)), None)
    if not library:
        return False, f'no family library beside {program}'
    folder = tempfile.mkdtemp(prefix='x360-play-')
    try:
        make = os.path.join(folder, 'game')
        os.makedirs(make)
        with open(os.path.join(make, 'default.xex'), 'wb') as f:
            f.write(make_program.make())      # (the one that waits for its controllers)
        done = subprocess.run([os.path.abspath(host), library, make, os.path.join(folder, 'data'), story], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              timeout=900, cwd=folder)
        said = done.stdout.decode('utf-8', 'replace')
        # (both: an exit code alone could come from something else than its last step)
        return done.returncode == 0 and any(line.startswith('ok: ') for line in said.splitlines()), said
    except subprocess.TimeoutExpired as e:
        return False, 'still running after 900 s\n' + (e.stdout or b'').decode('utf-8', 'replace')
    finally:
        shutil.rmtree(folder, ignore_errors=True)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('program')
    p.add_argument('game', help='folder with the default.xex of make_program.py --auto')
    p.add_argument('--log', help='keeps the whole logs in this file')
    p.add_argument('--play', help='the core\'s recomparch_x360_play: plays the family library too')
    args = p.parse_args()
    good, logs = True, []
    end = 'ends after 240 pictures'
    with tempfile.TemporaryDirectory(prefix='x360-test-', ignore_cleanup_errors=True) as folder:
        first = run(args.program, args.game, folder)
        logs.append(first)
        # the tone is a quarter of full volume: 8192 of 32767, on both sides
        peaks = [int(x) for x in re.findall(r'audio out \d+ frames/s, peak (\d+)', first[2])]
        saves = [f for f in glob.glob(f'{folder}/user/**/data.bin', recursive=True) if 'cache' not in f]
        content = b''
        if len(saves) == 1:
            with open(saves[0], 'rb') as f:
                content = f.read()
        good &= look('first run', ['starts', 'no save', 'save 1 begins', 'save 1 is written', 'save 1 is whole', end], first,
                     [(f'sound level {peaks}, not about 8192', any(7000 < x < 9500 for x in peaks)),
                      (f'the save on the disk: {len(saves)} files, {len(content)} bytes', content == b'\0\0\0\1' * 0x4000)])
        logs.append(run(args.program, args.game, folder))
        good &= look('its save again', ['starts', 'save 1 is whole', 'save 2 begins', 'save 2 is written', 'save 2 is whole', end], logs[-1], [])
        if saves:
            with open(saves[0], 'r+b') as f:
                f.truncate(0x3000)
        logs.append(run(args.program, args.game, folder))
        good &= look('a save cut off', ['starts', 'save 2 is BROKEN (12288 bytes)', 'save 3 begins', 'save 3 is written', 'save 3 is whole', end], logs[-1], [])
    whole = '\n'.join(f'==== run {n + 1}: exit code {code}\n{text}' for n, (code, _, text) in enumerate(logs))
    if args.log:
        with open(args.log, 'w', encoding='utf-8') as f:
            f.write(whole)
    if not good:
        print(whole[-6000:])
    if args.play:
        for story in STORIES:
            right, said = play(args.play, args.program, story)
            print(f'the hub\'s library, {story}: ' + (said.strip().splitlines() or ['said nothing'])[-1])
            if not right:
                print(said[-6000:])
            good &= right
    return 0 if good else 1


if __name__ == '__main__':
    sys.exit(main())
