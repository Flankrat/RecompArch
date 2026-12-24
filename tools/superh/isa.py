# SPDX-License-Identifier: GPL-3.0-or-later
"""The SuperH instruction table, for SH-2 (SH7604, Saturn) and SH-4 (SH7750/SH7091, Dreamcast).

One row per instruction. Its meaning is a few lines of C (the "body"), and those same lines become
both the interpreter and the recompiled code (cgen.py), so the two can't disagree.

Names a body may use (cgen.py replaces them):
  N M I D     the opcode's fields nnnn, mmmm, immediate, displacement (raw, zero-extended)
  PCB         the address PC-relative operands count from: the instruction's address + 4 (in an
              SH-2 delay slot: the branch's target + 2)
  R(n) RB(n)  general register; register of the bank that isn't in use (SH-4)
  T SR        the T flag; SR without it      GBR VBR PR MACH MACL SSR SPC SGR DBR FPUL FPSCR
  FR(n)       FP register of the bank in use, as its 32 bits
  DR(n) SETDR(n, v)  a double as 64 bits      PAIR(n, i)  word i of a 64-bit FMOV's register pair
  FPR FSZ     FPSCR's precision and transfer-size modes (numbers where the compiler knows them)
  RD8 RD16 RD32 WR8 WR16 WR32   memory; reads are zero-extended. On an access that can fault,
              nothing after it in the body runs, so registers change only after the access.
The other capital names are functions of runtime/superh/sh_state.h and sh_fpu.h (cgen.py NAMES).

A branch's row has `target` (and `cond`) worked out before the delay slot runs; its body (link
registers) runs before the slot too.

Sources: Hitachi's published SH-1/SH-2 and SH-4 programming manuals (the operations and the cycle
counts: SH-2 execution states, SH-4 issue cycles), from knowledge of them: they weren't open while this
was written. Flycast's SH-4 code had been read before, and the costs were compared with its table. No
emulator's code is in here (CREDITS.md).
"""
import re
from collections import namedtuple

SH2, SH4 = 'sh2', 'sh4'
ARCHS = (SH2, SH4)

# flow: what happens to the program counter
SEQ = 'seq'            # carries on
JUMP = 'jump'          # goes to a fixed address (BRA)
COND = 'cond'          # goes there or carries on (BT, BF)
CALL = 'call'          # fixed address, comes back (BSR)
JUMPR = 'jumpr'        # to an address in a register (JMP, BRAF)
CALLR = 'callr'        # the same, comes back (JSR, BSRF)
RET = 'ret'            # RTS
RTE = 'rte'            # return from an exception
TRAP = 'trap'          # TRAPA: the console's system call or the guest's own handler
STOP = 'stop'          # SLEEP: the console decides when it goes on

Row = namedtuple('Row', 'index pattern mask value name archs body cost taken flow delayed cond target flags')
# cost: {arch: cycles}; taken: extra cycles when a conditional branch is taken
# flags: 'mem' reaches memory; 'fpu' an FPU instruction; 'sr' writes SR; 'fpscr' writes FPSCR
#        (modes and banks change); 'pcrel' uses PCB; 'noslot' illegal in a delay slot;
#        'hold' SH-2 takes no interrupt right after it (LDC/STC/LDS/STS)

Insn = namedtuple('Insn', 'row op arch n m i d')

ROWS = []
_MEMORY = ('RD8', 'RD16', 'RD32', 'WR8', 'WR16', 'WR32', 'TAS(')


def op(pattern, name, body='', arch=ARCHS, cost=(1, 1), taken=(0, 0), flow=SEQ, delayed=False,
       cond=None, target=None, flags=''):
    """Adds a row. cost and taken are (SH-2, SH-4)."""
    archs = (arch,) if isinstance(arch, str) else arch
    mask = int(''.join('1' if c in '01' else '0' for c in pattern), 2)
    value = int(''.join(c if c in '01' else '0' for c in pattern), 2)
    fl, code = set(flags.split()), body + (target or '')
    if any(w in code for w in _MEMORY):
        fl.add('mem')
    if 'PCB' in code:
        fl.add('pcrel')
    if flow not in (SEQ, STOP):         # (SLEEP may stand there; the SH-4 refuses it in user mode only)
        fl.add('noslot')
    ROWS.append(Row(len(ROWS) + 1, pattern, mask, value, name, archs, body, dict(zip(ARCHS, cost)),
                    dict(zip(ARCHS, taken)), flow, delayed, cond, target, frozenset(fl)))


