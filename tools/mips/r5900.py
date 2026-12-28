# SPDX-License-Identifier: GPL-3.0-or-later
"""The PlayStation 2's main processor (the R5900, "Emotion Engine") for the MIPS front end.

  R5900        the processor: its table and its plugs, for flow.py and emit.py
  TABLE        [(name, mask, value, flow)], every instruction, MIPS I ones included
  lookup(word) the table's row of a word, or None

One table, two readers, so they can't disagree: generated code calls the function of the same name,
`ee::op_<name>`, in runtime/ps2/ee_ops.h, and so does the interpreter that takes over where no
compiled code exists; runtime/ps2/ee_isa.inc is the table written out for it (a test compares them).
The MIPS I instructions are in it too because they mean something else here: registers are 128 bits
wide and a 32-bit result fills 64 of them with its sign.

The R5900 is a 64-bit MIPS III processor with some instructions left out (no 64-bit multiply and
divide, no LL/SC, no double-precision floats) and many added (128-bit registers and the multimedia
set, a second multiplier, its own floating-point unit). Names follow the EE Core instruction manual,
as PCSX2's pcsx2/R5900OpcodeTables.cpp does, in lower case.

Usage:
  python tools/mips/r5900.py --inc runtime/ps2/ee_isa.inc     write the C++ table
  python tools/mips/r5900.py --decode 70a41234                say what one word is
"""
import argparse
import os
import sys

if __package__:
    from . import isa
else:   # run as a program
    sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    from mips import isa

# What an instruction does to the flow of the program.
PLAIN = "PLAIN"      # goes on with the next instruction
BRANCH = "BRANCH"    # to a fixed address or on; the next instruction (the delay slot) always runs first
LIKELY = "LIKELY"    # the same, but the delay slot runs only when the branch is taken
JUMP = "JUMP"        # always to a fixed address (j, jal), after the delay slot
JUMPREG = "JUMPREG"  # to an address in a register (jr, jalr), after the delay slot
TRAP = "TRAP"        # may leave to the system (syscall, break, eret, trap-if, additions that check overflow, vector unit 0)

TABLE = []  # (name, mask, value, flow)


def _add(name, mask, value, flow=PLAIN):
    TABLE.append((name, mask, value, flow))


def _group(names, shift, mask, value, flow=PLAIN):
    """A run of names, one per value of the field at `shift`; "-" leaves a hole."""
    for n, name in enumerate(names.split()):
        if name != "-":
            _add(name, mask, value + (n << shift), flow)


# --- by the main opcode (bits 31-26) ---
_MAIN = 0xFC000000
_group("j jal", 26, _MAIN, 0x02 << 26, JUMP)
_group("beq bne blez bgtz", 26, _MAIN, 0x04 << 26, BRANCH)
_add("addi", _MAIN, 0x08 << 26, TRAP)
_group("addiu slti sltiu andi ori xori lui", 26, _MAIN, 0x09 << 26)
_group("beql bnel blezl bgtzl", 26, _MAIN, 0x14 << 26, LIKELY)
_add("daddi", _MAIN, 0x18 << 26, TRAP)
_group("daddiu ldl ldr - - lq sq", 26, _MAIN, 0x19 << 26)
_group("lb lh lwl lw lbu lhu lwr lwu sb sh swl sw sdl sdr swr cache", 26, _MAIN, 0x20 << 26)
_group("lwc1 - pref - - - ld - swc1 - - - - - sd", 26, _MAIN, 0x31 << 26)
_add("lqc2", _MAIN, 0x36 << 26, TRAP)
_add("sqc2", _MAIN, 0x3E << 26, TRAP)

# --- SPECIAL (opcode 0), by bits 5-0 ---
_FN = 0xFC00003F
_group("sll - srl sra sllv - srlv srav", 0, _FN, 0x00)
_group("jr jalr", 0, _FN, 0x08, JUMPREG)
_group("movz movn", 0, _FN, 0x0A)
_group("syscall break", 0, _FN, 0x0C, TRAP)
_group("sync mfhi mthi mflo mtlo dsllv - dsrlv dsrav mult multu div divu", 0, _FN, 0x0F)
_add("add", _FN, 0x20, TRAP)
_add("addu", _FN, 0x21)
_add("sub", _FN, 0x22, TRAP)
_group("subu and or xor nor mfsa mtsa slt sltu", 0, _FN, 0x23)
_add("dadd", _FN, 0x2C, TRAP)
_add("daddu", _FN, 0x2D)
_add("dsub", _FN, 0x2E, TRAP)
_add("dsubu", _FN, 0x2F)
_group("tge tgeu tlt tltu teq - tne", 0, _FN, 0x30, TRAP)
_group("dsll - dsrl dsra dsll32 - dsrl32 dsra32", 0, _FN, 0x38)

