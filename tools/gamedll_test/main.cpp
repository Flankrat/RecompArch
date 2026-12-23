// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_gamedll_test: checks three things the program does for game code libraries, on
// made-up files in a temporary folder of its own and on chosen numbers:
//   stamp reader  runtime/cpu/game_dll_stamp.cpp GameDll_FileVariant, what the load check and
//                 "Build all" read a library's variant with (fma3 or plain) without loading it:
//                 one stamp (fma3, plain, no cpu: part), none, text that is not a stamp (no zero
//                 byte, no " lib:", too long), a stamp across the 1 MB block edge, two
//                 stamp-shaped strings in both orders (any naming fma3 wins), a stamp in a later
//                 block, a file that can't be opened
//   fused step    runtime/cpu/host_fma.h Recomp_FusedMultiplyAdd, the program's fma: the signs of
//                 zero results (a negative product too small for a double plus +0 is -0, as on
//                 the FMA3 instruction), on Windows also with the C library forced onto its
//                 software fma (_set_FMA3_enable(0), what a PC without FMA3 gets), plus ordinary
//                 results that must stay exactly the C library's
//   opening       runtime/cpu/game_library.cpp: a whole library opens; one that is empty, cut short at
//                 many places, ends in zeros, isn't a library, is made for another processor, or is
//                 changed inside its headers gives an error and the player's sentence, and none of
//                 them makes the check ask for much memory (operator new below says no to that). A
//                 library that needs another one: that one there, missing, damaged. Linux: a family's
//                 names go into the global scope, a game's code's don't. Windows: every load runs with
//                 this thread's "no system boxes" mode, which is as before afterwards; seen by a
//                 stand-in for LoadLibraryExW and, in real loads, by the sample library itself. NO BOX
//                 CAN COME from this test, also when the code it checks is broken: the whole process
//                 has them turned off first.
// Usage: recomparch_gamedll_test   (exit code 0 when every check passes)
#include "cpu/host_fma.h"
#include "cpu/game_dll_stamp.h"
#include "cpu/game_library.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <new>
#include <string>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#ifdef _WIN32
extern "C" int __cdecl _set_FMA3_enable(int);
#endif

namespace fs = std::filesystem;