# ---- moves ------------------------------------------------------------------------------------
op('1110nnnniiiiiiii', 'mov #imm,Rn', 'R(N) = SX8(I);')
op('1001nnnndddddddd', 'mov.w @(disp,PC),Rn', 'R(N) = SX16(RD16(PCB + D * 2));')
op('1101nnnndddddddd', 'mov.l @(disp,PC),Rn', 'R(N) = RD32((PCB & ~3u) + D * 4);')
op('0110nnnnmmmm0011', 'mov Rm,Rn', 'R(N) = R(M);')
op('0010nnnnmmmm0000', 'mov.b Rm,@Rn', 'WR8(R(N), R(M));')
op('0010nnnnmmmm0001', 'mov.w Rm,@Rn', 'WR16(R(N), R(M));')
op('0010nnnnmmmm0010', 'mov.l Rm,@Rn', 'WR32(R(N), R(M));')
op('0110nnnnmmmm0000', 'mov.b @Rm,Rn', 'R(N) = SX8(RD8(R(M)));')
op('0110nnnnmmmm0001', 'mov.w @Rm,Rn', 'R(N) = SX16(RD16(R(M)));')
op('0110nnnnmmmm0010', 'mov.l @Rm,Rn', 'R(N) = RD32(R(M));')
op('0010nnnnmmmm0100', 'mov.b Rm,@-Rn', 'uint32_t a = R(N) - 1; WR8(a, R(M)); R(N) = a;')
op('0010nnnnmmmm0101', 'mov.w Rm,@-Rn', 'uint32_t a = R(N) - 2; WR16(a, R(M)); R(N) = a;')
op('0010nnnnmmmm0110', 'mov.l Rm,@-Rn', 'uint32_t a = R(N) - 4; WR32(a, R(M)); R(N) = a;')
# (Rm and Rn the same: the loaded value wins over the increment)
op('0110nnnnmmmm0100', 'mov.b @Rm+,Rn', 'uint32_t v = SX8(RD8(R(M))); R(M) += 1; R(N) = v;')
op('0110nnnnmmmm0101', 'mov.w @Rm+,Rn', 'uint32_t v = SX16(RD16(R(M))); R(M) += 2; R(N) = v;')
op('0110nnnnmmmm0110', 'mov.l @Rm+,Rn', 'uint32_t v = RD32(R(M)); R(M) += 4; R(N) = v;')
op('10000000nnnndddd', 'mov.b R0,@(disp,Rn)', 'WR8(R(N) + D, R(0));')
op('10000001nnnndddd', 'mov.w R0,@(disp,Rn)', 'WR16(R(N) + D * 2, R(0));')
op('0001nnnnmmmmdddd', 'mov.l Rm,@(disp,Rn)', 'WR32(R(N) + D * 4, R(M));')
op('10000100mmmmdddd', 'mov.b @(disp,Rm),R0', 'R(0) = SX8(RD8(R(M) + D));')
op('10000101mmmmdddd', 'mov.w @(disp,Rm),R0', 'R(0) = SX16(RD16(R(M) + D * 2));')
op('0101nnnnmmmmdddd', 'mov.l @(disp,Rm),Rn', 'R(N) = RD32(R(M) + D * 4);')
op('0000nnnnmmmm0100', 'mov.b Rm,@(R0,Rn)', 'WR8(R(0) + R(N), R(M));')
op('0000nnnnmmmm0101', 'mov.w Rm,@(R0,Rn)', 'WR16(R(0) + R(N), R(M));')
op('0000nnnnmmmm0110', 'mov.l Rm,@(R0,Rn)', 'WR32(R(0) + R(N), R(M));')
op('0000nnnnmmmm1100', 'mov.b @(R0,Rm),Rn', 'R(N) = SX8(RD8(R(0) + R(M)));')
op('0000nnnnmmmm1101', 'mov.w @(R0,Rm),Rn', 'R(N) = SX16(RD16(R(0) + R(M)));')
op('0000nnnnmmmm1110', 'mov.l @(R0,Rm),Rn', 'R(N) = RD32(R(0) + R(M));')
op('11000000dddddddd', 'mov.b R0,@(disp,GBR)', 'WR8(GBR + D, R(0));')
op('11000001dddddddd', 'mov.w R0,@(disp,GBR)', 'WR16(GBR + D * 2, R(0));')
op('11000010dddddddd', 'mov.l R0,@(disp,GBR)', 'WR32(GBR + D * 4, R(0));')
op('11000100dddddddd', 'mov.b @(disp,GBR),R0', 'R(0) = SX8(RD8(GBR + D));')
op('11000101dddddddd', 'mov.w @(disp,GBR),R0', 'R(0) = SX16(RD16(GBR + D * 2));')
op('11000110dddddddd', 'mov.l @(disp,GBR),R0', 'R(0) = RD32(GBR + D * 4);')
op('11000111dddddddd', 'mova @(disp,PC),R0', 'R(0) = (PCB & ~3u) + D * 4;')
op('0000nnnn00101001', 'movt Rn', 'R(N) = T;')
op('0110nnnnmmmm1000', 'swap.b Rm,Rn', 'uint32_t v = R(M); R(N) = (v & 0xFFFF0000u) | ((v & 0xFF) << 8) | ((v >> 8) & 0xFF);')
op('0110nnnnmmmm1001', 'swap.w Rm,Rn', 'uint32_t v = R(M); R(N) = (v << 16) | (v >> 16);')
op('0010nnnnmmmm1101', 'xtrct Rm,Rn', 'R(N) = (R(M) << 16) | (R(N) >> 16);')

