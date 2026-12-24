// SPDX-License-Identifier: GPL-3.0-or-later
// dc_arm7.cpp: the sound processor's interpreter (dc_arm7.h). Encodings and behaviour from the ARM
// Architecture Reference Manual; the arithmetic is runtime/arm/arm_ops.h's, so it is the shared table's.
#include "dreamcast/dc_arm7.h"

#include <cstring>
#include <utility>

#include "arm/arm_ops.h"

// Cycles. The chip's own counts (ARM7DI data sheet): an instruction 1, a load 3, a store 2, a jump or a
// write to r15 2 more, a register-shifted operand 1 more, LDM n + 2, STM n + 1, a multiply 1 + its steps.
// Memory waits of the sound bus are not counted (the clock of 2.8224 MHz already is the processor's share of it).
namespace
{
constexpr unsigned JUMP = 2;
}

// ---- state
void DcArm7::Reset()
{
    // r0-r14 and the saved words are left as they are, as on the chip; only where it runs and how is set
    if (mode != ARM7_SVC) SwitchMode(ARM7_SVC);
    irq_off = fiq_off = true;
    c.r[15] = 0;
}

int DcArm7::Bank(uint32_t m)
{
    switch (m)
    {
    case ARM7_FIQ: return 1;
    case ARM7_IRQ: return 2;
    case ARM7_SVC: return 3;
    case ARM7_ABT: return 4;
    case ARM7_UND: return 5;
    default: return 0;                              // user and system
    }
}
static bool Valid(uint32_t m)
{
    return m == ARM7_USR || m == ARM7_FIQ || m == ARM7_IRQ || m == ARM7_SVC || m == ARM7_ABT || m == ARM7_UND || m == ARM7_SYS;
}

void DcArm7::SwitchMode(uint32_t to)
{
    const int from = Bank(mode), into = Bank(to);
    if (from != into)
    {
        banked[from][0] = c.r[13], banked[from][1] = c.r[14];
        c.r[13] = banked[into][0], c.r[14] = banked[into][1];
    }
    if ((mode == ARM7_FIQ) != (to == ARM7_FIQ))     // FIQ mode has r8-r12 of its own
        for (int i = 0; i < 5; i++) std::swap(c.r[8 + i], other_r8[i]);
    mode = to;
}

uint32_t DcArm7::Cpsr() const
{
    return uint32_t(c.n) << 31 | uint32_t(c.z) << 30 | uint32_t(c.c) << 29 | uint32_t(c.v) << 28 | uint32_t(c.q) << 27 |
           uint32_t(c.ge) << 16 | uint32_t(irq_off) << 7 | uint32_t(fiq_off) << 6 | mode;
}

void DcArm7::SetCpsr(uint32_t value, uint32_t mask)
{
    arm_set_cpsr_word(&c, value, mask);             // the flags (and the bits the shared table keeps), as its MSR does
    if (!(mask & 0xFF) || mode == ARM7_USR) return;
    irq_off = value >> 7 & 1, fiq_off = value >> 6 & 1;
    if (Valid(value & 0x1F)) SwitchMode(value & 0x1F);  // (T, bit 5, doesn't exist here; a mode that doesn't exist is ignored)
}

void DcArm7::Enter(uint32_t vector, uint32_t to, uint32_t lr)
{
    const uint32_t saved = Cpsr();
    SwitchMode(to);
    spsr[Bank(to)] = saved;
    c.r[14] = lr;
    irq_off = true;
    if (to == ARM7_FIQ) fiq_off = true;
    c.r[15] = vector;
}

void DcArm7::ReturnFromException()
{
    if (Bank(mode)) SetCpsr(spsr[Bank(mode)], 0xFFFFFFFF);  // (user and system mode have no saved word: nothing changes)
}

uint32_t& DcArm7::UserReg(int n)
{
    if (n >= 8 && n <= 12 && mode == ARM7_FIQ) return other_r8[n - 8];
    if ((n == 13 || n == 14) && Bank(mode)) return banked[0][n - 13];
    return c.r[n];
}

// ---- memory: sound memory from 0 (2 MB, seen four times), the rest goes to the machine
uint32_t DcArm7::Load(uint32_t a, int size)
{
    if (a < 0x800000)
    {
        uint32_t v = 0;
        std::memcpy(&v, ram + (a & 0x1FFFFF), size_t(size));
        return v;
    }
    return io_read(bus, a, size);
}
void DcArm7::Store(uint32_t a, uint32_t v, int size)
{
    if (a < 0x800000) std::memcpy(ram + (a & 0x1FFFFF), &v, size_t(size));
    else io_write(bus, a, v, size);
}

