// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_gamedll_test: checks two things the program does for game code libraries, on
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
//   quiet load    runtime/platform/quiet_load.h (Windows): the load runs with SEM_FAILCRITICALERRORS
//                 on the thread (recorded by recomparch_gamedll_probe.dll's DllMain), a damaged
//                 library is refused with ERROR_BAD_EXE_FORMAT, the thread's mode put back
//   whole file    runtime/platform/library_check.h LibraryFile_Problem: this program's own file (the
//                 same format as a library) is whole; copies of it that are cut short, empty, end in
//                 zeros (Linux), are something else or another processor's, or hold wrong numbers aren't
//   rebuilt       runtime/cpu/game_dll_open.h GameDll_OpenFile: a library whose file a build
//                 replaced while it was loaded (twice, the way build_game_dll.py install does it)
//                 gives the new build each time, and the same one while the file stays the same,
//                 with no extra files left, not from an earlier session either; the older builds
//                 stay usable; a new file of the same time but another size, two libraries by turns,
//                 and names other files already have;
//                 two versions of one library, recomparch_gamedll_swap1.lib1 and swap2.lib2
//   build notes   runtime/cpu/build_notes.h: a memory dump a build couldn't use isn't saved again
//                 for the same code and program version; a library whose code was checked since it
//                 was built counts from that check
// Usage: recomparch_gamedll_test   (exit code 0 when every check passes)
#include "cpu/host_fma.h"
#include "cpu/build_notes.h"
#include "cpu/game_dll_open.h"
#include "cpu/game_dll_stamp.h"
#include "platform/library_check.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <random>
#include <set>
#include <string>
#include <vector>

#ifdef _WIN32
#include "platform/quiet_load.h"
extern "C" int __cdecl _set_FMA3_enable(int);
#else
#include "platform/self_path.h"
#endif

namespace fs = std::filesystem;