# --- REGIMM (opcode 1), by bits 20-16 ---
_RI = 0xFC1F0000
_group("bltz bgez", 16, _RI, 0x04000000, BRANCH)
_group("bltzl bgezl", 16, _RI, 0x04020000, LIKELY)
_group("tgei tgeiu tlti tltiu teqi - tnei", 16, _RI, 0x04080000, TRAP)
_group("bltzal bgezal", 16, _RI, 0x04100000, BRANCH)
_group("bltzall bgezall", 16, _RI, 0x04120000, LIKELY)
_group("mtsab mtsah", 16, _RI, 0x04180000)

# --- MMI (opcode 0x1C): the multimedia set and the second multiplier ---
_MM = 0x70000000
_group("madd maddu - - plzcw", 0, _FN, _MM)
_group("mfhi1 mthi1 mflo1 mtlo1", 0, _FN, _MM | 0x10)
_group("mult1 multu1 div1 divu1", 0, _FN, _MM | 0x18)
_group("madd1 maddu1", 0, _FN, _MM | 0x20)
_group("pmfhl pmthl - - psllh - psrlh psrah", 0, _FN, _MM | 0x30)
_group("psllw - psrlw psraw", 0, _FN, _MM | 0x3C)
_SUB = 0xFC0007FF  # the four sub-tables: which one in bits 5-0, the instruction in bits 10-6
_group("paddw psubw pcgtw pmaxw paddh psubh pcgth pmaxh paddb psubb pcgtb - - - - - "
       "paddsw psubsw pextlw ppacw paddsh psubsh pextlh ppach paddsb psubsb pextlb ppacb - - pext5 ppac5",
       6, _SUB, _MM | 0x08)
_group("- pabsw pceqw pminw padsbh pabsh pceqh pminh - - pceqb - - - - - "
       "padduw psubuw pextuw - padduh psubuh pextuh - paddub psubub pextub qfsrv",
       6, _SUB, _MM | 0x28)
_group("pmaddw - psllvw psrlvw pmsubw - - - pmfhi pmflo pinth - pmultw pdivw pcpyld - "
       "pmaddh phmadh pand pxor pmsubh phmsbh - - - - pexeh prevh pmulth pdivbw pexew prot3w",
       6, _SUB, _MM | 0x09)
_group("pmadduw - - psravw - - - - pmthi pmtlo pinteh - pmultuw pdivuw pcpyud - "
       "- - por pnor - - - - - - pexch pcpyh - - pexcw",
       6, _SUB, _MM | 0x29)

# --- COP0 (opcode 0x10): system control ---
_CO = 0xFFE00000
_add("mfc0", _CO, 0x40000000)
_add("mtc0", _CO, 0x40800000)
_group("bc0f bc0t", 16, 0xFFFF0000, 0x41000000, BRANCH)
_group("bc0fl bc0tl", 16, 0xFFFF0000, 0x41020000, LIKELY)
_FS = 0xFFE0003F
_group("tlbr tlbwi - - - tlbwr - tlbp", 0, _FS, 0x42000001)
_add("eret", _FS, 0x42000018, TRAP)
_group("ei di", 0, _FS, 0x42000038)

# --- COP1 (opcode 0x11): the floating-point unit ---
_add("mfc1", _CO, 0x44000000)
_add("cfc1", _CO, 0x44400000)
_add("mtc1", _CO, 0x44800000)
_add("ctc1", _CO, 0x44C00000)
_group("bc1f bc1t", 16, 0xFFFF0000, 0x45000000, BRANCH)
_group("bc1fl bc1tl", 16, 0xFFFF0000, 0x45020000, LIKELY)
_group("add_s sub_s mul_s div_s sqrt_s abs_s mov_s neg_s", 0, _FS, 0x46000000)
_add("rsqrt_s", _FS, 0x46000016)
_group("adda_s suba_s mula_s - madd_s msub_s madda_s msuba_s", 0, _FS, 0x46000018)
_add("cvt_w_s", _FS, 0x46000024)
_group("max_s min_s", 0, _FS, 0x46000028)
_group("c_f_s - c_eq_s - c_lt_s - c_le_s", 0, _FS, 0x46000030)
_add("cvt_s_w", _FS, 0x46800020)