// ---- running
static bool Holds(const ArmCtx& c, uint32_t cond)
{
    switch (cond)
    {
    case 0: return c.z;
    case 1: return !c.z;
    case 2: return c.c;
    case 3: return !c.c;
    case 4: return c.n;
    case 5: return !c.n;
    case 6: return c.v;
    case 7: return !c.v;
    case 8: return c.c && !c.z;
    case 9: return !c.c || c.z;
    case 10: return c.n == c.v;
    case 11: return c.n != c.v;
    case 12: return !c.z && c.n == c.v;
    case 13: return c.z || c.n != c.v;
    case 14: return true;
    default: return false;                          // 15: "never" on ARMv3
    }
}

unsigned DcArm7::Step()
{
    if (fiq && !fiq_off)                            // between instructions: r14 = the next one + 4, as SUBS pc,lr,#4 wants
    {
        Enter(0x1C, ARM7_FIQ, c.r[15] + 4);
        cycles += 3;
        return 3;
    }
    const uint32_t pc = c.r[15] & ~3u, w = Load(pc, 4);
    c.r[15] = pc + 4;
    unsigned took = 1;
    if (Holds(c, w >> 28))
        switch (w >> 25 & 7)
        {
        case 0: case 1: took = Data(w, pc); break;
        case 2: case 3: took = Single(w, pc); break;
        case 4: took = Block(w, pc); break;
        case 5:                                     // B, BL
            if (w >> 24 & 1) c.r[14] = pc + 4;
            c.r[15] = pc + 8 + uint32_t(int32_t(w << 8) >> 6);
            took = 1 + JUMP;
            break;
        case 6: took = Undefined(pc); break;        // coprocessor loads: there is no coprocessor
        default:
            if (w >> 24 & 1)                        // SWI
            {
                swis++;
                Enter(0x08, ARM7_SVC, pc + 4);
                took = 1 + JUMP;
            }
            else took = Undefined(pc);
            break;
        }
    cycles += took;
    return took;
}

unsigned DcArm7::Undefined(uint32_t pc)
{
    undefined++;
    Enter(0x04, ARM7_UND, pc + 4);
    return 1 + JUMP;
}

// The barrel shifter with a shift by an immediate amount (data processing, and the offset of LDR/STR)
static uint32_t ShiftedByImmediate(uint32_t v, uint32_t w, uint32_t& carry, uint32_t c_in)
{
    const uint32_t amount = w >> 7 & 31;
    switch (w >> 5 & 3)
    {
    case 0:
        if (amount) carry = v >> (32 - amount) & 1u, v <<= amount;
        return v;
    case 1:                                         // LSR #0 means #32
        if (!amount) return carry = v >> 31, 0u;
        return carry = v >> (amount - 1) & 1u, v >> amount;
    case 2:                                         // ASR #0 means #32
        if (!amount) return carry = v >> 31, uint32_t(int32_t(v) >> 31);
        return carry = v >> (amount - 1) & 1u, uint32_t(int32_t(v) >> amount);
    default:                                        // ROR #0 means RRX
        if (!amount) return carry = v & 1u, c_in << 31 | v >> 1;
        v = arm_turn(v, amount);
        return carry = v >> 31, v;
    }
}

