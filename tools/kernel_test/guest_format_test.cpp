// SPDX-License-Identifier: GPL-2.0-or-later
// GuestFormat (runtime/kernel/hle_os.cpp, ported from Dolphin's GetStringVA): guest printf
// formats with arguments in GPRs, FPRs and the stack, against what Dolphin's GetStringVA gives
// for them (the host printf for ordinary conversions, which fmt::sprintf matches, and the
// worked-out results of its special cases).
#include "kernel_test.h"
#include "cpu/ppc_context.h"
#include "kernel/memory.h"

#include <cstdarg>
#include <cstring>
#include <string>

std::string GuestFormat(const PPCContext& ctx, uint32_t fmtAddr, uint32_t firstGpr);

namespace
{
constexpr uint32_t FMT = 0x80001000, STR = 0x80003000, SP = 0x80010000;

// A call of a guest printf-like function: the format and arguments as the EABI passes them
struct Call
{
    PPCContext ctx{};
    uint32_t gpr = 4;           // next argument GPR
    uint32_t fpr = 1;           // next argument FPR
    uint32_t stack = SP + 8;    // next stack parameter word
    uint32_t strAt = STR;       // where the next string argument goes
    explicit Call(const char* fmt, uint32_t firstGpr = 4)
    {
        gpr = firstGpr;
        ctx.r[1] = SP;
        memset(GuestPtr(SP), 0xEE, 0x100);   // (stale stack words)
        WriteStr(FMT, fmt);
        ctx.r[firstGpr - 1] = FMT;
    }
    static void WriteStr(uint32_t at, const char* s) { memcpy(GuestPtr(at), s, strlen(s) + 1); }
    Call& Word(uint32_t v)
    {
        if (gpr <= 10) ctx.r[gpr++] = v;
        else { stack = (stack + 3) & ~3u; Write32(stack, v); stack += 4; }
        return *this;
    }
    Call& DWord(uint64_t v)
    {
        if (gpr % 2 == 0) gpr++;
        if (gpr < 10) { ctx.r[gpr] = (uint32_t)(v >> 32); ctx.r[gpr + 1] = (uint32_t)v; gpr += 2; }
        else { stack = (stack + 7) & ~7u; Write64(stack, v); stack += 8; }
        return *this;
    }
    Call& Real(double d)
    {
        if (fpr <= 8) ctx.f[fpr++].f64 = d;
        else { stack = (stack + 7) & ~7u; uint64_t b; memcpy(&b, &d, 8); Write64(stack, b); stack += 8; }
        return *this;
    }
    Call& Str(const char* s)
    {
        WriteStr(strAt, s);
        Word(strAt);
        strAt += 0x100;
        return *this;
    }
    std::string Run() const { return GuestFormat(ctx, FMT, 4); }
};

// the host printf's text, the reference for ordinary conversions
std::string Host(const char* fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    return buf;
}
}  // namespace