# --- COP2 (opcode 0x12): vector unit 0 used as a coprocessor. Its calculations (bit 25 set) are one row
# here: runtime/ps2/vu_isa.inc tells them apart. All count as able to trap: the unit may be missing, or
# run a program that never ends. ---
_add("qmfc2", _CO, 0x48200000, TRAP)
_add("cfc2", _CO, 0x48400000, TRAP)
_add("qmtc2", _CO, 0x48A00000, TRAP)
_add("ctc2", _CO, 0x48C00000, TRAP)
_group("bc2f bc2t", 16, 0xFFFF0000, 0x49000000, BRANCH)
_group("bc2fl bc2tl", 16, 0xFFFF0000, 0x49020000, LIKELY)
_add("vu0_macro", 0xFE000000, 0x4A000000, TRAP)


# ---- the same table for flow.py and emit.py ----
# Which general registers an instruction reads and writes. Only the finder looks (at address
# arithmetic before a jump table, at function pointers put together by two instructions), so "none"
# is a safe answer for the rest; the multimedia set all writes rd.
isa.FORMS.update({"mult,d": ("st", "d", ""), "quad": ("st", "d", "")})
_FORM = {}
for _names, _form in [
        ("sll srl sra dsll dsrl dsra dsll32 dsrl32 dsra32", "d,t,sa"), ("sllv srlv srav dsllv dsrlv dsrav", "d,t,s"),
        ("addu subu and or xor nor slt sltu daddu dsubu add sub dadd dsub movz movn", "d,s,t"),
        ("addiu slti sltiu addi daddi daddiu", "t,s,imm"), ("andi ori xori", "t,s,uimm"), ("lui", "t,uimm"),
        ("lb lbu lh lhu lw lwu ld lq", "load"), ("lwl lwr ldl ldr", "loadpart"),
        ("sb sh sw sd sq swl swr sdl sdr", "store"), ("lwc1 lqc2", "copload"), ("swc1 sqc2", "copstore"),
        ("mult multu mult1 multu1 madd maddu madd1 maddu1", "mult,d"), ("div divu div1 divu1", "s,t"),
        ("mfhi mflo mfhi1 mflo1 mfsa", "d"), ("mthi mtlo mthi1 mtlo1 mtsa mtsab mtsah", "s"),
        ("mfc0 mfc1 cfc1 qmfc2 cfc2", "mfc"), ("mtc0 mtc1 ctc1 qmtc2 ctc2", "mtc"),
        ("jr", "jr"), ("jalr", "jalr"), ("j", "target"), ("jal", "target,link"),
        ("beq bne beql bnel", "s,t,rel"), ("blez bgtz blezl bgtzl bltz bgez bltzl bgezl", "s,rel"),
        ("bltzal bgezal bltzall bgezall", "s,rel,link")]:
    for _n in _names.split():
        _FORM[_n] = _form
_MEM = {"b": 1, "h": 2, "w": 4, "d": 8, "q": 16}


def _row(name, mask, value, flow):
    form = _FORM.get(name, "quad" if value >> 26 == 0x1C else "none")
    kind = {BRANCH: "branch", LIKELY: "branch", JUMP: "call" if name == "jal" else "jump",
            JUMPREG: "call_reg" if name == "jalr" else "jump_reg"}.get(flow)
    if name in ("syscall", "break", "eret"):
        kind = "eret" if name == "eret" else "trap"
    elif name in ("ei", "mtc0"):
        kind = "sync"   # interrupts may be allowed from here on
    mem = None
    if form in ("load", "loadpart", "store", "copload", "copstore"):
        size = 4 if name.endswith("c1") else 16 if name.endswith("c2") else _MEM[name[1]]
        mem = (size, form == "load" and name[-1] != "u", form in ("store", "copstore"))
    return isa.Row(name, mask, value, form, flow=kind, likely=flow == LIKELY, mem=mem, traps=flow == TRAP and kind is None)


def _call(insn):
    return f"ee::op_{insn.op}(*s, 0x{insn.word:08X}u)"


# What a loop that only waits is made of: loads, and sums that can't trap, all on the general registers. (movz, movn, lwl and friends keep a part of
# what was there, so they aren't in the list.)
_WAITING = frozenset("""lb lbu lh lhu lw lwu ld lq lui addiu daddiu slti sltiu andi ori xori addu subu daddu dsubu and or xor nor slt sltu
    sll srl sra dsll dsrl dsra dsll32 dsrl32 dsra32 beq bne blez bgtz bltz bgez beql bnel blezl bgtzl bltzl bgezl""".split())


def waits(block):
    """Whether a block that jumps back to its own start only waits: it stores nothing, and nothing it works out goes from one round into the next. Then
    every round does exactly the same as the last one, as long as its loads bring the same."""
    if block.kind != "branch" or block.target != block.start or any(i.op not in _WAITING for i in block.insns):
        return False
    written = 0
    for i in block.insns:
        written |= i.writes | i.delayed   # (delayed: what a load brings)
    done = 1   # (register 0 is always 0)
    for i in block.insns:
        if i.reads & written & ~done:
            return False
        done |= i.writes | i.delayed
    return any(i.row.mem for i in block.insns)