static int s_failed = 0, s_checks = 0;
#define CHECK(cond)                                                                   \
    do {                                                                              \
        s_checks++;                                                                   \
        if (!(cond)) { s_failed++; printf("FAILED line %d: %s\n", __LINE__, #cond); } \
    } while (0)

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

// The headers of a library file: this program's own file, whole and damaged in the ways a stopped build,
// a full disk and a power cut leave behind. Nothing here is loaded.
static void WholeFile()
{
    const int before = s_failed;
#ifdef _WIN32
    wchar_t self[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
#else
    const fs::path self = Platform_SelfPath();
#endif
    std::ifstream in(fs::path(self), std::ios::binary);
    const std::string whole((std::istreambuf_iterator<char>(in)), {});
    CHECK(whole.size() > 16384);
    if (whole.size() <= 16384) return;
    const fs::path file = s_base / "whole.dll";
    auto problem = [&](const std::string& data) {
        std::ofstream(file, std::ios::binary | std::ios::trunc).write(data.data(), (std::streamsize)data.size());
        return LibraryFile_Problem(file);
    };
    CHECK(problem(whole) == "");
    CHECK(problem("") != "");
    for (size_t left : { size_t(1), size_t(30), size_t(64), size_t(200), size_t(4096), whole.size() / 2, whole.size() - whole.size() / 50 })
        CHECK(problem(whole.substr(0, left)) != "");
    CHECK(problem(std::string(5000, 'x')) == "it isn't a library file");
    std::string other = whole;   // the number of the processor it is for
#ifdef _WIN32
    uint32_t pe = 0;
    std::memcpy(&pe, &whole[0x3C], 4);
    other[pe + 4] ^= 0x55;
#elif defined(__APPLE__)
    other[4] ^= 0x55;
    CHECK(problem(whole.substr(0, whole.size() - 1)) != "");
#else
    other[18] ^= 0x55;
    CHECK(problem(whole.substr(0, whole.size() - 1)) != "");
    std::string zeros = whole;
    std::fill(zeros.end() - 4096, zeros.end(), '\0');
    CHECK(problem(zeros) == "the end of the file was never written");
    std::string bare = whole;   // without a list of sections: the parts that are loaded still tell
    std::fill(bare.begin() + 40, bare.begin() + 48, '\0');
    bare[60] = bare[61] = '\0';
    CHECK(problem(bare) == "");
    CHECK(problem(bare.substr(0, 8192)) != "");
    std::string huge = whole;   // program headers that ask for 4 GB
    huge[54] = huge[55] = huge[56] = huge[57] = '\xFF';
    CHECK(problem(huge) != "");
#endif
    // sizes that a header claims: more memory than the file has bytes is normal (it starts as zeros), and a place and a size
    // whose sum runs over 64 bits must not look small
    std::string memory = whole;
    const auto number = [](std::string& s, size_t at, uint64_t v, size_t bytes) { std::memcpy(&s[at], &v, bytes); };
#ifdef _WIN32
    const size_t table = pe + 24 + (uint8_t)whole[pe + 20] + 256 * (uint8_t)whole[pe + 21];   // the first section
    number(memory, table + 8, 0x40000000, 4);
#elif defined(__APPLE__)
    (void)number;   // (WholeMacFile has these)
#else
    uint64_t part = 0;
    std::memcpy(&part, &whole[32], 8);
    while (whole[part] != 1) part += 56;   // the first part that is loaded
    number(memory, part + 40, uint64_t(1) << 40, 8);
    std::string over = whole;
    number(over, part + 8, ~uint64_t(0) - 4095, 8);
    number(over, part + 32, 8192, 8);
    CHECK(problem(over) == "part of the file is missing");
    std::string empty = whole;   // a part without bytes in the file can't be cut, wherever it is said to lie
    number(empty, part + 8, uint64_t(1) << 40, 8);
    number(empty, part + 32, 0, 8);
    CHECK(problem(empty) == "");
#endif
    CHECK(problem(memory) == "");
    CHECK(problem(other) == "it was made for another kind of processor");
    CHECK(LibraryFile_Problem(s_base / "missing.dll") == "");   // (loading it says why)
    // wrong numbers anywhere in the headers: an answer, whatever it is, and no crash
    std::mt19937 random(109);
    const std::string head = whole.substr(0, 4096);
    for (int n = 0; n < 2000; n++)
    {
        std::string bad = head;
        for (int k = 0; k < 4; k++) bad[random() % 1024] = (char)random();
        problem(bad);
    }
    printf("whole and damaged library files: %s\n", s_failed == before ? "ok" : "FAILED");
}

// macOS' kind of library, made up here so that every system checks it: a header, two parts of the memory and the signature
static void WholeMacFile()
{
    const int before = s_failed;
    const fs::path file = s_base / "whole.dylib";
    auto problem = [&](const std::string& data) {
        std::ofstream(file, std::ios::binary | std::ios::trunc).write(data.data(), (std::streamsize)data.size());
        return LibraryFile_MachOProblem(file);
    };
    const auto number = [](std::string& s, size_t at, uint64_t v, size_t bytes) { std::memcpy(&s[at], &v, bytes); };
    std::string whole(12288, '\x90');
    std::fill(whole.begin(), whole.begin() + 256, '\0');
    const size_t first = 32, second = first + 72, signature = second + 72;
    number(whole, 0, 0xFEEDFACF, 4), number(whole, 4, 0x0100000C, 4), number(whole, 16, 3, 4), number(whole, 20, 72 + 72 + 16, 4);
    number(whole, first, 0x19, 4), number(whole, first + 4, 72, 4), number(whole, first + 40, 0, 8), number(whole, first + 48, 8192, 8);
    number(whole, second, 0x19, 4), number(whole, second + 4, 72, 4), number(whole, second + 40, 8192, 8), number(whole, second + 48, 2048, 8);
    number(whole, signature, 0x1D, 4), number(whole, signature + 4, 16, 4), number(whole, signature + 8, 10240, 4), number(whole, signature + 12, 2048, 4);
    CHECK(problem(whole) == "");
    CHECK(problem("") == "the file is empty");
    for (size_t left : { size_t(1), size_t(31), size_t(32), size_t(33), size_t(100), size_t(191), size_t(4096), size_t(10239), size_t(10241), size_t(12287) })
        CHECK(problem(whole.substr(0, left)) == "part of the file is missing");
    CHECK(problem(std::string(5000, 'x')) == "it isn't a library file");
    const auto with = [&](size_t at, uint64_t v, size_t bytes) { std::string s = whole; number(s, at, v, bytes); return problem(s); };
    CHECK(with(4, 0x01000007, 4) == "it was made for another kind of processor");   // (an Intel Mac's)
    CHECK(with(0, 0xBEBAFECA, 4) == "");                                            // (for several processors: the system's matter)
    CHECK(with(first + 32, uint64_t(1) << 40, 8) == "");                            // more memory than the file has bytes is normal
    CHECK(with(second + 40, ~uint64_t(0) - 1023, 8) != "");                         // a place and a size whose sum runs over 64 bits
    CHECK(with(second + 4, 0, 4) != "");                                            // a command without a size leads nowhere
    CHECK(with(second + 4, 0xFFFFFFF8, 4) != "");
    CHECK(with(16, 0xFFFFFFFF, 4) != "");                                           // more commands than there are
    CHECK(LibraryFile_MachOProblem(s_base / "missing.dylib") == "");
    printf("whole and damaged macOS library files: %s\n", s_failed == before ? "ok" : "FAILED");
}

// the version the library at path says it is, opened as the program opens a game's (0: it didn't open)
static std::vector<void*> s_libs;
static int (*s_version)() = nullptr;   // the function of the library opened last
static int OpenedVersion(const fs::path& path)
{
    s_version = nullptr;
    std::string why;
    void* lib = GameDll_OpenFile(path, why);
    if (lib) s_libs.push_back(lib);
    CHECK(lib ? why.empty() : !why.empty());
    if (!lib) return 0;
#ifdef _WIN32
    s_version = (int (*)())GetProcAddress((HMODULE)lib, "SwapProbe_Version");
#else
    s_version = (int (*)())dlsym(lib, "SwapProbe_Version");
#endif
    return s_version ? s_version() : 0;
}

// The hub's "build it again": the game's library is loaded, a build moves its file aside and puts
// the new one there, the hub looks again. Before GameDll_OpenFile it got the old one (RECOMPARCH-H).
static void Rebuilt(const fs::path& programDir)
{
    const int before = s_failed;
    const fs::path one = programDir / "recomparch_gamedll_swap1.lib1", two = programDir / "recomparch_gamedll_swap2.lib2";
    CHECK(fs::exists(one));
    CHECK(fs::exists(two));
    const fs::path game = s_base / "rebuilt.dll";
    std::error_code ec;
    auto build = [&](const fs::path& made, const char* aside) {
        fs::rename(game, fs::path(game.string() + aside), ec);
        CHECK(!ec);
        fs::copy_file(made, game, ec);
        CHECK(!ec);
        fs::last_write_time(game, fs::file_time_type::clock::now(), ec);   // (a copy keeps the made file's on Windows)
    };
    auto extra = [&] {   // (files named after the game's library, besides itself)
        int n = 0;
        for (const auto& e : fs::directory_iterator(s_base)) n += e.path().filename().string().starts_with("rebuilt.dll.");
        return n;
    };
    CHECK(OpenedVersion(game) == 0);   // (not there yet)
    fs::copy_file(one, game, ec);
    std::ofstream(game.string() + ".old-123") << "moved aside by a build of an earlier session";
    std::ofstream(game.string() + ".native") << "a note that stays";
    CHECK(OpenedVersion(game) == 1);
    CHECK(OpenedVersion(game) == 1);
    CHECK(extra() == 1);
    int (*const first)() = s_version;
    build(two, ".old-1");
    CHECK(OpenedVersion(game) == 2);
    CHECK(OpenedVersion(game) == 2);
    CHECK(extra() == 2);   // (the note, and the first build, which this test moved aside)
    int (*const second)() = s_version;
    build(one, ".old-2");
    CHECK(OpenedVersion(game) == 1);
    CHECK(extra() == 3);
    // the older builds are still loaded: the runtime may hold pointers into them
    CHECK(first && first() == 1);
    CHECK(second && second() == 2);

    // a new file with the very time of the one before, but another size
    const fs::file_time_type same = fs::last_write_time(game);
    build(two, ".old-3");
    std::ofstream(game, std::ios::binary | std::ios::app) << "a few bytes more";
    fs::last_write_time(game, same);
    CHECK(OpenedVersion(game) == 2);

    // another game's library in between: each path has its own file
    const fs::path other = s_base / "other.dll";
    fs::copy_file(one, other, ec);
    CHECK(OpenedVersion(other) == 1);
    CHECK(OpenedVersion(game) == 2);
    fs::rename(other, s_base / "other.dll.old-1", ec);
    fs::copy_file(two, other, ec);
    fs::last_write_time(other, fs::file_time_type::clock::now(), ec);
    CHECK(OpenedVersion(other) == 2);
    CHECK(OpenedVersion(game) == 2);

    // the next names are taken (another copy of the program): they are passed over, not touched
    auto taken = [&](int n) { return fs::path(game.string() + ".old-loaded" + std::to_string(n)); };
    for (int n = 1; n <= 40; n++) std::ofstream(taken(n)) << "not ours";
    build(one, ".old-4");
    CHECK(OpenedVersion(game) == 1);
    for (int n = 1; n <= 40; n++)
    {
        std::string text;
        std::getline(std::ifstream(taken(n)), text);
        CHECK(text == "not ours");
    }
    CHECK(!fs::exists(taken(41)));   // (used and removed again)
#ifdef _WIN32
    // (closed, so that Windows lets the test remove its files; each open of a new file counts once)
    std::set<void*> each(s_libs.begin(), s_libs.end());
    for (void* lib : each) FreeLibrary((HMODULE)lib);
#endif
    printf("a library built again while it is loaded: %s\n", s_failed == before ? "ok" : "FAILED");
}

static void Notes()
{
    const int before = s_failed;
    const fs::path dir = s_base / "module_dump";
    fs::create_directories(dir);
    const std::string made = BuildNotes_DumpMade(0x90001234u, "v0.1.55");
    CHECK(made == "made: 90001234 v0.1.55");
    CHECK(!BuildNotes_DumpUnused(dir, made));   // (no build looked at one yet)
    // as tools/build_game_code.py leaves it, with Windows' line ends too
    std::ofstream(dir / "unused.txt", std::ios::binary) << "a reason\nmade: 90000000 v0.1.55\n\nanother\r\nmade: 90001234 v0.1.55\r\n";
    CHECK(BuildNotes_DumpUnused(dir, made));
    CHECK(BuildNotes_DumpUnused(dir, BuildNotes_DumpMade(0x90000000u, "v0.1.55")));
    CHECK(!BuildNotes_DumpUnused(dir, BuildNotes_DumpMade(0x90001238u, "v0.1.55")));   // (other code)
    CHECK(!BuildNotes_DumpUnused(dir, BuildNotes_DumpMade(0x90001234u, "v0.1.5")));    // (another program version)

    // a library, a sound program saved after it, then a check that found nothing to compile
    const fs::path lib = s_base / "noted.dll", note = s_base / "noted.dll.verified";
    std::error_code ec;
    CHECK(BuildNotes_LibraryTime(lib, ec) == (fs::file_time_type::min)());   // (Windows' headers make min a macro)
    CHECK(ec);
    std::ofstream(lib) << "x";
    const fs::file_time_type t = fs::last_write_time(lib);
    CHECK(BuildNotes_LibraryTime(lib, ec) == t);
    CHECK(!ec);
    std::ofstream(note) << "x";
    fs::last_write_time(note, t + std::chrono::seconds(20));
    CHECK(BuildNotes_LibraryTime(lib, ec) == t + std::chrono::seconds(20));
    CHECK(!ec);
    fs::last_write_time(note, t - std::chrono::seconds(20));   // (older than the library: about nothing)
    CHECK(BuildNotes_LibraryTime(lib, ec) == t);
    printf("build notes: %s\n", s_failed == before ? "ok" : "FAILED");
}

int main(int, char** argv)
{
    s_base = fs::temp_directory_path() /
             ("recomparch_gamedll_test_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(s_base);
    const size_t B = GAME_DLL_STAMP_BLOCK;
    WholeFile();
    WholeMacFile();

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

    Rebuilt(fs::absolute(argv[0]).parent_path());
    Notes();

    // the program's fused multiply-add
    FusedStep("the C library as it starts");
#ifdef _WIN32
    const int was = _set_FMA3_enable(0);   // (Windows' C library: its software fma from now on)
    printf("_set_FMA3_enable(0) returned %d\n", was);
    FusedStep("the C library's software fma");

    // the load runs with SEM_FAILCRITICALERRORS on the thread: recomparch_gamedll_probe.dll (beside
    // this program) writes down the loading thread's mode in its DllMain. A valid library never
    // raises a box, so this works whatever error mode this process inherited. The thread's own mode
    // is set to 0 around it so a quiet_load.h without its SetThreadErrorMode shows as 0 here, and
    // the mode must be 0 again afterwards.
    {
        wchar_t self[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, self, MAX_PATH);
        const fs::path probe = fs::path(self).parent_path() / "recomparch_gamedll_probe.dll";
        CHECK(fs::exists(probe));
        DWORD saved = 0;
        SetThreadErrorMode(0, &saved);
        HMODULE lib = Platform_LoadLibraryQuiet(probe.wstring().c_str());
        CHECK(GetThreadErrorMode() == 0);   // (put back)
        SetThreadErrorMode(saved, nullptr);
        CHECK(lib != nullptr);
        if (lib)
        {
            const DWORD* mode = reinterpret_cast<const DWORD*>(GetProcAddress(lib, "recomparch_probe_mode"));
            CHECK(mode != nullptr);
            if (mode)
            {
                printf("thread error mode during the quiet load: 0x%lx\n", (unsigned long)*mode);
                CHECK(*mode != ~0u);                            // (DllMain ran)
                CHECK((*mode & SEM_FAILCRITICALERRORS) != 0);   // (no box)
            }
            FreeLibrary(lib);
        }
    }

    // a damaged library (seven loose bytes, and 4 KB of filler with "MZ" in front) is refused with
    // ERROR_BAD_EXE_FORMAT, and the thread's earlier mode is back afterwards. (Processes started
    // from PowerShell, as the queue's and GitHub's tests are, inherit a process error mode that
    // already keeps the "Bad Image" box away, so this part alone can't tell whether quiet_load.h
    // set the thread mode: the probe above does.)
    {
        const DWORD before = GetThreadErrorMode();
        fs::path seven = s_base / "seven.dll";
        std::ofstream(seven, std::ios::binary).write("MZ\x90\x00\x03\x00\x00", 7);
        fs::path filler = Lib(4096, { { 0, "MZ" } });
        for (const fs::path& f : { seven, filler })
        {
            SetLastError(0);
            HMODULE lib = Platform_LoadLibraryQuiet(f.wstring().c_str());
            const DWORD error = GetLastError();
            CHECK(lib == nullptr);
            CHECK(error == ERROR_BAD_EXE_FORMAT);
            CHECK(GetThreadErrorMode() == before);
            if (lib) FreeLibrary(lib);
        }
        printf("damaged libraries refused without a box\n");
    }
#endif

    std::error_code ec;
    fs::remove_all(s_base, ec);   // (its own temporary folder)
    printf("game library loading: %d of %d checks passed\n", s_checks - s_failed, s_checks);
    return s_failed ? 1 : 0;
}
