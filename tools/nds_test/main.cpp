// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_nds_test: the Nintendo DS (runtime/nds) with small programs written for it (arm9.c,
// arm7.c, make_programs.py): right answers and pictures, the same run every time, several consoles
// at once, saves, damaged files, and the console family driven by a made-up host. No game is used.
#include "nds/nds_console.h"
#include "nds/nds_family.h"
#include "nds/nds_game_library.h"
#include "../test_harness/half_library.h"
#include "nds/nds_save.h"
#include "platform/save_file.h"
#include "../test_harness/second_self.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <new>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <csignal>
#include <sys/resource.h>
#endif

#include "programs.inc"

namespace fs = std::filesystem;

#if defined(__has_feature)
#if __has_feature(thread_sanitizer) || __has_feature(address_sanitizer) || __has_feature(memory_sanitizer)
#define OWN_NEW   // (the checkers bring their own operator new)
#endif
#endif
#ifndef OWN_NEW
// Memory never holds zeros by luck here: each piece is filled with other numbers, every second byte or so a zero. A console
// that reads what nobody has set shows it by running differently from the one beside it
void* operator new(size_t size)
{
    static std::atomic<uint32_t> s_pieces{ 0 };
    auto* p = (unsigned char*)std::malloc(size ? size : 1);
    if (!p) throw std::bad_alloc();
    uint32_t n = ++s_pieces * 0x9E3779B9u | 1;
    for (size_t i = 0; i < size; i++) n ^= n << 13, n ^= n >> 17, n ^= n << 5, p[i] = n & 0x100 ? 0 : (unsigned char)n;
    return p;
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }
#endif

