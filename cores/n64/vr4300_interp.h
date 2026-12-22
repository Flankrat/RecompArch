/* SPDX-License-Identifier: MIT */
/* vr4300_interp.h: runs VR4300 code one instruction at a time.
 *
 * It catches what wasn't compiled, and it checks the recompiler: it decodes by itself (nothing here comes from
 * the Python tables), so the same program run both ways must leave the same state. It shares the meaning of the
 * harder instructions with compiled code (vr4300_ops.h, vr4300_fpu.h); those are checked against other
 * implementations by tools/tests/test_n64_mips.py.
 *
 * n64_interpret_one runs one instruction, or a branch together with its delay slot, takes any exception, and
 * charges the same cycles as compiled code. */
#ifndef RECOMPARCH_N64_VR4300_INTERP_H
#define RECOMPARCH_N64_VR4300_INTERP_H
#include "vr4300.h"
#include "vr4300_ops.h"
#include "vr4300_fpu.h"

N64_NOINLINE int n64_fetch(N64Cpu* s, uint64_t pc, uint32_t* w)
{
    uint64_t v;
    if (n64_lwu(s, pc, &v)) return 1;
    *w = (uint32_t)v;
    return 0;
}

/* The floating-point unit's instructions (opcode 0x11), without its branches. */
N64_NOINLINE int n64_interp_cop1(N64Cpu* s, uint32_t w)
{
    static const uint8_t arith_cost[2][4] = { { 2, 2, 4, 28 }, { 2, 2, 7, 57 } };
    uint32_t fmt = w >> 21 & 31, rt = w >> 16 & 31, fs = w >> 11 & 31, fd = w >> 6 & 31, fn = w & 63;
    uint64_t* gpr = rt ? &s->r[rt] : &s->sink;
    if (!(s->status & N64_ST_CU1)) return n64_fault_cop(s, 1);
    switch (fmt)
    {
    case 0: *gpr = N64_SX32(n64_fget32(s, fs)); return 0;
    case 1: *gpr = s->f[n64_fs(s, fs)]; return 0;
    case 2: *gpr = n64_cfc1(s, fs); return 0;
    case 4: n64_fput32(s, fs, (uint32_t)s->r[rt]); return 0;
    case 5: s->f[n64_fs(s, fs)] = s->r[rt]; return 0;
    case 6: return n64_ctc1(s, fs, s->r[rt]);
    case 16: case 17:
    {
        int d = fmt == 17;
        if (fn < 4) s->budget -= arith_cost[d][fn];
        else if (fn == 4) s->budget -= d ? 57 : 28;
        else if ((fn >= 8 && fn < 16) || fn == 0x24 || fn == 0x25) s->budget -= 4;
        else if (fn == 0x20 && d) s->budget -= 1;
        switch (fn)
        {
        case 0: return d ? n64_add_d(s, fd, fs, rt) : n64_add_s(s, fd, fs, rt);
        case 1: return d ? n64_sub_d(s, fd, fs, rt) : n64_sub_s(s, fd, fs, rt);
        case 2: return d ? n64_mul_d(s, fd, fs, rt) : n64_mul_s(s, fd, fs, rt);
        case 3: return d ? n64_div_d(s, fd, fs, rt) : n64_div_s(s, fd, fs, rt);
        case 4: return d ? n64_sqrt_d(s, fd, fs) : n64_sqrt_s(s, fd, fs);
        case 5: return d ? n64_abs_d(s, fd, fs) : n64_abs_s(s, fd, fs);
        case 6: n64_mov_fmt(s, fd, fs); return 0;
        case 7: return d ? n64_neg_d(s, fd, fs) : n64_neg_s(s, fd, fs);
        case 8: case 9: case 10: case 11: return n64_to_int(s, fd, fs, d, 1, fn & 3);
        case 12: case 13: case 14: case 15: return n64_to_int(s, fd, fs, d, 0, fn & 3);
        case 0x20: return d ? n64_cvt_s_d(s, fd, fs) : n64_fp_reserved(s);
        case 0x21: return d ? n64_fp_reserved(s) : n64_cvt_d_s(s, fd, fs);
        case 0x24: return n64_to_int(s, fd, fs, d, 0, s->fcr31 & 3);
        case 0x25: return n64_to_int(s, fd, fs, d, 1, s->fcr31 & 3);
        default:
            if (fn >= 0x30) return d ? n64_cmp_d(s, fn & 15, fs, rt) : n64_cmp_s(s, fn & 15, fs, rt);
            return n64_fp_reserved(s);
        }
    }
    case 20: case 21:
        if (fn == 0x20 || fn == 0x21) s->budget -= 4;
        if (fn == 0x20) return fmt == 21 ? n64_cvt_s_l(s, fd, fs) : n64_cvt_s_w(s, fd, fs);
        if (fn == 0x21) return fmt == 21 ? n64_cvt_d_l(s, fd, fs) : n64_cvt_d_w(s, fd, fs);
        return n64_fp_reserved(s);
    default: return n64_fp_reserved(s);
    }
}

