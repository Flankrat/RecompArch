/* SPDX-License-Identifier: GPL-3.0-or-later */
/* r3000a_interp.h: a plain interpreter for the R3000A (the PlayStation's processor and the
 * PlayStation 2's I/O processor). It runs what a build has no compiled code for, and it is the
 * second opinion the compiled code is tested against, so it shares no instruction's meaning with
 * tools/mips/semantics.py or mips_ops.h. Written for RecompArch from the processor's public
 * description; nothing in it comes from an emulator.
 *
 * Besides the memory accesses (mips_state.h) the console gives
 *   MIPS_FETCH(s, addr, out)   reads the instruction at addr into *out; 0: nothing there
 *
 * Exact here: the delay slot of every branch (also a branch in a delay slot), the delay of loads
 * and coprocessor moves, LWL/LWR taking a value still on its way, what an exception leaves in
 * Cause and EPC. Not here (it is the console's business): the instruction cache, the time a
 * multiplication or a geometry command takes.
 */
#ifndef RECOMPARCH_R3000A_INTERP_H
#define RECOMPARCH_R3000A_INTERP_H

#include "r3000a_cop0.h"

static void r3000a_step(MipsState* s)
{
    const uint32_t pc = s->pc, slot = s->slot;
    /* the load the instruction before this one started: lands after this one, unless this one
     * writes the same register */
    uint32_t load_reg = s->pend_reg;
    const uint32_t load_val = s->pend_val;
    uint32_t w = 0;

    s->pend_reg = 0;
    s->cycles++;

#define RS s->r[w >> 21 & 31]
#define RT s->r[w >> 16 & 31]
#define IMM ((uint32_t)(int32_t)(int16_t)w)
#define SET(n, v)                        \
    do {                                 \
        const uint32_t n_ = (n), v_ = (v); \
        if (n_ == load_reg) load_reg = 0; \
        if (n_) s->r[n_] = v_;           \
    } while (0)
#define SET_RD(v) SET(w >> 11 & 31, v)
#define SET_RT(v) SET(w >> 16 & 31, v)
#define LOAD_RT(v)                       \
    do {                                 \
        s->pend_val = (v);               \
        s->pend_reg = w >> 16 & 31;      \
        if (s->pend_reg == load_reg) load_reg = 0; \
    } while (0)
#define RAISE(code, cop)                 \
    do {                                 \
        if (load_reg) s->r[load_reg] = load_val; \
        mips_raise(s, code, pc, slot, cop); \
        return;                          \
    } while (0)
#define ADDR_ERROR(code, a)              \
    do {                                 \
        s->cop0[MIPS_C0_BADVADDR] = (a); \
        RAISE(code, 0);                  \
    } while (0)
#define BRANCH_IF(c) do { s->slot = 1; if (c) s->npc = pc + 4 + (IMM << 2); } while (0)

    if (pc & 3) ADDR_ERROR(MIPS_EXC_ADEL, pc);
    if (!MIPS_FETCH(s, pc, &w)) RAISE(MIPS_EXC_IBE, 0);
    s->pc = s->npc;
    s->npc = s->pc + 4;
    s->slot = 0;

    switch (w >> 26)
    {
    case 0x00:
        switch (w & 63)
        {
        case 0x00: SET_RD(RT << (w >> 6 & 31)); break;
        case 0x02: SET_RD(RT >> (w >> 6 & 31)); break;
        case 0x03: SET_RD((uint32_t)((int32_t)RT >> (w >> 6 & 31))); break;
        case 0x04: SET_RD(RT << (RS & 31)); break;
        case 0x06: SET_RD(RT >> (RS & 31)); break;
        case 0x07: SET_RD((uint32_t)((int32_t)RT >> (RS & 31))); break;
        case 0x08: s->npc = RS; s->slot = 1; break;
        case 0x09: { const uint32_t to = RS; SET_RD(pc + 8); s->npc = to; s->slot = 1; break; }
        case 0x0C: RAISE(MIPS_EXC_SYS, 0);
        case 0x0D: RAISE(MIPS_EXC_BP, 0);
        case 0x10: SET_RD(s->hi); break;
        case 0x11: s->hi = RS; break;
        case 0x12: SET_RD(s->lo); break;
        case 0x13: s->lo = RS; break;
        case 0x18:
        {
            const int64_t p = (int64_t)(int32_t)RS * (int32_t)RT;
            s->lo = (uint32_t)p;
            s->hi = (uint32_t)((uint64_t)p >> 32);
            break;
        }
        case 0x19:
        {
            const uint64_t p = (uint64_t)RS * RT;
            s->lo = (uint32_t)p;
            s->hi = (uint32_t)(p >> 32);
            break;
        }
        case 0x1A:
        {
            /* in 64 bits every quotient fits; by zero: the remainder is the dividend, the
             * quotient all ones or 1 by its sign */
            const int64_t n = (int32_t)RS, d = (int32_t)RT;
            s->lo = d ? (uint32_t)(n / d) : n < 0 ? 1u : ~0u;
            s->hi = d ? (uint32_t)(n % d) : (uint32_t)n;
            break;
        }
        case 0x1B:
        {
            const uint32_t n = RS, d = RT;
            s->lo = d ? n / d : ~0u;
            s->hi = d ? n % d : n;
            break;
        }
        case 0x20:
        {
            const int64_t v = (int64_t)(int32_t)RS + (int32_t)RT;
            if (v != (int32_t)v) RAISE(MIPS_EXC_OV, 0);
            SET_RD((uint32_t)v);
            break;
        }
        case 0x21: SET_RD(RS + RT); break;
        case 0x22:
        {
            const int64_t v = (int64_t)(int32_t)RS - (int32_t)RT;
            if (v != (int32_t)v) RAISE(MIPS_EXC_OV, 0);
            SET_RD((uint32_t)v);
            break;
        }
        case 0x23: SET_RD(RS - RT); break;
        case 0x24: SET_RD(RS & RT); break;
        case 0x25: SET_RD(RS | RT); break;
        case 0x26: SET_RD(RS ^ RT); break;
        case 0x27: SET_RD(~(RS | RT)); break;
        case 0x2A: SET_RD((int32_t)RS < (int32_t)RT); break;
        case 0x2B: SET_RD(RS < RT); break;
        default: RAISE(MIPS_EXC_RI, 0);
        }
        break;
    case 0x01:
    {
        /* bit 16 picks "at least 0" over "below 0"; only 1000 in the four bits above it links */
        const uint32_t v = RS, c = (v >> 31) ^ (w >> 16 & 1);
        if ((w >> 17 & 15) == 8) SET(31, pc + 8);
        BRANCH_IF(c);
        break;
    }
    case 0x03: SET(31, pc + 8); /* fall through: JAL is J with a link */
    case 0x02: s->npc = (s->pc & 0xF0000000u) | (w << 6 >> 4); s->slot = 1; break;
    case 0x04: BRANCH_IF(RS == RT); break;
    case 0x05: BRANCH_IF(RS != RT); break;
    case 0x06: BRANCH_IF((int32_t)RS <= 0); break;
    case 0x07: BRANCH_IF((int32_t)RS > 0); break;
    case 0x08:
    {
        const int64_t v = (int64_t)(int32_t)RS + (int16_t)w;
        if (v != (int32_t)v) RAISE(MIPS_EXC_OV, 0);
        SET_RT((uint32_t)v);
        break;
    }
    case 0x09: SET_RT(RS + IMM); break;
    case 0x0A: SET_RT((int32_t)RS < (int32_t)IMM); break;
    case 0x0B: SET_RT(RS < IMM); break;
    case 0x0C: SET_RT(RS & (w & 0xFFFF)); break;
    case 0x0D: SET_RT(RS | (w & 0xFFFF)); break;
    case 0x0E: SET_RT(RS ^ (w & 0xFFFF)); break;
    case 0x0F: SET_RT(w << 16); break;

    case 0x10: case 0x11: case 0x12: case 0x13:
    {
        const unsigned cop = w >> 26 & 3;
        if (!mips_cop_usable(s, cop)) RAISE(MIPS_EXC_CPU, cop);
        if (cop == 0)
        {
            const unsigned rs = w >> 21 & 31;
            if (rs == 0) LOAD_RT(MIPS_COP0_READ(s, w >> 11 & 31));
            else if (rs == 4) MIPS_COP0_WRITE(s, w >> 11 & 31, RT);
            else if ((w >> 25 & 1) && (w & 63) == 0x10) mips_rfe(s);
        }
#ifndef R3000A_NO_GTE
        else if (cop == 2)
        {
            const unsigned rs = w >> 21 & 31, rd = w >> 11 & 31;
            if (rs & 16) MIPS_COP2_OP(s, w, 0);
            else if (rs == 0) LOAD_RT(MIPS_COP2_READ(s, rd, 0));
            else if (rs == 2) LOAD_RT(MIPS_COP2_CTRL_READ(s, rd, 0));
            else if (rs == 4) MIPS_COP2_WRITE(s, rd, RT, 0);
            else if (rs == 6) MIPS_COP2_CTRL_WRITE(s, rd, RT, 0);
        }
#endif
        break;
    }

    case 0x20: { const uint32_t a = RS + IMM; LOAD_RT((uint32_t)(int32_t)(int8_t)MIPS_LD8(s, a, 0)); break; }
    case 0x24: { const uint32_t a = RS + IMM; LOAD_RT(MIPS_LD8(s, a, 0)); break; }
    case 0x21:
    case 0x25:
    {
        const uint32_t a = RS + IMM;
        uint32_t v;
        if (a & 1) ADDR_ERROR(MIPS_EXC_ADEL, a);
        v = MIPS_LD16(s, a, 0);
        LOAD_RT((w >> 26) == 0x21 ? (uint32_t)(int32_t)(int16_t)v : v);
        break;
    }
    case 0x23:
    {
        const uint32_t a = RS + IMM;
        if (a & 3) ADDR_ERROR(MIPS_EXC_ADEL, a);
        LOAD_RT(MIPS_LD32(s, a, 0));
        break;
    }
    case 0x22:
    case 0x26:
    {
        /* byte by byte: LWL takes the bytes from the address downwards into the register's top,
         * LWR those from the address upwards into its bottom */
        const uint32_t a = RS + IMM, t = w >> 16 & 31, mem = MIPS_LD32(s, a & ~3u, 0);
        const int at = (int)(a & 3), left = (w >> 26) == 0x22;
        uint32_t v = t && t == load_reg ? load_val : s->r[t];
        int i;
        for (i = left ? 0 : at; i <= (left ? at : 3); i++)
        {
            const int to = 8 * (left ? 3 - at + i : i - at);
            v = (v & ~(0xFFu << to)) | (mem >> 8 * i & 0xFF) << to;
        }
        LOAD_RT(v);
        break;
    }
    case 0x28: { const uint32_t a = RS + IMM; MIPS_ST8(s, a, RT & 0xFF, 0); break; }
    case 0x29:
    {
        const uint32_t a = RS + IMM;
        if (a & 1) ADDR_ERROR(MIPS_EXC_ADES, a);
        MIPS_ST16(s, a, RT & 0xFFFF, 0);
        break;
    }
    case 0x2B:
    {
        const uint32_t a = RS + IMM;
        if (a & 3) ADDR_ERROR(MIPS_EXC_ADES, a);
        MIPS_ST32(s, a, RT, 0);
        break;
    }
    case 0x2A:
    case 0x2E:
    {
        const uint32_t a = RS + IMM, v = RT;
        const int at = (int)(a & 3), left = (w >> 26) == 0x2A;
        uint32_t mem = MIPS_LD32(s, a & ~3u, 0);
        int i;
        for (i = left ? 0 : at; i <= (left ? at : 3); i++)
        {
            const int from = 8 * (left ? 3 - at + i : i - at);
            mem = (mem & ~(0xFFu << 8 * i)) | (v >> from & 0xFF) << 8 * i;
        }
        MIPS_ST32(s, a & ~3u, mem, 0);
        break;
    }

    case 0x30: case 0x31: case 0x32: case 0x33: /* LWC0-3 */
    case 0x38: case 0x39: case 0x3A: case 0x3B: /* SWC0-3 */
    {
        const unsigned cop = w >> 26 & 3, store = w >> 29 & 1;
        const uint32_t a = RS + IMM;
        if (!mips_cop_usable(s, cop)) RAISE(MIPS_EXC_CPU, cop);
#ifndef R3000A_NO_GTE
        if (cop == 2)
        {
            if (a & 3) ADDR_ERROR(store ? MIPS_EXC_ADES : MIPS_EXC_ADEL, a);
            if (store) MIPS_ST32(s, a, MIPS_COP2_READ(s, w >> 16 & 31, 0), 0);
            else MIPS_COP2_WRITE(s, w >> 16 & 31, MIPS_LD32(s, a, 0), 0);
        }
#else
        (void)a; (void)store;
#endif
        break;
    }
    default: RAISE(MIPS_EXC_RI, 0);
    }

    if (load_reg) s->r[load_reg] = load_val;

#undef RS
#undef RT
#undef IMM
#undef SET
#undef SET_RD
#undef SET_RT
#undef LOAD_RT
#undef RAISE
#undef ADDR_ERROR
#undef BRANCH_IF
}

#endif