def _again(ctx):
    """The plug for a block's way back to its own start: rounds that would only wait are counted, not run (ee_mips.h)."""
    return [f"EeWait(*s, {len(ctx.block.insns)});"] if waits(ctx.block) else []


def _goes_on(insn, ctx):
    """C text of the address the program goes on at after `insn`."""
    if not ctx.slot:
        return f"0x{insn.pc + 4 & 0xFFFFFFFF:X}u"
    jump, end = ctx.block.insns[-2], f"0x{ctx.block.end & 0xFFFFFFFF:X}u"
    if jump.flow in ("jump_reg", "call_reg"):
        return "to"
    if jump.flow != "branch" or jump.likely:
        return f"0x{jump.target:X}u"
    return f"(taken ? 0x{jump.target:X}u : {end})"


def emit(insn, ctx):
    """The meaning plug: every instruction is a call to its function. What can trap leaves the
    compiled code when the system changed where the program goes on."""
    call = _call(insn) + ";"
    # What looks at the clock, or at vector unit 0 (which is brought up to it), needs the exact time: the
    # block has charged instructions that haven't run yet. They are given back meanwhile.
    before, after = (f"MIPS_CYCLES(s, -{ctx.left}); ", f" MIPS_CYCLES(s, {ctx.left});") if ctx.left else ("", "")
    # Loads and stores may reach a hardware register (a program that waits for the picture's pause reads CSR in a loop): they too
    # happen at their own time, as in the interpreter, not at the end of the block (gsKit's vsync example drew other pictures).
    # Which ones: every row of the table that accesses memory and can't trap (lqc2 and sqc2 can, and get the time with the traps).
    if insn.op == "mfc0" or (insn.row.mem and not insn.row.traps):
        first = insn.row.mem and waits(ctx.block) and insn is next(i for i in ctx.block.insns if i.row.mem)
        return [("s->steady = INT64_MAX; " if first else "") + before + call + after]
    if insn.flow not in ("trap", "eret") and not insn.row.traps:
        return [call]
    if insn.flow in ("trap", "eret"):   # (the writer has set where a trap goes on)
        return [f"{before}{call} return;"]
    return [f"{{ const uint32_t next = {_goes_on(insn, ctx)}; s->pc = next; {before}{call}",
            f"  if (s->pc != next || s->limit == 0) return;{after} }}"]


def _condition(insn, ctx):
    # Conditions that look at the rest of the machine are asked at the branch's own time, as the interpreter does, not
    # after its slot is charged: bc2f and friends ask whether vector unit 1 runs, bc0f and friends whether the transfers
    # named in D_PCR are done (D_STAT). gsKit's vsync example waits for its transfers with bc0t and saw them one cycle late.
    if insn.word >> 26 in (0x10, 0x12):
        return f"EeOnTime<ee::op_{insn.op}>(*s, 0x{insn.word:08X}u, {ctx.left})"
    return _call(insn)


R5900 = isa.Variant("R5900", ["R5900"], [_row(*_r) for _r in TABLE], bits=64, emit=emit,
                    condition=_condition, headers=(), again=_again)


def lookup(word):
    """(name, mask, value, flow) of an instruction word, or None when the R5900 has no such one."""
    for row in TABLE:
        if word & row[1] == row[2]:
            return row
    return None


def inc_text():
    """The table as C++ (runtime/ps2/ee_isa.inc)."""
    out = ["// SPDX-License-Identifier: GPL-3.0-or-later",
           "// Written by tools/mips/r5900.py --inc; don't edit it here, change the table there.",
           "// EE_OP(name, mask, value, flow)"]
    out += [f"EE_OP({n}, 0x{m:08X}u, 0x{v:08X}u, {f})" for n, m, v, f in TABLE]
    return "\n".join(out) + "\n"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--inc", metavar="FILE", help="write the table as C++")
    ap.add_argument("--decode", metavar="HEX", help="say what one instruction word is")
    a = ap.parse_args()
    if a.inc:
        with open(a.inc, "w", encoding="utf-8", newline="\n") as f:
            f.write(inc_text())
    if a.decode:
        row = lookup(int(a.decode, 16))
        print(f"{row[0]} ({row[3]})" if row else "not an R5900 instruction")
    if not (a.inc or a.decode):
        ap.print_help()
    return 0


if __name__ == "__main__":
    sys.exit(main())