/* One instruction that doesn't change the flow; 1 after a fault. */
N64_NOINLINE int n64_interp_plain(N64Cpu* s, uint32_t w)
{
    uint32_t op = w >> 26, rs = w >> 21 & 31, rt = w >> 16 & 31, rd = w >> 11 & 31, sa = w >> 6 & 31;
    uint64_t a = s->r[rs], b = s->r[rt], imm = (uint64_t)(int64_t)(int16_t)w, u = w & 0xFFFF, va = a + imm;
    uint64_t* t = rt ? &s->r[rt] : &s->sink;
    uint64_t* d = rd ? &s->r[rd] : &s->sink;
    int wide = n64_kernel(s);
    s->budget -= 1;
#define N64_WIDE if (!wide) return n64_fault(s, N64_EXC_RESERVED)
#define N64_TRAP_IF(c) return (c) ? n64_fault(s, N64_EXC_TRAP) : 0
    switch (op)
    {
    case 0x00:
        switch (w & 63)
        {
        case 0x00: *d = n64_sll(b, sa); return 0;
        case 0x02: *d = n64_srl(b, sa); return 0;
        case 0x03: *d = n64_sra(b, sa); return 0;
        case 0x04: *d = n64_sll(b, (uint32_t)a); return 0;
        case 0x06: *d = n64_srl(b, (uint32_t)a); return 0;
        case 0x07: *d = n64_sra(b, (uint32_t)a); return 0;
        case 0x0C: return n64_fault(s, N64_EXC_SYSCALL);
        case 0x0D: return n64_fault(s, N64_EXC_BREAK);
        case 0x0F: return 0;
        case 0x10: *d = s->hi; return 0;
        case 0x11: s->hi = a; return 0;
        case 0x12: *d = s->lo; return 0;
        case 0x13: s->lo = a; return 0;
        case 0x14: N64_WIDE; *d = b << (a & 63); return 0;
        case 0x16: N64_WIDE; *d = b >> (a & 63); return 0;
        case 0x17: N64_WIDE; *d = n64_dsra(b, (uint32_t)a); return 0;
        case 0x18: n64_mult(s, a, b); s->budget -= 4; return 0;
        case 0x19: n64_multu(s, a, b); s->budget -= 4; return 0;
        case 0x1A: n64_div(s, a, b); s->budget -= 36; return 0;
        case 0x1B: n64_divu(s, a, b); s->budget -= 36; return 0;
        case 0x1C: N64_WIDE; n64_dmult(s, a, b); s->budget -= 7; return 0;
        case 0x1D: N64_WIDE; n64_dmultu(s, a, b); s->budget -= 7; return 0;
        case 0x1E: N64_WIDE; n64_ddiv(s, a, b); s->budget -= 68; return 0;
        case 0x1F: N64_WIDE; n64_ddivu(s, a, b); s->budget -= 68; return 0;
        case 0x20: return n64_add(s, a, b, d);
        case 0x21: *d = n64_addu(a, b); return 0;
        case 0x22: return n64_sub(s, a, b, d);
        case 0x23: *d = n64_subu(a, b); return 0;
        case 0x24: *d = a & b; return 0;
        case 0x25: *d = a | b; return 0;
        case 0x26: *d = a ^ b; return 0;
        case 0x27: *d = ~(a | b); return 0;
        case 0x2A: *d = n64_slt(a, b); return 0;
        case 0x2B: *d = n64_sltu(a, b); return 0;
        case 0x2C: N64_WIDE; return n64_dadd(s, a, b, d);
        case 0x2D: N64_WIDE; *d = a + b; return 0;
        case 0x2E: N64_WIDE; return n64_dsub(s, a, b, d);
        case 0x2F: N64_WIDE; *d = a - b; return 0;
        case 0x30: N64_TRAP_IF((int64_t)a >= (int64_t)b);
        case 0x31: N64_TRAP_IF(a >= b);
        case 0x32: N64_TRAP_IF((int64_t)a < (int64_t)b);
        case 0x33: N64_TRAP_IF(a < b);
        case 0x34: N64_TRAP_IF(a == b);
        case 0x36: N64_TRAP_IF(a != b);
        case 0x38: N64_WIDE; *d = b << sa; return 0;
        case 0x3A: N64_WIDE; *d = b >> sa; return 0;
        case 0x3B: N64_WIDE; *d = n64_dsra(b, sa); return 0;
        case 0x3C: N64_WIDE; *d = b << (sa + 32); return 0;
        case 0x3E: N64_WIDE; *d = b >> (sa + 32); return 0;
        case 0x3F: N64_WIDE; *d = n64_dsra(b, sa + 32); return 0;
        default: return n64_fault(s, N64_EXC_RESERVED);
        }
    case 0x01:
        switch (rt)
        {
        case 0x08: N64_TRAP_IF((int64_t)a >= (int64_t)imm);
        case 0x09: N64_TRAP_IF(a >= imm);
        case 0x0A: N64_TRAP_IF((int64_t)a < (int64_t)imm);
        case 0x0B: N64_TRAP_IF(a < imm);
        case 0x0C: N64_TRAP_IF(a == imm);
        case 0x0E: N64_TRAP_IF(a != imm);
        default: return n64_fault(s, N64_EXC_RESERVED);
        }
    case 0x08: return n64_add(s, a, imm, t);
    case 0x09: *t = n64_addu(a, imm); return 0;
    case 0x0A: *t = n64_slt(a, imm); return 0;
    case 0x0B: *t = n64_sltu(a, imm); return 0;
    case 0x0C: *t = a & u; return 0;
    case 0x0D: *t = a | u; return 0;
    case 0x0E: *t = a ^ u; return 0;
    case 0x0F: *t = N64_SX32((uint32_t)u << 16); return 0;
    case 0x10:
        if (!wide && !(s->status & 0x10000000u)) return n64_fault_cop(s, 0);
        if (rs == 0) { *t = N64_SX32(n64_mfc0(s, (int)rd)); return 0; }
        if (rs == 1) { *t = n64_mfc0(s, (int)rd); return 0; }
        if (rs == 4) { n64_mtc0(s, (int)rd, N64_SX32(b)); return 0; }
        if (rs == 5) { n64_mtc0(s, (int)rd, b); return 0; }
        if (rs == 16) { s->bus->tlb(s, w); s->stop = 1; return 0; }
        return n64_fault(s, N64_EXC_RESERVED);
    case 0x11: return n64_interp_cop1(s, w);
    case 0x18: N64_WIDE; return n64_dadd(s, a, imm, t);
    case 0x19: N64_WIDE; *t = a + imm; return 0;
    case 0x1A: N64_WIDE; return n64_ldl(s, va, b, t);
    case 0x1B: N64_WIDE; return n64_ldr(s, va, b, t);
    case 0x20: return n64_lb(s, va, t);
    case 0x21: return n64_lh(s, va, t);
    case 0x22: return n64_lwl(s, va, b, t);
    case 0x23: return n64_lw(s, va, t);
    case 0x24: return n64_lbu(s, va, t);
    case 0x25: return n64_lhu(s, va, t);
    case 0x26: return n64_lwr(s, va, b, t);
    case 0x27: return n64_lwu(s, va, t);
    case 0x28: return n64_sb(s, va, b);
    case 0x29: return n64_sh(s, va, b);
    case 0x2A: return n64_swl(s, va, b);
    case 0x2B: return n64_sw(s, va, b);
    case 0x2C: N64_WIDE; return n64_sdl(s, va, b);
    case 0x2D: N64_WIDE; return n64_sdr(s, va, b);
    case 0x2E: return n64_swr(s, va, b);
    case 0x2F:
        if (!wide && !(s->status & 0x10000000u)) return n64_fault_cop(s, 0);
        if (s->bus->cache(s, (int)rt, va)) return 1;
        s->stop = 1;
        return 0;
    case 0x30: return n64_ll(s, va, t);
    case 0x34: N64_WIDE; return n64_lld(s, va, t);
    case 0x37: N64_WIDE; return n64_ld(s, va, t);
    case 0x38: return n64_sc(s, va, b, t);
    case 0x3C: N64_WIDE; return n64_scd(s, va, b, t);
    case 0x3F: N64_WIDE; return n64_sd(s, va, b);
    case 0x31: case 0x35: case 0x39: case 0x3D:
        if (!(s->status & N64_ST_CU1)) return n64_fault_cop(s, 1);
        if (op == 0x31) { if (n64_lwu(s, va, &s->sink)) return 1; n64_fput32(s, rt, (uint32_t)s->sink); return 0; }
        if (op == 0x35) { if (n64_ld(s, va, &s->sink)) return 1; s->f[n64_fs(s, rt)] = s->sink; return 0; }
        if (op == 0x39) return n64_sw(s, va, n64_fget32(s, rt));
        return n64_sd(s, va, s->f[n64_fs(s, rt)]);
    default: return n64_fault(s, N64_EXC_RESERVED);
    }
#undef N64_WIDE
#undef N64_TRAP_IF
}