# ---- arithmetic -------------------------------------------------------------------------------
op('0011nnnnmmmm1100', 'add Rm,Rn', 'R(N) += R(M);')
op('0111nnnniiiiiiii', 'add #imm,Rn', 'R(N) += SX8(I);')
op('0011nnnnmmmm1110', 'addc Rm,Rn', 'uint64_t v = (uint64_t)R(N) + R(M) + T; R(N) = (uint32_t)v; T = (uint32_t)(v >> 32);')
op('0011nnnnmmmm1111', 'addv Rm,Rn', 'uint32_t a = R(N), b = R(M), v = a + b; R(N) = v; T = (~(a ^ b) & (a ^ v)) >> 31;')
op('0011nnnnmmmm1000', 'sub Rm,Rn', 'R(N) -= R(M);')
op('0011nnnnmmmm1010', 'subc Rm,Rn', 'uint64_t v = (uint64_t)R(N) - R(M) - T; R(N) = (uint32_t)v; T = (uint32_t)(v >> 32) & 1;')
op('0011nnnnmmmm1011', 'subv Rm,Rn', 'uint32_t a = R(N), b = R(M), v = a - b; R(N) = v; T = ((a ^ b) & (a ^ v)) >> 31;')
op('0110nnnnmmmm1011', 'neg Rm,Rn', 'R(N) = 0u - R(M);')
op('0110nnnnmmmm1010', 'negc Rm,Rn', 'uint64_t v = (uint64_t)0 - R(M) - T; R(N) = (uint32_t)v; T = (uint32_t)(v >> 32) & 1;')
op('0100nnnn00010000', 'dt Rn', 'R(N) -= 1; T = R(N) == 0;')
op('0110nnnnmmmm1110', 'exts.b Rm,Rn', 'R(N) = SX8(R(M));')
op('0110nnnnmmmm1111', 'exts.w Rm,Rn', 'R(N) = SX16(R(M));')
op('0110nnnnmmmm1100', 'extu.b Rm,Rn', 'R(N) = R(M) & 0xFF;')
op('0110nnnnmmmm1101', 'extu.w Rm,Rn', 'R(N) = R(M) & 0xFFFF;')
op('10001000iiiiiiii', 'cmp/eq #imm,R0', 'T = R(0) == SX8(I);')
op('0011nnnnmmmm0000', 'cmp/eq Rm,Rn', 'T = R(N) == R(M);')
op('0011nnnnmmmm0010', 'cmp/hs Rm,Rn', 'T = R(N) >= R(M);')
op('0011nnnnmmmm0011', 'cmp/ge Rm,Rn', 'T = (int32_t)R(N) >= (int32_t)R(M);')
op('0011nnnnmmmm0110', 'cmp/hi Rm,Rn', 'T = R(N) > R(M);')
op('0011nnnnmmmm0111', 'cmp/gt Rm,Rn', 'T = (int32_t)R(N) > (int32_t)R(M);')
op('0100nnnn00010001', 'cmp/pz Rn', 'T = (int32_t)R(N) >= 0;')
op('0100nnnn00010101', 'cmp/pl Rn', 'T = (int32_t)R(N) > 0;')
op('0010nnnnmmmm1100', 'cmp/str Rm,Rn', 'uint32_t v = R(N) ^ R(M); T = !(v & 0xFF) || !(v & 0xFF00) || !(v & 0xFF0000) || !(v >> 24);')
op('0000000000011001', 'div0u', 'DIV0(0, 0); T = 0;')
op('0010nnnnmmmm0111', 'div0s Rm,Rn', 'uint32_t q = R(N) >> 31, m = R(M) >> 31; DIV0(q, m); T = q ^ m;')
op('0011nnnnmmmm0100', 'div1 Rm,Rn', 'DIV1(N, M);')
op('0000nnnnmmmm0111', 'mul.l Rm,Rn', 'MACL = R(N) * R(M);', cost=(2, 2))
op('0010nnnnmmmm1110', 'mulu.w Rm,Rn', 'MACL = (R(N) & 0xFFFF) * (R(M) & 0xFFFF);', cost=(1, 2))
op('0010nnnnmmmm1111', 'muls.w Rm,Rn', 'MACL = (uint32_t)((int32_t)SX16(R(N)) * (int32_t)SX16(R(M)));', cost=(1, 2))
op('0011nnnnmmmm0101', 'dmulu.l Rm,Rn', 'uint64_t v = (uint64_t)R(N) * R(M); MACH = (uint32_t)(v >> 32); MACL = (uint32_t)v;', cost=(2, 2))
op('0011nnnnmmmm1101', 'dmuls.l Rm,Rn', 'uint64_t v = (uint64_t)((int64_t)(int32_t)R(N) * (int32_t)R(M)); MACH = (uint32_t)(v >> 32); MACL = (uint32_t)v;', cost=(2, 2))
# (Rn is read first; with one register for both, each read takes the next value)
op('0100nnnnmmmm1111', 'mac.w @Rm+,@Rn+', 'uint32_t a = RD16(R(N)); uint32_t b = RD16(R(M) + (N == M ? 2 : 0)); R(N) += 2; R(M) += 2; MACW(a, b);', cost=(2, 2))
op('0000nnnnmmmm1111', 'mac.l @Rm+,@Rn+', 'uint32_t a = RD32(R(N)); uint32_t b = RD32(R(M) + (N == M ? 4 : 0)); R(N) += 4; R(M) += 4; MACLL(a, b);', cost=(2, 2))
op('0000000000101000', 'clrmac', 'MACH = 0; MACL = 0;')

