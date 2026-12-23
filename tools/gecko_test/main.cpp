// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_gecko_test: runs the Gecko code engine (runtime/gecko/gecko_engine.cpp) on a
// made-up memory (MEM1 only, big-endian like the console) and checks the results.
//   recomparch_gecko_test     prints PASS/FAIL per check; exit code 1 if any failed
#include "gecko/gecko_engine.h"
#include "gecko/gecko_list.h"

#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

static int s_failed = 0;
#define CHECK(c) do { bool ok_ = (c); printf("%s %s\n", ok_ ? "PASS" : "FAIL", #c); if (!ok_) s_failed++; } while (0)

// MEM1 at 0x80000000 (cached) and 0xC0000000 (uncached), 24 MiB, starts as zeros;
// "game code" (.text) is 0x80003100-0x80003200
static std::vector<uint8_t> s_mem(0x01800000);
static uint8_t* P(uint32_t a) { return &s_mem[a & 0x01FFFFFF]; }
static uint32_t R32(uint32_t a) { uint8_t* p = P(a); return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static uint16_t R16(uint32_t a) { uint8_t* p = P(a); return (uint16_t)(p[0] << 8 | p[1]); }
static void W32(uint32_t a, uint32_t v) { uint8_t* p = P(a); p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = (uint8_t)v; }

static GeckoMemory Mem()
{
    GeckoMemory m;
    m.read8 = [](uint32_t a) { return *P(a); };
    m.read16 = R16;
    m.read32 = R32;
    m.write8 = [](uint32_t a, uint8_t v) { *P(a) = v; };
    m.write16 = [](uint32_t a, uint16_t v) { P(a)[0] = v >> 8; P(a)[1] = (uint8_t)v; };
    m.write32 = W32;
    m.isCode = [](uint32_t a) { return (a & 0x3FFFFFFF) >= 0x00003100 && (a & 0x3FFFFFFF) < 0x00003200 && a >= 0x80000000; };
    return m;
}

// runs a plain code list once on a cleared memory; returns the reported problems
static std::vector<std::string> Run(const std::string& codes, int frames = 1)
{
    std::fill(s_mem.begin(), s_mem.end(), 0);
    GeckoEngine e(Mem());
    e.SetCodes(Gecko_ParseText(codes));
    std::vector<std::string> all;
    for (int f = 0; f < frames; f++)
        for (auto& p : e.RunFrame()) all.push_back(p);
    return all;
}

static bool Has(const std::vector<std::string>& v, const std::string& s)
{
    for (auto& x : v)
        if (x.find(s) != std::string::npos) return true;
    return false;
}

int main()
{
    // a game option's codes (codeCompiledIn): writes into the code are compiled both ways, so
    // there is no report; the word still goes into memory (codes keep data in the game's
    // code: Project+), and data writes happen as usual
    {
        std::fill(s_mem.begin(), s_mem.end(), 0);
        GeckoMemory m = Mem();
        m.codeCompiledIn = true;
        GeckoEngine e(std::move(m));
        e.SetCodes(Gecko_ParseText("$opt\n04003104 38600001\n04001700 00000042\n"));
        std::vector<std::string> problems = e.RunFrame();
        CHECK(problems.empty());
        CHECK(R32(0x80003104) == 0x38600001 && R32(0x80001700) == 0x42);
    }

    // plain writes and fills
    Run("$w\n04001000 12345678\n02001010 00024E80\n00001020 000200AB\n");
    CHECK(R32(0x80001000) == 0x12345678);
    CHECK(R16(0x80001010) == 0x4E80 && R16(0x80001012) == 0x4E80 && R16(0x80001014) == 0x4E80 && R16(0x80001016) == 0);
    CHECK(*P(0x80001020) == 0xAB && *P(0x80001022) == 0xAB && *P(0x80001023) == 0);

    // address bit 24: 05 = 0x81000000 + offset
    Run("$hi\n05000010 00000001\n");
    CHECK(R32(0x81000010) == 1);

    // string write
    Run("$s\n06001100 00000005\n48454C4C 4F000000\n");
    CHECK(std::string((char*)P(0x80001100), 5) == "HELLO" && *P(0x80001105) == 0);

    // serial write: 3 words, address +8, value +1
    Run("$ser\n08001200 00000010\n20020008 00000001\n");
    CHECK(R32(0x80001200) == 0x10 && R32(0x80001208) == 0x11 && R32(0x80001210) == 0x12 && R32(0x80001218) == 0);

    // if-blocks: write only when the condition holds; E2 ends the block
    {
        std::fill(s_mem.begin(), s_mem.end(), 0);
        GeckoEngine e(Mem());
        e.SetCodes(Gecko_ParseText("$if\n20001300 00000001\n04001304 000000AA\nE2000001 00000000\n04001308 000000BB\n"));
        e.RunFrame();
        CHECK(R32(0x80001304) == 0 && R32(0x80001308) == 0xBB);   // condition false: skipped
        W32(0x80001300, 1);
        e.RunFrame();
        CHECK(R32(0x80001304) == 0xAA);                           // now true: written
    }
    // 16-bit masked compare (28): ([addr] & ~mask) == value
    {
        std::fill(s_mem.begin(), s_mem.end(), 0);
        GeckoEngine e(Mem());
        e.SetCodes(Gecko_ParseText("$btn\n28001400 FF000010\n04001404 00000001\nE0000000 80008000\n"));
        P(0x80001400)[0] = 0x12; P(0x80001400)[1] = 0x10;   // high byte masked away, low byte 0x10
        e.RunFrame();
        CHECK(R32(0x80001404) == 1);
    }
    // nested ifs: an inner true if inside a false block stays skipped
    Run("$nest\n20001500 00000001\n22001504 00000001\n04001508 00000001\nE0000000 80008000\n");
    CHECK(R32(0x80001508) == 0);
    // "endif, then if" (address bit 0)
    Run("$chain\n20001600 00000001\n04001604 00000001\n20001601 00000000\n04001608 00000002\nE0000000 80008000\n");
    CHECK(R32(0x80001604) == 0 && R32(0x80001608) == 2);

    // pointer code: po = [ptr]; check range; write at po + offset
    {
        std::fill(s_mem.begin(), s_mem.end(), 0);
        GeckoEngine e(Mem());
        e.SetCodes(Gecko_ParseText("$ptr\n48000000 80001700\nDE000000 80008180\n14000010 00000063\nE0000000 80008000\n"
                                   "$after\n04001800 00000001\n"));
        e.RunFrame();
        CHECK(R32(0x80001800) == 1);   // pointer 0 is not valid: nothing written, later codes still run
        W32(0x80001700, 0x80002000);
        e.RunFrame();
        CHECK(R32(0x80002010) == 0x63);
    }
    // pointer in pointer: 58010000 = po = [po + X]
    {
        std::fill(s_mem.begin(), s_mem.end(), 0);
        GeckoEngine e(Mem());
        W32(0x80001900, 0x80002100);
        W32(0x80002108, 0x80002200);
        e.SetCodes(Gecko_ParseText("$pp\n48000000 80001900\n58010000 00000008\n14000004 00000007\nE0000000 80008000\n"));
        e.RunFrame();
        CHECK(R32(0x80002204) == 7);
    }
    // base address: 42 sets it, E0 80008000 restores it
    Run("$ba\n42000000 80001000\n04000010 00000005\nE0000000 80008000\n04000010 00000006\n");
    CHECK(R32(0x80001010) == 5 && R32(0x80000010) == 6);

    // writes into the game's code are skipped and reported
    auto p = Run("$code\n04003104 38600001\n");
    CHECK(R32(0x80003104) == 0 && Has(p, "game's code"));
    // writes outside memory are skipped and reported
    p = Run("$bad\n4A000000 70000000\n14000000 00000001\nE0000000 80008000\n");
    CHECK(Has(p, "outside the console's memory"));

    // unsupported code types turn off only that code
    p = Run("$c0\nC0000000 00000001\n4E800020 00000000\n$ok\n04001A00 00000001\n");
    CHECK(Has(p, "C0") && R32(0x80001A00) == 1);
    // C0 from a code file: the list is copied into the code handler's area (after what the
    // inserted codes take, freeFrom) and its PowerPC run from there, each frame
    {
        std::fill(s_mem.begin(), s_mem.end(), 0);
        GeckoMemory m = Mem();
        static std::vector<uint32_t> ran;
        ran.clear();
        m.execute = [](uint32_t a) { ran.push_back(a); };
        m.freeFrom = 0x80002104;   // (8-aligned up: the list goes to 80002108)
        GeckoEngine e(std::move(m));
        e.SetCodes(Gecko_ParseText("$c0\nC0000000 00000001\n4E800020 00000000\n"));
        auto q = e.RunFrame();
        q = e.RunFrame();
        CHECK(q.empty() && ran.size() == 2 && ran[0] == 0x80002110);
        CHECK(R32(0x80002108) == 0xC0000000 && R32(0x80002110) == 0x4E800020 && R32(0x80002118) == 0xF0000000);
    }
    // D2 at the pointer into recompiled code (isCode: 80003100-80003200): done in memory as the
    // real handler does (the list copied into the area), the program told once (codeWritten)
    {
        std::fill(s_mem.begin(), s_mem.end(), 0);
        GeckoMemory m = Mem();
        static std::vector<uint32_t> told;
        told.clear();
        m.codeWritten = [](uint32_t a) { told.push_back(a); };
        GeckoEngine e(std::move(m));
        // po = 80003100 (4A: po = XXXXXXXX), D2 at po + 8: li r3,1 ; (last word: branch back)
        e.SetCodes(Gecko_ParseText("$d2\n4A000000 80003100\nD2000008 00000001\n38600001 00000000\nE0000000 80008000\n"));
        auto q = e.RunFrame();
        q = e.RunFrame();
        // the list at 80002000: line 0 4A, 1 D2, 2 its assembly (cave 80002010, last word 80002014)
        CHECK(q.empty() && told.size() == 1 && told[0] == 0x80003108);
        CHECK(R32(0x80003108) == (0x48000000u | ((0x80002010u - 0x80003108u) & 0x03FFFFFCu)));
        CHECK(R32(0x80002014) == (0x48000000u | ((0x8000310Cu - 0x80002014u) & 0x03FFFFFCu)));
    }
    p = Run("$unknown\nFA000000 00000000\n$ok\n04001A04 00000001\n");
    CHECK(Has(p, "code type FA") && R32(0x80001A04) == 1);

    // Gecko registers: 80 set/add, 84 store (with a count), 82 load
    Run("$r\n80000001 00000005\n80100001 00000003\n84200001 80004000\n");
    CHECK(R32(0x80004000) == 8);
    {
        std::fill(s_mem.begin(), s_mem.end(), 0);
        W32(0x80004010, 0xAB001234);
        GeckoEngine e(Mem());
        e.SetCodes(Gecko_ParseText("$ld\n82200002 80004010\n82000003 80004010\n82110004 00004012\n"));
        e.RunFrame();
        CHECK(e.Register(2) == 0xAB001234 && e.Register(3) == 0xAB && e.Register(4) == 0x1234);   // 82 Y=1: ba + X
    }
    Run("$st\n80000004 00000007\n84000024 80004020\n");      // byte 07 at 3 consecutive addresses
    CHECK(*P(0x80004020) == 7 && *P(0x80004022) == 7 && *P(0x80004023) == 0);
    // 86/88 operations: mul, slw, add into memory at [grN], operand from memory, register operand
    {
        std::fill(s_mem.begin(), s_mem.end(), 0);
        W32(0x80004100, 10);
        GeckoEngine e(Mem());
        e.SetCodes(Gecko_ParseText("$ops\n80000005 00000006\n86100005 00000007\n86500005 00000001\n"
                                   "80000006 80004100\n86010006 00000005\n80000009 00000000\n86020009 80004100\n"
                                   "80000007 00000002\n80000008 00000003\n88000007 00000008\n"
                                   "8000000A 3F800000\n8690000A 40000000\n"));
        e.RunFrame();
        CHECK(e.Register(5) == 84);                       // 6 * 7 << 1
        CHECK(R32(0x80004100) == 15);                     // [gr6] += 5
        CHECK(e.Register(9) == 15);                       // gr9 += [80004100]
        CHECK(e.Register(7) == 5);                        // gr7 += gr8
        CHECK(e.Register(10) == 0x40400000);              // 1.0f + 2.0f = 3.0f
    }
    // 8A / 8C memory copies
    {
        std::fill(s_mem.begin(), s_mem.end(), 0);
        W32(0x80004200, 0x11223344);
        GeckoEngine e(Mem());
        e.SetCodes(Gecko_ParseText("$cp\n80000009 80004200\n8000000A 80004300\n8A00049A 00000004\n"
                                   "8C0004FA 00004200\n"));
        e.RunFrame();
        CHECK(R32(0x80004304) == 0x11223344);             // [gr9] -> gr10 + 4
        CHECK(R32(0x80004300) == 0x11223344);             // ba + 4200 -> [gr10]
    }

    // flow control: goto, gosub/return, repeat, an endless loop
    Run("$g\n66200001 00000000\n04004400 00000001\n04004404 00000002\n");
    CHECK(R32(0x80004400) == 0 && R32(0x80004404) == 2);
    Run("$sub\n68200002 00000003\n04004410 00000001\n66200002 00000000\n04004414 00000002\n64200000 00000003\n"
        "04004418 00000003\n");
    CHECK(R32(0x80004410) == 1 && R32(0x80004414) == 2 && R32(0x80004418) == 3);
    Run("$rep\n80000001 00000000\n60000003 00000000\n80100001 00000001\n62000000 00000000\n84200001 80004420\n");
    CHECK(R32(0x80004420) == 4);
    p = Run("$loop\n6620FFFF 00000000\n$ok\n04004430 00000001\n");
    CHECK(Has(p, "never ends"));
    // loops whose lines do a lot: a 128 KB fill, 4096 writes, an if left open each time round
    for (const char* code : { "$fill\n02004600 FFFF0000\n6620FFFE 00000000\n", "$serial\n08004600 00000000\n2FFF0000 00000000\n6620FFFD 00000000\n",
                              "$ifs\n22004600 12345678\n6620FFFE 00000000\n" })
    {
        const auto start = std::chrono::steady_clock::now();
        p = Run(code);
        CHECK(Has(p, "never ends") && std::chrono::steady_clock::now() - start < std::chrono::seconds(10));
    }
    // goto only when the execution is off (6610)
    Run("$goff\n20004440 00000001\n66100001 00000000\n04004444 00000001\nE0000000 80008000\n04004448 00000002\n");
    CHECK(R32(0x80004444) == 0 && R32(0x80004448) == 2);

    // address range check (CE) and else (E2 T=1)
    Run("$ce\nCE000000 80008100\n04004500 00000001\nE0000000 80008000\nCE000000 81008200\n04004504 00000001\n"
        "E0000000 80008000\n");
    CHECK(R32(0x80004500) == 1 && R32(0x80004504) == 0);
    Run("$else\n20004510 00000001\n04004514 00000001\nE2100000 00000000\n04004518 00000002\nE0000000 80008000\n");
    CHECK(R32(0x80004514) == 0 && R32(0x80004518) == 2);

    // register if (A0): 16-bit [gr1] == [gr2]
    {
        std::fill(s_mem.begin(), s_mem.end(), 0);
        W32(0x80004600, 0x00050000);
        W32(0x80004604, 0x00050000);
        GeckoEngine e(Mem());
        e.SetCodes(Gecko_ParseText("$a0\n80000001 80004600\n80000002 80004604\nA0000000 21000000\n"
                                   "04004608 00000001\nE0000000 80008000\n"));
        e.RunFrame();
        CHECK(R32(0x80004608) == 1);
    }
    // counter if (A8): true on the 3rd frame the block runs
    {
        std::fill(s_mem.begin(), s_mem.end(), 0);
        GeckoEngine e(Mem());
        e.SetCodes(Gecko_ParseText("$cnt\nA8000000 00000003\n04004700 00000001\nE0000000 80008000\n"));
        e.RunFrame();
        e.RunFrame();
        CHECK(R32(0x80004700) == 0);
        e.RunFrame();
        CHECK(R32(0x80004700) == 1);
    }
    // on/off switch (CC): toggles each time the if goes false and true again
    {
        std::fill(s_mem.begin(), s_mem.end(), 0);
        GeckoEngine e(Mem());
        e.SetCodes(Gecko_ParseText("$sw\n20004800 00000001\nCC000000 00000000\n04004804 00000001\nE0000000 80008000\n"));
        e.RunFrame();                                     // not pressed
        W32(0x80004800, 1);
        e.RunFrame();                                     // pressed: on
        bool on1 = R32(0x80004804) == 1;
        W32(0x80004804, 0);
        e.RunFrame();                                     // still held: stays on
        bool on2 = R32(0x80004804) == 1;
        W32(0x80004804, 0);
        W32(0x80004800, 0);
        e.RunFrame();                                     // released
        W32(0x80004800, 1);
        e.RunFrame();                                     // pressed again: off
        CHECK(on1 && on2 && R32(0x80004804) == 0);
    }
    // 46: ba = the address of a line of the code list, which is copied to 80002000
    Run("$own\n46000008 00000000\n66200001 00000000\n12345678 9ABCDEF0\n82210001 00000000\n84200001 80004900\n");
    CHECK(R32(0x80002000) == 0x46000008 && R32(0x80004900) == 0x12345678);
    // F6: search once, po = where found; an if
    {
        std::fill(s_mem.begin(), s_mem.end(), 0);
        W32(0x80005000, 0xCAFEBABE);
        W32(0x80005004, 0x01020304);
        GeckoEngine e(Mem());
        e.SetCodes(Gecko_ParseText("$find\nF6000001 80008001\nCAFEBABE 01020304\n14000008 00000001\nE0000000 80008000\n"
                                   "$miss\nF6000001 80008001\n0BADF00D 0BADF00D\n04005100 00000001\nE0000000 80008000\n"));
        e.RunFrame();
        CHECK(R32(0x80005008) == 1 && R32(0x80005100) == 0);
        W32(0x80005008, 0);
        e.RunFrame();                                     // the saved result is used again
        CHECK(R32(0x80005008) == 1);
    }
    // insert assembly: the engine turns on the compiled-in code (same key as tools/gecko.py)
    {
        const uint32_t w[2] = { 0x38600001, 0 };
        CHECK(Gecko_HookKey(0x80003104, w, 2) == 0x3F92964Bu);
        std::vector<uint32_t> keys;
        std::fill(s_mem.begin(), s_mem.end(), 0);
        GeckoMemory m = Mem();
        m.hookOn = [&](uint32_t k) { keys.push_back(k); };
        GeckoEngine e(m);
        e.SetCodes(Gecko_ParseText("$c2\nC2003104 00000001\n38600001 00000000\n"
                                   "$off\n20004A00 00000001\nC2003108 00000001\n38600002 00000000\nE0000000 80008000\n"
                                   "$f2\nF2003104 02000001\n38600001 00000000\n"
                                   "$f2bad\nF2003104 02123401\n38600003 00000000\n"
                                   "$after\n04004A04 00000001\n"));
        auto pr = e.RunFrame();
        CHECK(keys.size() == 2 && keys[0] == 0x3F92964Bu && keys[1] == 0x3F92964Bu);   // C2, F2 (checksum 0)
        CHECK(Has(pr, "checksum") && R32(0x80004A04) == 1);
    }

    // Dolphin's [Gecko_Enabled] names a code without its "[creator]"; values to fill in turn a code off
    {
        auto cs = Gecko_ParseText("[Gecko]\n$Health [Bob]\n04001000 00000001\n$Pick\n04001004 0000XXXX\n"
                                  "[Gecko_Enabled]\n$Health\n$Pick\n");
        CHECK(cs.size() == 2 && cs[0].enabled && !cs[1].enabled && cs[1].problem.find("fill in") != std::string::npos);
        std::fill(s_mem.begin(), s_mem.end(), 0);
        GeckoEngine e(Mem());
        e.SetCodes(std::move(cs));
        auto pr = e.RunFrame();
        CHECK(R32(0x80001000) == 1 && Has(pr, "fill in"));
    }

    // the player's code list (gecko_list.cpp): download format, merge, INI round trip
    {
        std::string dl = "G8ME01\nPaper Mario The Thousand Year Door\n\n"
                         "Mario: Max Health [Someone]\n04B07BD0 03E703E7\n02B07BEE 000003E7\n\n"
                         "Pick a Badge\n04B00000 0000XXXX\nXXXX = badge ID\nmore notes\n\n"
                         "Insert\nC22A4D58 00000001\n60000000 00000000\n";
        std::vector<GeckoListCode> got;
        std::string err;
        CHECK(GeckoList_ParseDownload(dl, "G8ME01", got, err) && got.size() == 3);
        CHECK(got[0].name == "Mario: Max Health" && got[0].creator == "Someone" && got[0].lines.size() == 2);
        CHECK(got[1].NeedsValues() && got[1].notes.size() == 2 && !got[0].NeedsValues());
        CHECK(got[2].HasAssembly() && !got[0].HasAssembly());
        CHECK(!GeckoList_ParseDownload("<html>error</html>", "G8ME01", got, err));
        CHECK(!GeckoList_ParseDownload("G8ME01\nTitle\n\n", "G8ME01", got, err));   // no codes
        GeckoList_ParseDownload(dl, "G8ME01", got, err);

        // an existing file: another section, one code on, one code the player filled in
        std::string ini = "[Core]\nCPUThread = True\n[Gecko]\n$Mine\n04001000 00000001\n"
                          "$Pick a Badge\n04B00000 00000012\n[Gecko_Enabled]\n$Mine\n[OnFrame]\n$x\n";
        auto list = GeckoList_ParseIni(ini);
        CHECK(list.size() == 2 && list[0].enabled && !list[1].enabled);
        int added = 0, updated = 0;
        GeckoList_Merge(list, got, added, updated);
        CHECK(added == 2 && updated == 0 && list.size() == 4);            // the filled-in one is kept
        CHECK(list[1].lines[0] == "04B00000 00000012" && !list[2].enabled);
        GeckoList_Merge(list, got, added, updated);
        CHECK(added == 0 && updated == 0);                                // no duplicates
        list[2].enabled = true;
        std::string out = GeckoList_WriteIni(ini, list);
        CHECK(out.find("[Core]\nCPUThread = True\n") == 0 && out.find("[OnFrame]\n$x\n") != std::string::npos);
        auto back = GeckoList_ParseIni(out);
        CHECK(back.size() == 4 && back[0].enabled && back[2].enabled && back[2].creator == "Someone" &&
              back[2].name == "Mario: Max Health");
        // the engine runs what the list turned on
        auto run = Gecko_ParseText(out);
        CHECK(run.size() == 2 && run[1].name == "Mario: Max Health [Someone]");
        // a database fix replaces the lines of a code with the same name
        std::vector<GeckoListCode> fixed = { got[0] };
        fixed[0].lines[1] = "02B07BEE 00000063";
        GeckoList_Merge(list, fixed, added, updated);
        CHECK(updated == 1 && list[2].lines[1] == "02B07BEE 00000063" && list[2].enabled);
    }

    // problems are reported once, not every frame
    p = Run("$code\n04003104 38600001\n", 3);
    CHECK(p.size() == 1);

    // INI: only the codes in [Gecko_Enabled]; .gct parsing
    auto codes = Gecko_ParseText("[Gecko]\n$On\n04001000 00000001\n$Off\n04001004 00000001\n[Gecko_Enabled]\n$On\n");
    CHECK(codes.size() == 1 && codes[0].name == "On");
    codes = Gecko_ParseText("[Gecko]\n$On\n04001000 00000001\n");   // no [Gecko_Enabled]: none
    CHECK(codes.empty());
    std::vector<uint8_t> gct = { 0x00, 0xD0, 0xC0, 0xDE, 0x00, 0xD0, 0xC0, 0xDE, 0x04, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x09,
                                 0xF0, 0, 0, 0, 0, 0, 0, 0 };
    codes = Gecko_ParseGct(gct, "x.gct");
    CHECK(codes.size() == 1 && codes[0].lines.size() == 1 && codes[0].lines[0] == 0x0400100000000009ull);
    CHECK(Gecko_ParseGct({ 1, 2, 3 }, "bad").empty());

    // a code list built into a main.dol: found in its data section; an offset outside the file, also
    // one so big that adding to it wraps in 32 bits, names nothing
    std::vector<uint8_t> dol(0x120);
    auto put = [&](size_t at, uint32_t v) { for (int k = 0; k < 4; k++) dol[at + k] = (uint8_t)(v >> (24 - 8 * k)); };
    put(4 * 7, 0x100);
    put(0x48 + 4 * 7, 0x80001000);
    put(0x90 + 4 * 7, 0x20);
    std::copy(gct.begin(), gct.end(), dol.begin() + 0x100);
    CHECK(Gecko_ListInDol(dol) == 0x80001008);
    for (uint32_t off : { 0x119u, 0x120u, 0x80000000u, 0xFFFFFFF8u, 0xFFFFFFFFu })
    {
        put(4 * 7, off);
        CHECK(Gecko_ListInDol(dol) == 0);
    }
    CHECK(Gecko_ListInDol({}) == 0);

    printf(s_failed ? "%d FAILED\n" : "ALL PASSED (0 failed)\n", s_failed);
    return s_failed ? 1 : 0;
}
