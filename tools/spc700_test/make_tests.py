#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes the programs recomparch_spc700_test compares recompiled code with the interpreter on.

    python tools/spc700_test/make_tests.py <out.inc> [--seed N]

Every opcode appears twice, with random operands, in programs that mean nothing. Every fourth program
lies in the direct page, where it changes itself all the time. Nothing in them comes from a game.
"""

import argparse
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from spc700 import emit_blocks, isa  # noqa: E402

PER_PROGRAM = 32


def instruction(rng, op, base):
    """Its bytes, with random operands; jumps stay near or in this program."""
    insn = isa.INSNS[op]
    tail = [rng.randrange(256) for _ in range(insn.length - 1)]
    if op in (0x3F, 0x5F):
        to = base + rng.randrange(80)
        tail = [to & 255, to >> 8]
    elif insn.flow in ("jump", "branch"):
        tail[-1] = rng.randrange(-40, 40) & 255
    return [op] + tail


def programs(seed):
    rng = random.Random(seed)
    picks = []
    for _ in range(2):
        half = list(range(256))
        rng.shuffle(half)
        picks += half
    for n, k in enumerate(range(0, len(picks), PER_PROGRAM)):
        base = 0x20 + rng.choice((0, 0x100)) if n % 4 == 3 else 0x8000
        data, starts = [], []
        for op in picks[k:k + PER_PROGRAM]:
            starts.append(base + len(data))
            data += instruction(rng, op, base)
        yield base, data + [0x2F, 0xFE], starts, k < 256  # for good: jump to itself
    # CLRP; DBNZ $23,+4: it counts down its own last byte, reads it after that and so jumps to 27, not to 28; NOPs; BRA
    yield 0x20, [0x20, 0x6E, 0x23, 0x04] + [0x00] * 6 + [0x2F, 0xFE], [0x20], False


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out")
    ap.add_argument("--seed", type=int, default=700)
    a = ap.parse_args()
    out, progs, total = ["/* Made by tools/spc700_test/make_tests.py */"], [], 0
    for n, (base, data, starts, all_starts) in enumerate(programs(a.seed)):
        def read_byte(addr, base=base, data=data):
            return data[addr - base] if 0 <= addr - base < len(data) else None

        # the second half: found from its start only, so that code without labels is tried too
        text, code = emit_blocks.emit_code(read_byte, starts if all_starts else starts[:1], "p%d" % n)
        out.append(text)
        out.append("static const uint8_t p%d_bytes[] = {%s};" % (n, ",".join(map(str, data))))
        out.append("static const uint32_t p%d_starts[] = {%s};" % (n, ",".join("0x%X" % s for s in starts)))
        progs.append("{p%d_bytes, %d, 0x%X, p%d_starts, %d, p%d_blocks, (uint32_t)(sizeof(p%d_blocks) / sizeof(Spc700Block))}"
                     % (n, len(data), base, n, len(starts), n, n))
        total += len(code.insns)
    out.append("static const TestProgram<Spc700Block> programs[] = {\n%s};" % ",\n".join(progs))
    Path(a.out).write_text("\n".join(out) + "\n", encoding="utf-8", newline="\n")
    print("SPC700 test programs: %d, %d instructions recompiled -> %s" % (len(progs), total, a.out))


if __name__ == "__main__":
    main()