# ---- logic and shifts -------------------------------------------------------------------------
op('0010nnnnmmmm1001', 'and Rm,Rn', 'R(N) &= R(M);')
op('0010nnnnmmmm1011', 'or Rm,Rn', 'R(N) |= R(M);')
op('0010nnnnmmmm1010', 'xor Rm,Rn', 'R(N) ^= R(M);')
op('0110nnnnmmmm0111', 'not Rm,Rn', 'R(N) = ~R(M);')
op('0010nnnnmmmm1000', 'tst Rm,Rn', 'T = (R(N) & R(M)) == 0;')
op('11001001iiiiiiii', 'and #imm,R0', 'R(0) &= I;')
op('11001011iiiiiiii', 'or #imm,R0', 'R(0) |= I;')
op('11001010iiiiiiii', 'xor #imm,R0', 'R(0) ^= I;')
op('11001000iiiiiiii', 'tst #imm,R0', 'T = (R(0) & I) == 0;')
op('11001101iiiiiiii', 'and.b #imm,@(R0,GBR)', 'uint32_t a = R(0) + GBR; uint32_t v = RD8(a); WR8(a, v & I);', cost=(3, 4))
op('11001111iiiiiiii', 'or.b #imm,@(R0,GBR)', 'uint32_t a = R(0) + GBR; uint32_t v = RD8(a); WR8(a, v | I);', cost=(3, 4))
op('11001110iiiiiiii', 'xor.b #imm,@(R0,GBR)', 'uint32_t a = R(0) + GBR; uint32_t v = RD8(a); WR8(a, v ^ I);', cost=(3, 4))
op('11001100iiiiiiii', 'tst.b #imm,@(R0,GBR)', 'uint32_t v = RD8(R(0) + GBR); T = (v & I) == 0;', cost=(3, 3))
op('0100nnnn00011011', 'tas.b @Rn', 'uint32_t v = TAS(R(N)); T = v == 0;', cost=(4, 5))
op('0100nnnn00000000', 'shll Rn', 'T = R(N) >> 31; R(N) <<= 1;')
op('0100nnnn00100000', 'shal Rn', 'T = R(N) >> 31; R(N) <<= 1;')
op('0100nnnn00000001', 'shlr Rn', 'T = R(N) & 1; R(N) >>= 1;')
op('0100nnnn00100001', 'shar Rn', 'T = R(N) & 1; R(N) = (uint32_t)((int32_t)R(N) >> 1);')
op('0100nnnn00000100', 'rotl Rn', 'T = R(N) >> 31; R(N) = (R(N) << 1) | T;')
op('0100nnnn00000101', 'rotr Rn', 'T = R(N) & 1; R(N) = (R(N) >> 1) | (T << 31);')
op('0100nnnn00100100', 'rotcl Rn', 'uint32_t c = R(N) >> 31; R(N) = (R(N) << 1) | T; T = c;')
op('0100nnnn00100101', 'rotcr Rn', 'uint32_t c = R(N) & 1; R(N) = (R(N) >> 1) | (T << 31); T = c;')
for _k, _bits in ((2, '00'), (8, '01'), (16, '10')):
    op(f'0100nnnn00{_bits}1000', f'shll{_k} Rn', f'R(N) <<= {_k};')
    op(f'0100nnnn00{_bits}1001', f'shlr{_k} Rn', f'R(N) >>= {_k};')