static int s_failed = 0, s_checks = 0;
#define CHECK(ok, ...) \
    do { \
        s_checks++; \
        if (!(ok)) { s_failed++; std::printf("FAILED line %d: %s: ", __LINE__, #ok); std::printf(__VA_ARGS__); std::printf("\n"); } \
    } while (0)

static constexpr uint32_t kResults = 0x02200000, kDone = 0x4B4F5344;   // arm9.c

static void Put(std::vector<uint8_t>& d, size_t at, uint32_t v)
{
    for (int i = 0; i < 4; i++) d[at + i] = (uint8_t)(v >> (8 * i));
}

// A game file around a program, as make_programs.py's rom()
static std::vector<uint8_t> MakeRom(const Program& p, uint32_t place = 0, uint32_t leastSize = 0)
{
    const bool flash = !std::strcmp(p.name, "flash"), game = flash || !std::strcmp(p.name, "save") || !std::strcmp(p.name, "busy");   // (only a cartridge game has save memory)
    const uint32_t at9 = place ? place : game ? 0x4000 : 0x200, start = game ? 0x800 : 0;
    const uint32_t size9 = std::max(leastSize, start + (uint32_t)p.words9 * 4), size7 = (uint32_t)p.words7 * 4, at7 = (at9 + size9 + 511) & ~511u;
    std::vector<uint8_t> d(0x20000);
    std::memcpy(d.data(), "RATEST", 6);
    std::memcpy(d.data() + 12, flash ? "UZCJ" : game ? "ZRAE" : "####", 4);
    const uint32_t h[8] = { at9, 0x02000000 + start, 0x02000000, size9, at7, 0x02380000, 0x02380000, size7 };
    for (int i = 0; i < 8; i++) Put(d, 0x20 + i * 4, h[i]);
    Put(d, 0x80, at7 + size7);
    Put(d, 0x84, 0x200);
    for (size_t i = 0; i < p.words9; i++) Put(d, at9 + start + i * 4, p.arm9[i]);
    for (size_t i = 0; i < p.words7; i++) Put(d, at7 + i * 4, p.arm7[i]);
    return d;
}
static std::vector<uint8_t> MakeRom(const char* name, uint32_t place = 0, uint32_t leastSize = 0)
{
    return MakeRom(*std::find_if(std::begin(kPrograms), std::end(kPrograms), [&](const Program& q) { return !std::strcmp(q.name, name); }), place, leastSize);
}

static std::unique_ptr<NdsConsole> Start(const char* name, const std::vector<uint8_t>& save = {})
{
    std::string error;
    auto c = NdsConsole::Open(MakeRom(name), save, {}, error);
    CHECK(c, "%s: %s", name, error.c_str());
    if (!c) std::exit(1);
    return c;
}
static bool RunUntilDone(NdsConsole& c, int most = 600)
{
    for (int i = 0; i < most; i++)
    {
        c.Run({});
        if (c.MemoryWord(kResults) == kDone) return true;
    }
    return false;
}
static uint32_t Result(const NdsConsole& c, int i) { return c.MemoryWord(kResults + 8 + i * 4); }
struct Color { int r, g, b; };
static Color At(const uint32_t* picture, int x, int y)   // 5 bits each, as the console has them
{
    const uint32_t p = picture[y * NdsConsole::kWidth + x];
    return { (int)(p >> 19 & 31), (int)(p >> 11 & 31), (int)(p >> 3 & 31) };
}

// What arm7.c's TEST 9 must get from the system file's division
static uint32_t DivideAnswer()
{
    const auto divided = [](int64_t a, int64_t b) { return (uint32_t)(a / b * 31 + a % b); };   // (the rest has the sign of a)
    uint32_t s = 0;
    for (int i = 0; i < 400; i++)
    {
        s = (s << 5 | s >> 27) ^ divided((i & 1 ? -1 : 1) * (0x1F400000 >> i % 23) + i, (i & 2 ? -1 : 1) * (0xA000 >> i % 13));
    }
    for (int i = 0; i < 32; i++) s = (s << 5 | s >> 27) ^ divided(INT32_MIN, (int32_t)(1u << i)) ^ divided(INT32_MIN, -(int32_t)(1u << i % 31));
    return s;
}

static void Answers()
{
    auto c = Start("cpu");
    CHECK(RunUntilDone(*c), "cpu");
    CHECK(Result(*c, 0) == kCpuAnswers[0] && Result(*c, 1) == kCpuAnswers[1], "cpu %08x %08x", Result(*c, 0), Result(*c, 1));
    c = Start("moves");
    CHECK(RunUntilDone(*c), "moves");
    CHECK(Result(*c, 0) == kMovesAnswer, "moves %08x", Result(*c, 0));
    c = Start("divide");
    CHECK(RunUntilDone(*c), "divide: the second processor doesn't come back");
    CHECK(Result(*c, 0) == DivideAnswer() && Result(*c, 1) == DivideAnswer(), "divide %08x, ARM9 %08x, not %08x", Result(*c, 0), Result(*c, 1), DivideAnswer());
    c = Start("turns");
    CHECK(RunUntilDone(*c), "turns");
    CHECK(Result(*c, 0) == 0 && Result(*c, 1) == 0, "turns: %u and %u wrong", Result(*c, 0), Result(*c, 1));
}

static void Pictures()
{
    auto c = Start("pic2d");
    CHECK(RunUntilDone(*c), "pic2d");
    c->Run({});
    c->Run({});
    int wrong = 0;
    for (int y = 0; y < 192; y++)
        for (int x = 0; x < 256; x++)
        {
            const Color u = At(c->Picture(), x, y), l = At(c->Picture(), x, y + 192);
            wrong += u.r != x >> 3 || u.g != y >> 3 || u.b != (x ^ y) >> 3;
            wrong += l.r != (x + y) >> 4 || l.g != 31 - (x >> 3) || l.b != y >> 3;
        }
    CHECK(wrong == 0, "pic2d: %d of 98304 pixels", wrong);

    c = Start("pic3d");
    CHECK(RunUntilDone(*c), "pic3d");
    c->Run({});
    c->Run({});
    const uint32_t* p = c->Picture();
    const auto is = [&](int x, int y, Color want) {
        const Color got = At(p, x, y);
        CHECK(got.r == want.r && got.g == want.g && got.b == want.b, "pic3d at %d,%d: %d %d %d", x, y, got.r, got.g, got.b);
    };
    is(2, 2, { 8, 8, 8 });                                  // the empty colour
    is(253, 189, { 8, 8, 8 });
    is(40, 30, { 0, 16, 0 });                               // the square, behind
    is(215, 160, { 0, 16, 0 });
    const Color left = At(p, 72, 140), right = At(p, 184, 140), top = At(p, 128, 50), middle = At(p, 128, 110);
    CHECK(left.r > 20 && left.g < 10 && left.b < 10, "left corner %d %d %d", left.r, left.g, left.b);
    CHECK(right.g > 20 && right.r < 10 && right.b < 10, "right corner %d %d %d", right.r, right.g, right.b);
    CHECK(top.b > 20 && top.r < 10 && top.g < 10, "top corner %d %d %d", top.r, top.g, top.b);
    CHECK(middle.r > 3 && middle.g > 3 && middle.b > 3, "middle %d %d %d", middle.r, middle.g, middle.b);
}

static uint32_t Shown(uint32_t pixel)   // the colour as the 15 bits the program wrote
{
    return (pixel >> 19 & 31) | (pixel >> 11 & 31) << 5 | (pixel >> 3 & 31) << 10;
}

static void ButtonsAndTouch()
{
    auto c = Start("input");
    CHECK(RunUntilDone(*c), "input");
    const auto run = [&](const NdsConsole::Input& in) { for (int i = 0; i < 5; i++) c->Run(in); };
    run({});
    CHECK(Result(*c, 0) == 0x3FF && (Result(*c, 1) & 3) == 3, "nothing held: %03x %02x", Result(*c, 0), Result(*c, 1));
    for (int b = 0; b < 12; b++)
    {
        NdsConsole::Input in;
        in.buttons = 1u << b;
        run(in);
        const uint32_t want = b < 10 ? 0x3FF & ~(1u << b) : 0x3FF, wantXY = b < 10 ? 3 : 3 & ~(1u << (b - 10));
        CHECK(Result(*c, 0) == want && (Result(*c, 1) & 3) == wantXY, "button %d: %03x %02x", b, Result(*c, 0), Result(*c, 1));
        CHECK(Shown(c->Picture()[0]) == 1u << b, "button %d shows %04x", b, Shown(c->Picture()[0]));
    }
    uint32_t lastX = 0, lastY = 0;
    for (const auto& [x, y] : { std::pair{ 10, 10 }, { 100, 50 }, { 250, 185 } })
    {
        NdsConsole::Input in;
        in.touching = true;
        in.touchX = x, in.touchY = y;
        run(in);
        const uint32_t rx = Result(*c, 2), ry = Result(*c, 3);
        CHECK(!(Result(*c, 1) & 0x40), "touch not seen");
        CHECK(rx > lastX && ry > lastY && rx < 0x1000 && ry < 0x1000, "touch %d,%d reads %u,%u", x, y, rx, ry);
        lastX = rx, lastY = ry;
    }
    run({});
    CHECK(Result(*c, 1) & 0x40, "finger still there");
}

static void SoundTone()
{
    auto c = Start("tone");
    CHECK(RunUntilDone(*c), "tone");
    for (int i = 0; i < 10; i++) c->Run({});
    size_t pairs = 0;
    c->Sound(pairs);
    std::vector<int> all;
    for (int i = 0; i < 60; i++)
    {
        c->Run({});
        const int16_t* s = c->Sound(pairs);
        for (size_t k = 0; k < pairs; k++) all.push_back(s[k * 2]);
    }
    CHECK(all.size() > 47000 && all.size() < 49200, "%zu sound frames in 60 pictures", all.size());
    if (all.empty()) return;
    const auto [lo, hi] = std::minmax_element(all.begin(), all.end());
    CHECK(*hi - *lo > 1000, "loudness %d", *hi - *lo);
    const int middle = (*lo + *hi) / 2, gap = (*hi - *lo) / 4;
    int rises = 0;
    bool up = false;
    for (const int v : all)
        if (!up && v > middle + gap) up = true, rises++;
        else if (up && v < middle - gap) up = false;
    const double hz = rises * 48000.0 / (double)all.size();
    CHECK(hz > 435 && hz < 445, "%.1f Hz, not 440", hz);
}

static std::vector<uint64_t> Hashes(const char* name, int pictures, NdsConsole* other = nullptr)
{
    auto c = Start(name);
    std::vector<uint64_t> h;
    for (int i = 0; i < pictures; i++)
    {
        NdsConsole::Input in;
        in.buttons = (i / 7) & 0xF;
        in.touching = i % 5 == 0;
        in.touchX = i, in.touchY = i / 2;
        c->Run(in);
        if (other) other->Run({});
        h.push_back(c->MemoryHash());
        uint64_t p = 0;
        for (int k = 0; k < NdsConsole::kWidth * NdsConsole::kHeight; k++) p = p * 31 + c->Picture()[k];
        h.push_back(p);
    }
    return h;
}

static void SameEveryTime()
{
    for (const char* name : { "input", "turns", "pic3d", "draws" })
    {
        const auto alone = Hashes(name, 60);
        CHECK(alone == Hashes(name, 60), "%s: a second run differs", name);
        auto other = Start("moves");
        CHECK(alone == Hashes(name, 60, other.get()), "%s: differs beside another console", name);
        // two consoles on two threads, with every processor of this PC busy
        std::atomic<bool> stop{ false };
        std::vector<std::thread> load;
        for (unsigned i = 0; i < std::min(4u, std::max(1u, std::thread::hardware_concurrency())); i++)
            load.emplace_back([&] { while (!stop) {} });
        std::vector<uint64_t> a, b;
        std::thread t([&] { a = Hashes(name, 60); });
        b = Hashes(name, 60);
        t.join();
        stop = true;
        for (auto& l : load) l.join();
        CHECK(a == alone && b == alone, "%s: differs on a busy PC", name);
    }
    // off and on again
    auto c = Start("cpu");
    CHECK(RunUntilDone(*c), "cpu");
    c->Reset();
    CHECK(c->MemoryWord(kResults) != kDone, "memory kept over a reset");
    CHECK(RunUntilDone(*c) && Result(*c, 0) == kCpuAnswers[0], "after a reset");
}

// Memory, both pictures and the sound of two consoles after every picture, with the same buttons held
static int FirstDifference(NdsConsole& a, NdsConsole& b, int pictures, uint32_t course = 0)   // 0: none
{
    for (int i = 1; i <= pictures; i++)
    {
        NdsConsole::Input in;
        in.buttons = course ? course : (i / 7) & 0xF;
        in.touching = i % 5 == 0;
        in.touchX = i, in.touchY = i / 2;
        a.Run(in);
        b.Run(in);
        size_t n, m;
        const int16_t *x = a.Sound(n), *y = b.Sound(m);
        if (a.MemoryHash() != b.MemoryHash() || n != m || std::memcmp(x, y, n * 4) ||
            std::memcmp(a.Picture(), b.Picture(), NdsConsole::kWidth * NdsConsole::kHeight * 4))
            return i;
    }
    return 0;
}

// The 3D picture drawn by a thread of its own beside the console, against the same drawn in between: "draws" (arm9.c) makes
// pictures by chance and does what a game can do to one while it is drawn. Each course is another run of it
static void DrawnBeside()
{
    const auto open = [&](bool beside) {
        auto c = Start("draws");
        c->DrawBeside(beside);
        CHECK(c->DrawsBeside() == beside, "asked for a drawing thread: %d", beside);
        return c;
    };
    CHECK(Start("draws")->DrawsBeside() == (std::thread::hardware_concurrency() > 1), "the default");
    std::vector<uint64_t> seen;
    for (uint32_t course = 0; course < 12; course++)
    {
        auto a = open(false), b = open(true);
        const int differs = FirstDifference(*a, *b, 150, course);
        CHECK(!differs, "course %u: drawn beside and drawn in between differ after picture %d", course, differs);
        CHECK(a->MemoryWord(kResults) == kDone, "course %u: only %u pictures made", course, Result(*a, 0));
        uint64_t p = 0;
        for (int k = 0; k < NdsConsole::kWidth * NdsConsole::kHeight; k++) p = p * 31 + a->Picture()[k];
        seen.push_back(p);
    }
    std::sort(seen.begin(), seen.end());
    const auto different = std::unique(seen.begin(), seen.end()) - seen.begin();
    CHECK(different >= 10, "12 courses, only %d different pictures: too little is drawn", (int)different);

    // off and on again, and the thread taken away and given back, in the middle of everything
    std::mt19937 dice(3);
    auto a = open(false), b = open(true);
    for (int i = 0; i < 40; i++)
    {
        const int differs = FirstDifference(*a, *b, 1 + (int)(dice() % 12), 1 + dice() % 15);
        CHECK(!differs, "stretch %d differs after picture %d", i, differs);
        if (dice() % 3 == 0) a->Reset(), b->Reset();
        if (dice() % 3 == 0) b->DrawBeside(!b->DrawsBeside());
    }
    // closed while a picture is being drawn
    for (int i = 0; i < 60; i++)
    {
        auto c = open(true);
        for (int k = 0; k <= i % 6; k++) c->Run({});
    }
    // every processor busy
    std::atomic<bool> stop{ false };
    std::vector<std::thread> load;
    for (unsigned i = 0; i < std::max(1u, std::thread::hardware_concurrency()); i++) load.emplace_back([&] { while (!stop) {} });
    a = open(false), b = open(true);
    const int differs = FirstDifference(*a, *b, 60, 5);
    stop = true;
    for (auto& l : load) l.join();
    CHECK(!differs, "on a busy PC: differs after picture %d", differs);
}

#ifdef RECOMPARCH_NDS_TEST_CODE
#include "nds_test_code.inc"
// Each program's code compiled ahead of time (make_code.py, tools/nds_recomp.py) beside the same program interpreted:
// memory, both pictures and the sound must be equal after every picture, and nearly all of it must really run compiled
static void CompiledCode()
{
    std::string error;
    for (const TestCode& t : kTestCode)
    {
        const auto rom = t.own ? MakeRom(*t.own) : MakeRom(t.name);
        auto a = NdsConsole::Open(rom, {}, {}, error), b = NdsConsole::Open(rom, {}, {}, error, {}, 0, t.module);
        CHECK(a && b, "%s: %s", t.name, error.c_str());
        if (!a || !b) continue;
        const int differs = FirstDifference(*a, *b, 90);
        CHECK(!differs, "%s: compiled and interpreted differ after picture %d", t.name, differs);
        if (!std::strcmp(t.name, "divide")) CHECK(RunUntilDone(*b) && Result(*b, 0) == DivideAnswer() && Result(*b, 1) == DivideAnswer(), "divide, compiled: %08x %08x", Result(*b, 0), Result(*b, 1));
        if (!std::strcmp(t.name, "moves")) CHECK(RunUntilDone(*b) && Result(*b, 0) == kMovesAnswer, "moves, compiled: %08x", Result(*b, 0));
        const auto counts = b->Counts();
        for (int p = 0; p < 2; p++)
        {
            const double all = (double)(counts.compiled[p] + counts.interpreted[p]);
            CHECK(all > 0 && counts.compiled[p] >= t.most * all, "%s: ARM%d ran %.1f%% compiled", t.name, p ? 7 : 9, all ? 100 * counts.compiled[p] / all : 0.0);
        }
        CHECK(a->Counts().compiled[0] + a->Counts().compiled[1] == 0, "%s: compiled code without any", t.name);
    }
    // Another program's code: functions at the same addresses, made from other bytes. They may never run
    const auto rom = MakeRom("pic2d");
    auto a = NdsConsole::Open(rom, {}, {}, error), b = NdsConsole::Open(rom, {}, {}, error, {}, 0, kTestCode[0].module);
    CHECK(a && b && !std::strcmp(kTestCode[0].name, "cpu"), "pic2d with cpu's code: %s", error.c_str());
    if (a && b)
    {
        const int differs = FirstDifference(*a, *b, 60);
        CHECK(!differs, "pic2d with cpu's code differs after picture %d", differs);
    }
}

// A game's code as the player's PC builds it (tools/build_rom_code.py --core core_nds: no C++ library, melonDS's
// objects through runtime/nds/library/nds_view.h), loaded as the family loads it: only when one is named,
// RECOMP_NDS_TEST_LIBRARY=<library> RECOMP_NDS_TEST_ROM=<the .nds it was built from>
static void GameLibrary()
{
    const char* library = std::getenv("RECOMP_NDS_TEST_LIBRARY");
    const char* file = std::getenv("RECOMP_NDS_TEST_ROM");
    if (!library || !file) return;
    std::ifstream in(file, std::ios::binary);
    const std::vector<uint8_t> rom{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
    std::string error;
    const auto lib = NdsGameLibrary::Load(library, error);
    CHECK(lib && !rom.empty(), "%s (%s)", error.c_str(), file);
    if (!lib || rom.empty()) return;
    auto a = NdsConsole::Open(rom, {}, {}, error), b = NdsConsole::Open(rom, {}, {}, error, {}, 0, lib->Module());
    CHECK(a && b, "%s", error.c_str());
    if (!a || !b) return;
    const int differs = FirstDifference(*a, *b, 120);
    const auto counts = b->Counts();
    std::printf("  game library: 120 pictures, %s; ARM9 %llu, ARM7 %llu instructions compiled\n", differs ? "DIFFERENT" : "the same",
                (unsigned long long)counts.compiled[0], (unsigned long long)counts.compiled[1]);
    CHECK(!differs, "the library's code and the interpreter differ after picture %d", differs);
    CHECK(counts.compiled[0] + counts.compiled[1] > 0, "nothing of the library's code ran");
}
#endif

static void Saves()
{
    auto c = Start("save");
    const uint64_t before = c->SaveMark();
    CHECK(RunUntilDone(*c), "save");
    CHECK(Result(*c, 0) == 0xFFFFFFFF && Result(*c, 1) == 0x1234, "new save %08x %08x", Result(*c, 0), Result(*c, 1));
    CHECK(c->SaveMark() != before, "the change wasn't told");
    // (what the console leaves of a cartridge's first 2 KB of code when they aren't valid)
    CHECK(c->MemoryWord(0x02000000) == 0xE7FFDEFF && c->MemoryWord(0x020007FC) == 0xE7FFDEFF, "the empty secure area became %08x", c->MemoryWord(0x02000000));
    c->Reset();
    CHECK(RunUntilDone(*c) && Result(*c, 0) == 0x1234, "save after a reset %08x", Result(*c, 0));
    // four bytes at one place say too little about the save memory: no save file, but the notes hold it all
    CHECK(!c->SaveKnown() && c->Save().empty(), "sure after four bytes");
    const auto rom = MakeRom("save");
    std::string error;
    auto next = NdsConsole::Open(rom, {}, {}, error, c->SaveNotes({}));
    CHECK(next && next->NotesTaken() == NdsConsole::Notes::Used && RunUntilDone(*next) && Result(*next, 0) == 0x1235, "the next start: %s", error.c_str());
    // the player says what it is: a whole save
    next = NdsConsole::Open(rom, {}, {}, error, c->SaveNotes({}), 8192);
    CHECK(next && next->SaveKnown() && next->Save().size() == 8192 && next->Save()[0x40] == 0x35, "with the kind chosen");
    const auto save = next ? next->Save() : std::vector<uint8_t>();
    next = NdsConsole::Open(rom, save, {}, error, {}, 8192);
    CHECK(next && RunUntilDone(*next) && Result(*next, 0) == 0x1235 && Result(*next, 1) == 0x1236, "old save");
    CHECK(Start("cpu")->Save().empty(), "a program without save memory has a save");

    // Notes that take the save for the larger kind, just about. The program's first look at it tips the balance:
    // it has got something else by then, so the console goes off and on, and the program finds what is there
    NdsSaveChip chip({});
    for (const std::vector<uint8_t>& bytes : { std::vector<uint8_t>{ 6 }, { 2, 0, 1, 0, 9, 9, 9, 9 }, { 6 }, { 2, 0, 0x40, 0, 9 }, { 6 }, { 2, 0, 0x40, 0x44, 0x33, 0x22, 0x11 } })
    {
        chip.Select();
        for (const uint8_t v : bytes) chip.Transfer(v);
        chip.Release();
    }
    next = NdsConsole::Open(rom, {}, {}, error, chip.Notes({}));
    CHECK(next && RunUntilDone(*next) && next->SaveRestarts() == 1 && Result(*next, 0) == 0x11223344, "misread and not started again: %d, %08x", next ? next->SaveRestarts() : -1, next ? Result(*next, 0) : 0);
}

// A save from elsewhere is kept, whatever its size: a cartridge's sizes play, others are refused
static void SaveSizes()
{
    const auto rom = MakeRom("save");
    for (const size_t size : { 512, 8 << 10, 32 << 10, 64 << 10, 128 << 10, 256 << 10, 512 << 10, 1 << 20, 8 << 20 })
    {
        std::vector<uint8_t> old(size);
        for (size_t i = 0; i < size; i++) old[i] = (uint8_t)(i * 7 + i / 251);
        std::string error;
        auto c = NdsConsole::Open(rom, old, {}, error);
        CHECK(c && c->Save() == old && c->SaveKnown(), "%zu bytes: %s", size, error.c_str());
        if (!c) continue;
        for (int i = 0; i < 60; i++) c->Run({});
        const auto now = c->Save();
        CHECK(now.size() == size, "%zu bytes became %zu", size, now.size());
        CHECK(c->SaveKnown() && !c->SaveRestarts(), "%zu bytes: not taken for what it is", size);
        // (the program speaks with 2 bytes of address)
        const bool own = size >= 8 << 10 && size <= 64 << 10;
        size_t changed = 0;
        for (size_t i = 0; i < size && i < now.size(); i++) changed += now[i] != old[i] && (i < 0x40 || i >= 0x44);
        CHECK(!own || (!changed && now[0x40] == (uint8_t)(old[0x40] + 1)), "%zu bytes: %zu changed elsewhere", size, changed);
    }
    for (const size_t size : { 1, 511, 513, 8191, 8193, 8192 + 122, 16 << 10, 2 << 20 })
    {
        std::string error;
        CHECK(!NdsConsole::Open(rom, std::vector<uint8_t>(size), {}, error) && error.find("left as it is") != std::string::npos, "%zu bytes: \"%s\"", size, error.c_str());
        CHECK(NdsConsole::Open(MakeRom("cpu"), std::vector<uint8_t>(size), {}, error), "a program without save memory cares about %zu bytes", size);
    }
}

int NdsNavi_Test(int& checks);   // navi_test.cpp
// Kuruma de DS's cartridge: a flash chip for the save, and the car navigation unit at the other end of its radio
static void CarNavigation()
{
    s_failed += NdsNavi_Test(s_checks);
    // As a whole console: a program of ours in such a cartridge. A save from elsewhere is the whole chip, and goes back unchanged; the
    // notes say whether it is RecompArch's own
    auto rom = MakeRom("cpu", 0x4000);
    std::memcpy(&rom[0x0C], "UZCJ", 4);
    std::string error;
    auto c = NdsConsole::Open(rom, {}, {}, error);
    CHECK(c && RunUntilDone(*c), "a console with that cartridge: %s", error.c_str());
    if (!c) return;
    CHECK(c->Save().empty() && c->SaveKnown() && c->SaveCertain() && !c->SaveKindChanges(), "a new chip isn't blank");
    std::vector<uint8_t> whole(0x2000000, 0xFF);
    whole[0x12345] = 0x42;
    c = NdsConsole::Open(rom, whole, {}, error);
    CHECK(c && c->Save() == whole, "the whole chip: %s", error.c_str());
    if (!c) return;
    const auto save = c->Save();
    CHECK(NdsConsole::Open(rom, save, {}, error, c->SaveNotes(save, true))->NotesTaken() == NdsConsole::Notes::UsedAndOwn, "own save not known again");
    CHECK(NdsConsole::Open(rom, save, {}, error, c->SaveNotes(save, false))->NotesTaken() == NdsConsole::Notes::None, "another's save taken for our own");
    whole[0x12345] = 0x43;
    CHECK(NdsConsole::Open(rom, whole, {}, error, c->SaveNotes(save, true))->NotesTaken() == NdsConsole::Notes::None, "notes of another save used");
    c->Reset();
    CHECK(c->Save() == save && RunUntilDone(*c), "the save after a reset");
    for (const size_t size : { size_t(1), size_t(8192), size_t(0x1FFFFFF), size_t(0x2000001) })
        CHECK(!NdsConsole::Open(rom, std::vector<uint8_t>(size), {}, error) && error.find("left as it is") != std::string::npos, "%zu bytes: \"%s\"", size, error.c_str());
}

int NdsSave_Test(int& checks);   // save_test.cpp
static void SaveChip() { s_failed += NdsSave_Test(s_checks); }

static void BadFiles()
{
    const auto refused = [](std::vector<uint8_t> d, const char* words, const char* what) {
        std::string error;
        const auto c = NdsConsole::Open(d, {}, {}, error);
        CHECK(!c && error.find(words) != std::string::npos, "%s: \"%s\"", what, error.c_str());
    };
    const auto rom = MakeRom("cpu"), game = MakeRom("save");
    const auto with = [](std::vector<uint8_t> d, size_t at, uint32_t v) { Put(d, at, v); return d; };
    refused({}, "isn't", "empty");
    refused(std::vector<uint8_t>(rom.begin(), rom.begin() + 0x800), "isn't", "short");
    refused(std::vector<uint8_t>(0x20000), "damaged", "zeros");
    refused(std::vector<uint8_t>(0x20000, 0xFF), "damaged", "ones");
    uint32_t seed = 12345;
    const auto spread = [&](std::vector<uint8_t> d, size_t from, size_t to) {
        for (size_t i = from; i < to; i++) seed = seed * 1664525 + 1013904223, d[i] = (uint8_t)(seed >> 24);
        return d;
    };
    const auto encrypted = spread(game, 0x4000, 0x4800);
    refused(encrypted, "encrypted", "encrypted");
    std::string error;
    CHECK(NdsConsole::Open(with(encrypted, 0x0C, 0x23232323), {}, {}, error), "homebrew's game code: %s", error.c_str());
    // homebrew may have its code right there, under its own game code or a made-up one, and be short
    for (const uint32_t gameCode : { 0x23232323u, 0x4541525Au })
        for (const uint32_t size : { 0x900u, 0u })
        {
            auto c = NdsConsole::Open(with(MakeRom("cpu", 0x4000, size), 0x0C, gameCode), {}, {}, error);
            CHECK(c && RunUntilDone(*c) && Result(*c, 0) == kCpuAnswers[0], "code at 0x4000, %08x, size %x: %s", gameCode, size, error.c_str());
        }
    refused(with(rom, 0x10, 0x00030000), "DSi", "DSi only");
    refused(with(rom, 0x20, 0xFFFFFE00), "damaged", "offset that wraps round");
    refused(with(rom, 0x20, 0x1FFFC), "damaged", "program past the end");
    refused(with(rom, 0x2C, 0xFFFFFFFF), "damaged", "huge program");
    refused(with(rom, 0x2C, 0x7FFFFFFF), "damaged", "large program");
    refused(with(rom, 0x28, 0x04000000), "damaged", "program over the hardware registers");
    refused(with(rom, 0x24, 0x08000000), "damaged", "start outside the program's memory");
    refused(with(rom, 0x30, 0x20001), "damaged", "second program's offset");
    refused(with(rom, 0x38, 0x03810000), "damaged", "second program's address");
    // a sound header around random code must not take the test down with it
    for (int n = 0; n < 40; n++)
    {
        const auto d = spread(rom, 0x200, rom.size());
        if (auto c = NdsConsole::Open(d, {}, {}, error))
            for (int i = 0; i < 3; i++) c->Run({});
    }
}

// ---- the family, with a made-up host
struct Host
{
    RaHost table = {};
    std::mutex lock;
    fs::path folder;
    std::atomic<int> pictures{ 0 };
    int soundFrames = 0, warnings = 0, infos = 0;
    std::atomic<int> lateLines{ 0 };  // melonDS's lines after the games were over
    bool shapeOk = true;
    uint32_t upper = 0, lower = 0;   // the last picture's first pixel on each screen
    std::atomic<uint32_t> buttons{ 0 };
    std::atomic<bool> finger{ false }, hover{ false };   // (hover: the mouse is there without a pressed button)
    float x = 0, y = 0;
    std::string saveMemory = "0";    // the settings
    const char* compiled = nullptr;
    std::string processors;          // what the log says about how the game's code runs
    std::function<void()> atPicture5;
};
static Host* s_host = nullptr;

static int HostPath(const RaHost*, RaPathKind, char* out, size_t size)
{
    const std::u8string p = s_host->folder.u8string();
    std::snprintf(out, size, "%s", (const char*)p.c_str());
    return RA_OK;
}
static int HostPresent(const RaHost*, const RaFrame* f)
{
    s_host->shapeOk &= f->struct_size == sizeof(RaFrame) && f->kind == RA_FRAME_CPU_BGRA8 && f->width == 256 && f->height == 384 && f->pitch == 1024 && f->pixels;
    s_host->upper = ((const uint32_t*)f->pixels)[0];
    s_host->lower = ((const uint32_t*)f->pixels)[256 * 192];
    if (++s_host->pictures == 5 && s_host->atPicture5) s_host->atPicture5();
    return RA_OK;
}
static int HostSound(const RaHost*, const RaAudioBlock* b)
{
    s_host->shapeOk &= b->format == RA_SAMPLES_S16 && b->channels == 2 && b->rate == 48000;
    s_host->soundFrames += (int)b->frames;
    return RA_OK;
}
static int HostPad(const RaHost*, uint32_t port, RaPad* p)
{
    p->connected = port == 0;
    p->buttons = (uint16_t)s_host->buttons;
    return RA_OK;
}
static int HostPointer(const RaHost*, uint32_t, RaPointer* p)
{
    p->valid = 1;
    p->x = s_host->x, p->y = s_host->y;
    p->buttons = s_host->hover ? 2 | 4 : s_host->finger ? 1 : 0;   // (and the other two buttons aren't a finger)
    return RA_OK;
}
static void HostLog(const RaHost*, RaLogLevel level, const char*, const char* text)
{
    std::lock_guard g(s_host->lock);
    if (level >= RA_LOG_ERROR) std::printf("  log: %s\n", text);
    if (!std::strncmp(text, "processors: ", 12)) s_host->processors = text + 12;
}
static const char* HostSetting(const RaHost*, const char* key)
{
    return !std::strcmp(key, "nds.save_memory") ? s_host->saveMemory.c_str() : !std::strcmp(key, "nds.compiled") ? s_host->compiled : nullptr;
}
static void HostNotice(const RaHost*, RaNoticeKind kind, const char*, const char*) { (kind == RA_NOTICE_INFO ? s_host->infos : s_host->warnings)++; }

static void SetEnv(const char* name, const char* value)
{
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

static void FillTable(RaHost& t)
{
    t.struct_size = sizeof(RaHost);
    t.abi = RA_FAMILY_ABI;
    t.path = HostPath;
    t.present = HostPresent;
    t.audio_push = HostSound;
    t.pad = HostPad;
    t.pointer = HostPointer;
    t.log = HostLog;
    t.notice = HostNotice;
    t.setting = HostSetting;
}

// Plays the game file in the current folder, as fast as it goes, until this program is ended (Family's second self)
static int PlayOn()
{
    Host host;
    s_host = &host;
    host.folder = fs::current_path();
    host.saveMemory = "8192";
    FillTable(host.table);
    SetEnv("RECOMP_NDS_CLOCK", "fixed");
    SetEnv("RECOMP_NDS_FAST", "1");
    SetEnv("RECOMP_NDS_PICTURES", "0");
    const std::u8string dir = host.folder.u8string();
    RaGameInfo info = {};
    info.struct_size = sizeof(info);
    info.game_id = "ZRAE";
    info.console = "nds";
    info.core = "core_nds";
    info.install_dir = (const char*)dir.c_str();
    info.disc_image = info.game_code_lib = "";
    char err[256] = {};
    const RaFamily* f = Nds_Family(RA_FAMILY_ABI);
    if (RaGame* g = f->open(&host.table, &info, err, sizeof(err))) f->start(g);
    return 1;
}

static void Family(const fs::path& folder)
{
#ifndef __APPLE__
    {   // a game's library that was cut short: refused with a reason, and nothing of it is touched
        std::string error;
        const fs::path half = folder / "half.lib";
        CHECK(HalfLibrary(half), "half a library");
        const std::u8string name = half.u8string();
        CHECK(!NdsGameLibrary::Load(std::string(name.begin(), name.end()), error) && error.find("damaged (part of the file is missing)") != std::string::npos,
              "half a library: \"%s\"", error.c_str());
    }
#endif
    CHECK(!Nds_Family(RA_FAMILY_ABI + 1), "a newer host was accepted");
    const RaFamily* f = Nds_Family(RA_FAMILY_ABI);
    CHECK(f, "no family");
    if (!f) return;
    Host host;
    s_host = &host;
    host.folder = folder;
    FillTable(host.table);

    const std::u8string dir = folder.u8string();
    RaGameInfo info = {};
    info.struct_size = sizeof(info);
    info.game_id = "ZRAE";
    info.console = "nds";
    info.core = "core_nds";
    info.install_dir = (const char*)dir.c_str();
    info.disc_image = info.game_code_lib = "";
    CHECK(f->probe(&host.table, &info) == 1, "not recognised");
    RaGameInfo wii = info;
    wii.console = "wii", wii.core = "core_gc_wii";
    CHECK(f->probe(&host.table, &wii) == 0, "took a Wii game");

    char err[256] = {};
    CHECK(!f->open(&host.table, &info, err, sizeof(err)) && err[0], "a missing file was opened");
    const auto put = [&](const char* name) {
        const auto rom = MakeRom(name);
        std::ofstream(folder / "game.nds", std::ios::binary).write((const char*)rom.data(), (std::streamsize)rom.size());
    };

    // at the console's own speed, with a pause
    SetEnv("RECOMP_NDS_CLOCK", "fixed");
    put("input");
    RaGame* g = f->open(&host.table, &info, err, sizeof(err));
    CHECK(g, "%s", err);
    if (!g) return;
    CHECK(f->state(g) == RA_STATE_STARTING, "state before the start");
    const auto t0 = std::chrono::steady_clock::now();
    std::thread run([&] { f->start(g); });
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    CHECK(f->state(g) == RA_STATE_RUNNING, "not running");
    f->pause(g, 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    const int held = host.pictures;
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    CHECK(host.pictures == held && f->state(g) == RA_STATE_PAUSED, "the pause doesn't hold");
    f->pause(g, 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    f->reset(g);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    f->stop(g);
    run.join();
    const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    // (an upper limit only: a slow or busy PC may well make fewer)
    CHECK(host.pictures > 0 && host.pictures <= (int)(s * 60) + 2, "%d pictures in %.2f s: too fast", host.pictures.load(), s);
    CHECK(host.soundFrames > 0 && host.shapeOk, "%d sound frames", host.soundFrames);

    SetEnv("RECOMP_NDS_FAST", "1");
    put("save");
    {
        // The game's code, a library that is there (here one that can't be loaded): it isn't looked at unless the player
        // has asked for compiled code, and then the game plays all the same
        const fs::path code = folder / "code.bin";
        std::ofstream(code) << "no library";
        const std::u8string name = code.u8string();
        info.game_code_lib = (const char*)name.c_str();
        SetEnv("RECOMP_NDS_PICTURES", "2");
        const std::pair<const char*, const char*> cases[] = { { nullptr, "interpreted (as its settings say)" }, { "0", "interpreted (as its settings say)" }, { "1", "interpreted: The game's code " } };
        for (const auto& [setting, says] : cases)
        {
            host.compiled = setting, host.processors.clear();
            RaGame* one = f->open(&host.table, &info, err, sizeof(err));
            CHECK(one && host.processors.rfind(says, 0) == 0, "compiled = %s: \"%s\" %s", setting ? setting : "(none)", host.processors.c_str(), err);
            if (one) f->start(one);
        }
        info.game_code_lib = "";
        CHECK((g = f->open(&host.table, &info, err, sizeof(err))) && host.processors == "interpreted (the game's code isn't built)", "not built: \"%s\"", host.processors.c_str());
        if (g) f->start(g);
        host.compiled = nullptr;
        fs::remove(code);
    }
    const auto onDisk = [&](const fs::path& p) {
        std::ifstream in(p, std::ios::binary);
        return std::vector<uint8_t>{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
    };
    const auto put2 = [&](const fs::path& p, const std::vector<uint8_t>& d) { std::ofstream(p, std::ios::binary).write((const char*)d.data(), (std::streamsize)d.size()); };
    const auto play = [&](const char* pictures = "120") -> bool {
        SetEnv("RECOMP_NDS_PICTURES", pictures);
        host.warnings = host.infos = 0, host.pictures = 0;
        g = f->open(&host.table, &info, err, sizeof(err));
        if (g) f->start(g);
        return g != nullptr;
    };
    const fs::path sav = folder / "ZRAE.sav", notes = folder / "ZRAE.sav.notes";
    const auto copies = [&] {   // the dated ones of the save
        std::vector<fs::path> c;
        for (const auto& e : fs::directory_iterator(folder))
            if (const std::string n = e.path().filename().string(); n.rfind("ZRAE.sav.2", 0) == 0) c.push_back(e.path());
        return c;
    };
    const auto clear = [&] {
        for (const auto& c : copies()) fs::remove(c);
        fs::remove(sav), fs::remove(notes);
        std::vector<fs::path> old;
        for (const auto& e : fs::directory_iterator(folder))
            if (e.path().filename().string().rfind("ZRAE.sav.notes.", 0) == 0) old.push_back(e.path());
        for (const auto& o : old) fs::remove(o);
    };
    clear();
    // a new game that says too little about its save memory: the notes alone; the player quits right after saving. At
    // the next start it reads what it wrote: that is enough, and the save is written. Then he chooses the kind
    CHECK(play("5") && !fs::exists(sav) && fs::exists(notes) && host.warnings == 0, "a new game: %d notices, %s", host.warnings, err);
    CHECK(play() && onDisk(sav).size() == 8192 && onDisk(sav)[0x40] == 0x35 && host.warnings == 0 && host.infos == 1, "clear at the second start: %d notices, %d informations", host.warnings, host.infos);
    host.saveMemory = "8192";
    CHECK(play() && onDisk(sav).size() == 8192 && onDisk(sav)[0x40] == 0x36 && onDisk(sav)[0x41] == 0x12 && host.warnings == 0, "the kind chosen: %d notices", host.warnings);
    CHECK(play("5") && onDisk(sav)[0x40] == 0x37 && copies().empty(), "RecompArch's own save was copied, or not written at the end");
    // back to automatic. This save could be one of 512 bytes that somebody filled up, and nothing rules it out: it stays
    // as it is, and the game goes on from the notes
    host.saveMemory = "0";
    auto old = onDisk(sav);
    CHECK(play() && onDisk(sav) == old && host.warnings == 1 && play() && onDisk(sav) == old, "a save that isn't clear was written");
    host.saveMemory = "8192";
    CHECK(play() && onDisk(sav)[0x40] == 0x3A && copies().size() == 1 && onDisk(copies()[0]) == old, "%02x after the choice, %zu copies", onDisk(sav)[0x40], copies().size());
    host.saveMemory = "0";
    // a save from elsewhere: believed, copied once before the first write; again when another one is put in its place, or
    // when it changes while the game is played
    for (int round = 0; round < 2; round++)
    {
        clear();
        old.resize(64 << 10);
        for (size_t i = 0; i < old.size(); i++) old[i] = (uint8_t)(i * 7 + i / 251 + round);
        put2(sav, old);
        const auto is = [&](int plus) { auto want = old; want[0x40] = (uint8_t)(old[0x40] + plus); return onDisk(sav) == want; };
        CHECK(play() && is(1) && host.warnings == 0 && copies().size() == 1 && onDisk(copies()[0]) == old, "a save from elsewhere: %zu copies", copies().size());
        CHECK(play() && is(2) && copies().size() == 1, "the second start: %zu copies", copies().size());
        const std::vector<uint8_t> other(old.rbegin(), old.rend());
        if (round) put2(sav, other);
        else host.atPicture5 = [&] { put2(sav, other); };
        CHECK(play() && copies().size() == 2 && (onDisk(copies()[0]) == other || onDisk(copies()[1]) == other), "changed elsewhere: %zu copies", copies().size());
        CHECK(host.warnings == !round && (round || is(3)), "changed while the game is played: %d notices", host.warnings);
        host.atPicture5 = nullptr;
    }
    // written back unchanged at its first start, or recognised and not written: still somebody else's, so copied
    clear();
    put2(sav, old);
    put2(notes, NdsSaveChip(old).Notes(old));
    CHECK(play() && onDisk(sav)[0x40] == (uint8_t)(old[0x40] + 1) && copies().size() == 1 && onDisk(copies()[0]) == old, "a save from elsewhere at its second start: %zu copies", copies().size());
    CHECK(play() && copies().size() == 1, "its third start: %zu copies", copies().size());
    clear();
    // one that may have been filled up, and one of no known size: untouched
    for (const size_t size : { 512 << 10, 70000 })
    {
        old.assign(size, 0x5A);
        put2(sav, old);
        CHECK(play() == (size != 70000) && onDisk(sav) == old && copies().empty(), "a save of %zu bytes: %s", size, err);
        CHECK(host.warnings == (size == 512 << 10), "a save of %zu bytes: %d notices", size, host.warnings);
    }
    clear();
    host.saveMemory = "8192";
#ifndef _WIN32
    // no room: the old save stays whole, nothing half-written is left, and it is said once
    old.assign(8192, 0xFF), old[1] = 1;
    put2(sav, old);
    rlimit room{};
    getrlimit(RLIMIT_FSIZE, &room);
    const rlimit little{ 4096, room.rlim_max };
    std::signal(SIGXFSZ, SIG_IGN);
    setrlimit(RLIMIT_FSIZE, &little);
    const bool played = play();
    setrlimit(RLIMIT_FSIZE, &room);
    CHECK(played && onDisk(sav) == old && host.warnings == 1, "no room: %d notices", host.warnings);
    for (const auto& e : fs::directory_iterator(folder)) CHECK(e.path().extension() != ".new", "left behind: %s", e.path().filename().string().c_str());
    CHECK(copies().empty(), "a copy without room");
    clear();
#endif
    put2(sav, {});
    CHECK(!play() && std::strstr(err, "is empty"), "an empty save: \"%s\"", err);
    // a folder where a file should be is an answer, not the end of the program; what can't be written leaves nothing behind
    fs::remove(sav), fs::create_directory(sav);
    CHECK(!play() && std::strstr(err, "can't be read"), "a folder as the save: \"%s\"", err);
    fs::remove(sav), fs::remove(folder / "game.nds"), fs::create_directory(folder / "game.nds");
    CHECK(!play() && std::strstr(err, "can't be read"), "a folder as the game: \"%s\"", err);
    fs::remove(folder / "game.nds");
    put("save");
#ifndef _WIN32
    // a link stays a link, and the file it leads to gets the save
    fs::create_directory(folder / "far");
    put2(folder / "far" / "x.sav", std::vector<uint8_t>(8192, 0xFF));
    fs::create_symlink(fs::path("far") / "x.sav", sav);
    CHECK(play() && fs::is_symlink(sav) && onDisk(folder / "far" / "x.sav")[0x40] == 0x34, "a save that is a link");
    // (something of that name that leads elsewhere isn't written through)
    fs::create_symlink(fs::path("x.sav"), folder / "far" / "x.sav.new");
    CHECK(play() && fs::is_symlink(sav) && !fs::is_symlink(folder / "far" / "x.sav") && onDisk(sav)[0x40] == 0x35, "a link in the way");
    clear(), fs::remove_all(folder / "far");
#endif
    {
        // A game that leaves its save memory alone in this start: what an earlier one left in the notes gets into the
        // save all the same, as soon as the kind is known
        auto quiet = MakeRom("cpu", 0x4000, 0x900);
        Put(quiet, 0x0C, 0x4541525A);   // (the game code of a cartridge)
        put2(folder / "game.nds", quiet);
        const auto send = [](NdsSaveChip& chip, const std::vector<uint8_t>& bytes) {
            chip.Select();
            for (const uint8_t v : bytes) chip.Transfer(v);
            chip.Release();
        };
        clear();
        NdsSaveChip small({});
        send(small, { 6 }), send(small, { 2, 0, 0x40, 1, 2, 3, 4 });
        put2(notes, small.Notes({}));
        host.saveMemory = "0";
        CHECK(play() && !fs::exists(sav) && host.warnings == 1, "a game that only waits: %d notices, %s", host.warnings, err);
        host.saveMemory = "8192";
        CHECK(play() && onDisk(sav).size() == 8192 && onDisk(sav)[0x40] == 1 && onDisk(sav)[0x43] == 4 && !host.warnings && !host.infos, "known only by the player's choice: %zu bytes", onDisk(sav).size());
        // A guess that is wrong and can't be known to be: records of 15 bytes on a 128 KB chip. Said once; everything is
        // right when the player chooses the kind, and the save of the wrong one is kept
        clear();
        host.saveMemory = "0";
        NdsSaveChip guess({});
        std::vector<uint8_t> real(128 << 10, 0xFF);
        for (int i = 1; i < 40 && !guess.Sure(); i++)
        {
            const uint32_t at = (uint32_t)(i * 37 % 500) * 15;
            std::vector<uint8_t> w{ 2, 0, (uint8_t)(at >> 8), (uint8_t)at };
            for (int k = 0; k < 15; k++) w.push_back(real[at + k] = (uint8_t)(i * 16 + k));
            send(guess, { 6 }), send(guess, w);
        }
        CHECK(guess.Sure() && guess.New() && guess.File().size() == 8192, "the wrong guess isn't one: %zu bytes", guess.File().size());
        put2(notes, guess.Notes({}));
        CHECK(play() && onDisk(sav) == guess.File() && host.infos == 1 && !host.warnings, "a guess: said %d times", host.infos);
        CHECK(play() && onDisk(sav) == guess.File() && host.infos == 0 && !host.warnings && copies().empty(), "a guess, the next start: said %d times", host.infos);
        host.saveMemory = "131072";
        CHECK(play() && onDisk(sav) == real && copies().size() == 1 && onDisk(copies()[0]) == guess.File(), "a wrong guess put right: %zu bytes, %zu copies", onDisk(sav).size(), copies().size());
        CHECK(play() && onDisk(sav) == real && copies().size() == 1, "and once more: %zu copies", copies().size());
        {
            // A kind that is taken for right but isn't certain, a game that gets something else than another kind would
            // give it, and saves: what was there is kept, he is told, and it can be put back
            clear();
            put("save");
            host.saveMemory = "0";
            NdsSaveChip wide({});
            for (int i = 0; i < 24; i++)
            {
                std::vector<uint8_t> w{ 2, 1, (uint8_t)(i * 3), (uint8_t)(i ? 0 : 7) };
                for (int k = 0; k < 16; k++) w.push_back((uint8_t)(i * 5 + k * k + 1));
                send(wide, { 6 }), send(wide, w);
            }
            send(wide, { 6 }), send(wide, { 2, 0, 0x40, 0, 9 }), send(wide, { 6 }), send(wide, { 2, 0, 0x40, 0x44, 0x33, 0x22, 0x11 });
            CHECK(wide.Sure() && !wide.Certain() && wide.File().size() == 128 << 10, "not what this needs: %zu bytes", wide.File().size());
            put2(sav, wide.File());
            put2(notes, wide.Notes(wide.File(), true));
            CHECK(play() && host.warnings == 1, "saved over what it may have misread: %d notices", host.warnings);
            std::vector<fs::path> kept;
            for (const auto& e : fs::directory_iterator(folder))
                if (e.path().filename().string().rfind("ZRAE.sav.notes.2", 0) == 0) kept.push_back(e.path());
            CHECK(kept.size() == 1, "%zu notes kept", kept.size());
            // (as the notice says)
            fs::remove(sav);
            if (!kept.empty()) fs::remove(notes), fs::rename(kept[0], notes);
            host.saveMemory = "8192";
            put2(folder / "game.nds", quiet);
            CHECK(play() && onDisk(sav).size() == 8192 && onDisk(sav)[0x40] == 0x44 && onDisk(sav)[0x43] == 0x11, "put back: %zu bytes, %02x", onDisk(sav).size(), onDisk(sav).size() > 0x40 ? onDisk(sav)[0x40] : 0);
        }
        // (and only once, though the file is written again while it is still a guess)
        clear();
        host.saveMemory = "0";
        put2(notes, guess.Notes({}));
        CHECK(play() && host.infos == 1, "a guess, again: said %d times", host.infos);
        put("save");
        CHECK(play() && onDisk(sav) != guess.File() && host.infos == 0 && !host.warnings, "a guess, written again: said %d times", host.infos);
    }
#ifndef _WIN32
    const std::string longId(300, 'x');   // (a name no file can have: the question itself fails)
    RaGameInfo odd = info;
    odd.game_id = longId.c_str();
    CHECK(!f->open(&host.table, &odd, err, sizeof(err)) && std::strstr(err, "can't be looked for"), "a failed question: \"%s\"", err);
#endif
    {
        // A cartridge whose save is a flash chip of 32 MB. The program changes it once a start, by a write or by erasing a sector
        clear();
        put("flash");
        host.saveMemory = "0";
        const auto word = [](const std::vector<uint8_t>& d, size_t at) { return d.size() == 32 << 20 ? (uint32_t)d[at] | (uint32_t)d[at + 1] << 8 | (uint32_t)d[at + 2] << 16 | (uint32_t)d[at + 3] << 24 : 0u; };
        const auto keptNotes = [&] {
            size_t n = 0;
            for (const auto& e : fs::directory_iterator(folder)) n += e.path().filename().string().rfind("ZRAE.sav.notes.2", 0) == 0;
            return n;
        };
        const auto is = [&](uint32_t value) { const auto d = onDisk(sav); return word(d, 0x11000) == value && word(d, 0x30000) == 0x5AFE; };
        CHECK(play() && is(0x1234) && copies().empty() && !host.warnings && !host.infos, "a new chip: %zu bytes, %d notices, %s", onDisk(sav).size(), host.warnings, err);
        const auto first = onDisk(sav), firstNotes = onDisk(notes);
        CHECK(play() && is(0x1235) && copies().empty(), "a write to the chip isn't saved: %x", word(onDisk(sav), 0x11000));
        const auto second = onDisk(sav), secondNotes = onDisk(notes);
        if (first.size() != 32 << 20 || second.size() != first.size()) return;   // (the rest needs both; it has failed already)
        CHECK(play() && is(0xFFFFFFFF) && copies().empty(), "an erased sector isn't saved: %x", word(onDisk(sav), 0x11000));
        // ended while it saved, before or after the new save was put in its place: its own save all the same, and no copy of it
        auto both = secondNotes;
        both.insert(both.end(), firstNotes.begin(), firstNotes.end());
        for (const auto* there : { &first, &second })
        {
            put2(sav, *there), put2(notes, both);
            CHECK(play() && is(there == &first ? 0x1235 : 0xFFFFFFFF) && copies().empty() && onDisk(notes).size() == firstNotes.size(), "ended while it saved: %zu copies", copies().size());
        }
#ifndef _WIN32
        // (and this is what lies there then: no room for the save, but for the notes)
        put2(sav, first), put2(notes, firstNotes);
        rlimit all{};
        getrlimit(RLIMIT_FSIZE, &all);
        const rlimit few{ 4096, all.rlim_max };
        std::signal(SIGXFSZ, SIG_IGN);
        setrlimit(RLIMIT_FSIZE, &few);
        const bool played = play();
        setrlimit(RLIMIT_FSIZE, &all);
        CHECK(played && onDisk(sav) == first && onDisk(notes) == both, "the notes while the save is written: %zu bytes", onDisk(notes).size());
#endif
        // ended while it wrote its first save: only the notes are there
        fs::remove(sav), put2(notes, firstNotes);
        CHECK(play() && is(0x1234) && copies().empty() && keptNotes() == 0, "ended before its first save: %zu notes kept", keptNotes());
        // one from elsewhere is still kept, once
        auto other = first;
        other[5] = 9;
        put2(sav, other);
        CHECK(play() && is(0x1235) && copies().size() == 1 && onDisk(copies()[0]) == other, "a chip from elsewhere: %zu copies", copies().size());
        CHECK(play() && copies().size() == 1, "its second start: %zu copies", copies().size());
    }
    clear();
    host.saveMemory = "8192";
    host.warnings = 0;
    {
        // stopped at 24 random moments of its first pictures, in which it saves: the save is there and whole when stop comes back.
        // Each start adds 1, or nothing when it was stopped before that; a reset (every third time) adds one more
        SetEnv("RECOMP_NDS_PICTURES", "0");
        std::mt19937 random(std::random_device{}());
        put("save");
        uint32_t before = 0x1233, wrong = 0;
        for (int i = 0; i < 24; i++)
        {
            SetEnv("RECOMP_NDS_FAST", i % 2 ? "1" : "0");
            g = f->open(&host.table, &info, err, sizeof(err));
            CHECK(g, "%s", err);
            if (!g) return;
            std::thread play2([&] { f->start(g); });
            std::this_thread::sleep_for(std::chrono::microseconds(random() % 150000));
            if (i % 3 == 0) f->reset(g);
            if (i % 4 == 0) f->pause(g, 1);
            wrong += f->stop(g) != RA_OK;
            const auto now = onDisk(sav);
            play2.join();
            wrong += onDisk(sav) != now;
            if (now.empty()) continue;   // (stopped before the first one)
            uint32_t v = 0;
            for (int k = 0; k < 4; k++) v |= (uint32_t)now[0x40 + k] << (8 * k);
            wrong += now.size() != 8192 || v < before || v > before + 2;
            before = v;
        }
        CHECK(!wrong && before > 0x1233, "stopped at random moments: %u wrong, %x at the end", wrong, before);
        CHECK(host.warnings == 0, "stopped at random moments: %d notices", host.warnings);

        // a program that never leaves its save memory alone: written after 20 seconds of its time, and once more at the end
        clear();
        SetEnv("RECOMP_NDS_FAST", "1");
        put("busy");
        const auto counted = [&] {
            const auto d = onDisk(sav);
            return d.size() == 8192 ? (uint32_t)d[0x40] | (uint32_t)d[0x41] << 8 | (uint32_t)d[0x42] << 16 | (uint32_t)d[0x43] << 24 : 0xFFFFFFFFu;
        };
        host.pictures = 0;
        g = f->open(&host.table, &info, err, sizeof(err));
        CHECK(g, "%s", err);
        if (!g) return;
        std::thread play2([&] { f->start(g); });
        for (int i = 0; i < 60000 && !fs::exists(sav); i++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        const int first = host.pictures;
        const uint32_t then = counted();
        CHECK(first >= 1190 && then != 0xFFFFFFFFu, "a save memory that never rests: on the disk at picture %d", first);
        for (int i = 0; i < 60000 && host.pictures < first + 20; i++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        CHECK(f->stop(g) == RA_OK && counted() != 0xFFFFFFFFu && counted() > then, "and once more at the end: %u, then %u", then, counted());
        play2.join();
        CHECK(host.warnings == 0, "a save memory that never rests: %d notices", host.warnings);

        // the saving program in a second process that is ended by force, 24 times: every other time as soon as its save is there, else at
        // any moment before or after that. Always a whole save, the one from before or the one after it
        clear();
        put("save");
        uint32_t last = 0x1233, wrong_ones = 0, newer = 0;
        int took = 100;   // milliseconds from a start to its save
        for (int i = 0; i < 24; i++)
        {
            const auto t0 = std::chrono::steady_clock::now();
            const auto since = [&] { return (int)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count(); };
            SecondSelf p("--play", folder);
            if (i % 2) std::this_thread::sleep_for(std::chrono::microseconds(random() % (1 + took * 1500)));
            else
            {
                const auto there = [&] { return counted() != 0xFFFFFFFFu && counted() > last; };
                while (since() < 60000 && p.Runs() && !there()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                took = since();
            }
            CHECK(p.Runs(), "ended by force: it had ended itself");
            p.End();
            const uint32_t now = counted();
            wrong_ones += now != last && now != last + 1;
            wrong_ones += i % 2 == 0 && now != last + 1;
            newer += now == last + 1;
            last = now;
        }
        CHECK(!wrong_ones && newer >= 12, "ended by force 24 times: %u wrong, %u new saves", wrong_ones, newer);

        // a full disk, and another program that has the save open: the old save stays, he is told once; the second one is used later
        clear();
        CHECK(play("60"), "%s", err);
        const auto first_save = onDisk(sav);
        g_saveFileFailClose = [](const fs::path&) { return true; };
        CHECK(play("60") && onDisk(sav) == first_save && host.warnings == 1, "a full disk: %d notices", host.warnings);
        g_saveFileFailClose = nullptr;
        g_saveFileFailRename = [](const fs::path&, const fs::path& to) { return to.extension() == ".sav"; };
        CHECK(play("60") && onDisk(sav) == first_save && host.warnings == 1, "a save that another program has open: %d notices", host.warnings);
        CHECK(!play("60") && std::strstr(err, "Another program"), "still open at the next start: \"%s\"", err);
        g_saveFileFailRename = nullptr;
        CHECK(play("60") && host.warnings == 1 && onDisk(sav).size() == 8192 && onDisk(sav)[0x40] == (uint8_t)(first_save[0x40] + 2),
              "the blocked save is used at the next start: %d notices, %02x after %02x", host.warnings, onDisk(sav)[0x40], first_save[0x40]);
        host.warnings = 0;
    }
    clear();
    host.saveMemory = "0";

    // every button of the pad, and the finger where the pointer is, reach the program
    SetEnv("RECOMP_NDS_PICTURES", "10");
    put("input");
    const std::pair<uint32_t, uint32_t> kPad[] = {
        { 0x1000, NdsConsole::kA }, { 0x2000, NdsConsole::kB }, { 0x4000, NdsConsole::kX }, { 0x8000, NdsConsole::kY },
        { 0x0100, NdsConsole::kL }, { 0x0200, NdsConsole::kR }, { 0x0010, NdsConsole::kStart }, { 0x0020, NdsConsole::kSelect },
        { 0x0001, NdsConsole::kUp }, { 0x0002, NdsConsole::kDown }, { 0x0004, NdsConsole::kLeft }, { 0x0008, NdsConsole::kRight },
        { 0x000C, 0 }, { 0x0003, 0 },   // (both ways at once: neither)
    };
    for (const auto& [pad, want] : kPad)
    {
        host.buttons = pad;
        g = f->open(&host.table, &info, err, sizeof(err));
        CHECK(g, "%s", err);
        if (!g) return;
        f->start(g);
        CHECK(Shown(host.upper) == want && Shown(host.lower) == 0, "pad %04x shows %04x, %04x", pad, Shown(host.upper), Shown(host.lower));
    }
    host.buttons = 0;
    host.finger = true;
    for (const bool lowerHalf : { true, false })
    {
        host.x = (100.5f / 256) * 2 - 1, host.y = (lowerHalf ? -1.0f : 1.0f) * (50.5f / 192);
        auto direct = Start("input");
        NdsConsole::Input in;
        in.touching = lowerHalf;
        in.touchX = 100, in.touchY = 50;
        for (int i = 0; i < 10; i++) direct->Run(in);
        g = f->open(&host.table, &info, err, sizeof(err));
        CHECK(g, "%s", err);
        if (!g) return;
        f->start(g);
        CHECK(Shown(host.lower) == Shown(direct->Picture()[256 * 192]) && (Shown(host.lower) != 0) == lowerHalf, "the finger shows %04x", Shown(host.lower));
    }
    host.hover = true;
    host.y = -0.25f;
    g = f->open(&host.table, &info, err, sizeof(err));
    CHECK(g, "%s", err);
    if (!g) return;
    f->start(g);
    CHECK(Shown(host.lower) == 0, "the mouse without its left button shows %04x", Shown(host.lower));
    host.hover = false;
    CHECK(host.warnings == 0, "%d notices", host.warnings);
    // Once its games are over, melonDS's lines don't go to the host any more: it may have let its table go.
    // (They did: the next part's consoles called this host's log after Family() had returned, which jumped
    // into the old stack on Windows.)
    host.table.log = [](const RaHost*, RaLogLevel, const char*, const char*) { s_host->lateLines++; };
    {
        auto late = Start("input");
        CHECK(late && host.lateLines == 0, "%d lines of melonDS reached the host after its games were over", host.lateLines.load());
    }
    s_host = nullptr;   // (the games are left as they are: a family has no close, the program ends)
}

// view_test.cpp: melonDS's objects as a game's library sees them
std::string NdsViewCheck();
bool NdsViewWrite(const fs::path& file);
fs::path NdsViewFile();

static void LibraryView()
{
    const std::string wrong = NdsViewCheck();
    CHECK(wrong.empty(), "%s", wrong.c_str());
}

// A folder of this run's own under `base`: a new name each time, made with create_directory, which
// fails when the name is taken, so two runs at once (two test jobs, two checkouts) never share one.
// Empty when none could be made. `name` gives the name to try at each attempt (the test hands in its own).
static std::string RandomRunName(int)
{
    static std::atomic<uint32_t> s_count{ 0 };
    std::random_device random;
    char name[64];
    std::snprintf(name, sizeof(name), "recomparch_nds_test-%08x%08x-%u", (uint32_t)random(), (uint32_t)std::chrono::steady_clock::now().time_since_epoch().count(),
                  (uint32_t)s_count.fetch_add(1));
    return name;
}

static fs::path NewRunFolder(const fs::path& base, const std::function<std::string(int)>& name = RandomRunName)
{
    std::error_code ec;
    fs::create_directories(base, ec);
    for (int attempt = 0; attempt < 100; attempt++)
    {
        const fs::path p = base / name(attempt);
        if (fs::create_directory(p, ec) && !ec) return p;   // (false, and no folder of ours, when anything stands there)
    }
    return {};
}

// the run folders: each call a new one, also from several threads at once; a taken name is never handed out
static void RunFolders(const fs::path& base)
{
    std::vector<fs::path> made(16);
    std::vector<std::thread> threads;
    for (size_t i = 0; i < made.size(); i++) threads.emplace_back([&, i] { made[i] = NewRunFolder(base); });
    for (auto& t : threads) t.join();
    std::vector<fs::path> sorted = made;
    std::sort(sorted.begin(), sorted.end());
    CHECK(std::adjacent_find(sorted.begin(), sorted.end()) == sorted.end(), "two runs got the same folder");
    // (the same folder, not the same spelling: the temp folder comes with a separator at its end, or in 8.3 form)
    std::error_code ec;
    for (const auto& p : made)
        CHECK(!p.empty() && fs::is_directory(p) && fs::is_empty(p) && fs::equivalent(p.parent_path(), base, ec), "run folder \"%s\" in \"%s\"", p.string().c_str(), base.string().c_str());
    for (const auto& p : made) fs::remove(p, ec);

    // names already taken by a folder (another run's) and by a file are passed over, the next free one is used
    const fs::path own = NewRunFolder(base);
    CHECK(!own.empty(), "a folder to try names in");
    if (own.empty()) return;
    fs::create_directory(own / "taken", ec);
    std::ofstream(own / "takenfile") << "x";
    const auto names = [](int attempt) { return attempt == 0 ? std::string("taken") : attempt == 1 ? std::string("takenfile") : "free" + std::to_string(attempt); };
    const fs::path got = NewRunFolder(own, names);
    CHECK(got == own / "free2" && fs::is_directory(own / "taken") && fs::is_regular_file(own / "takenfile"), "taken names: got \"%s\"", got.string().c_str());
    CHECK(NewRunFolder(own, [](int) { return std::string("taken"); }).empty(), "a name that stays taken gives no folder");
    fs::remove_all(own, ec);   // (only what this part made)
}

int main(int argc, char** argv)
{
    if (argc == 2 && !std::strcmp(argv[1], "--play")) return PlayOn();
    // --write-view [file]: the view of this target, into the repository unless a file is named
    if (argc > 1 && !std::strcmp(argv[1], "--write-view"))
    {
        const fs::path file = argc > 2 ? fs::path(argv[2]) : NdsViewFile();
        const bool ok = NdsViewWrite(file);
        std::printf("%s %s\n", ok ? "written:" : "can't write", file.string().c_str());
        return ok ? 0 : 1;
    }
    const fs::path base = argc > 1 ? fs::path(argv[1]) : fs::temp_directory_path();
    const fs::path folder = NewRunFolder(base);
    if (folder.empty())
    {
        std::printf("no folder of its own could be made in \"%s\"\n", base.string().c_str());
        return 1;
    }
    std::error_code ec;
    const std::pair<const char*, std::function<void()>> parts[] = {
        { "run folders", [&] { RunFolders(base); } },
        { "answers", Answers }, { "pictures", Pictures }, { "buttons and touch", ButtonsAndTouch }, { "sound", SoundTone },
        { "same every time", SameEveryTime }, { "drawn beside", DrawnBeside }, { "saves", Saves }, { "save chip", SaveChip }, { "save sizes", SaveSizes }, { "car navigation", CarNavigation }, { "bad files", BadFiles },
        { "family", [&] { Family(folder); } }, { "library view", LibraryView },
#ifdef RECOMPARCH_NDS_TEST_CODE
        { "compiled code", CompiledCode }, { "game library", GameLibrary },
#endif
    };
    for (const auto& [name, part] : parts)
    {
        if (argc > 2 && std::strcmp(argv[2], name)) continue;   // (recomparch_nds_test <folder> "<part>": that part alone)
        const int before = s_failed;
        const auto t = std::chrono::steady_clock::now();
        part();
        std::printf("%-18s %s (%.1f s)\n", name, s_failed == before ? "ok" : "FAILED",
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count());
        std::fflush(stdout);
    }
    // this run's folder goes when all is right; after a failure it stays for a look and is named
    if (!s_failed) fs::remove_all(folder, ec);
    else std::printf("files of this run: %s\n", folder.string().c_str());
    std::printf("%d checks, %d failed\n", s_checks, s_failed);
    return s_failed ? 1 : 0;
}