static int s_failed = 0, s_checks = 0;
#define CHECK(cond)                                                                   \
    do {                                                                              \
        s_checks++;                                                                   \
        if (!(cond)) { s_failed++; printf("FAILED line %d: %s\n", __LINE__, #cond); } \
    } while (0)

// The program's memory, with a limit on one piece: a damaged header must not make the check ask for
// the gigabytes it names. (A limit here costs the test computer nothing, and works everywhere.)
static size_t s_largest = 0;
static constexpr size_t kMostAtOnce = 64u << 20;
void* operator new(size_t size)
{
    if (size > s_largest) s_largest = size;
    void* p = size <= kMostAtOnce ? std::malloc(size ? size : 1) : nullptr;
    if (!p) throw std::bad_alloc();
    return p;
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }

// a made-up library: filler bytes (0x90, not text), with these strings put at these offsets
struct Put { size_t at; std::string text; };
static fs::path s_base;
static int s_files = 0;
static fs::path Lib(size_t size, std::initializer_list<Put> puts)
{
    std::string data(size, '\x90');
    for (const Put& p : puts)
    {
        if (data.size() < p.at + p.text.size()) data.resize(p.at + p.text.size(), '\x90');
        std::memcpy(&data[p.at], p.text.data(), p.text.size());
    }
    fs::path file = s_base / ("lib" + std::to_string(++s_files) + ".dll");
    std::ofstream(file, std::ios::binary).write(data.data(), (std::streamsize)data.size());
    return file;
}
// a stamp as build_game_dll.py compiles it in: the text and its zero byte
static std::string Stamp(const std::string& cpu)
{
    std::string s = "gen:0123456789abcdef lib:fedcba9876543210";
    if (!cpu.empty()) s += " cpu:" + cpu;
    return s + std::string(1, '\0');
}

static uint64_t Bits(double d) { uint64_t u; std::memcpy(&u, &d, 8); return u; }
static double Dbl(uint64_t u) { double d; std::memcpy(&d, &u, 8); return d; }
// through volatile pointers, so the compiler can't work the results out itself
static double (*volatile s_fma)(double, double, double) = Recomp_FusedMultiplyAdd;
static double (*volatile s_libFma)(double, double, double) = static_cast<double (*)(double, double, double)>(std::fma);
static uint64_t F(uint64_t x, uint64_t y, uint64_t z) { return Bits(s_fma(Dbl(x), Dbl(y), Dbl(z))); }

static void FusedStep(const char* path)
{
    const uint64_t P0 = 0, N0 = 0x8000000000000000ull;
    const uint64_t ONE = 0x3FF0000000000000ull, MONE = 0xBFF0000000000000ull;
    const uint64_t TINY = 0x0000000000000001ull;          // the smallest double, 2^-1074
    const uint64_t SMALL = 0x2000000000000000ull;         // 2^-511: SMALL * SMALL = 2^-1022 (normal)
    const int before = s_failed;
    // the C1f review's case: a negative product far below the smallest double, plus +0
    CHECK(F(0x9ac31c243e48d37aull, 0x21436169651980b8ull, P0) == N0);
    // the same with other signs: the result's sign is the product's
    CHECK(F(0x1ac31c243e48d37aull, 0x21436169651980b8ull, P0) == P0);
    CHECK(F(0x9ac31c243e48d37aull, 0xa1436169651980b8ull, P0) == P0);
    CHECK(F(0x9ac31c243e48d37aull, 0x21436169651980b8ull, N0) == N0);
    CHECK(F(0x1ac31c243e48d37aull, 0x21436169651980b8ull, N0) == P0);
    // the smallest double times one half: a tie, rounds to even (zero), keeping the sign
    CHECK(F(TINY | N0, 0x3FE0000000000000ull, P0) == N0);
    CHECK(F(TINY, 0x3FE0000000000000ull, P0) == P0);
    // ... times three quarters: rounds up to the smallest double, not to zero
    CHECK(F(TINY | N0, 0x3FE8000000000000ull, P0) == (TINY | N0));
    // a zero multiplied: the sum of two zeros (+0 unless both are -0)
    CHECK(F(P0, MONE, P0) == P0);
    CHECK(F(N0, ONE, N0) == N0);
    CHECK(F(N0, ONE, P0) == P0);
    CHECK(F(P0, ONE, N0) == P0);
    // exact cancellation: +0
    CHECK(F(ONE, ONE, MONE) == P0);
    CHECK(F(MONE, ONE, ONE) == P0);
    // ordinary results: one rounding ((1 + 2^-30)^2 - 1 = 2^-29 + 2^-60 exactly; a separate
    // multiply would lose the 2^-60), and exactly the C library's
    CHECK(F(SMALL, SMALL, P0) == 0x0010000000000000ull);
    CHECK(F(0x3FF0000000400000ull, 0x3FF0000000400000ull, MONE) == 0x3E20000000200000ull);
    CHECK(F(ONE, ONE, ONE) == 0x4000000000000000ull);
    uint64_t s = 0x9E3779B97F4A7C15ull;
    auto next = [&s] { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; };
    for (int i = 0; i < 100000; i++)
    {
        double x = Dbl(next()), y = Dbl(next()), z = Dbl(next());
        double r = s_fma(x, y, z), l = s_libFma(x, y, z);
        if (std::isnan(r) && std::isnan(l)) continue;
        if (Bits(r) != Bits(l) && !(r == 0.0 && l == 0.0)) { CHECK(Bits(r) == Bits(l)); break; }
    }
    printf("fused step (%s): %s\n", path, s_failed == before ? "ok" : "FAILED");
}

// ---- opening a library
static fs::path Damaged(const std::string& data)
{
    fs::path file = s_base / ("damaged" + std::to_string(++s_files) + ".lib");
    std::ofstream(file, std::ios::binary).write(data.data(), (std::streamsize)data.size());
    return file;
}
// what is wrong with a file holding this; a check that ran out of memory counts as "nothing"
static LibraryFault FaultOf(const std::string& data)
{
    try { return GameLibrary_FileProblem(Damaged(data)); }
    catch (const std::bad_alloc&) { printf("  the check asked for %zu bytes\n", s_largest); return {}; }
}
static bool Has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

#ifdef _WIN32
static DWORD s_modeSeen = 0;
static unsigned long s_flagsSeen = 0, s_errorGiven = 0;
static void* LoadStandIn(const wchar_t*, unsigned long flags)
{
    s_modeSeen = GetThreadErrorMode();
    s_flagsSeen = flags;
    SetLastError(s_errorGiven);
    return s_errorGiven ? nullptr : (void*)1;
}
#endif

static void Opening()
{
    const int before = s_failed;
    std::string whole;
    {
        std::ifstream f(fs::path(RECOMP_SAMPLE_LIBRARY), std::ios::binary);
        whole.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }
    CHECK(whole.size() > 1024);   // (tools/gamedll_test/sample.cpp, built with this test)
    if (whole.size() <= 1024) return;

    // a whole one opens, both ways, and its function answers
    for (LibraryUse use : { LibraryUse::GameCode, LibraryUse::Family })
    {
        const fs::path file = Damaged(whole);
        CHECK(!GameLibrary_FileProblem(file));
        LibraryOpened r = GameLibrary_Open(file, use);
        CHECK(r.handle && r.problem == LibraryProblem::None && r.detail.empty());
        if (!r.handle) { printf("  %s\n", r.detail.c_str()); continue; }
        using Fn = int (*)();
#ifdef _WIN32
        Fn fn = (Fn)GetProcAddress((HMODULE)r.handle, "RecompSample_Answer");
        CHECK(fn && fn() == 42);
        // the real load ran in the quiet mode, not only the stand-in's below
        using ModeFn = unsigned long (*)();
        ModeFn mode = (ModeFn)GetProcAddress((HMODULE)r.handle, "RecompSample_ModeAtLoad");
        CHECK(mode && (mode() & SEM_FAILCRITICALERRORS));
        CHECK(GetThreadErrorMode() == 0);
        FreeLibrary((HMODULE)r.handle);
#else
        Fn fn = (Fn)dlsym(r.handle, "RecompSample_Answer");
        CHECK(fn && fn() == 42);
        // a family's names are seen by everything loaded later (FamilyHost_LoadLibrary says why an
        // Xbox 360 game needs that), a game's code's names only through its own handle
        CHECK((dlsym(RTLD_DEFAULT, "RecompSample_Answer") != nullptr) == (use == LibraryUse::Family));
        dlclose(r.handle);
#endif
    }

    // cut short anywhere: found before the system sees the file (on Linux loading some of these
    // would end this test with SIGBUS)
    for (size_t i = 1; i < 64; i++)
    {
        const fs::path file = Damaged(whole.substr(0, whole.size() * i / 64));
        CHECK(GameLibrary_FileProblem(file).problem == LibraryProblem::Damaged);
        LibraryOpened r = GameLibrary_Open(file, LibraryUse::GameCode);
        CHECK(!r.handle && r.problem == LibraryProblem::Damaged && !r.detail.empty());
    }
    for (size_t size : { size_t(1), size_t(2), size_t(63), size_t(64), size_t(65), size_t(200), whole.size() - 1 })
        CHECK(FaultOf(whole.substr(0, size)).problem == LibraryProblem::Damaged);
    CHECK(FaultOf("").detail == "the file is empty");
    // something else than a library; zeros (what a computer that lost power can leave)
    CHECK(FaultOf(std::string(5000, 'x')).problem == LibraryProblem::Damaged);
    CHECK(FaultOf(std::string(whole.size(), '\0')).problem == LibraryProblem::Damaged);
    // headers of nothing but ones after the first bytes: sizes and places far outside the file
    {
        std::string bad = whole;
        for (size_t i = 8; i < 1024; i++)
            if (i != 18 && i != 19) bad[i] = '\xff';   // (an ELF file's processor stays)
        CHECK(FaultOf(bad).problem == LibraryProblem::Damaged);
    }
#ifndef _WIN32
    // two numbers that ask for a table of 4 GB
    {
        std::string bad = whole;
        for (size_t i = 54; i < 58; i++) bad[i] = '\xff';
        CHECK(FaultOf(bad).problem == LibraryProblem::Damaged);
    }
    // the right size, but zeros from some place on: the end was never written (loading some of
    // these would end this test with a signal)
    for (size_t i = 0; i < 200; i++)
    {
        const size_t from = whole.size() * i / 200;
        CHECK(FaultOf(whole.substr(0, from) + std::string(whole.size() - from, '\0')).problem == LibraryProblem::Damaged);
    }
    // a library without a section table (a stripped one): its loaded parts alone tell
    {
        std::string stripped = whole;
        std::memset(&stripped[40], 0, 8), std::memset(&stripped[60], 0, 2);
        CHECK(!FaultOf(stripped));
        CHECK(FaultOf(stripped.substr(0, stripped.size() / 4)).problem == LibraryProblem::Damaged);
        // a part whose place and size add up to a small number, past the end of 64 bits
        uint64_t parts = 0, place = ~uint64_t(0) - 0xFFF, size = 0x2000;
        std::memcpy(&parts, &whole[32], 8);
        for (int i = 0; i < whole[56]; i++)
        {
            char* part = &stripped[parts + i * 56];
            if (part[0] == 1) std::memcpy(part + 8, &place, 8), std::memcpy(part + 32, &size, 8);
        }
        CHECK(FaultOf(stripped).problem == LibraryProblem::Damaged);
    }
#endif
    CHECK(s_largest <= kMostAtOnce);
    // made for another processor: not "damaged", and not "a file it needs is missing"
    {
        std::string bad = whole;
#ifdef _WIN32
        uint32_t pe = 0;
        std::memcpy(&pe, &bad[0x3C], 4);
        bad[pe + 4] = 0x4C, bad[pe + 5] = 0x01;   // (made for a 32-bit x86 processor)
#else
        bad[18] = 3, bad[19] = 0;                 // (the same, as ELF numbers it)
#endif
        CHECK(FaultOf(bad).problem == LibraryProblem::OtherProcessor);
        LibraryOpened r = GameLibrary_Open(Damaged(bad), LibraryUse::Family);
        CHECK(!r.handle && r.problem == LibraryProblem::OtherProcessor && !r.detail.empty());
#ifndef _WIN32
        bad = whole, bad[4] = 1;                  // (a 32-bit library)
        CHECK(FaultOf(bad).problem == LibraryProblem::OtherProcessor);
#endif
    }
    // a library that needs another one of its folder, as the Xbox families' do
    {
        const fs::path dir = s_base / "undefined symbol";   // (a folder's name must not be read as a reason)
        fs::create_directories(dir);
        const fs::path needed = dir / fs::path(RECOMP_NEEDED_LIBRARY).filename(), needs = dir / fs::path(RECOMP_NEEDS_LIBRARY).filename();
        fs::copy_file(RECOMP_NEEDS_LIBRARY, needs);
        // missing
        LibraryOpened r = GameLibrary_Open(needs, LibraryUse::Family);
        CHECK(!r.handle && r.problem == LibraryProblem::NeedsFile);
        // there, but not a library: the one that was opened is whole, and isn't called damaged alone
        std::ofstream(needed, std::ios::binary) << std::string(5000, 'x');
        r = GameLibrary_Open(needs, LibraryUse::Family);
        CHECK(!r.handle && r.problem == LibraryProblem::DamagedOrNeeds);
        fs::remove(needed);
        // a library, but one without the function (another version of it): found out at the load, not
        // when the game first calls it
        fs::copy_file(RECOMP_SAMPLE_LIBRARY, needed);
        r = GameLibrary_Open(needs, LibraryUse::Family);
        CHECK(!r.handle && r.problem == LibraryProblem::NeedsFile);
        fs::remove(needed);
        fs::copy_file(RECOMP_NEEDED_LIBRARY, needed);
#ifdef _WIN32
        // whole, but only a family's load looks in the library's own folder
        r = GameLibrary_Open(needs, LibraryUse::GameCode);
        CHECK(!r.handle && r.problem == LibraryProblem::NeedsFile);
#endif
        r = GameLibrary_Open(needs, LibraryUse::Family);
        CHECK(r.handle && r.problem == LibraryProblem::None);
        if (!r.handle) printf("  %s\n", r.detail.c_str());
#ifdef _WIN32
        else FreeLibrary((HMODULE)r.handle);
#else
        else dlclose(r.handle);
#endif
    }
    // a file that isn't there: not "damaged"
    CHECK(!GameLibrary_FileProblem(s_base / "missing.lib"));
    {
        LibraryOpened r = GameLibrary_Open(s_base / "missing.lib", LibraryUse::GameCode);
        CHECK(!r.handle && r.problem == LibraryProblem::NeedsFile);
    }

    // the player's sentence
    for (LibraryProblem p : { LibraryProblem::Damaged, LibraryProblem::OtherProcessor, LibraryProblem::NeedsFile,
                              LibraryProblem::DamagedOrNeeds, LibraryProblem::Other })
    {
        const std::string text = GameLibrary_Sentence("some.dll", p, "the detail");
        CHECK(Has(text, "\"Build it again\"") && Has(text, "some.dll") && Has(text, "the detail"));
        CHECK(Has(text, "library is damaged") == (p == LibraryProblem::Damaged));
        CHECK(Has(text, "a file it needs is damaged") == (p == LibraryProblem::DamagedOrNeeds));
        CHECK(Has(text, "install this program again") == (p == LibraryProblem::NeedsFile || p == LibraryProblem::DamagedOrNeeds));
    }

#ifdef _WIN32
    // the mode every load runs under, and after it the thread's own again, whatever that was
    const fs::path file = Damaged(whole);
    g_testLibraryLoad = LoadStandIn;
    struct { unsigned long error; LibraryProblem problem; } const kinds[] = {
        { 0, LibraryProblem::None },
        { ERROR_BAD_EXE_FORMAT, LibraryProblem::DamagedOrNeeds },
        { ERROR_FILE_CORRUPT, LibraryProblem::DamagedOrNeeds },
        { ERROR_MOD_NOT_FOUND, LibraryProblem::NeedsFile },
        { ERROR_PROC_NOT_FOUND, LibraryProblem::NeedsFile },
        { ERROR_DLL_INIT_FAILED, LibraryProblem::Other },
    };
    for (DWORD mode : { DWORD(0), DWORD(SEM_NOOPENFILEERRORBOX), DWORD(SEM_FAILCRITICALERRORS) })
        for (const auto& kind : kinds)
            for (LibraryUse use : { LibraryUse::GameCode, LibraryUse::Family })
            {
                SetThreadErrorMode(mode, nullptr);
                s_modeSeen = 0, s_flagsSeen = ~0ul, s_errorGiven = kind.error;
                LibraryOpened r = GameLibrary_Open(file, use);
                CHECK(s_modeSeen == (mode | SEM_FAILCRITICALERRORS));
                CHECK(GetThreadErrorMode() == mode);
                CHECK(s_flagsSeen == (use == LibraryUse::Family ? (unsigned long)LOAD_WITH_ALTERED_SEARCH_PATH : 0ul));
                CHECK(r.problem == kind.problem && (r.handle != nullptr) == (kind.error == 0));
                CHECK(kind.error == 0 || Has(r.detail, std::to_string(kind.error).c_str()));
            }
    g_testLibraryLoad = nullptr;
    SetThreadErrorMode(0, nullptr);
#endif
    printf("opening a library: %s\n", s_failed == before ? "ok" : "FAILED");
}

int main()
{
#ifdef _WIN32
    // no system box from any part of this test, whatever the code it checks does (above)
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
#endif
    s_base = fs::temp_directory_path() /
             ("recomparch_gamedll_test_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(s_base);
    const size_t B = GAME_DLL_STAMP_BLOCK;

    // one stamp
    CHECK(GameDll_FileVariant(Lib(4096, { { 1000, Stamp("fma3.7a0a5745") } })) == "fma3");
    CHECK(GameDll_FileVariant(Lib(4096, { { 1000, Stamp("plain.da39a3ee") } })) == "plain");
    CHECK(GameDll_FileVariant(Lib(4096, { { 0, Stamp("fma3.7a0a5745") } })) == "fma3");
    // no cpu: part (built before variants: never with FMA3)
    CHECK(GameDll_FileVariant(Lib(4096, { { 1000, Stamp("") } })) == "plain");
    // no stamp at all; text that is not a stamp
    CHECK(GameDll_FileVariant(Lib(4096, {})) == "plain");
    CHECK(GameDll_FileVariant(Lib(4096, { { 1000, "gen:0 lib:0 cpu:fma3.1" } })) == "plain");   // (no zero byte: 0x90 follows)
    CHECK(GameDll_FileVariant(Lib(4096, { { 1000, std::string("gen:0 cpu:fma3.1") + '\0' } })) == "plain");   // (no " lib:")
    CHECK(GameDll_FileVariant(Lib(4096, { { 1000, "gen:0 lib:0 cpu:fma3." + std::string(300, 'a') + '\0' } })) == "plain");   // (too long)
    // a stamp at the very end of the file, its zero byte the file's last byte
    CHECK(GameDll_FileVariant(Lib(0, { { 5000, Stamp("fma3.7a0a5745") } })) == "fma3");
    // across the block edge: from a few bytes before it to wholly before it (60 = its length)
    for (size_t back : { size_t(1), size_t(4), size_t(20), size_t(40), size_t(60) })
    {
        CHECK(GameDll_FileVariant(Lib(B + 4096, { { B - back, Stamp("fma3.7a0a5745") } })) == "fma3");
        CHECK(GameDll_FileVariant(Lib(B + 4096, { { B - back, Stamp("plain.da39a3ee") } })) == "plain");
    }
    CHECK(GameDll_FileVariant(Lib(B + 4096, { { B, Stamp("fma3.7a0a5745") } })) == "fma3");
    // in a later block (the third)
    CHECK(GameDll_FileVariant(Lib(3 * B, { { 2 * B + 77, Stamp("fma3.7a0a5745") } })) == "fma3");
    // two stamp-shaped strings: any that names fma3 wins, in either order, in one block or two
    CHECK(GameDll_FileVariant(Lib(8192, { { 100, Stamp("plain.0") }, { 5000, Stamp("fma3.7a0a5745") } })) == "fma3");
    CHECK(GameDll_FileVariant(Lib(8192, { { 100, Stamp("fma3.7a0a5745") }, { 5000, Stamp("plain.0") } })) == "fma3");
    CHECK(GameDll_FileVariant(Lib(2 * B, { { 100, Stamp("plain.0") }, { B - 10, Stamp("fma3.7a0a5745") } })) == "fma3");
    CHECK(GameDll_FileVariant(Lib(2 * B, { { 100, Stamp("") }, { B + 10, Stamp("fma3.7a0a5745") } })) == "fma3");
    CHECK(GameDll_FileVariant(Lib(8192, { { 100, Stamp("plain.0") }, { 5000, Stamp("") } })) == "plain");
    // one stamp-shaped string naming two variants
    CHECK(GameDll_FileVariant(Lib(4096, { { 1000, Stamp("plain.0 cpu:fma3.1") } })) == "fma3");
    CHECK(GameDll_FileVariant(Lib(4096, { { 1000, Stamp("fma3.1 cpu:plain.0") } })) == "fma3");
    // a file that can't be opened
    CHECK(GameDll_FileVariant(s_base / "missing.dll") == "");

    Opening();

    // the program's fused multiply-add
    FusedStep("the C library as it starts");
#ifdef _WIN32
    const int was = _set_FMA3_enable(0);   // (Windows' C library: its software fma from now on)
    printf("_set_FMA3_enable(0) returned %d\n", was);
    FusedStep("the C library's software fma");
#endif

    std::error_code ec;
    fs::remove_all(s_base, ec);   // (its own temporary folder)
    printf("game library loading: %d of %d checks passed\n", s_checks - s_failed, s_checks);
    return s_failed ? 1 : 0;
}