/* What a branch or jump does: 0 = not one. */
typedef struct N64Branch { int taken, likely; uint64_t target; } N64Branch;
N64_INLINE int n64_interp_branch(N64Cpu* s, uint32_t w, N64Branch* o)
{
    uint32_t op = w >> 26, rs = w >> 21 & 31, rt = w >> 16 & 31;
    uint64_t next = s->pc + 4, link = s->pc + 8;
    int64_t a = (int64_t)s->r[rs];
    int same = s->r[rs] == s->r[rt];
    o->target = next + (uint64_t)((int64_t)(int16_t)w * 4);
    o->likely = 0;
    switch (op)
    {
    case 0x00:
        if ((w & 63) != 8 && (w & 63) != 9) return 0;
        o->taken = 1;
        o->target = (uint64_t)a;
        if ((w & 63) == 9 && (w >> 11 & 31)) s->r[w >> 11 & 31] = link;
        return 1;
    case 0x01:
        if ((rt & 0x0C) != 0) return 0;          /* 0-3 and 16-19 */
        o->taken = rt & 1 ? a >= 0 : a < 0;
        o->likely = rt >> 1 & 1;
        if (rt & 16) s->r[31] = link;
        return 1;
    case 0x02: case 0x03:
        o->taken = 1;
        o->target = (next & ~0x0FFFFFFFull) | (w & 0x03FFFFFFu) << 2;
        if (op == 3) s->r[31] = link;
        return 1;
    case 0x04: case 0x14: o->taken = same; break;
    case 0x05: case 0x15: o->taken = !same; break;
    case 0x06: case 0x16: o->taken = a <= 0; break;
    case 0x07: case 0x17: o->taken = a > 0; break;
    case 0x11:
        if (rs != 8 || !(s->status & N64_ST_CU1)) return 0;
        o->taken = !!(s->fcr31 & N64_FCR31_C) == (int)(rt & 1);
        o->likely = rt >> 1 & 1;
        return 1;
    default: return 0;
    }
    o->likely = op >= 0x14;
    return 1;
}