op('0100nnnnmmmm1100', 'shad Rm,Rn', 'R(N) = SHAD(R(N), R(M));', arch=SH4)
op('0100nnnnmmmm1101', 'shld Rm,Rn', 'R(N) = SHLD(R(N), R(M));', arch=SH4)

# ---- branches ---------------------------------------------------------------------------------
_D8 = 'PCB + SX8(D) * 2'
_D12 = 'PCB + SX12(D) * 2'
op('10001011dddddddd', 'bf label', flow=COND, cond='!T', target=_D8, taken=(2, 1))
op('10001001dddddddd', 'bt label', flow=COND, cond='T', target=_D8, taken=(2, 1))
op('10001111dddddddd', 'bf/s label', flow=COND, cond='!T', target=_D8, delayed=True, taken=(1, 1))
op('10001101dddddddd', 'bt/s label', flow=COND, cond='T', target=_D8, delayed=True, taken=(1, 1))
op('1010dddddddddddd', 'bra label', flow=JUMP, target=_D12, delayed=True, cost=(2, 1))
op('1011dddddddddddd', 'bsr label', 'PR = PCB;', flow=CALL, target=_D12, delayed=True, cost=(2, 1))
op('0000mmmm00100011', 'braf Rm', flow=JUMPR, target='PCB + R(M)', delayed=True, cost=(2, 2))
op('0000mmmm00000011', 'bsrf Rm', 'PR = PCB;', flow=CALLR, target='PCB + R(M)', delayed=True, cost=(2, 2))
op('0100mmmm00101011', 'jmp @Rm', flow=JUMPR, target='R(M)', delayed=True, cost=(2, 2))
op('0100mmmm00001011', 'jsr @Rm', 'PR = PCB;', flow=CALLR, target='R(M)', delayed=True, cost=(2, 2))
op('0000000000001011', 'rts', flow=RET, target='PR', delayed=True, cost=(2, 2))
# SH-2 keeps PC and SR on the stack, SH-4 in SPC and SSR
op('0000000000101011', 'rte', 'uint32_t v = RD32(R(15) + 4); R(15) += 8; SETSR(v);', arch=SH2,
   flow=RTE, target='RD32(R(15))', delayed=True, cost=(4, 0), flags='sr')
op('0000000000101011', 'rte', 'SETSR(SSR);', arch=SH4, flow=RTE, target='SPC', delayed=True, cost=(0, 5), flags='sr')
op('11000011iiiiiiii', 'trapa #imm', 'TRAPA(I);', flow=TRAP, cost=(8, 7), flags='mem')    # (the SH-2 pushes SR and PC and reads a vector)