unsigned DcArm7::Data(uint32_t w, uint32_t pc)
{
    const uint32_t op = w >> 21 & 15, rn = w >> 16 & 15, rd = w >> 12 & 15, rm = w & 15;
    const bool imm = w >> 25 & 1, sets = w >> 20 & 1;
    auto reg = [&](uint32_t n, uint32_t ahead) { return n == 15 ? pc + ahead : c.r[n]; };
    if (!imm && (w & 0x90) == 0x90)                 // multiplies, swaps; the rest of this space is ARMv4's
    {
        if ((w & 0x0FC000F0) == 0x00000090)         // MUL, MLA
        {
            const uint32_t rs = c.r[w >> 8 & 15];
            uint32_t v = c.r[rm] * rs;
            if (w >> 21 & 1) v += c.r[rd];          // (rd here is the accumulator's field, bits 12-15)
            c.r[rn] = v;                            // (and rn the destination's, bits 16-19)
            if (sets) c.n = uint8_t(v >> 31), c.z = v == 0;     // C stays, as in the shared table
            unsigned steps = 4;                     // the multiplier takes 8 bits of rs a cycle and stops where only 0s or 1s are left
            for (unsigned k = 1; k < 4; k++)
                if ((rs >> (8 * k)) == 0 || (rs >> (8 * k)) == 0xFFFFFFFFu >> (8 * k)) { steps = k; break; }
            return 1 + steps + (w >> 21 & 1);
        }
        if ((w & 0x0FB00FF0) == 0x01000090)         // SWP, SWPB
        {
            const uint32_t a = c.r[rn];
            uint32_t v;
            if (w >> 22 & 1) v = Load(a, 1), Store(a, c.r[rm] & 0xFF, 1);
            else v = arm_turn(Load(a & ~3u, 4), (a & 3) * 8), Store(a & ~3u, c.r[rm], 4);
            c.r[rd] = v;
            return 4;
        }
        return Undefined(pc);
    }
    if (op >= 8 && op <= 11 && !sets)               // the status register's instructions
    {
        const bool saved = w >> 22 & 1;
        if ((w & 0x0FBF0FFF) == 0x010F0000)         // MRS
        {
            c.r[rd] = saved && Bank(mode) ? spsr[Bank(mode)] : Cpsr();
            return 1;
        }
        if ((w & 0x0DB0F000) == 0x0120F000 && (imm || (w & 0xFF0) == 0))   // MSR
        {
            const uint32_t value = imm ? arm_turn(w & 0xFF, (w >> 7) & 30) : c.r[rm];
            uint32_t mask = 0;
            for (int k = 0; k < 4; k++)
                if (w >> (16 + k) & 1) mask |= 0xFFu << (8 * k);
            if (!saved) SetCpsr(value, mask);
            else if (Bank(mode)) spsr[Bank(mode)] = (spsr[Bank(mode)] & ~mask) | (value & mask);
            return 1;
        }
        return Undefined(pc);
    }
    uint32_t b, carry = c.c, ahead = 8;
    unsigned took = 1;
    if (imm)
    {
        const uint32_t turn = (w >> 7) & 30;
        b = arm_turn(w & 0xFF, turn);
        if (turn) carry = b >> 31;
    }
    else if (w & 0x10)                              // shifted by a register: PC reads 12 ahead
    {
        ahead = 12, took = 2;
        const uint32_t by = reg(w >> 8 & 15, 8) & 0xFF, v = reg(rm, 12);
        switch (w >> 5 & 3)
        {
        case 0: b = arm_lsl(v, by, &carry); break;
        case 1: b = arm_lsr(v, by, &carry); break;
        case 2: b = arm_asr(v, by, &carry); break;
        default: b = arm_ror(v, by, &carry); break;
        }
    }
    else b = ShiftedByImmediate(reg(rm, 8), w, carry, c.c);
    const uint32_t a = reg(rn, ahead);
    uint32_t v = 0, cf = c.c, vf = c.v;
    bool arithmetic = true;
    switch (op)
    {
    case 0: case 8: v = a & b, arithmetic = false; break;           // AND, TST
    case 1: case 9: v = a ^ b, arithmetic = false; break;           // EOR, TEQ
    case 2: case 10: v = arm_add_flags(a, ~b, 1, &cf, &vf); break;  // SUB, CMP
    case 3: v = arm_add_flags(b, ~a, 1, &cf, &vf); break;           // RSB
    case 4: case 11: v = arm_add_flags(a, b, 0, &cf, &vf); break;   // ADD, CMN
    case 5: v = arm_add_flags(a, b, c.c, &cf, &vf); break;          // ADC
    case 6: v = arm_add_flags(a, ~b, c.c, &cf, &vf); break;         // SBC
    case 7: v = arm_add_flags(b, ~a, c.c, &cf, &vf); break;         // RSC
    case 12: v = a | b, arithmetic = false; break;                  // ORR
    case 13: v = b, arithmetic = false; break;                      // MOV
    case 14: v = a & ~b, arithmetic = false; break;                 // BIC
    default: v = ~b, arithmetic = false; break;                     // MVN
    }
    if (op >= 8 && op <= 11)                        // compares keep nothing but the flags
    {
        c.n = uint8_t(v >> 31), c.z = v == 0;
        if (arithmetic) c.c = uint8_t(cf), c.v = uint8_t(vf);
        else c.c = uint8_t(carry);
        return took;
    }
    if (rd == 15)
    {
        if (sets) ReturnFromException();            // MOVS pc,lr and its kin: the saved word comes back
        c.r[15] = v & ~3u;
        return took + JUMP;
    }
    c.r[rd] = v;
    if (sets)
    {
        c.n = uint8_t(v >> 31), c.z = v == 0;
        if (arithmetic) c.c = uint8_t(cf), c.v = uint8_t(vf);
        else c.c = uint8_t(carry);
    }
    return took;
}

