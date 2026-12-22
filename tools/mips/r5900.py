# SPDX-License-Identifier: GPL-3.0-or-later
"""The instruction table of the PlayStation 2's main processor (the R5900, "Emotion Engine").

One row per instruction: how to recognise it (mask, value), its name, and what it does to the
flow of the program. Two readers use the same table, so they can't disagree:
  * the build tools (Python): `lookup(word)` says what an instruction is, and the emitted C++ calls
    the function of the same name, `ee::op_<name>`, in runtime/ps2/ee_ops.h;
  * the interpreter that takes over where no compiled code exists (C++): runtime/ps2/ee_isa.inc is
    this table written out as C++. A test fails when the two differ.

The R5900 is a 64-bit MIPS III processor with some instructions left out (no 64-bit multiply and
divide, no LL/SC, no double-precision floats) and many added (128-bit registers and the multimedia
set, a second multiplier, its own floating-point unit). Names follow the EE Core instruction manual,
as PCSX2's pcsx2/R5900OpcodeTables.cpp does, in lower case.

Usage:
  python tools/mips/r5900.py --inc runtime/ps2/ee_isa.inc     write the C++ table
  python tools/mips/r5900.py --decode 70a41234                say what one word is
"""
import argparse
import sys

# What an instruction does to the flow of the program.
PLAIN = "PLAIN"      # goes on with the next instruction
BRANCH = "BRANCH"    # to a fixed address or on; the next instruction (the delay slot) always runs first
LIKELY = "LIKELY"    # the same, but the delay slot runs only when the branch is taken
JUMP = "JUMP"        # always to a fixed address (j, jal), after the delay slot
JUMPREG = "JUMPREG"  # to an address in a register (jr, jalr), after the delay slot
TRAP = "TRAP"        # may leave to the system (syscall, break, eret, trap-if, additions that check overflow)

ROWS = []  # (name, mask, value, flow)


def _add(name, mask, value, flow=PLAIN):
    ROWS.append((name, mask, value, flow))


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

# --- COP2 (opcode 0x12): vector unit 0 used as a coprocessor. Its calculations (bit 25 set) are one
# row until the vector units' own table exists; running one stops with a message (so all are TRAP). ---
_add("qmfc2", _CO, 0x48200000, TRAP)
_add("cfc2", _CO, 0x48400000, TRAP)
_add("qmtc2", _CO, 0x48A00000, TRAP)
_add("ctc2", _CO, 0x48C00000, TRAP)
_group("bc2f bc2t", 16, 0xFFFF0000, 0x49000000, BRANCH)
_group("bc2fl bc2tl", 16, 0xFFFF0000, 0x49020000, LIKELY)
_add("vu0_macro", 0xFE000000, 0x4A000000, TRAP)

_BY_OPCODE = [[] for _ in range(64)]
for _row in ROWS:
    _BY_OPCODE[_row[2] >> 26].append(_row)


def lookup(word):
    """(name, mask, value, flow) of an instruction word, or None when the R5900 has no such one."""
    for row in _BY_OPCODE[word >> 26]:
        if word & row[1] == row[2]:
            return row
    return None


def branch_target(word, pc):
    """Where a BRANCH, LIKELY or JUMP instruction at `pc` goes."""
    if word >> 26 in (2, 3):
        return (pc + 4) & 0xF0000000 | (word & 0x03FFFFFF) << 2
    offset = (word & 0xFFFF) - (0x10000 if word & 0x8000 else 0)
    return (pc + 4 + offset * 4) & 0xFFFFFFFF


def inc_text():
    """The table as C++ (runtime/ps2/ee_isa.inc)."""
    out = ["// SPDX-License-Identifier: GPL-3.0-or-later",
           "// Written by tools/mips/r5900.py --inc; don't edit it here, change the table there.",
           "// EE_OP(name, mask, value, flow)"]
    out += [f"EE_OP({n}, 0x{m:08X}u, 0x{v:08X}u, {f})" for n, m, v, f in ROWS]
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
