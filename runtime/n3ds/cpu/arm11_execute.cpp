// SPDX-License-Identifier: GPL-3.0-or-later
// The ARM11's own instructions, one at a time (arm11_execute.h). The encodings are the ARM
// Architecture Reference Manual's; what each does is in runtime/arm (arm_v6_media.h, arm_vfp.h).
#include "arm11_execute.h"

#include "arm/arm_v6_media.h"
#include "arm/arm_vfp.h"

namespace n3ds
{
namespace media = arm::media;
namespace vfp = arm::vfp;
namespace
{
constexpr uint32_t Field(uint32_t i, int low, int width) { return i >> low & ((1u << width) - 1); }
constexpr Arm11Result Done = Arm11Result::Done, NotMine = Arm11Result::NotMine, Undefined = Arm11Result::Undefined;

// ---- media instructions: cond 011 xxxxx .... .... .... xxx1 .... ----
Arm11Result Media(Arm11State& cpu, uint32_t i)
{
    using namespace media;
    const uint32_t kind = Field(i, 20, 5), op2 = Field(i, 5, 3);
    const uint32_t rn = Field(i, 16, 4), rd = Field(i, 12, 4), rs = Field(i, 8, 4), rm = Field(i, 0, 4);
    const uint32_t m = cpu.r[rm];
    uint32_t* r = cpu.r;

    if (kind < 8)   // parallel add/subtract
    {
        const uint32_t how = kind & 7;
        if (how == 0 || how == 4 || op2 == 5 || op2 == 6 || rs != 15 || rd == 15) return Undefined;
        r[rd] = ParallelAddSub((Parallel)how, (Lanes)op2, r[rn], m, cpu.ge);
        return Done;
    }
    if (kind < 16)
    {
        if (rd == 15) return Undefined;
        const uint32_t shift = Field(i, 7, 5);
        const bool topForm = i >> 6 & 1;   // ASR instead of LSL; PKHTB instead of PKHBT
        if (kind == 8 && !(op2 & 1))       // PKHBT, PKHTB
        {
            if (topForm)
                r[rd] = (r[rn] & 0xFFFF0000) | ((uint32_t)((int32_t)m >> (shift ? shift : 31)) & 0xFFFF);
            else
                r[rd] = (r[rn] & 0xFFFF) | (m << shift & 0xFFFF0000);
            return Done;
        }
        if ((kind & 2) && !(op2 & 1))      // SSAT, USAT with a shifted operand
        {
            const uint32_t value = topForm ? (uint32_t)((int32_t)m >> (shift ? shift : 31)) : m << shift;
            const int bits = (int)Field(i, 16, 5);
            r[rd] = kind & 4 ? Usat(value, bits, cpu.q) : Ssat(value, bits + 1, cpu.q);
            return Done;
        }
        if (op2 == 3)                      // SXT* and UXT*, alone (Rn = 15) or added to Rn
        {
            if (Field(i, 8, 2) != 0) return Undefined;
            const uint32_t v = RotateRight(m, (int)Field(i, 10, 2) * 8), base = rn == 15 ? 0 : r[rn];
            switch (kind)
            {
            case 0x8: r[rd] = AddHalves(base, Sxtb16(v)); return Done;
            case 0xA: r[rd] = base + Sxtb(v); return Done;
            case 0xB: r[rd] = base + Sxth(v); return Done;
            case 0xC: r[rd] = AddHalves(base, Uxtb16(v)); return Done;
            case 0xE: r[rd] = base + (v & 0xFF); return Done;
            case 0xF: r[rd] = base + (v & 0xFFFF); return Done;
            default: return Undefined;
            }
        }
        if (rs != 15) return Undefined;
        if (kind == 8 && op2 == 5) return r[rd] = Select(r[rn], m, cpu.ge), Done;
        if (kind == 0xA && op2 == 1) return r[rd] = Ssat16(m, (int)rn + 1, cpu.q), Done;
        if (kind == 0xE && op2 == 1) return r[rd] = Usat16(m, (int)rn, cpu.q), Done;
        if (rn != 15) return Undefined;
        if (kind == 0xB && op2 == 1) return r[rd] = Rev(m), Done;
        if (kind == 0xB && op2 == 5) return r[rd] = Rev16(m), Done;
        if (kind == 0xF && op2 == 5) return r[rd] = Revsh(m), Done;
        return Undefined;
    }

    // multiplies: the result is in bits 19-16, the accumulator in 15-12, the operands in 3-0 and 11-8
    const uint32_t to = rn, add = rd, s = r[rs];
    if (to == 15) return Undefined;
    const bool option = op2 & 1;   // swap the halfwords, or round
    if (kind == 0x10 && op2 < 4)
    {
        r[to] = DualMultiply(m, s, add == 15 ? 0 : r[add], option, op2 & 2, cpu.q);
        return Done;
    }
    if (kind == 0x14 && op2 < 4)
    {
        if (add == 15) return Undefined;
        const uint64_t sum = DualMultiplyLong(m, s, (uint64_t)r[to] << 32 | r[add], option, op2 & 2);
        r[add] = (uint32_t)sum;
        r[to] = (uint32_t)(sum >> 32);
        return Done;
    }
    if (kind == 0x15 && (op2 < 2 || op2 > 5))
    {
        const bool subtract = op2 > 5;
        if (subtract && add == 15) return Undefined;
        r[to] = TopMultiply(m, s, add == 15 ? 0 : r[add], option, subtract);
        return Done;
    }
    if (kind == 0x18 && op2 == 0)
    {
        r[to] = ByteDifferences(m, s) + (add == 15 ? 0 : r[add]);
        return Done;
    }
    return Undefined;
}

// ---- LDREX, STREX and their byte, halfword and doubleword forms ----
Arm11Result Exclusive(Arm11State& cpu, Arm11Memory& memory, uint32_t i)
{
    const uint32_t kind = Field(i, 21, 2), rn = Field(i, 16, 4), rd = Field(i, 12, 4), rt = Field(i, 0, 4);
    const bool load = i >> 20 & 1;
    constexpr uint32_t kBytes[4] = { 4, 8, 1, 2 };
    const uint32_t bytes = kBytes[kind], address = cpu.r[rn];
    if (rn == 15 || rd == 15 || Field(i, 8, 4) != 15) return Undefined;
    if (address & (bytes - 1)) return Undefined;   // (an exclusive access must be aligned: a data abort)
    if (load)
    {
        if (rt != 15 || (kind == 1 && ((rd & 1) || rd == 14))) return Undefined;
        cpu.exclusive = true;
        cpu.exclusiveAddress = address;
        cpu.exclusiveBytes = bytes;
        if (kind == 1) cpu.r[rd + 1] = memory.Read32(address + 4);
        cpu.r[rd] = kind == 2 ? memory.Read8(address) : kind == 3 ? memory.Read16(address) : memory.Read32(address);
        return Done;
    }
    if (rt == 15 || rd == rn || rd == rt || (kind == 1 && ((rt & 1) || rt == 14 || rd == rt + 1))) return Undefined;
    const bool mine = cpu.exclusive && cpu.exclusiveAddress == address && cpu.exclusiveBytes == bytes;
    cpu.CancelExclusive();
    if (mine)
    {
        const uint32_t value = cpu.r[rt];
        if (kind == 2) memory.Write8(address, (uint8_t)value);
        else if (kind == 3) memory.Write16(address, (uint16_t)value);
        else memory.Write32(address, value);
        if (kind == 1) memory.Write32(address + 4, cpu.r[rt + 1]);
    }
    cpu.r[rd] = mine ? 0 : 1;   // 0: stored
    return Done;
}

// ---- CP15: the thread's local storage and the memory barriers ----
Arm11Result SystemRegister(Arm11State& cpu, uint32_t i)
{
    const bool toRegister = i >> 20 & 1;
    const uint32_t opc1 = Field(i, 21, 3), crn = Field(i, 16, 4), rt = Field(i, 12, 4), opc2 = Field(i, 5, 3), crm = Field(i, 0, 4);
    if (opc1 != 0 || rt == 15) return Undefined;
    if (crn == 13 && crm == 0 && opc2 == 2)
    {
        if (toRegister) cpu.r[rt] = cpu.threadLocalUser;
        else cpu.threadLocalUser = cpu.r[rt];
        return Done;
    }
    if (crn == 13 && crm == 0 && opc2 == 3 && toRegister) return cpu.r[rt] = cpu.threadLocal, Done;
    // data synchronization and memory barriers, prefetch flush: guest cores take turns on one host
    // thread, so every access is already in order
    if (!toRegister && crn == 7 && ((crm == 10 && (opc2 == 4 || opc2 == 5)) || (crm == 5 && opc2 == 4))) return Done;
    return Undefined;
}

// ---- VFP ----
// One operand size's view of the registers and its arithmetic
template <class Bits> struct Registers
{
    static constexpr bool kDouble = sizeof(Bits) == 8;
    // the number of a register from its four-bit field and the extra bit beside it
    static uint32_t Number(uint32_t field, uint32_t extra) { return kDouble ? field | extra << 4 : field << 1 | extra; }
    static Bits Get(const Arm11State& cpu, uint32_t n)
    {
        if constexpr (kDouble) return cpu.D((int)n);
        else return cpu.s[n];
    }
    static void Set(Arm11State& cpu, uint32_t n, Bits value)
    {
        if constexpr (kDouble) cpu.SetD((int)n, value);
        else cpu.s[n] = value;
    }
    // Vectors run inside a bank of 8 singles or 4 doubles and wrap round in it
    static constexpr uint32_t kBank = kDouble ? 4 : 8;
    static uint32_t Next(uint32_t n, uint32_t stride) { return (n & ~(kBank - 1)) | ((n + stride) & (kBank - 1)); }
};

template <class Bits> Bits Calculate(uint32_t op, Bits d, Bits n, Bits m, uint32_t& fpscr)
{
    using namespace vfp;
    switch (op)
    {
    // the multiply-accumulates round twice: once after the multiply, once after the add
    case 0: return Add(d, Mul(n, m, fpscr), fpscr);             // FMAC
    case 1: return Add(d, Neg(Mul(n, m, fpscr)), fpscr);        // FNMAC
    case 2: return Add(Neg(d), Mul(n, m, fpscr), fpscr);        // FMSC
    case 3: return Add(Neg(d), Neg(Mul(n, m, fpscr)), fpscr);   // FNMSC
    case 4: return Mul(n, m, fpscr);
    case 5: return Neg(Mul(n, m, fpscr));
    case 6: return Add(n, m, fpscr);
    case 7: return Sub(n, m, fpscr);
    case 8: return Div(n, m, fpscr);
    // one operand (numbered 16 + the instruction's own field)
    case 16: return m;                                          // FCPY
    case 17: return Abs(m);
    case 18: return Neg(m);
    default: return Sqrt(m, fpscr);
    }
}

template <class Bits> Arm11Result VfpData(Arm11State& cpu, uint32_t i)
{
    using R = Registers<Bits>;
    const uint32_t extraD = Field(i, 22, 1), extraN = Field(i, 7, 1), extraM = Field(i, 5, 1);
    const uint32_t fieldN = Field(i, 16, 4);
    uint32_t op = Field(i, 23, 1) << 3 | Field(i, 20, 2) << 1 | Field(i, 6, 1);
    uint32_t d = R::Number(Field(i, 12, 4), extraD), n = R::Number(fieldN, extraN), m = R::Number(Field(i, 0, 4), extraM);
    uint32_t& fpscr = cpu.fpscr;

    if (op == 15)   // one operand: which operation is in the first operand's field
    {
        const uint32_t other = fieldN << 1 | extraN;
        if (other >= 4)   // comparisons and conversions: never vectors
        {
            // the single-precision side of a conversion, whatever the instruction's own size
            const uint32_t sd = Field(i, 12, 4) << 1 | extraD, sm = Field(i, 0, 4) << 1 | extraM;
            const bool dOk = !R::kDouble || d < 16, mOk = !R::kDouble || m < 16;
            const vfp::Round mode = vfp::RoundingMode(fpscr);
            switch (other)
            {
            case 0x08: case 0x09: case 0x0A: case 0x0B:   // FCMP, FCMPE, and with zero FCMPZ, FCMPEZ
            {
                const bool withZero = other & 2;
                if (!dOk || !mOk || (withZero && (Field(i, 0, 4) || extraM))) return Undefined;
                const uint32_t flags = vfp::Compare<Bits>(R::Get(cpu, d), withZero ? 0 : R::Get(cpu, m), other & 1, fpscr);
                fpscr = (fpscr & ~vfp::kFlagsMask) | flags;
                return Done;
            }
            case 0x0F:   // FCVTDS, FCVTSD
                if constexpr (R::kDouble)
                {
                    if (!mOk) return Undefined;
                    cpu.s[sd] = vfp::DoubleToSingle(cpu.D((int)m), fpscr);
                }
                else
                {
                    if (extraD) return Undefined;
                    cpu.SetD((int)Field(i, 12, 4), vfp::SingleToDouble(cpu.s[m], fpscr));
                }
                return Done;
            case 0x10: case 0x11:   // FUITO, FSITO
                if (!dOk) return Undefined;
                R::Set(cpu, d, vfp::FromInt<Bits>(cpu.s[sm], other & 1, fpscr));
                return Done;
            case 0x18: case 0x19: case 0x1A: case 0x1B:   // FTOUI, FTOUIZ, FTOSI, FTOSIZ
                if (!mOk) return Undefined;
                cpu.s[sd] = vfp::ToInt<Bits>(R::Get(cpu, m), other & 2, other & 1 ? vfp::Round::Zero : mode, fpscr);
                return Done;
            default: return Undefined;
            }
        }
        op = 16 + other;
        n = 0;
    }
    else if (op > 8) return Undefined;
    if (R::kDouble && (d | n | m) >= 16) return Undefined;   // (VFPv2 has 16 doubles)

    // Short vectors (FPSCR LEN and STRIDE): a destination in the first bank means one plain
    // operation; a second operand in the first bank is one value used for every element.
    uint32_t length = Field(fpscr, 16, 3) + 1;
    const uint32_t stride = Field(fpscr, 20, 2) == 3 ? 2 : 1;
    if (d < R::kBank) length = 1;
    if (length > 1 && length * stride > R::kBank) return Undefined;
    for (uint32_t done = 0; done < length; done++)
    {
        R::Set(cpu, d, Calculate<Bits>(op, R::Get(cpu, d), R::Get(cpu, n), R::Get(cpu, m), fpscr));
        d = R::Next(d, stride);
        n = R::Next(n, stride);
        if (m >= R::kBank) m = R::Next(m, stride);
    }
    return Done;
}

// FLDS/FLDD/FSTS/FSTD, FLDM/FSTM in every form, and the moves of two registers at once
Arm11Result VfpLoadStore(Arm11State& cpu, Arm11Memory& memory, uint32_t i)
{
    const bool before = i >> 24 & 1, up = i >> 23 & 1, extra = i >> 22 & 1, writeBack = i >> 21 & 1, load = i >> 20 & 1;
    const bool isDouble = i >> 8 & 1;
    const uint32_t rn = Field(i, 16, 4), words = Field(i, 0, 8);
    if (!before && !up && !writeBack)   // FMSRR, FMRRS, FMDRR, FMRRD
    {
        if (!extra) return Undefined;
        const uint32_t rt = Field(i, 12, 4), rt2 = rn;
        if (rt == 15 || rt2 == 15 || (load && rt == rt2) || (i & 0xD0) != 0x10) return Undefined;
        const uint32_t m = Field(i, 0, 4) << 1 | Field(i, 5, 1);
        uint32_t first = m;
        if (isDouble)
        {
            if (m & 1) return Undefined;   // (d16 and up)
        }
        else if (m == 31) return Undefined;
        if (load)
        {
            cpu.r[rt] = cpu.s[first];
            cpu.r[rt2] = cpu.s[first + 1];
        }
        else
        {
            cpu.s[first] = cpu.r[rt];
            cpu.s[first + 1] = cpu.r[rt2];
        }
        return Done;
    }
    uint32_t first = Field(i, 12, 4) << 1 | (uint32_t)extra, count = words;
    if (isDouble)
    {
        if (extra) return Undefined;
        first &= ~1u;
        count &= ~1u;   // FLDMX/FSTMX (an odd number): the odd word is skipped, but counts for the address
    }
    uint32_t address = cpu.r[rn];
    if (rn == 15) address &= ~3u;
    if (before && !writeBack)
    {
        address += up ? words * 4 : 0u - words * 4;
        count = isDouble ? 2 : 1;
    }
    else
    {
        if (before == up || words == 0 || first + count > 32 || (writeBack && rn == 15)) return Undefined;
        if (before) address -= words * 4;
        if (writeBack) cpu.r[rn] = before ? address : address + words * 4;
    }
    for (uint32_t w = 0; w < count; w++, address += 4)
    {
        if (load) cpu.s[first + w] = memory.Read32(address);
        else memory.Write32(address, cpu.s[first + w]);
    }
    return Done;
}

// One register between the ARM and the VFP side
Arm11Result VfpTransfer(Arm11State& cpu, uint32_t i)
{
    constexpr uint32_t kFpsid = 0x410120B4;   // the MPCore's VFP11
    const uint32_t op = Field(i, 21, 3), rt = Field(i, 12, 4), rn = Field(i, 16, 4), extra = Field(i, 7, 1);
    const bool toArm = i >> 20 & 1, isDouble = i >> 8 & 1;
    if ((i & 0x6F) != 0) return Undefined;
    if (op == 7 && !isDouble)   // FMRX, FMXR
    {
        if (extra) return Undefined;
        if (rn == 1 && toArm && rt == 15)   // FMSTAT: the comparison's flags into the CPSR
        {
            cpu.n = cpu.fpscr >> 31 & 1;
            cpu.z = cpu.fpscr >> 30 & 1;
            cpu.c = cpu.fpscr >> 29 & 1;
            cpu.v = cpu.fpscr >> 28 & 1;
            return Done;
        }
        if (rt == 15) return Undefined;
        if (rn == 1)
        {
            if (toArm) cpu.r[rt] = cpu.fpscr;
            else cpu.fpscr = cpu.r[rt] & vfp::kFpscrWritable;
            return Done;
        }
        if (rn == 0 && toArm) return cpu.r[rt] = kFpsid, Done;
        return Undefined;   // (FPEXC and the rest aren't for user mode)
    }
    if (rt == 15) return Undefined;
    uint32_t n;
    if (isDouble)   // FMDLR, FMDHR and back: a double's low or high word
    {
        if (op > 1 || extra) return Undefined;
        n = rn << 1 | op;
    }
    else
    {
        if (op != 0) return Undefined;
        n = rn << 1 | extra;
    }
    if (toArm) cpu.r[rt] = cpu.s[n];
    else cpu.s[n] = cpu.r[rt];
    return Done;
}
}   // namespace

Arm11Result Arm11_Execute(Arm11State& cpu, Arm11Memory& memory, uint32_t i)
{
    if (i >> 28 == 15)   // the space without a condition
    {
        if (i == 0xF57FF01F) return cpu.CancelExclusive(), Done;   // CLREX
        if ((i & 0xFFF1FE20) == 0xF1000000) return Done;           // CPS: does nothing in user mode
        // SETEND LE is where the processor already is. No 3DS program is known to use big-endian
        // data, so SETEND BE stops here, where it can be seen, instead of reading wrong values.
        if (i == 0xF1010000) return Done;
        if (i == 0xF1010200) return Undefined;
        return NotMine;
    }
    switch (Field(i, 25, 3))
    {
    case 0:
        if ((i & 0x0F8000F0) == 0x01800090) return Exclusive(cpu, memory, i);
        if ((i & 0x0FF000F0) == 0x00400090)   // UMAAL
        {
            const uint32_t high = Field(i, 16, 4), low = Field(i, 12, 4), rs = Field(i, 8, 4), rm = Field(i, 0, 4);
            if (high == 15 || low == 15 || rs == 15 || rm == 15 || high == low) return Undefined;
            const uint64_t sum = media::Umaal(cpu.r[rm], cpu.r[rs], cpu.r[high], cpu.r[low]);
            cpu.r[low] = (uint32_t)sum;
            cpu.r[high] = (uint32_t)(sum >> 32);
            return Done;
        }
        return NotMine;
    case 1:
        if ((i & 0x0FFFFF00) == 0x0320F000)   // hints; an unknown one does nothing
        {
            const uint32_t hint = i & 0xFF;
            return hint >= 1 && hint <= 3 ? Arm11Result::Yield : Done;
        }
        return NotMine;
    case 3:
        return i & 0x10 ? Media(cpu, i) : NotMine;
    case 6:
        return (i & 0xE00) == 0xA00 ? VfpLoadStore(cpu, memory, i) : NotMine;
    case 7:
        if (i >> 24 & 1) return NotMine;      // SVC
        if ((i & 0xE00) == 0xA00)
        {
            if (i & 0x10) return VfpTransfer(cpu, i);
            return i & 0x100 ? VfpData<uint64_t>(cpu, i) : VfpData<uint32_t>(cpu, i);
        }
        if ((i & 0xF10) == 0xF10) return SystemRegister(cpu, i);
        return NotMine;
    default: return NotMine;
    }
}

Arm11Result Arm11_ExecuteThumb(Arm11State& cpu, uint16_t i)
{
    using namespace media;
    const uint32_t m = cpu.r[Field(i, 3, 3)];
    uint32_t& d = cpu.r[Field(i, 0, 3)];
    switch (i >> 6)
    {
    case 0xB200 >> 6: return d = Sxth(m), Done;
    case 0xB240 >> 6: return d = Sxtb(m), Done;
    case 0xB280 >> 6: return d = m & 0xFFFF, Done;
    case 0xB2C0 >> 6: return d = m & 0xFF, Done;
    case 0xBA00 >> 6: return d = Rev(m), Done;
    case 0xBA40 >> 6: return d = Rev16(m), Done;
    case 0xBAC0 >> 6: return d = Revsh(m), Done;
    case 0xB640 >> 6:
        if (i == 0xB650) return Done;        // SETEND LE
        if (i == 0xB658) return Undefined;   // SETEND BE, as above
        return (i & 0xFFE8) == 0xB660 ? Done : Undefined;   // CPS
    default: return NotMine;
    }
}
}   // namespace n3ds