unsigned DcArm7::Single(uint32_t w, uint32_t pc)
{
    if ((w >> 25 & 1) && (w & 0x10)) return Undefined(pc);     // (that space is the media instructions' on later ARMs)
    const uint32_t rn = w >> 16 & 15, rd = w >> 12 & 15;
    const bool pre = w >> 24 & 1, up = w >> 23 & 1, byte = w >> 22 & 1, back = w >> 21 & 1, load = w >> 20 & 1;
    uint32_t offset = w & 0xFFF, ignored = 0;
    if (w >> 25 & 1) offset = ShiftedByImmediate((w & 15) == 15 ? pc + 8 : c.r[w & 15], w, ignored, c.c);   // a shifted register
    const uint32_t base = rn == 15 ? pc + 8 : c.r[rn], moved = up ? base + offset : base - offset, a = pre ? moved : base;
    const bool writeback = (!pre || back) && rn != 15;  // (a post-indexed form with W is LDRT/STRT: the same here, there is no protection)
    if (load)
    {
        const uint32_t v = byte ? Load(a, 1) : arm_turn(Load(a & ~3u, 4), (a & 3) * 8);
        if (writeback) c.r[rn] = moved;
        if (rd == 15) return c.r[15] = v & ~3u, 3 + JUMP;
        c.r[rd] = v;
        return 3;
    }
    const uint32_t v = rd == 15 ? pc + 12 : c.r[rd];
    if (byte) Store(a, v & 0xFF, 1);
    else Store(a & ~3u, v, 4);
    if (writeback) c.r[rn] = moved;
    return 2;
}

unsigned DcArm7::Block(uint32_t w, uint32_t pc)
{
    const uint32_t rn = w >> 16 & 15;
    const bool pre = w >> 24 & 1, up = w >> 23 & 1, user = w >> 22 & 1, back = w >> 21 & 1, load = w >> 20 & 1;
    if (rn == 15) return Undefined(pc);             // (unpredictable on the chip; nothing uses it)
    uint32_t list = w & 0xFFFF, total = 0;
    for (uint32_t k = list; k; k &= k - 1) total += 4;
    if (!list) list = 0x8000, total = 64;           // an empty list moves r15 alone, and the base by 64 bytes (ARMv4)
    const uint32_t base = c.r[rn], end = up ? base + total : base - total;
    uint32_t a = up ? (pre ? base + 4 : base) : (pre ? base - total : base - total + 4);
    const bool with_pc = list >> 15 & 1, as_user = user && !(load && with_pc);
    unsigned took = 0;
    if (!load)
    {
        bool first = true;
        for (int n = 0; n < 16; n++)
        {
            if (!(list >> n & 1)) continue;
            uint32_t v = n == 15 ? pc + 12 : as_user ? UserReg(n) : c.r[n];
            if (n == int(rn) && back && !first) v = end;    // the base, stored after it moved unless it comes first
            Store(a & ~3u, v, 4);               // (the address's low bits are left out)
            a += 4, took++, first = false;
        }
        if (back) c.r[rn] = end;
        return took + 1;
    }
    if (back) c.r[rn] = end;                        // a base that is loaded keeps what was loaded (ARMv4)
    uint32_t to = 0;
    for (int n = 0; n < 16; n++)
    {
        if (!(list >> n & 1)) continue;
        const uint32_t v = Load(a & ~3u, 4);
        if (n == 15) to = v;
        else (as_user ? UserReg(n) : c.r[n]) = v;
        a += 4, took++;
    }
    if (!with_pc) return took + 2;
    if (user) ReturnFromException();                // LDM ...^ with r15: the return from an exception
    c.r[15] = to & ~3u;
    return took + 2 + JUMP;
}