void GuestFormatSuite()
{
    // plain text, %% and an empty format
    CHECK_EQ(Call("hello, world\n").Run(), "hello, world\n");
    CHECK_EQ(Call("100%% done").Run(), "100% done");
    CHECK_EQ(Call("").Run(), "");

    // %d / %i with flags, widths, precisions, and the h / hh / ll lengths
    CHECK_EQ(Call("%d").Word((uint32_t)-42).Run(), "-42");
    CHECK_EQ(Call("%i|%5d|%-5d|%05d|%+d|% d").Word(7).Word(42).Word(42).Word(42).Word(42).Word(42).Run(),
             Host("%i|%5d|%-5d|%05d|%+d|% d", 7, 42, 42, 42, 42, 42));
    CHECK_EQ(Call("%.3d|%8.4d|%-8.3d|").Word(5).Word(-17).Word(9).Run(), Host("%.3d|%8.4d|%-8.3d|", 5, -17, 9));
    CHECK_EQ(Call("%hd %hhd %hu %hhx").Word(0x12345678).Word(0x1FF).Word(0xFFFF8000).Word(0x1AB).Run(),
             Host("%hd %hhd %hu %hhx", (short)0x5678, (signed char)0xFF, 0x8000u, 0xABu));
    CHECK_EQ(Call("%ld %lu").Word((uint32_t)-1).Word((uint32_t)-1).Run(), "-1 4294967295");   // (long is 32 bits)
    CHECK_EQ(Call("%lld").DWord((uint64_t)-1234567890123ll).Run(), "-1234567890123");
    // a 64-bit argument skips r4 to start at an odd register (r5:r6)
    {
        Call c("%d %lld %d");
        c.Word(1).DWord(0x0000000100000002ull).Word(3);
        CHECK_EQ(c.ctx.r[5], 1u);
        CHECK_EQ(c.Run(), "1 4294967298 3");
    }

    // %u %x %X %o and the alternative form
    CHECK_EQ(Call("%u %x %X %o").Word(3000000000u).Word(0xbeef).Word(0xbeef).Word(8).Run(), "3000000000 beef BEEF 10");
    CHECK_EQ(Call("%#x %#o %#X %08x %-8x| %.6x").Word(255).Word(8).Word(255).Word(0xabc).Word(0xabc).Word(0x12).Run(),
             Host("%#x %#o %#X %08x %-8x| %.6x", 255, 8, 255, 0xabc, 0xabc, 0x12));
    CHECK_EQ(Call("%llx %llX").DWord(0x123456789abcdefull).DWord(0xfedcba9876543210ull).Run(), "123456789abcdef FEDCBA9876543210");

    // %c with a width; %lc, a 16-bit character, as UTF-8
    CHECK_EQ(Call("[%c][%3c][%-3c]").Word('A').Word('b').Word('c').Run(), "[A][  b][c  ]");
    CHECK_EQ(Call("%lc%lc").Word(0x3042).Word('x').Run(), "\xE3\x81\x82x");

    // %s: width, left justify, precision (a maximum length), null and unmapped pointers
    CHECK_EQ(Call("[%s][%8s][%-8s][%.3s]").Str("abc").Str("abc").Str("abc").Str("abcdef").Run(), "[abc][     abc][abc     ][abc]");
    CHECK_EQ(Call("[%s]").Word(0).Run(), "[(null)]");
    CHECK_EQ(Call("[%s]").Word(0x12345678).Run(), "[(bad pointer 12345678)]");
    CHECK_EQ(Call("[%*s|%-*s]").Word(6).Str("ab").Word((uint32_t)-5).Str("cd").Run(), "[    ab|cd   ]");
    // %ls: UTF-16 big-endian text, as UTF-8
    {
        Call c("%ls!");
        const uint8_t w[] = { 0x00, 'h', 0x00, 'i', 0x30, 0x42, 0x00, 0x00 };
        memcpy(GuestPtr(0x80005000), w, sizeof w);
        c.Word(0x80005000);
        CHECK_EQ(c.Run(), "hi\xE3\x81\x82!");
    }
    // Dolphin: a zero precision reads no string, and takes no argument
    CHECK_EQ(Call("[%.0s][%d]").Word(77).Run(), "[][77]");
    CHECK_EQ(Call("[%.0ls][%d]").Word(78).Run(), "[][78]");

    // floating point: f1..f8, any of f/F/e/E/g/G/a/A, flags, widths, precisions
    CHECK_EQ(Call("%f %.2f %10.3f %-10.1f|").Real(3.5).Real(2.0 / 3).Real(-1.25).Real(9.99).Run(),
             Host("%f %.2f %10.3f %-10.1f|", 3.5, 2.0 / 3, -1.25, 9.99));
    CHECK_EQ(Call("%e %E %g %G %+.1f %#.0f %08.2f").Real(12345.678).Real(0.000123).Real(1e20).Real(1e-5).Real(1.0).Real(3.0).Real(-2.5).Run(),
             Host("%e %E %g %G %+.1f %#.0f %08.2f", 12345.678, 0.000123, 1e20, 1e-5, 1.0, 3.0, -2.5));
    CHECK_EQ(Call("%a %F %Lf").Real(1.0).Real(2.5).Real(0.5).Run(), Host("%a %F %f", 1.0, 2.5, 0.5));
    // integers and doubles each keep their own registers
    CHECK_EQ(Call("%d %f %d %f").Word(1).Real(1.5).Word(2).Real(2.5).Run(), "1 1.500000 2 2.500000");

    // '*' width and precision from the arguments; a negative width means left-justified, a
    // negative precision counts as precision 0 (Dolphin's value_or(0))
    CHECK_EQ(Call("[%*d][%-*d][%.*f][%*d]").Word(5).Word(42).Word(5).Word(42).Word(2).Real(3.14159).Word((uint32_t)-4).Word(7).Run(),
             "[   42][42   ][3.14][7   ]");
    CHECK_EQ(Call("[%.*d]").Word((uint32_t)-1).Word(42).Run(), "[42]");
    CHECK_EQ(Call("[%.*s][%d]").Word((uint32_t)-1).Word(5).Run(), "[][5]");   // (precision 0: no string read)

    // %p: hex digits without a prefix; the precision isn't used
    CHECK_EQ(Call("%p|%10p|%-10p|").Word(0x80001234).Word(0xabc).Word(0xabc).Run(), "80001234|       abc|abc       |");

    // %n writes nothing and, as in Dolphin, takes no argument
    CHECK_EQ(Call("a%nb%d").Word(5).Run(), "ab5");

    // an unknown conversion is copied through, the arguments untouched
    CHECK_EQ(Call("[%y][%5k][%d]").Word(9).Run(), "[%y][%5k][9]");
    // a format that ends inside a conversion: the rest as it is
    CHECK_EQ(Call("abc %-08").Run(), "abc %-08");
    CHECK_EQ(Call("abc %ll").Run(), "abc %ll");
    CHECK_EQ(Call("%").Run(), "%");

    // more integer arguments than GPRs: the rest from the stack's parameter area (r1 + 8)
    {
        Call c("%d %d %d %d %d %d %d %d %d %d");
        for (uint32_t i = 1; i <= 10; i++) c.Word(i);
        CHECK_EQ(Read32(SP + 8), 8u);   // (r4..r10 hold 1..7)
        CHECK_EQ(c.Run(), "1 2 3 4 5 6 7 8 9 10");
    }
    // a 64-bit integer past the registers: 8-aligned on the stack, and the words after it too
    {
        Call c("%d %d %d %d %d %d %lld %d");
        for (uint32_t i = 1; i <= 6; i++) c.Word(i);   // r4..r9
        c.DWord(0x1122334455667788ull);                 // no odd-even pair left (r11): the stack
        c.Word(99);
        CHECK_EQ(Read64(SP + 8), 0x1122334455667788ull);
        CHECK_EQ(Read32(SP + 16), 99u);
        CHECK_EQ(c.Run(), "1 2 3 4 5 6 1234605616436508552 99");
    }
    // more doubles than f1..f8: the rest from the stack, 8-aligned, after any words there
    {
        Call c("%f %f %f %f %f %f %f %f %f %d %d %d %d %d %d %d %d %f");
        for (int i = 1; i <= 9; i++) c.Real(i);         // f1..f8, then the stack (SP+8)
        for (uint32_t i = 1; i <= 8; i++) c.Word(i);    // r4..r10, then the stack (SP+16)
        c.Real(10.5);                                   // stack, aligned to SP+24
        CHECK_EQ(c.Run(), "1.000000 2.000000 3.000000 4.000000 5.000000 6.000000 7.000000 8.000000 9.000000 1 2 3 4 5 6 7 8 10.500000");
    }
    // OSPanic-style: format in r5, arguments from r6
    {
        PPCContext ctx{};
        ctx.r[1] = SP;
        Call::WriteStr(FMT, "%s:%d %x");
        Call::WriteStr(STR, "file.c");
        ctx.r[5] = FMT;
        ctx.r[6] = STR;
        ctx.r[7] = 12;
        ctx.r[8] = 0xff;
        CHECK_EQ(GuestFormat(ctx, FMT, 6), "file.c:12 ff");
    }
    // the format string is read up to 4096 characters
    {
        std::string longFmt(5000, 'x');
        Call c(longFmt.c_str());
        CHECK_EQ(c.Run().size(), (size_t)4096);
    }
    // field widths and precisions are capped at 4096 (written out or from '*'), so a format
    // asking for billions of characters makes a short string instead of using up the host's
    // memory; the arguments after it are still taken in order
    CHECK_EQ(Call("%5000d|%d").Word(7).Word(8).Run(), std::string(4095, ' ') + "7|8");
    CHECK_EQ(Call("%-5000d|").Word(7).Run(), "7" + std::string(4095, ' ') + "|");
    CHECK_EQ(Call("%.5000d").Word(7).Run(), std::string(4095, '0') + "7");
    CHECK_EQ(Call("%*d|%d").Word(5000).Word(7).Word(8).Run(), std::string(4095, ' ') + "7|8");
    CHECK_EQ(Call("%-*d|").Word((uint32_t)-5000).Word(7).Run(), "7" + std::string(4095, ' ') + "|");
    CHECK_EQ(Call("%.*d").Word(5000).Word(7).Run(), std::string(4095, '0') + "7");
    CHECK_EQ(Call("%.5000f").Real(1.0).Run(), "1." + std::string(4096, '0'));
    CHECK_EQ(Call("%5000s|").Str("ab").Run(), std::string(4094, ' ') + "ab|");
    CHECK_EQ(Call("%5000c|").Word('x').Run(), std::string(4095, ' ') + "x|");
    CHECK_EQ(Call("%4096d").Word(7).Run().size(), (size_t)4096);   // (the cap itself is kept)
    CHECK_EQ(Call("%4095d").Word(7).Run().size(), (size_t)4095);
    // two billion, as digits or from '*', and a number too long for 32 bits: still 4096
    CHECK_EQ(Call("%2000000000d").Word(7).Run().size(), (size_t)4096);
    CHECK_EQ(Call("%*d").Word(2000000000).Word(7).Run().size(), (size_t)4096);
    CHECK_EQ(Call("%-*d").Word(0x80000000u).Word(7).Run().size(), (size_t)4096);
    CHECK_EQ(Call("%.2000000000d").Word(7).Run().size(), (size_t)4096);
    CHECK_EQ(Call("%99999999999999999999d").Word(7).Run().size(), (size_t)4096);
    // the string precision limits how much is read; a big one is no limit for a short string
    CHECK_EQ(Call("[%.2000000000s]").Str("abc").Run(), "[abc]");
    CHECK_EQ(Call("[%.*s]").Word(2000000000).Str("abc").Run(), "[abc]");

    // a null format pointer
    {
        PPCContext ctx{};
        CHECK_EQ(GuestFormat(ctx, 0, 4), "(null)");
    }
}