# ---- system -----------------------------------------------------------------------------------
op('0000000000001000', 'clrt', 'T = 0;')
op('0000000000011000', 'sett', 'T = 1;')
op('0000000001001000', 'clrs', 'SR &= ~SH_SR_S;', arch=SH4)
op('0000000001011000', 'sets', 'SR |= SH_SR_S;', arch=SH4)
op('0000000000001001', 'nop')
op('0000000000011011', 'sleep', 'SLEEP();', flow=STOP, cost=(3, 4))
op('0000000000111000', 'ldtlb', 'LDTLB();', arch=SH4)
op('0000nnnn10000011', 'pref @Rn', 'PREF(R(N));', arch=SH4, flags='mem')
op('0000nnnn11000011', 'movca.l R0,@Rn', 'WR32(R(N), R(0));', arch=SH4)
for _k, _bits in (('i', '1001'), ('p', '1010'), ('wb', '1011')):
    op(f'0000nnnn{_bits}0011', f'ocb{_k} @Rn', f'OCB(SH_OCB{_k.upper()}, R(N));', arch=SH4, flags='mem')

# control registers: name, field, versions, then the costs (SH-2, SH-4) of STC, STC.L, LDC, LDC.L
for _r, _f, _a, _stc, _stcl, _ldc, _ldcl in (
        ('SR', '0000', ARCHS, (1, 2), (2, 2), (1, 4), (3, 4)),
        ('GBR', '0001', ARCHS, (1, 2), (2, 2), (1, 3), (3, 3)),
        ('VBR', '0010', ARCHS, (1, 2), (2, 2), (1, 1), (3, 1)),
        ('SSR', '0011', SH4, (0, 2), (0, 2), (0, 1), (0, 1)),
        ('SPC', '0100', SH4, (0, 2), (0, 2), (0, 1), (0, 1)),
        ('Rm_BANK', '1mmm', SH4, (0, 2), (0, 2), (0, 1), (0, 1))):
    _get = {'SR': 'GETSR()', 'Rm_BANK': 'RB(M)'}.get(_r, _r)
    _set = 'SETSR(v);' if _r == 'SR' else f'{_get} = v;'
    _fl = 'hold sr' if _r == 'SR' else 'hold'
    op(f'0000nnnn{_f}0010', f'stc {_r},Rn', f'R(N) = {_get};', arch=_a, cost=_stc, flags='hold')
    op(f'0100nnnn{_f}0011', f'stc.l {_r},@-Rn', f'uint32_t a = R(N) - 4; WR32(a, {_get}); R(N) = a;', arch=_a, cost=_stcl, flags='hold')
    op(f'0100nnnn{_f}1110', f'ldc Rn,{_r}', f'uint32_t v = R(N); {_set}', arch=_a, cost=_ldc, flags=_fl)
    op(f'0100nnnn{_f}0111', f'ldc.l @Rn+,{_r}', f'uint32_t v = RD32(R(N)); R(N) += 4; {_set}', arch=_a, cost=_ldcl, flags=_fl)
# system registers, with DBR and SGR, whose opcodes sit among them (SGR can only be read)
for _r, _f, _a, _sts, _lds in (
        ('MACH', '0000', ARCHS, (1, 1), (1, 1)),
        ('MACL', '0001', ARCHS, (1, 1), (1, 1)),
        ('PR', '0010', ARCHS, (1, 2), (1, 2)),
        ('SGR', '0011', SH4, (0, 3), None),
        ('FPUL', '0101', SH4, (0, 1), (0, 1)),
        ('FPSCR', '0110', SH4, (0, 1), (0, 1)),
        ('DBR', '1111', SH4, (0, 2), (0, 1))):
    _fp = 'fpu ' if _r.startswith('FP') else ''
    _set = 'SETFPSCR(v);' if _r == 'FPSCR' else f'{_r} = v;'
    _get = 'GETFPSCR()' if _r == 'FPSCR' else _r
    _fl = _fp + ('hold fpscr' if _r == 'FPSCR' else 'hold')
    op(f'0000nnnn{_f}1010', f'sts {_r},Rn', f'R(N) = {_get};', arch=_a, cost=_sts, flags=_fp + 'hold')
    op(f'0100nnnn{_f}0010', f'sts.l {_r},@-Rn', f'uint32_t a = R(N) - 4; WR32(a, {_get}); R(N) = a;', arch=_a, cost=_sts, flags=_fp + 'hold')
    if _lds:
        op(f'0100nnnn{_f}1010', f'lds Rn,{_r}', f'uint32_t v = R(N); {_set}', arch=_a, cost=_lds, flags=_fl)
        op(f'0100nnnn{_f}0110', f'lds.l @Rn+,{_r}', f'uint32_t v = RD32(R(N)); R(N) += 4; {_set}', arch=_a, cost=_lds, flags=_fl)