/* Returns 0, or -1 for the one thing it doesn't do: a branch in another branch's delay slot (undefined on the
 * processor). */
N64_NOINLINE int n64_interpret_one(N64Cpu* s)
{
    uint64_t pc = s->pc;
    uint32_t w, slot;
    N64Branch br;
    if (n64_fetch(s, pc, &w)) { n64_take_exception(s, pc, 0); return 0; }
    if (w == 0x42000018u && n64_kernel(s)) { s->budget -= 1; n64_eret(s); return 0; }
    if (!n64_interp_branch(s, w, &br))
    {
        if (n64_interp_plain(s, w)) n64_take_exception(s, pc, 0);
        else s->pc = pc + 4;
        return 0;
    }
    s->budget -= 1;
    if (br.likely && !br.taken) { s->pc = pc + 8; return 0; }
    if (n64_fetch(s, pc + 4, &slot)) { n64_take_exception(s, pc + 4, 1); return 0; }
    {
        uint32_t op = slot >> 26;
        if ((op >= 1 && op <= 7 && (op != 1 || !(slot >> 18 & 3))) || (op >= 0x14 && op <= 0x17) ||
            (op == 0 && ((slot & 63) == 8 || (slot & 63) == 9)) || (op == 0x11 && (slot >> 21 & 31) == 8) || slot == 0x42000018u)
            return -1;
    }
    if (n64_interp_plain(s, slot)) n64_take_exception(s, pc + 4, 1);
    else s->pc = br.taken ? br.target : pc + 8;
    return 0;
}

#endif
