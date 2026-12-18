# SPDX-License-Identifier: GPL-2.0-or-later
"""Write a "soak" script of random inputs, for stability runs that last a long time.

Usage:
    python tools/gen_soak.py OUT [--seconds S] [--seed N] [--head FILE] [--head-until T]

The file OUT uses the format --input-script reads for gamepad input: each line is one event,
"<start s> <duration s> <inputs>", where the inputs are buttons (UP, RB, A, B, X and so on)
or stick values (LX=0.50, for example) joined by "+".

  --seconds S      how long the whole script runs (default 900)
  --seed N         seed of the random choices (default 1); a given seed always yields an
                   identical file
  --head FILE      opening lines for the soak, taken from this script (default
                   tools/scripts/bk_smoke.txt if it is there; else the soak has no opening)
  --head-until T   the random part starts at T, and head lines that start at T or later are
                   dropped (default 118: by then the default head has reached the first
                   stage, before the HOME menu gets pressed and before the mission ends)

Until the clock reaches S - 10, the random part keeps mixing walks, attacks, guarding, D-pad
bursts, dialog answers, confirms, back presses and title-screen presses.
"""
import argparse
import os
import random

# Absolute (links left as they are) folder this generator lives in.
_FOLDER_OF_THIS_SCRIPT = os.path.dirname(os.path.abspath(__file__))
DEFAULT_HEAD = os.path.join(_FOLDER_OF_THIS_SCRIPT, 'scripts', 'bk_smoke.txt')

# (share in percent, action name); picks are weighted by these shares.
ACTIONS = [
    (32, 'move'), (23, 'slash'), (11, 'confirm'), (6, 'yes'), (10, 'dpad'),
    (4, 'back'), (4, 'guard'), (2, 'title'), (8, 'confirm'),
]


def fmt(x):
    """Format a time or duration with one decimal."""
    return f'{x:.1f}'


def read_head(path, until):
    """Non-blank lines of the head file whose first number is below `until`, unchanged."""
    if not path or not os.path.exists(path):
        return []
    lines = []
    with open(path, encoding='utf-8') as f:
        for raw in f:
            line = raw.rstrip('\r\n')
            if not line.strip():
                continue
            # Comment lines have no start time; the reader ignores them, so drop them.
            if line.lstrip().startswith('#'):
                continue
            if float(line.split()[0]) < until:
                lines.append(line)
    return lines


def make_action(rng, kind, t):
    """Return (event lines, time the action itself takes) for one action starting at t."""
    if kind == 'move':
        # Walk: stick held for 1-4 s, mostly forward with some sideways drift.
        dur = round(rng.uniform(1.0, 4.0), 1)
        lx = rng.uniform(-0.8, 0.8)
        ly = rng.uniform(0.3, 1.0)
        return [f'{fmt(t)} {fmt(dur)} LX={lx:.2f}+LY={ly:.2f}'], 0.0
    if kind == 'slash':
        return [f'{fmt(t)} 0.15 X'], 0.0
    if kind == 'confirm':
        return [f'{fmt(t)} 0.2 A'], 0.0
    if kind == 'yes':
        # Answer "yes" in a dialog: UP, then A half a second later.
        return [f'{fmt(t)} 0.2 UP', f'{fmt(t + 0.5)} 0.2 A'], 0.6
    if kind == 'dpad':
        # Press one direction 1-3 times, 0.4 s apart, then confirm with A.
        direction = rng.choice(['RIGHT', 'LEFT', 'UP', 'DOWN'])
        n = rng.randint(1, 3)
        lines = [f'{fmt(t + 0.4 * i)} 0.15 {direction}' for i in range(n)]
        # A starts 0.3 s after the n-th press slot ends (0.7 s after the last press starts).
        lines.append(f'{fmt(t + 0.4 * n + 0.3)} 0.2 A')
        return lines, 0.4 * n + 0.4
    if kind == 'back':
        return [f'{fmt(t)} 0.2 B'], 0.0
    if kind == 'guard':
        return [f'{fmt(t)} 0.5 RB'], 0.0
    if kind == 'title':
        return [f'{fmt(t)} 0.3 A+B'], 0.0
    raise AssertionError(kind)


def generate(seconds, seed, head_lines, head_until):
    """Return (opening lines, random lines, number of random events)."""
    rng = random.Random(seed)
    kinds = [k for _, k in ACTIONS]
    weights = [w for w, _ in ACTIONS]
    lines = []
    events = 0
    t = float(head_until)
    while t < seconds - 10:
        kind = rng.choices(kinds, weights)[0]
        new, extra = make_action(rng, kind, t)
        lines += new
        events += 1
        # Gap before the next action: 0.3-1.2 s, plus any extra the action took.
        gap = rng.randint(3, 12) / 10
        t = round(t + extra + gap, 1)
    return head_lines, lines, events


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('out', metavar='OUT', help='script file to write')
    ap.add_argument('--seconds', type=float, default=900, help='script length in seconds (default 900)')
    ap.add_argument('--seed', type=int, default=1, help='random seed (default 1)')
    ap.add_argument('--head', default=DEFAULT_HEAD,
                    help='script whose early lines open the soak (default tools/scripts/bk_smoke.txt if present)')
    ap.add_argument('--head-until', type=float, default=118,
                    help='keep head lines starting before this time; random part starts here (default 118)')
    args = ap.parse_args()

    head = read_head(args.head, args.head_until)
    head, body, events = generate(args.seconds, args.seed, head, args.head_until)
    with open(args.out, 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(head + body) + '\n')
    print(f'{events} random events, {args.seconds:g} s -> {args.out}')


if __name__ == '__main__':
    main()