# ---- SH-4 floating point ----------------------------------------------------------------------
# With FPR set the registers pair up as doubles (even numbers only); with FSZ set FMOV moves 64
# bits, and an odd register number means the pair of the other bank.
def fp(pattern, name, body, flags='fpu'):
    op(pattern, name, body, arch=SH4, flags=flags, cost=(0, 1))


for _name, _bits in (('fadd', '0000'), ('fsub', '0001'), ('fmul', '0010'), ('fdiv', '0011')):
    fp(f'1111nnnnmmmm{_bits}', f'{_name} FRm,FRn',
       f'if (FPR) SETDR(N, sh_{_name}64(DR(N), DR(M))); else FR(N) = sh_{_name}32(FR(N), FR(M));')
fp('1111nnnnmmmm0100', 'fcmp/eq FRm,FRn', 'T = FPR ? sh_feq64(DR(N), DR(M)) : sh_feq32(FR(N), FR(M));')
fp('1111nnnnmmmm0101', 'fcmp/gt FRm,FRn', 'T = FPR ? sh_fgt64(DR(N), DR(M)) : sh_fgt32(FR(N), FR(M));')
_LOAD = 'uint32_t a = {ea}; if (FSZ) {{ uint32_t x = RD32(a); uint32_t y = RD32(a + 4); PAIR(N, 0) = x; PAIR(N, 1) = y; }} else {{ uint32_t x = RD32(a); FR(N) = x; }}'
_STORE = 'uint32_t a = {ea}; if (FSZ) {{ WR32(a, PAIR(M, 0)); WR32(a + 4, PAIR(M, 1)); }} else {{ WR32(a, FR(M)); }}'
fp('1111nnnnmmmm0110', 'fmov.s @(R0,Rm),FRn', _LOAD.format(ea='R(0) + R(M)'))
fp('1111nnnnmmmm0111', 'fmov.s FRm,@(R0,Rn)', _STORE.format(ea='R(0) + R(N)'))
fp('1111nnnnmmmm1000', 'fmov.s @Rm,FRn', _LOAD.format(ea='R(M)'))
fp('1111nnnnmmmm1001', 'fmov.s @Rm+,FRn', _LOAD.format(ea='R(M)') + ' R(M) += FSZ ? 8 : 4;')
fp('1111nnnnmmmm1010', 'fmov.s FRm,@Rn', _STORE.format(ea='R(N)'))
fp('1111nnnnmmmm1011', 'fmov.s FRm,@-Rn', _STORE.format(ea='R(N) - (FSZ ? 8 : 4)') + ' R(N) = a;')
fp('1111nnnnmmmm1100', 'fmov FRm,FRn', 'if (FSZ) { uint32_t x = PAIR(M, 0), y = PAIR(M, 1); PAIR(N, 0) = x; PAIR(N, 1) = y; } else FR(N) = FR(M);')
fp('1111nnnnmmmm1110', 'fmac FR0,FRm,FRn', 'FR(N) = sh_fmac32(FR(0), FR(M), FR(N));')
fp('1111nnnn00001101', 'fsts FPUL,FRn', 'FR(N) = FPUL;')
fp('1111nnnn00011101', 'flds FRn,FPUL', 'FPUL = FR(N);')
fp('1111nnnn00101101', 'float FPUL,FRn', 'if (FPR) SETDR(N, sh_float64(FPUL)); else FR(N) = sh_float32(FPUL);')
fp('1111nnnn00111101', 'ftrc FRn,FPUL', 'FPUL = FPR ? sh_ftrc64(DR(N)) : sh_ftrc32(FR(N));')
fp('1111nnnn01001101', 'fneg FRn', 'FR(N) ^= 0x80000000u;')
fp('1111nnnn01011101', 'fabs FRn', 'FR(N) &= 0x7FFFFFFFu;')
fp('1111nnnn01101101', 'fsqrt FRn', 'if (FPR) SETDR(N, sh_fsqrt64(DR(N))); else FR(N) = sh_fsqrt32(FR(N));')
fp('1111nnnn01111101', 'fsrra FRn', 'FR(N) = sh_fsrra(FR(N));')
fp('1111nnnn10001101', 'fldi0 FRn', 'FR(N) = 0;')
fp('1111nnnn10011101', 'fldi1 FRn', 'FR(N) = 0x3F800000u;')
fp('1111nnn010101101', 'fcnvsd FPUL,DRn', 'SETDR(N * 2, sh_fcnvsd(FPUL));')
fp('1111nnn010111101', 'fcnvds DRn,FPUL', 'FPUL = sh_fcnvds(DR(N * 2));')
fp('1111nnmm11101101', 'fipr FVm,FVn', 'FIPR(N * 4, M * 4);')
fp('1111nn0111111101', 'ftrv XMTRX,FVn', 'FTRV(N * 4);')
fp('1111nnn011111101', 'fsca FPUL,DRn', 'FSCA(N * 2);')
fp('1111101111111101', 'frchg', 'FLIPFPSCR(SH_FPSCR_FR);', flags='fpu fpscr')
fp('1111001111111101', 'fschg', 'FLIPFPSCR(SH_FPSCR_SZ);', flags='fpu fpscr')

