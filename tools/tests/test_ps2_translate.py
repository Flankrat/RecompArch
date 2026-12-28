# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for the PlayStation 2 build tools (tools/mips/r5900.py, tools/ps2/ee_translate.py) on
programs put together here (no game data):
  * the C++ instruction table is the Python one, and no word is two instructions;
  * a program's code is found through branches, calls, a pointer in its data and an address built by
    two instructions, and a file that isn't a PS2 program is refused with a sentence;
  * the translated program, compiled, ends with the same registers and memory as the interpreter
    (skipped without a C++ compiler that knows clang's vector types).

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import random
import struct
import subprocess
import sys
import tempfile
import unittest

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ROOT = os.path.dirname(TOOLS)
sys.path[:0] = [os.path.join(TOOLS, "ps2"), TOOLS, os.path.join(TOOLS, "tests")]
import ee_translate  # noqa: E402
from mips import isa, r5900  # noqa: E402
from cxx_compiler import find_cxx  # noqa: E402

VALUE = {name: value for name, _, value, _ in r5900.TABLE}
BASE = 0x100000


def ins(name, rs=0, rt=0, rd=0, sa=0, imm=0):
    """One instruction word. For the floating-point unit: rd = fs, rt = ft, sa = fd."""
    return VALUE[name] | rs << 21 | rt << 16 | rd << 11 | sa << 6 | (imm & 0xFFFF)


class Program:
    """Words from BASE on, with labels for branches."""

    def __init__(self):
        self.words, self.labels, self.fixes = [], {}, []

    def here(self):
        return BASE + 4 * len(self.words)

    def label(self, name):
        self.labels[name] = self.here()

    def add(self, *words):
        self.words += words

    def branch(self, name, to, rs=0, rt=0):
        self.fixes.append((len(self.words), "b", to))
        self.add(ins(name, rs, rt))

    def jump(self, name, to):
        self.fixes.append((len(self.words), "j", to))
        self.add(VALUE[name])

    def address(self, reg, to):
        self.fixes.append((len(self.words), "a", to))
        self.add(ins("lui", rt=reg), ins("addiu", reg, reg))

    def word(self, to):
        self.fixes.append((len(self.words), "w", to))
        self.add(0)

    def elf(self, entry="start"):
        w = list(self.words)
        for n, kind, to in self.fixes:
            a = self.labels[to]
            if kind == "b":
                w[n] |= (a - (BASE + 4 * n + 4)) >> 2 & 0xFFFF
            elif kind == "j":
                w[n] |= a >> 2 & 0x03FFFFFF
            elif kind == "w":
                w[n] = a
            else:
                w[n] |= (a + 0x8000) >> 16
                w[n + 1] |= a & 0xFFFF
        code = struct.pack(f"<{len(w)}I", *w)
        head = b"\x7fELF\x01\x01\x01" + bytes(9) + struct.pack("<HHIIIIIHHHHHH", 2, 8, 1, self.labels[entry], 52, 0, 0,
                                                              52, 32, 1, 40, 0, 0)
        return head + struct.pack("<8I", 1, 0x80, BASE, BASE, len(code), len(code) + 64, 7, 16) + bytes(0x80 - 84) + code


def program_of(parts, times=1):
    """A program file of [(address, bytes)], every part named `times` times. It starts at the first part."""
    at, heads, body = 52 + 32 * len(parts) * times, b"", b""
    for address, blob in parts:
        heads += struct.pack("<8I", 1, at + len(body), address, address, len(blob), len(blob), 7, 16) * times
        body += blob
    return b"\x7fELF\x01\x01\x01" + bytes(9) + struct.pack(
        "<HHIIIIIHHHHHH", 2, 8, 1, parts[0][0], 52, 0, 0, 52, 32, len(parts) * times, 40, 0, 0) + heads + body


def sample(seed):
    """A loop, both kinds of branch, calls (direct, through data, through an address made by code), a
    checked division, loads and stores, and a run of random calculations."""
    rng = random.Random(seed)
    p = Program()
    p.label("start")
    for r in range(8, 24):
        p.add(ins("lui", rt=r, imm=rng.getrandbits(16)), ins("ori", r, r, imm=rng.getrandbits(16)),
              ins("pcpyld", r, r - 1 if r > 8 else r, r))
        p.add(ins("mtc1", rt=r, rd=r))
    p.add(ins("lui", rt=4, imm=0x20), ins("addiu", 0, 5, imm=50))
    p.label("loop")
    calc = [n for n, _, _, f in r5900.TABLE if f == r5900.PLAIN and (n.startswith("p") and n not in ("pref", "pmfhl", "pmthl"))]
    calc += ["addu", "subu", "daddu", "slt", "sltu", "xor", "nor", "mult", "mult1", "maddu", "movn", "movz", "dsllv", "dsrav", "qfsrv"]
    real = ["add_s", "sub_s", "mul_s", "div_s", "madd_s", "msub_s", "max_s", "rsqrt_s", "adda_s", "mula_s", "cvt_w_s", "cvt_s_w", "c_lt_s"]
    for _ in range(120):
        a, b, d = (rng.randrange(8, 24) for _ in range(3))
        n = rng.choice(calc + real)
        p.add(VALUE[n] | (0 if n in real else a << 21) | b << 16 | (a if n in real else d) << 11 |
              (d << 6 if n in real else rng.randrange(32) << 6 if n in ("psllh", "psrlh", "psrah", "psllw", "psrlw", "psraw") else 0))
        if rng.random() < 0.05:  # how far vector unit 0 has got meanwhile (the driver starts a program that counts)
            p.branch("beq", f"unit {len(p.words)}")
            p.labels[f"unit {len(p.words) - 1}"] = p.here() + 4
            p.add(ins("cfc2", rt=rng.randrange(8, 24), rd=1), ins("cfc2", rt=d, rd=1))
            p.branch("bc2t", f"both {len(p.words)}")  # not taken: unit 1 doesn't run
            p.labels[f"both {len(p.words) - 1}"] = p.here() + 4
            p.add(ins("cfc2", rt=rng.randrange(8, 24), rd=1))
        if rng.random() < 0.05:  # the clock, read in a straight run and in the slots of three kinds of branch
            here = len(p.words)
            p.add(ins("mfc0", rt=d, rd=9))
            for k, name in enumerate(("beq", "bne", "bnel")):  # taken, not taken, not taken without its slot
                p.branch(name, f"clock {here} {k}")
                p.add(ins("mfc0", rt=rng.randrange(8, 24), rd=9))
                p.label(f"clock {here} {k}")
        if rng.random() < 0.2:
            p.add(ins("sq", 4, d, imm=16 * rng.randrange(8)), ins("lwr", 4, a, imm=rng.randrange(120)))
    p.add(ins("ori", 10, 10, imm=1), ins("divu", 9, 10))
    p.branch("bnel", "divided", 10, 0)
    p.add(ins("mflo", rd=11))
    p.add(ins("break"))
    p.label("divided")
    p.jump("jal", "leaf")
    p.add(ins("addiu", 4, 4, imm=128))  # the delay slot of the call
    p.address(6, "table")
    p.add(ins("lw", 6, 7), ins("jalr", 7, rd=31), 0)
    p.address(7, "built")
    p.add(ins("jalr", 7, rd=31), ins("daddu", 12, 0, 13))
    p.add(ins("addiu", 5, 5, imm=-1))
    p.branch("bne", "loop", 5, 0)
    p.add(ins("mtsab", 5, imm=3))
    p.add(ins("syscall"), 0)
    p.label("leaf")
    p.branch("bgezal", "leaf2", 0)
    p.add(ins("daddu", 31, 0, 3))  # sees the link the branch just made
    p.label("leaf2")
    p.address(31, "back")  # returns somewhere else than to its caller, as thread switches do
    p.add(ins("jr", 31), 0)
    # (a function right behind a plain j would be missed: the finder looks for "jr ra" in front of a start)
    p.label("pointed")
    p.add(ins("jr", 31), ins("xor", 14, 15, 14))
    p.label("built")
    p.add(ins("jr", 31), ins("paddb", 16, 17, 16))
    p.label("back")
    p.jump("j", "after")
    p.add(0)
    p.label("table")
    p.word("pointed")
    p.add(1)  # the list's end: no instruction, so the list isn't taken for code
    # "leaf" came back here instead of to its caller: go on where the caller would.
    p.label("after")
    p.jump("j", "resume")
    p.add(0)
    p.labels["resume"] = p.labels["divided"] + 8
    return p


DRIVER = r"""
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "ps2/ee_mips.h"
#include "ps2/vu.h"
#include "mips/mips_code.h"
#include "main_functions.h"
static bool g_done;
static void Trap(ee::State& s, ee::Trap what, uint32_t) { g_done = true; s.limit = 0; if (what != ee::Trap::Syscall) std::printf("trap %d at %x\n", (int)what, s.pc); }
// "clock": hardware that changes with the time. D_PCR asks for channel 0; D_STAT says it is done on some cycles and not on
// others, by a hash of the cycle (no period a loop could fall in step with, so a read one or more cycles off shows).
static void Clock(void* user, uint32_t address, void* out, uint32_t size)
{
    uint32_t h = (uint32_t)((ee::State*)user)->cycles * 0x9E3779B1u; // (mixed further: cycles a loop's length apart differ too)
    h = (h ^ h >> 15) * 0x85EBCA77u;
    const uint32_t v = (address & 0xFFFF) == 0xE020 ? 1u : (h ^ h >> 13) >> 31;
    std::memset(out, 0, size);
    std::memcpy(out, &v, size < 4 ? size : 4);
}
int main(int argc, char** argv)
{
    std::vector<uint8_t> ram[2]; ee::State s[2]{}; std::vector<uint8_t> scratch(ee::SCRATCH_SIZE);
    unsigned long long left = 0;
    // Vector unit 0 counts in vi1: iaddiu vi1, vi1, 1 / b to the start / the branch's slot.
    static vu::Machine unit[2]; std::vector<uint8_t> memory(0x1000), code(0x1000);
    const uint32_t count[] = {0x10010801, 0x2FF, 0x400007FE, 0x2FF, 0x8000033C, 0x2FF}; std::memcpy(code.data(), count, sizeof count);
    for (int k = 0; k < 2; k++)
    {
        ram[k].resize(ee::RAM_SIZE);
        FILE* f = std::fopen(argv[1], "rb"); std::fseek(f, 0x80, SEEK_SET); (void)!std::fread(&ram[k][0x100000], 1, 1 << 20, f); std::fclose(f);
        s[k].bus = {ram[k].data(), scratch.data(), nullptr, nullptr, nullptr}; s[k].trap = Trap; s[k].pc = 0x100000; g_done = false;
        if (argc == 3 && std::strcmp(argv[2], "clock") == 0) s[k].bus.user = &s[k], s[k].bus.read = Clock;
        if (argc != 3) vu::Reset(unit[k], 0, memory.data(), code.data()), vu::Start(unit[k], 0), s[k].vu[0] = &unit[k];
        if (argc > 3) // memory holds other code than what was compiled
            ee::Store<uint32_t>(s[k], (uint32_t)std::strtoul(argv[2], nullptr, 16), (uint32_t)std::strtoul(argv[3], nullptr, 16));
        mips_code_init(&s[k]); mips_code_add(&s[k], &mips_piece_main);
        for (int n = 0; n < 1000000 && !g_done; n++)
        {
            const MipsFn fn = k ? mips_code_find(&s[k], s[k].pc) : nullptr; s[k].limit = s[k].cycles + 1000;
            if (fn) fn(&s[k]); else left += k * ee::InterpretBlock(s[k]);
        }
        if (!g_done) return std::printf("never ends\n"), 1;
    }
    const bool same = !std::memcmp(s[0].r, s[1].r, sizeof s[0].r) && !std::memcmp(&s[0].hi, &s[1].hi, 32) && !std::memcmp(s[0].f, s[1].f, sizeof s[0].f)
        && s[0].acc == s[1].acc && s[0].fcr31 == s[1].fcr31 && s[0].pc == s[1].pc && s[0].cycles == s[1].cycles && ram[0] == ram[1];
    std::printf("%s after %llu instructions, %llu of them interpreted\n", same ? "same" : "DIFFERENT", (unsigned long long)s[1].cycles, left);
    for (int k = 0; k < 2; k++) // the counts the "clock" tests keep in r8, r9, r13, r15
        std::printf("counts %u %u %u %u\n", s[k].r[8].w[0], s[k].r[9].w[0], s[k].r[13].w[0], s[k].r[15].w[0]);
    return same && (s[1].cycles > 5000 || argc > 2) ? 0 : 1;
}
"""


class TableTest(unittest.TestCase):
    def test_cpp_table_is_current(self):
        with open(os.path.join(ROOT, "runtime", "ps2", "ee_isa.inc"), encoding="utf-8") as f:
            self.assertEqual(f.read(), r5900.inc_text(), "run tools/mips/r5900.py --inc runtime/ps2/ee_isa.inc")

    def test_no_word_is_two_instructions(self):
        names = [row[0] for row in r5900.TABLE]
        self.assertEqual(len(names), len(set(names)))
        for a in r5900.TABLE:
            self.assertEqual(r5900.lookup(a[2])[0], a[0])
            for b in r5900.TABLE:
                if a is not b:
                    self.assertTrue((a[2] ^ b[2]) & a[1] & b[1], f"{a[0]} and {b[0]}")

    def test_known_words(self):
        for word, name in [(0x03E00008, "jr"), (0x27BDFFE0, "addiu"), (0x7FB00000, "sq"), (0x70A41588, "pextlh"),
                           (0x46010002, "mul_s"), (0x4A0002FF, "vu0_macro"), (0, "sll")]:
            self.assertEqual(r5900.lookup(word)[0], name)
        self.assertIsNone(r5900.lookup(0x0000001C))  # dmult: not on this processor
        self.assertEqual(isa.decode(0x1000FFFF, r5900.R5900, 0x1000).target, 0x1000)

    def test_shared_front_end_reads_the_same(self):
        self.assertEqual(isa.check_table(r5900.R5900), [])
        for name, _, value, flow in r5900.TABLE:
            i = isa.decode(value, r5900.R5900)
            self.assertEqual(i.op, name)
            self.assertEqual((i.has_slot, i.likely), (flow in ("BRANCH", "LIKELY", "JUMP", "JUMPREG"), flow == "LIKELY"), name)


class TranslateTest(unittest.TestCase):
    def test_finds_code(self):
        p = sample(1)
        prog = ee_translate.find(p.elf())
        blocks = {a for f in prog.functions for a in f.blocks}
        for name in ("start", "loop", "divided", "leaf", "pointed", "built"):
            self.assertIn(p.labels[name], blocks, name)
        self.assertNotIn(p.labels["table"], blocks, "a list of addresses was taken for code")

    def test_refuses_other_files(self):
        good = sample(1).elf()
        for bad in (good[:0x80] + b"\x1c\0\0\0" + good[0x84:],  # no instruction where it starts
                    program_of([(BASE, struct.pack("<I", ins("jr", 31)))]),  # a jump as its last word
                    b"", b"MZ" + bytes(100), good[:60], good[:18] + b"\x03\x00" + good[20:],
                    good[:44] + b"\0\0" + good[46:],  # no parts
                    good[:24] + bytes(4) + good[28:],  # starts outside of them
                    good[:60] + b"\0\0\xff\x01" + good[64:]):  # reaches past the end of the memory
            with self.assertRaises(ee_translate.ElfError):
                ee_translate.translate(bad)
        # Parts that together are bigger than the memory: many may name the same place in the file.
        parts = [(BASE, bytes(2 << 20))]
        ee_translate.read_program(program_of(parts, 16))
        with self.assertRaises(ee_translate.ElfError):
            ee_translate.read_program(program_of(parts, 17))

    def test_parts_far_apart(self):
        """The output grows with the program, not with the distance between its parts."""
        code = struct.pack("<2I", ins("jr", 31), 0)
        def size(files):
            return sum(map(len, files.values()))
        near = size(ee_translate.translate(program_of([(BASE, code)]))[0])
        for far in (0x01F00000, 0x70000000, 0x80100000):  # the memory's end, the scratchpad, the kernel's view
            start = struct.pack("<4I", ins("lui", rt=7, imm=far >> 16), ins("ori", 7, 7, imm=far), ins("jalr", 7, rd=31), 0)
            there = struct.pack("<I", ins("addiu", 29, 29, imm=-16)) + code
            files, facts = ee_translate.translate(program_of([(BASE, start + code), (far, there)]))
            self.assertEqual(facts["functions"], 2)
            self.assertLess(size(files), near + 5000, hex(far))

    def test_reads_all_views_of_the_memory(self):
        good = sample(1).elf()
        for view in (0x20000000, 0x30000000, 0x80000000, 0xA0000000):
            moved = bytearray(good)
            struct.pack_into("<I", moved, 24, BASE | view)
            struct.pack_into("<I", moved, 60, BASE | view)
            entry, parts = ee_translate.read_program(bytes(moved))
            self.assertEqual((entry, parts[0][0]), (BASE | view, BASE | view))
            ee_translate.translate(bytes(moved))

    def test_trap_knows_its_place(self):
        """An instruction this version can't run stops the program right there, compiled or not."""
        p = Program()
        p.label("start")
        p.add(ins("addiu", 0, 8, imm=1), 0x4A0002FF, ins("addiu", 0, 9, imm=2), ins("jr", 31), 0)
        with tempfile.TemporaryDirectory() as d:
            r = self.run_both(d, p.elf(), "short")
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertEqual(r.stdout.count(f"trap 5 at {BASE + 8:x}\n"), 2, r.stdout)

    def test_hardware_seen_at_its_own_time(self):
        """Compiled code charges a block's cycles at its start. A read of a hardware register early in a long block (lw
        and ld of D_STAT) must still see the time the interpreter sees there, which charges one cycle before each
        instruction. The driver's "clock" hardware says done on some cycles only (a hash of the cycle)."""
        p = Program()
        p.label("start")
        p.add(ins("lui", rt=10, imm=0x1001), ins("addiu", 0, 12, imm=60))
        p.label("loop")
        p.add(ins("lw", 10, 11, imm=-0x1FF0), ins("addu", 13, 11, rd=13))   # r13: how often lw saw done
        p.add(ins("ld", 10, 14, imm=-0x1FF0), ins("addu", 15, 14, rd=15))   # r15: how often ld saw done
        p.add(*[0] * 8)                                                       # (the block goes on long after both)
        p.add(ins("addiu", 12, 12, imm=-1))
        p.branch("bne", "loop", rs=12)
        p.add(0, ins("addiu", 0, 3, imm=0x23), ins("syscall"))
        counts = self.clock_counts(p)
        self.assertTrue(all(0 < c < 60 for c in (counts[2], counts[3])), counts)   # the clock really changed what each saw

    def test_condition_seen_at_its_own_time(self):
        """bc0t and bc0fl ask whether the transfers D_PCR names are done (D_STAT): at the branch's own time, as the
        interpreter does, not after the slot is charged too. gsKit's vsync example waits for its transfers with bc0t."""
        p = Program()
        p.label("start")
        p.add(ins("addiu", 0, 12, imm=60))
        p.label("loop")
        p.branch("bc0t", "yes")
        p.add(0, ins("addiu", 8, 8, imm=1))       # r8: how often bc0t said not done
        p.label("yes")
        p.branch("bc0fl", "no")
        p.add(ins("addiu", 9, 9, imm=1))          # r9: bc0fl taken (its slot runs only then)
        p.label("no")
        p.add(ins("addiu", 12, 12, imm=-1))
        p.branch("bne", "loop", rs=12)
        p.add(0, ins("addiu", 0, 3, imm=0x23), ins("syscall"))
        counts = self.clock_counts(p)
        self.assertTrue(all(0 < c < 60 for c in (counts[0], counts[1])), counts)

    def clock_counts(self, p):
        """Runs p both ways with the driver's "clock" hardware: they must end the same. The counts in r8, r9, r13, r15."""
        with tempfile.TemporaryDirectory() as d:
            r = self.run_both(d, p.elf(), "clock")
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn("same after", r.stdout)
            return [int(v) for v in r.stdout.split("counts ")[1].split()[:4]]

    def test_every_memory_access_at_its_own_time(self):
        """Every load and store that can't trap gives back the cycles its block has charged but not run yet, so that a
        hardware register sees the access at its own time (stores too: a write that starts a transfer)."""
        class Ctx:
            left, slot = 3, 0
            block = type("Block", (), {"kind": "fall"})   # (no loop)
        names = "lb lh lwl lw lbu lhu lwr lwu ld ldl ldr lq lwc1 sb sh swl sw sdl sdr swr sd sq swc1".split()
        rows = {isa.decode(value, r5900.R5900).row for _, _, value, _ in r5900.TABLE}
        self.assertEqual(sorted(r.name for r in rows if r.mem and not r.traps), sorted(names))   # (the table names the same ones)
        for op in names:
            insn = isa.decode(VALUE[op], r5900.R5900, BASE)
            text = " ".join(r5900.emit(insn, Ctx()))
            self.assertTrue(text.startswith("MIPS_CYCLES(s, -3); ") and text.endswith(" MIPS_CYCLES(s, 3);"), f"{op}: {text}")
        # The two that can trap (vector unit 0 may not be there for them) do so at their own time too, and leave the compiled
        # code when the system changed where the program goes on: before the cycles are charged again.
        self.assertEqual(sorted(r.name for r in rows if r.mem and r.traps), ["lqc2", "sqc2"])
        for op in ("lqc2", "sqc2"):
            insn = isa.decode(VALUE[op], r5900.R5900, BASE)
            text = " ".join(r5900.emit(insn, Ctx()))
            self.assertRegex(text, r"s->pc = next; MIPS_CYCLES\(s, -3\); .*if \(s->pc != next \|\| s->limit == 0\) return; MIPS_CYCLES\(s, 3\); }$")

    def test_compiled_equals_interpreted(self):
        for seed in range(1, 1 + int(os.environ.get("RECOMP_PS2_SEEDS", 4))):
            with tempfile.TemporaryDirectory() as d:
                r = self.run_both(d, sample(seed).elf())
                self.assertEqual(r.returncode, 0, f"seed {seed}: {r.stdout}{r.stderr}")
                self.assertIn(", 0 of them interpreted", r.stdout)
                # One function's bytes changed after the build (an overlay, a program that rewrites itself): the
                # old compiled function must not run.
                at = sample(seed).labels["pointed"] + 4
                r = self.start([os.path.join(d, "t.exe"), os.path.join(d, "p.elf"), f"{at:x}", f"{ins('nor', 14, 15, 14):x}"])
                self.assertEqual(r.returncode, 0, f"seed {seed}, changed code: {r.stdout}{r.stderr}")
                self.assertNotIn(", 0 of them interpreted", r.stdout)

    def test_which_loops_only_wait(self):
        """A loop whose rounds are all the same may be cut short; one that counts, stores, follows a list or keeps a part of a register may not."""
        ld, andi, nop = ins("ld", 3, 2), ins("andi", 2, 2, imm=8), 0
        for waits, words, branch in [
                (True, (ld, andi), ("beq", 2, 0)), (True, (ins("lui", rt=3, imm=0x1200), ins("lw", 3, 2)), ("bgez", 2, 0)), (True, (ld, andi), ("beql", 2, 0)),
                (False, (ld, ins("addiu", 4, 4, imm=1)), ("bne", 2, 4)),   # counts
                (False, (ld, ins("sw", 3, 0)), ("beq", 2, 0)),             # stores
                (False, (ins("lw", 2, 2),), ("bne", 2, 0)),                # goes from one place to the next
                (False, (ins("movn", 2, 5, 6), ld), ("beq", 2, 0)),        # keeps what was there, or not
                (False, (ins("lwl", 3, 2),), ("beq", 2, 0)), (False, (ld, ins("mfc0", rt=4, rd=9)), ("beq", 2, 0)),
                (False, (ld, ins("lwc1", 3, 4)), ("beq", 2, 0)), (False, (andi, ins("xor", 2, 5, 2)), ("beq", 2, 0))]:
            p = Program()
            p.label("start")
            p.add(ins("lui", rt=3, imm=0x20))
            p.label("again")
            p.add(*words)
            p.branch(branch[0], "again", *branch[1:])
            p.add(nop, ins("jr", 31), 0)
            prog = ee_translate.find(p.elf())
            block = next(f.blocks[p.labels["again"]] for f in prog.functions if p.labels["again"] in f.blocks)
            self.assertEqual(r5900.waits(block), waits, [str(i) for i in block.insns])
            text = "".join(ee_translate.translate(p.elf())[0].values())
            self.assertEqual("EeWait(*s, " in text, waits)

    def run_both(self, d, elf, *args):
        """Builds DRIVER with the translated program in the folder d and runs it."""
        cxx = find_cxx()
        if not cxx or "g++" in os.path.basename(cxx[0]).replace("clang++", ""):
            self.skipTest("no clang++")
        with open(os.path.join(d, "p.elf"), "wb") as f:
            f.write(elf)
        files = ee_translate.translate(elf)[0]
        for name, text in files.items():
            with open(os.path.join(d, name), "w", encoding="utf-8") as f:
                f.write(text)
        with open(os.path.join(d, "driver.cpp"), "w", encoding="utf-8") as f:
            f.write(DRIVER)
        exe, inc = os.path.join(d, "t.exe"), os.path.join(ROOT, "runtime")
        sources = [os.path.join(d, n) for n in ["driver.cpp", *files] if n.endswith(".cpp")]
        sources += [os.path.join(inc, "ps2", n) for n in ("ee_interp.cpp", "ee_vu.cpp", "vu.cpp")]
        r = self.start(cxx + ["-std=c++20", "-O1", "-w", "-I", inc, "-I", os.path.join(inc, "mips"), "-I", d, *sources, "-o", exe])
        self.assertEqual(r.returncode, 0, r.stderr[-3000:])
        return self.start([exe, os.path.join(d, "p.elf"), *args])

    @staticmethod
    def start(command):
        return subprocess.run(command, capture_output=True, text=True)


if __name__ == "__main__":
    unittest.main()
