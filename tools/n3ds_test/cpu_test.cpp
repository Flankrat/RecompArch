// SPDX-License-Identifier: GPL-3.0-or-later
// The ARM11's own instructions (runtime/n3ds/cpu). Instructions are given as their encodings, with
// the assembly beside them; expected values are worked out from the ARM manual's definitions.
#include <cfenv>
#include <cmath>
#include <cstring>
#include <map>

#include "arm/arm_v6_media.h"
#include "arm/arm_vfp.h"
#include "n3ds/cpu/arm11_execute.h"
#include "n3ds_test.h"

using namespace n3ds;
namespace vfp = arm::vfp;

namespace
{
class TestMemory final : public Arm11Memory
{
public:
    std::map<uint32_t, uint8_t> bytes;
    uint8_t Read8(uint32_t a) override { return bytes[a]; }
    uint16_t Read16(uint32_t a) override { return (uint16_t)(bytes[a] | bytes[a + 1] << 8); }
    uint32_t Read32(uint32_t a) override { return Read16(a) | (uint32_t)Read16(a + 2) << 16; }
    void Write8(uint32_t a, uint8_t v) override { bytes[a] = v; }
    void Write16(uint32_t a, uint16_t v) override { bytes[a] = (uint8_t)v, bytes[a + 1] = (uint8_t)(v >> 8); }
    void Write32(uint32_t a, uint32_t v) override { Write16(a, (uint16_t)v), Write16(a + 2, (uint16_t)(v >> 16)); }
};

Arm11State s_cpu;
TestMemory s_memory;
Arm11Result Run(uint32_t instruction) { return Arm11_Execute(s_cpu, s_memory, instruction); }
void MustRun(uint32_t instruction, const char* text)
{
    N3dsCheck(Run(instruction) == Arm11Result::Done, std::string(text) + ": didn't run");
}

// r0 = instruction(r1, r2, r3), with a clean state
struct Example
{
    uint32_t instruction;
    const char* text;
    uint32_t r1, r2, r3, want;
    int q = 0, ge = -1;   // the flags after it (-1: not checked)
};
void Media()
{
    const Example examples[] = {
        { 0xE6510F92, "uadd8 r0,r1,r2", 0xFF010280, 0x01010380, 0, 0x00020500, 0, 0x9 },
        { 0xE6510F92, "uadd8 r0,r1,r2", 0x00000080, 0x0000007F, 0, 0x000000FF, 0, 0x0 },   // full, no carry
        { 0xE6510FF2, "usub8 r0,r1,r2", 0x05050505, 0x04050607, 0, 0x0100FFFE, 0, 0xC },
        { 0xE6110F92, "sadd8 r0,r1,r2", 0x7F80FF01, 0x01FF0101, 0, 0x807F0002, 0, 0xB },
        { 0xE6110F12, "sadd16 r0,r1,r2", 0x7FFF8000, 0x0001FFFF, 0, 0x80007FFF, 0, 0xC },
        { 0xE6110F32, "saddsubx r0,r1,r2", 0x00100020, 0x00030005, 0, 0x0015001D, 0, 0xF },
        { 0xE6510F52, "usubaddx r0,r1,r2", 0x00010001, 0x00030002, 0, 0xFFFF0004, 0, 0x0 },
        { 0xE6210F12, "qadd16 r0,r1,r2", 0x7FFF8000, 0x0001FFFF, 0, 0x7FFF8000 },   // (doesn't touch Q)
        { 0xE6610FF2, "uqsub8 r0,r1,r2", 0x05050505, 0x04050607, 0, 0x01000000 },
        { 0xE6310F92, "shadd8 r0,r1,r2", 0x7F80FF01, 0x01FF0101, 0, 0x40BF0001 },
        { 0xE6710F92, "uhadd8 r0,r1,r2", 0xFF010280, 0x01010380, 0, 0x80010280 },
        { 0xE6810012, "pkhbt r0,r1,r2", 0x11112222, 0x33334444, 0, 0x33332222 },
        { 0xE6810812, "pkhbt r0,r1,r2,lsl #16", 0x11112222, 0x33334444, 0, 0x44442222 },
        { 0xE6810052, "pkhtb r0,r1,r2,asr #32", 0x11112222, 0x83334444, 0, 0x1111FFFF },
        { 0xE6A70011, "ssat r0,#8,r1", 0x00000080, 0, 0, 0x0000007F, 1 },
        { 0xE6A70011, "ssat r0,#8,r1", 0xFFFFFF80, 0, 0, 0xFFFFFF80, 0 },
        { 0xE6A70451, "ssat r0,#8,r1,asr #8", 0xFFFF0000, 0, 0, 0xFFFFFF80, 1 },
        { 0xE6E80011, "usat r0,#8,r1", 0xFFFFFFFF, 0, 0, 0, 1 },
        { 0xE6E80211, "usat r0,#8,r1,lsl #4", 0x0000000F, 0, 0, 0xF0, 0 },
        { 0xE6E00011, "usat r0,#0,r1", 1, 0, 0, 0, 1 },
        { 0xE6A70F31, "ssat16 r0,#8,r1", 0x0100FF00, 0, 0, 0x007FFF80, 1 },
        { 0xE6E80F31, "usat16 r0,#8,r1", 0x0100FF00, 0, 0, 0x00FF0000, 1 },
        { 0xE6E80F31, "usat16 r0,#8,r1", 0xFF000001, 0, 0, 0x00000001, 1 },
        { 0xE6AF0071, "sxtb r0,r1", 0x000000FF, 0, 0, 0xFFFFFFFF },
        { 0xE6AF0471, "sxtb r0,r1,ror #8", 0x00007F00, 0, 0, 0x7F },
        { 0xE6A20071, "sxtab r0,r2,r1", 0xFF, 0x10, 0, 0x0F },
        { 0xE6BF0871, "sxth r0,r1,ror #16", 0x80010000, 0, 0, 0xFFFF8001 },
        { 0xE6EF0C71, "uxtb r0,r1,ror #24", 0xAB000000, 0, 0, 0xAB },
        { 0xE6F20071, "uxtah r0,r2,r1", 0xABCDFFFF, 1, 0, 0x10000 },
        { 0xE68F0071, "sxtb16 r0,r1", 0x00800001, 0, 0, 0xFF800001 },
        { 0xE6C20071, "uxtab16 r0,r2,r1", 0x12FF34FF, 0x00010001, 0, 0x01000100 },
        { 0xE6BF0F31, "rev r0,r1", 0x11223344, 0, 0, 0x44332211 },
        { 0xE6BF0FB1, "rev16 r0,r1", 0x11223344, 0, 0, 0x22114433 },
        { 0xE6FF0FB1, "revsh r0,r1", 0x11220080, 0, 0, 0xFFFF8000 },
        { 0xE7003211, "smlad r0,r1,r2,r3", 0x00020003, 0x00050007, 100, 131 },
        { 0xE7003231, "smladx r0,r1,r2,r3", 0x00020003, 0x00050007, 100, 129 },
        { 0xE700F211, "smuad r0,r1,r2", 0x80008000, 0x80008000, 0, 0x80000000, 1 },
        // the two products alone overflow, the sum of all three doesn't: Q stays clear
        { 0xE7003211, "smlad r0,r1,r2,r3", 0x80008000, 0x80008000, 0xFFFFFFFF, 0x7FFFFFFF, 0 },
        { 0xE700F251, "smusd r0,r1,r2", 0x00020003, 0x00050007, 0, 11 },
        { 0xE7003251, "smlsd r0,r1,r2,r3", 0x00020003, 0x00050007, 0x7FFFFFFF, 0x8000000A, 1 },
        { 0xE750F211, "smmul r0,r1,r2", 0x40000000, 0x7FFFFFFF, 0, 0x1FFFFFFF },
        { 0xE750F231, "smmulr r0,r1,r2", 0x40000000, 0x7FFFFFFF, 0, 0x20000000 },
        { 0xE7503211, "smmla r0,r1,r2,r3", 0xFFFFFFFF, 1, 5, 4 },
        { 0xE75032D1, "smmls r0,r1,r2,r3", 1, 1, 5, 4 },
        { 0xE780F211, "usad8 r0,r1,r2", 0x01FF0510, 0xFF010610, 0, 254 + 254 + 1 },
        { 0xE7803211, "usada8 r0,r1,r2,r3", 0x01FF0510, 0xFF010610, 1000, 1509 },
        { 0xE6A70051, "ssat r0,#8,r1,asr #32", 0x80000000, 0, 0, 0xFFFFFFFF, 0 },
        { 0xE7503231, "smmlar r0,r1,r2,r3", 0x40000000, 2, 5, 6 },                   // exactly a half: up
        { 0xE75032F1, "smmlsr r0,r1,r2,r3", 1, 1, 0, 0 },
        { 0xE7003211, "smlad r0,r1,r2,r3", 0x80008000, 0x7FFF7FFF, 0x80000000, 0x00010000, 1 },   // too far below
        { 0xE6820071, "sxtab16 r0,r2,r1", 0x00010001, 0x0000FFFF, 0, 0x00010000 },   // no carry into the upper half
    };
    for (const Example& e : examples)
    {
        s_cpu = Arm11State();
        s_cpu.r[1] = e.r1, s_cpu.r[2] = e.r2, s_cpu.r[3] = e.r3;
        MustRun(e.instruction, e.text);
        N3dsEqual(s_cpu.r[0], e.want, e.text);
        N3dsEqual(s_cpu.q, (uint64_t)e.q, std::string(e.text) + " Q");
        if (e.ge >= 0) N3dsEqual(s_cpu.ge, (uint64_t)e.ge, std::string(e.text) + " GE");
    }

    // SEL reads what the subtraction left: the larger of each byte pair (usub8 + sel)
    s_cpu = Arm11State();
    s_cpu.r[1] = 0x10FF2030, s_cpu.r[2] = 0x20013030;
    MustRun(0xE6510FF2, "usub8 r0,r1,r2");
    MustRun(0xE6810FB2, "sel r0,r1,r2");
    N3dsEqual(s_cpu.r[0], 0x20FF3030, "usub8 + sel: the larger bytes");

    // 64-bit results
    s_cpu = Arm11State();
    s_cpu.r[1] = 0xFFFFFFFF, s_cpu.r[2] = 0xFFFFFFFF, s_cpu.r[4] = 0xFFFFFFFF, s_cpu.r[5] = 0xFFFFFFFF;
    MustRun(0xE0454291, "umaal r4,r5,r1,r2");
    N3dsEqual((uint64_t)s_cpu.r[5] << 32 | s_cpu.r[4], ~0ull, "umaal: the largest possible");
    s_cpu.r[1] = 0x10000, s_cpu.r[2] = 0x10000, s_cpu.r[4] = 5, s_cpu.r[5] = 7;
    MustRun(0xE0454291, "umaal r4,r5,r1,r2");
    N3dsCheck(s_cpu.r[4] == 12 && s_cpu.r[5] == 1, "umaal: which register gets which half");
    s_cpu.r[1] = 0x00020003, s_cpu.r[2] = 0x00050007, s_cpu.r[4] = 0xFFFFFFFF, s_cpu.r[5] = 0;
    MustRun(0xE7454211, "smlald r4,r5,r1,r2");
    N3dsEqual((uint64_t)s_cpu.r[5] << 32 | s_cpu.r[4], 0x10000001Eull, "smlald");
    MustRun(0xE7454251, "smlsld r4,r5,r1,r2");
    N3dsEqual((uint64_t)s_cpu.r[5] << 32 | s_cpu.r[4], 0x10000001Eull + 11, "smlsld");

    // Thumb's additions
    s_cpu = Arm11State();
    s_cpu.r[1] = 0x112280F0;
    const struct { uint16_t code; uint32_t want; const char* text; } thumb[] = {
        { 0xB208, 0xFFFF80F0, "sxth" }, { 0xB248, 0xFFFFFFF0, "sxtb" }, { 0xB288, 0x80F0, "uxth" }, { 0xB2C8, 0xF0, "uxtb" },
        { 0xBA08, 0xF0802211, "rev" },  { 0xBA48, 0x2211F080, "rev16" }, { 0xBAC8, 0xFFFFF080, "revsh" },
    };
    for (const auto& t : thumb)
    {
        N3dsCheck(Arm11_ExecuteThumb(s_cpu, t.code) == Arm11Result::Done, std::string("thumb ") + t.text + " runs");
        N3dsEqual(s_cpu.r[0], t.want, std::string("thumb ") + t.text);
    }
}

void Exclusives()
{
    s_cpu = Arm11State();
    s_memory.bytes.clear();
    s_memory.Write32(0x100, 0x12345678);
    s_memory.Write32(0x104, 0x9ABCDEF0);
    s_cpu.r[1] = 0x100, s_cpu.r[2] = 7;
    MustRun(0xE1910F9F, "ldrex r0,[r1]");
    N3dsEqual(s_cpu.r[0], 0x12345678, "ldrex loads");
    MustRun(0xE1813F92, "strex r3,r2,[r1]");
    N3dsEqual(s_cpu.r[3], 0, "strex after ldrex succeeds");
    N3dsEqual(s_memory.Read32(0x100), 7, "strex stores");
    s_cpu.r[2] = 9;
    MustRun(0xE1813F92, "strex r3,r2,[r1]");
    N3dsEqual(s_cpu.r[3], 1, "a second strex fails");
    N3dsEqual(s_memory.Read32(0x100), 7, "and stores nothing");
    MustRun(0xE1910F9F, "ldrex r0,[r1]");
    s_cpu.CancelExclusive();   // another thread got its turn in between
    MustRun(0xE1813F92, "strex r3,r2,[r1]");
    N3dsEqual(s_cpu.r[3], 1, "strex after a thread switch fails");
    MustRun(0xE1910F9F, "ldrex r0,[r1]");
    MustRun(0xF57FF01F, "clrex");
    MustRun(0xE1813F92, "strex r3,r2,[r1]");
    N3dsEqual(s_cpu.r[3], 1, "strex after clrex fails");
    MustRun(0xE1910F9F, "ldrex r0,[r1]");
    s_cpu.r[1] = 0x104;
    MustRun(0xE1813F92, "strex r3,r2,[r1]");
    N3dsEqual(s_cpu.r[3], 1, "strex to another address fails");
    s_cpu.r[1] = 0x100;
    MustRun(0xE1B14F9F, "ldrexd r4,r5,[r1]");
    N3dsEqual((uint64_t)s_cpu.r[5] << 32 | s_cpu.r[4], 0x9ABCDEF000000007ull, "ldrexd");
    s_cpu.r[4] = 1, s_cpu.r[5] = 2;
    MustRun(0xE1A13F94, "strexd r3,r4,r5,[r1]");
    N3dsEqual(s_memory.Read32(0x104), 2, "strexd stores the second word");
    MustRun(0xE1D10F9F, "ldrexb r0,[r1]");
    MustRun(0xE1C13F92, "strexb r3,r2,[r1]");
    N3dsEqual(s_memory.Read32(0x100), 9, "strexb");
    s_cpu.r[1] = 0x102;
    N3dsCheck(Run(0xE1910F9F) == Arm11Result::Undefined, "an unaligned ldrex is refused");

    // halfwords, and a store of another size than the load
    s_memory.Write32(0x100, 0x12345678);
    s_cpu.r[2] = 0xABCD9999;
    MustRun(0xE1F10F9F, "ldrexh r0,[r1]");
    N3dsEqual(s_cpu.r[0], 0x1234, "ldrexh");
    MustRun(0xE1E13F92, "strexh r3,r2,[r1]");
    N3dsEqual(s_cpu.r[3], 0, "strexh succeeds");
    N3dsEqual(s_memory.Read32(0x100), 0x99995678, "strexh stores two bytes");
    N3dsEqual(s_memory.Read32(0x104), 2, "strexh leaves the next word alone");
    s_cpu.r[1] = 0x101;
    N3dsCheck(Run(0xE1F10F9F) == Arm11Result::Undefined, "an unaligned ldrexh is refused");
    s_cpu.r[1] = 0x100;
    MustRun(0xE1910F9F, "ldrex r0,[r1]");
    MustRun(0xE1C13F92, "strexb r3,r2,[r1]");
    N3dsEqual(s_cpu.r[3], 1, "strexb after ldrex fails");
    N3dsEqual(s_memory.Read32(0x100), 0x99995678, "and stores nothing");

    s_cpu.r[0] = 0x1234;
    MustRun(0xEE0D0F50, "mcr p15,0,r0,c13,c0,2");
    N3dsEqual(s_cpu.threadLocalUser, 0x1234, "the program's own word");
    s_cpu.r[0] = 0;
    MustRun(0xEE1D0F50, "mrc p15,0,r0,c13,c0,2");
    N3dsEqual(s_cpu.r[0], 0x1234, "the program's own word, read");
    N3dsCheck(Run(0xEE0D0F70) == Arm11Result::Undefined, "the address of the thread's storage can't be written");

    s_cpu.threadLocal = 0x1FF82000;
    MustRun(0xEE1D0F70, "mrc p15,0,r0,c13,c0,3");
    N3dsEqual(s_cpu.r[0], 0x1FF82000, "the thread's local storage");
    MustRun(0xEE070FBA, "mcr p15,0,r0,c7,c10,5");
    N3dsCheck(Run(0xE320F001) == Arm11Result::Yield, "yield");
    N3dsCheck(Run(0xE0810002) == Arm11Result::NotMine, "add belongs to the shared part");
    N3dsCheck(Run(0xE5910000) == Arm11Result::NotMine, "ldr belongs to the shared part");
    N3dsCheck(Run(0xEF000032) == Arm11Result::NotMine, "svc belongs to the shared part");
    N3dsCheck(Run(0xE7F000F0) == Arm11Result::Undefined, "udf is undefined");
    N3dsCheck(Run(0xF1010200) == Arm11Result::Undefined, "setend be is refused");
}

uint32_t F(float v) { uint32_t b; std::memcpy(&b, &v, 4); return b; }
uint64_t F(double v) { uint64_t b; std::memcpy(&b, &v, 8); return b; }

void VfpInstructions()
{
    s_cpu = Arm11State();
    s_memory.bytes.clear();
    N3dsEqual(s_cpu.fpscr, 0x03C00010, "a thread's first FPSCR");
    s_cpu.s[1] = F(1.5f), s_cpu.s[2] = F(2.25f), s_cpu.s[0] = F(10.0f);
    MustRun(0xEE000A81, "fmacs s0,s1,s2");
    N3dsEqual(s_cpu.s[0], F(13.375f), "fmacs");
    MustRun(0xEE000AC1, "fnmacs s0,s1,s2");
    N3dsEqual(s_cpu.s[0], F(10.0f), "fnmacs");
    MustRun(0xEE100A81, "fmscs s0,s1,s2");
    N3dsEqual(s_cpu.s[0], F(-6.625f), "fmscs");
    MustRun(0xEE100AC1, "fnmscs s0,s1,s2");
    N3dsEqual(s_cpu.s[0], F(3.25f), "fnmscs");
    MustRun(0xEE200AC1, "fnmuls s0,s1,s2");
    N3dsEqual(s_cpu.s[0], F(-3.375f), "fnmuls");
    MustRun(0xEE700A81, "fadds s1,s1,s2");
    N3dsEqual(s_cpu.s[1], F(3.75f), "fadds with an odd destination");

    // 1/3 rounds towards zero as the thread starts, to nearest when asked
    s_cpu.s[1] = F(1.0f), s_cpu.s[2] = F(3.0f);
    MustRun(0xEE800A81, "fdivs s0,s1,s2");
    N3dsEqual(s_cpu.s[0], 0x3EAAAAAA, "1/3 towards zero");
    s_cpu.r[0] = 0;
    MustRun(0xEEE10A10, "fmxr fpscr,r0");
    MustRun(0xEE800A81, "fdivs s0,s1,s2");
    N3dsEqual(s_cpu.s[0], 0x3EAAAAAB, "1/3 to nearest");
    N3dsEqual(s_cpu.fpscr, vfp::kInexact, "and is inexact");

    // doubles, conversions, comparisons
    s_cpu.SetD(1, F(2.0));
    MustRun(0xEEB10BC1, "fsqrtd d0,d1");
    N3dsEqual(s_cpu.D(0), 0x3FF6A09E667F3BCDull, "fsqrtd");
    MustRun(0xEEB70BC0, "fcvtsd s0,d0");
    N3dsEqual(s_cpu.s[0], 0x3FB504F3, "fcvtsd");
    MustRun(0xEEB71AC0, "fcvtds d1,s0");
    N3dsEqual(s_cpu.D(1), 0x3FF6A09E60000000ull, "fcvtds");
    s_cpu.s[3] = (uint32_t)-7;
    MustRun(0xEEB80AE1, "fsitos s0,s3");
    N3dsEqual(s_cpu.s[0], F(-7.0f), "fsitos");
    MustRun(0xEEB82B61, "fuitod d2,s3");
    N3dsEqual(s_cpu.D(2), F(4294967289.0), "fuitod");
    s_cpu.s[0] = F(-2.75f);
    MustRun(0xEEFD0AC0, "ftosizs s1,s0");
    N3dsEqual(s_cpu.s[1], (uint32_t)-2, "ftosizs");
    MustRun(0xEEFD0A40, "ftosis s1,s0");
    N3dsEqual(s_cpu.s[1], (uint32_t)-3, "ftosis, to nearest");
    MustRun(0xEEFC0AC0, "ftouizs s1,s0");
    N3dsEqual(s_cpu.s[1], 0, "ftouizs of a negative number");
    N3dsCheck(s_cpu.fpscr & vfp::kInvalid, "is an invalid operation");
    s_cpu.s[1] = F(4.0f);
    MustRun(0xEEB40A60, "fcmps s0,s1");
    MustRun(0xEEF1FA10, "fmstat");
    N3dsEqual((uint64_t)(s_cpu.n << 3 | s_cpu.z << 2 | s_cpu.c << 1 | s_cpu.v), 8, "-2.75 < 4");
    MustRun(0xEEF50A40, "fcmpzs s1");
    MustRun(0xEEF1FA10, "fmstat");
    N3dsEqual((uint64_t)(s_cpu.n << 3 | s_cpu.z << 2 | s_cpu.c << 1 | s_cpu.v), 2, "4 > 0");
    s_cpu.s[1] = 0x7FC00000;
    MustRun(0xEEB40A60, "fcmps s0,s1");
    N3dsEqual(s_cpu.fpscr >> 28, 3, "unordered");

    // moves between the register files
    s_cpu.r[0] = 0x11111111, s_cpu.r[1] = 0x22222222;
    MustRun(0xEC410B18, "fmdrr d8,r0,r1");
    N3dsEqual(s_cpu.D(8), 0x2222222211111111ull, "fmdrr");
    MustRun(0xEE182A90, "fmrs r2,s17");
    N3dsEqual(s_cpu.r[2], 0x22222222, "fmrs");
    MustRun(0xEE080B10, "fmdlr d8,r0");
    MustRun(0xEE282B10, "fmdhr d8,r2");
    N3dsEqual(s_cpu.D(8), 0x2222222211111111ull, "fmdlr, fmdhr");

    // a function's prologue and epilogue
    s_cpu.r[13] = 0x1000;
    MustRun(0xED2D8B02, "fstmdbd sp!,{d8}");
    N3dsEqual(s_cpu.r[13], 0xFF8, "vpush moves sp");
    N3dsEqual(s_memory.Read32(0xFFC), 0x22222222, "vpush stores the high word above");
    s_cpu.SetD(8, 0);
    MustRun(0xECBD8B02, "fldmiad sp!,{d8}");
    N3dsEqual(s_cpu.D(8), 0x2222222211111111ull, "vpop");
    N3dsEqual(s_cpu.r[13], 0x1000, "vpop moves sp back");
    s_cpu.r[1] = 0x1000;
    MustRun(0xED510A01, "flds s1,[r1,#-4]");
    N3dsEqual(s_cpu.s[1], 0x22222222, "flds with a negative offset");

    // Short vectors: s8-s11 = s16-s19 + s0 (a second operand in the first bank is one value)
    s_cpu.fpscr = 3u << 16;
    for (int i = 0; i < 4; i++) s_cpu.s[16 + i] = F((float)i);
    s_cpu.s[0] = F(10.0f);
    MustRun(0xEE384A00, "fadds s8,s16,s0 (length 4)");
    for (int i = 0; i < 4; i++) N3dsEqual(s_cpu.s[8 + i], F(10.0f + (float)i), "short vector element");
    s_cpu.s[1] = F(1.0f), s_cpu.s[2] = F(2.0f);
    MustRun(0xEE300A81, "fadds s0,s1,s2 (length 4)");
    N3dsEqual(s_cpu.s[0], F(3.0f), "a destination in the first bank is one operation");
    N3dsEqual(s_cpu.s[1], F(1.0f), "and touches nothing else");
    // stride 2 wraps round inside the bank: s14, s8, s10 (length 3)
    s_cpu.fpscr = 2u << 16 | 3u << 20;
    s_cpu.s[8] = s_cpu.s[10] = s_cpu.s[14] = 0;
    s_cpu.s[1] = F(5.0f);
    MustRun(0xEEB07A60, "fcpys s14,s1 (length 3, stride 2)");
    N3dsCheck(s_cpu.s[14] == F(5.0f) && s_cpu.s[8] == F(5.0f) && s_cpu.s[10] == F(5.0f), "a vector wraps inside its bank");
    // the first operand wraps too: s30, s31, s24, s25
    s_cpu.fpscr = 3u << 16;
    for (int i = 0; i < 8; i++) s_cpu.s[16 + i] = F(100.0f), s_cpu.s[24 + i] = F((float)i);
    MustRun(0xEE3F4A08, "fadds s8,s30,s16 (length 4)");
    N3dsCheck(s_cpu.s[8] == F(106.0f) && s_cpu.s[9] == F(107.0f) && s_cpu.s[10] == F(100.0f) && s_cpu.s[11] == F(101.0f), "a first operand wraps");
    // doubles have banks of four: d7, d4 = d11, d8 + d15, d12
    s_cpu.fpscr = 1u << 16;
    for (int i = 0; i < 16; i++) s_cpu.SetD(i, F((double)i));
    MustRun(0xEE3B7B0F, "faddd d7,d11,d15 (length 2)");
    N3dsCheck(s_cpu.D(7) == F(26.0) && s_cpu.D(4) == F(20.0) && s_cpu.D(5) == F(5.0) && s_cpu.D(8) == F(8.0), "vectors of doubles");
    N3dsCheck(Run(0xEE3B7B0F) == Arm11Result::Done && (s_cpu.fpscr = 4u << 16, Run(0xEE3B7B0F)) == Arm11Result::Undefined, "five doubles don't fit a bank");

    // ---- one thing each ----
    s_cpu = Arm11State();
    s_cpu.s[1] = F(-2.5f), s_cpu.SetD(1, F(-2.5));
    MustRun(0xEEB00AE0, "fabss s0,s1");
    N3dsEqual(s_cpu.s[0], F(2.5f), "fabss");
    MustRun(0xEEB00BC1, "fabsd d0,d1");
    N3dsEqual(s_cpu.D(0), F(2.5), "fabsd");
    s_cpu.s[0] = 0x7FC00000, s_cpu.s[1] = 0;
    MustRun(0xEEB40A60, "fcmps s0,s1");
    N3dsCheck(!(s_cpu.fpscr & vfp::kInvalid), "fcmps takes a quiet NaN quietly");
    MustRun(0xEEB40AE0, "fcmpes s0,s1");
    N3dsCheck(s_cpu.fpscr & vfp::kInvalid, "fcmpes doesn't");
    for (int i = 0; i < 32; i++) s_cpu.s[i] = 0x55555555;
    s_cpu.SetD(1, F(-9.75));
    MustRun(0xEEFD2BC1, "ftosizd s5,d1");
    N3dsCheck(s_cpu.s[5] == (uint32_t)-9 && s_cpu.s[4] == 0x55555555 && s_cpu.s[10] == 0x55555555, "ftosizd writes one single register");
    s_cpu.SetD(8, 0x2222222211111111ull);
    MustRun(0xEC510B18, "fmrrd r0,r1,d8");
    N3dsCheck(s_cpu.r[0] == 0x11111111 && s_cpu.r[1] == 0x22222222, "fmrrd: the low word first");
    s_cpu.r[0] = 3, s_cpu.r[1] = 4;
    MustRun(0xEC410A31, "fmsrr s3,s4,r0,r1");
    s_cpu.r[0] = s_cpu.r[1] = 0;
    MustRun(0xEC510A31, "fmrrs r0,r1,s3,s4");
    N3dsCheck(s_cpu.s[3] == 3 && s_cpu.s[4] == 4 && s_cpu.r[0] == 3 && s_cpu.r[1] == 4, "fmsrr, fmrrs");
    s_cpu.r[0] = 0xFFFFFFFF;
    MustRun(0xEEE10A10, "fmxr fpscr,r0");
    MustRun(0xEEF12A10, "fmrx r2,fpscr");
    N3dsEqual(s_cpu.r[2], 0xF3F79F9F, "fpscr keeps the bits that exist");
    s_cpu.fpscr = 0;

    // FLDMX and FSTMX: an odd number of words, of which the last is no data
    s_memory.bytes.clear();
    for (uint32_t i = 0; i < 6; i++) s_memory.Write32(0x200 + 4 * i, i + 1);
    for (int i = 0; i < 32; i++) s_cpu.s[i] = 0x55555555;
    s_cpu.r[1] = 0x200;
    MustRun(0xECB18B03, "fldmiax r1!,{d8}");
    N3dsCheck(s_cpu.s[16] == 1 && s_cpu.s[17] == 2 && s_cpu.s[18] == 0x55555555 && s_cpu.r[1] == 0x20C, "fldmiax");
    MustRun(0xECA18B03, "fstmiax r1!,{d8}");
    N3dsCheck(s_memory.Read32(0x20C) == 1 && s_memory.Read32(0x210) == 2 && s_memory.Read32(0x214) == 6 && s_cpu.r[1] == 0x218, "fstmiax");
    s_cpu.r[1] = 0x210;
    MustRun(0xED318B03, "fldmdbx r1!,{d8}");
    N3dsCheck(s_cpu.s[16] == 2 && s_cpu.s[17] == 3 && s_cpu.r[1] == 0x204, "fldmdbx");
    s_cpu.r[15] = 0x200;
    MustRun(0xEDDF0A02, "flds s1,[pc,#8]");
    N3dsEqual(s_cpu.s[1], 3, "flds from beside the code");
    for (const uint32_t high : { 0xEE754B06u, 0xEE354B26u, 0xEE354B86u, 0xEDDF0B02u, 0xEC510B38u, 0xEEF12BC1u })
        N3dsCheck(Run(high) == Arm11Result::Undefined, "there is no d16: " + Hex(high));
}

// ---- floating point against the PC's own ----
// Both follow IEEE 754, so for ordinary modes (no flush, NaNs aside) every bit must agree.
template <class Float, class Bits> void AgainstHost(const char* name)
{
    using namespace vfp;
    constexpr int kModes[4] = { FE_TONEAREST, FE_UPWARD, FE_DOWNWARD, FE_TOWARDZERO };
    constexpr int kFractionBits = sizeof(Bits) == 4 ? 23 : 52;
    constexpr Bits kTop = (Bits)(sizeof(Bits) == 4 ? 0xFF : 0x7FF) << kFractionBits;      // infinity
    constexpr Bits kOne = (Bits)(sizeof(Bits) == 4 ? 0x7F : 0x3FF) << kFractionBits;      // 1.0
    constexpr Bits kSign = (Bits)1 << (sizeof(Bits) * 8 - 1);
    N3dsRandom random;
    const auto any = [&]() -> Bits {
        const Bits r = (Bits)random.Next64();
        const uint32_t pick = random.Next();
        switch (pick % 8)
        {
        case 0: return r;                                                            // anything at all
        case 1: return r & ~kTop;                                                    // denormals, zero
        case 2: return (r & kSign) | (pick & 256 ? kTop : 0);                        // infinities, zeros
        case 3: return (r & ~kTop) | (kTop - ((Bits)(1 + pick / 256 % 3) << kFractionBits));   // huge
        default: return (r & ~kTop) | (kOne + ((Bits)(pick / 256 % 60) << kFractionBits) - ((Bits)30 << kFractionBits));
        }
    };
    int bad = 0;
    for (int i = 0; i < 400000 && bad < 5; i++)
    {
        const Bits a = any(), b = any();
        volatile Float x, y, r;
        Float t;
        std::memcpy(&t, &a, sizeof t);
        x = t;
        std::memcpy(&t, &b, sizeof t);
        y = t;
        const int mode = i & 3, op = i / 4 % 5;
        uint32_t fpscr = (uint32_t)mode << 22;
        std::feclearexcept(FE_ALL_EXCEPT);
        std::fesetround(kModes[mode]);
        Bits got;
        switch (op)
        {
        case 0: r = x + y; got = Add(a, b, fpscr); break;
        case 1: r = x - y; got = Sub(a, b, fpscr); break;
        case 2: r = x * y; got = Mul(a, b, fpscr); break;
        case 3: r = x / y; got = Div(a, b, fpscr); break;
        default: r = std::sqrt((Float)x); got = Sqrt(a, fpscr); break;
        }
        const int raised = std::fetestexcept(FE_ALL_EXCEPT);
        std::fesetround(FE_TONEAREST);
        t = r;
        Bits want;
        std::memcpy(&want, &t, sizeof want);
        bool ok = Abs(want) > kTop ? Abs(got) > kTop : got == want;   // (any NaN for a NaN)
        // the flags too, except underflow (PCs may decide "tiny" after rounding, ARM before)
        ok &= !!(raised & FE_INVALID) == !!(fpscr & kInvalid) && !!(raised & FE_DIVBYZERO) == !!(fpscr & kDivideByZero) &&
              !!(raised & FE_OVERFLOW) == !!(fpscr & kOverflow) && !!(raised & FE_INEXACT) == !!(fpscr & kInexact);
        if (!ok) bad++;
        N3dsCheck(ok, ok ? std::string() : std::string(name) + " op " + std::to_string(op) + " mode " + std::to_string(mode) + ": " +
                                               Hex(a) + ", " + Hex(b) + " = " + Hex(got) + ", PC " + Hex(want) + ", flags " +
                                               Hex(fpscr & 0x9F) + ", PC " + Hex((uint32_t)raised));
    }
}

void FloatRules()
{
    using namespace vfp;
    uint32_t f = kFlushToZero;
    N3dsEqual(Mul(0x00800000u, F(0.5f), f), 0, "a tiny result is flushed");
    N3dsEqual(f & 0x9F, kUnderflow, "with underflow and nothing else");
    N3dsEqual(Mul(0x80800000u, F(0.5f), f), 0x80000000, "and keeps its sign");
    f = kFlushToZero;
    N3dsEqual(Compare<uint32_t>(0x80000001u, 0x00000001u, false, f), 0x60000000, "flushed operands compare equal");
    N3dsEqual(f & 0x9F, kInputDenormal, "and leave their mark");
    f = 0;
    N3dsEqual(Compare<uint32_t>(0x80000001u, 0x00000001u, false, f), 0x80000000, "unflushed ones don't");
    f = kFlushToZero;
    N3dsEqual(Add(0x80000001u, 0x80000000u, f), 0x80000000, "a denormal operand counts as a zero of its sign");
    N3dsEqual(f & 0x9F, kInputDenormal, "and leaves its mark");
    f = 0;
    N3dsEqual(Add(0x7F800001u, 0x7FC00002u, f), 0x7FC00001, "a signalling NaN comes out quiet");
    N3dsEqual(f, kInvalid, "and is an invalid operation");
    f = 0;
    N3dsEqual(Add(0x7FC00002u, 0x7F800001u, f), 0x7FC00001, "even when a quiet one comes first");
    f = 0;
    N3dsEqual(Add(0x7FC00005u, 0xFFC00002u, f), 0x7FC00005, "of two quiet NaNs the first wins");
    N3dsEqual(f, 0, "quietly");
    f = 0;
    N3dsEqual(Sub(F(1.0f), 0x7FC00005u, f), 0x7FC00005, "a subtracted NaN keeps its sign");
    f = kDefaultNan;
    N3dsEqual(Mul(0xFFC12345u, F(1.0f), f), 0x7FC00000, "default NaN");
    f = 2u << 22;
    N3dsEqual(Sub(F(1.0f), F(1.0f), f), 0x80000000, "x - x is -0 when rounding down");
    f = 0;
    N3dsEqual(ToInt(F(2147483648.0f), true, Round::Zero, f), 0x7FFFFFFF, "too big for an integer");
    N3dsEqual(f, kInvalid, "is invalid, not inexact");
    f = 0;
    N3dsEqual(ToInt(F(-2147483648.0f), true, Round::Zero, f), 0x80000000, "the lowest integer fits");
    N3dsEqual(f, 0, "exactly");
    N3dsEqual(ToInt(F(-2147483904.0f), true, Round::Zero, f), 0x80000000, "the next number below doesn't");
    N3dsEqual(f, kInvalid, "and is invalid");
    f = 0;
    N3dsEqual(ToInt(F(-0.5f), false, Round::Nearest, f), 0, "-0.5 rounds to 0, which fits");
    N3dsEqual(f, kInexact, "inexactly");
    f = 0;
    N3dsEqual(ToInt(0x7FC00000u, true, Round::Zero, f), 0, "NaN to integer");
    f = 3u << 22;
    N3dsEqual(FromInt<uint32_t>(0x7FFFFFFF, true, f), 0x4EFFFFFF, "an integer with too many bits, towards zero");
    f = 0;
    N3dsEqual(DoubleToSingle(0x7FF0000020000000ull, f), 0x7FC00001, "a signalling double NaN to single");
}
}   // namespace

void CpuSuite()
{
    Media();
    Exclusives();
    VfpInstructions();
    FloatRules();
    AgainstHost<float, uint32_t>("single");
    AgainstHost<double, uint64_t>("double");
}