# ---- decoding ---------------------------------------------------------------------------------
_TABLES = {}


def table(arch):
    """Every opcode's row on one version: 65536 entries, None = illegal instruction."""
    if arch not in _TABLES:
        if arch not in ARCHS:
            raise ValueError(f'no SuperH version {arch!r}')
        rows = [None] * 0x10000
        for row in ROWS:
            if arch not in row.archs:
                continue
            free = ~row.mask & 0xFFFF
            sub = free
            while True:          # every value of the operand bits
                word = row.value | sub
                if rows[word] is not None:
                    raise ValueError(f'{word:04X}: both {rows[word].name} and {row.name}')
                rows[word] = row
                if not sub:
                    break
                sub = (sub - 1) & free
        _TABLES[arch] = rows
    return _TABLES[arch]


def field(pattern, letter, word):
    """The value of the pattern's bits named `letter` (0 when it has none)."""
    v = 0
    for i, c in enumerate(pattern):
        if c == letter:
            v = (v << 1) | ((word >> (15 - i)) & 1)
    return v


def decode(word, arch):
    """The instruction `word` is on `arch`, or None when that version doesn't have it."""
    row = table(arch)[word]
    if row is None:
        return None
    return Insn(row, word, arch, *(field(row.pattern, c, word) for c in 'nmid'))


def sign(v, bits):
    return v - (1 << bits) if v >> (bits - 1) & 1 else v


def slot_ok(row, arch):
    """Whether the instruction may stand in a delay slot. The SH-4 also refuses the PC-relative ones and
    writes to SR; on the SH-2 `rts; ldc r0,sr` is a usual way to give the interrupt mask back."""
    return 'noslot' not in row.flags and not (arch == SH4 and row.flags & {'pcrel', 'sr'})


def branch_target(insn, pc):
    """Where a direct branch at `pc` goes; None for one whose address is in a register."""
    if insn.row.flow not in (JUMP, COND, CALL):
        return None
    return (pc + 4 + sign(insn.d, 8 if insn.row.flow == COND else 12) * 2) & 0xFFFFFFFF


_USES = re.compile(r'\bR\((N|M|0|15)\)(\s*(?:[-+|&^]|<<|>>)?=(?!=))?')


def registers(insn):
    """(read, written): the general registers an instruction uses, taken from its own C text so the
    two can't fall out of step. A load's or multiply's lateness is the console's to know."""
    r, read, written = insn.row, set(), set()
    for name, assign in _USES.findall(' '.join((r.body, r.target or ''))):
        reg = insn.n if name == 'N' else insn.m if name == 'M' else int(name)
        if assign:
            written.add(reg)
        if assign.strip() != '=':
            read.add(reg)
    if 'DIV1' in r.body:
        read |= {insn.n, insn.m}
        written.add(insn.n)
    if 'sr' in r.flags and insn.arch == SH4:
        written |= set(range(8))        # the register bank may change
    return read, written


def text(insn, pc=None):
    """The instruction in assembler, for logs and comments."""
    if insn is None:
        return '.word'
    s = insn.row.name
    if 'label' in s:
        return s.replace('label', f'{branch_target(insn, pc):08X}' if pc is not None else str(insn.d))
    bank = 'Rm_BANK' in s
    s = s.replace('Rm_BANK', f'R{insn.m}_BANK').replace('#imm', f'#{insn.i:#x}').replace('disp', str(insn.d))
    for a, v in (('FVm', insn.m * 4), ('FVn', insn.n * 4), ('DRn', insn.n * 2), ('FRm', insn.m), ('FRn', insn.n)):
        s = s.replace(a, f'{a[:2]}{v}')
    s = s.replace('Rn', f'R{insn.n}')
    return s if bank else s.replace('Rm', f'R{insn.m}')
