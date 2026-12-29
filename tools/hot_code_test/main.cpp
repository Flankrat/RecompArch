// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_hot_code_test: pieces for code a game loads its own way (runtime/cpu/hot_code.cpp,
// #included whole), with a stand-in for the compiler that takes as long as the test wants.
//
// Call of Duty 2's levels load functions of a few words with data right behind them that changes all
// the time. A piece is named after the 256 bytes at the address, so each call looked like another
// version of the code: after four the place was given up, and its finished pieces were never used.
#include "cpu/hot_code.cpp"

#include <atomic>
#include <cstdio>

static int g_checks = 0, g_fails = 0;
#define CHECK(c)                                                    \
    do                                                              \
    {                                                               \
        g_checks++;                                                 \
        if (!(c))                                                   \
        {                                                           \
            g_fails++;                                              \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);     \
        }                                                           \
    } while (0)

// ---------------------------------------------------------------- stand-ins
static std::vector<uint8_t> s_ram(0x02000000);
uint8_t* g_base = nullptr;
bool g_isGameCube = true;
int g_programSlot = 0;
extern "C" PPCGuestVars g_ppcGuest{};
static const GameInfo s_game{ "made_up", "Made up" };
static PPCRegionCode s_main{ "TEST01" }, s_level{ "TEST01~level" };
static const PPCRegionCode* s_code = &s_main;
static fs::path s_dir;
const GameInfo* Game_Current() { return &s_game; }
const PPCRegionCode& Region_Code() { return *s_code; }
std::string GameDll_CurrentStamp() { return "stamp"; }
fs::path GameBuild_HotDir(const GameInfo&) { return s_dir; }
bool GameBuild_Available(std::string&) { return true; }
bool Cpu_MainReplaced() { return g_programSlot != 0; }
uint32_t Cpu_ModuleGeneration() { return 0; }
bool Cpu_ModuleAt(uint32_t, const char**, uint32_t*) { return false; }
bool Discovered_InMainCode(uint32_t) { return false; }
extern "C" PPCFunc ppc_lookup(uint32_t) { return nullptr; }
void Log_Write(int, const std::string&) {}
uint64_t Platform_PerfCounter() { return 0; }
uint64_t Platform_PerfFrequency() { return 1; }
void Platform_SleepMs(uint32_t) { std::this_thread::sleep_for(std::chrono::microseconds(200)); }

// the compiler: a function ends at its blr; the "library" is a text file with its range and hash
static std::atomic<int> s_compiles{ 0 };
static std::atomic<bool> s_hold{ false }, s_broken{ false };
struct PlatformChild
{
    fs::path piece, image;
    uint32_t addr, base;
};
bool GameBuild_HotCommand(const GameInfo&, const std::string&, uint32_t addr, const std::string&, const fs::path& piece, fs::path&,
                          std::vector<std::string>& args, fs::path&, const fs::path& image, uint32_t imageBase)
{
    args = { piece.string(), image.string(), std::to_string(addr), std::to_string(imageBase) };
    return true;
}
PlatformChild* Platform_StartChild(const fs::path&, const std::vector<std::string>& a, const fs::path&, const fs::path&, std::string&, ChildPriority)
{
    s_compiles++;
    return new PlatformChild{ a[0], a[1], (uint32_t)std::stoul(a[2]), (uint32_t)std::stoul(a[3]) };
}
bool Platform_ChildDone(PlatformChild* c, int& code, std::vector<std::string>*)
{
    if (s_hold.load()) return false;
    code = s_broken.load() ? 1 : 0;
    if (!code)
    {
        std::ifstream f(c->image, std::ios::binary);
        const std::vector<char> b((std::istreambuf_iterator<char>(f)), {});
        const uint8_t* p = (const uint8_t*)b.data() + (c->addr - c->base);
        uint32_t n = 0;
        while (!(p[n] == 0x4E && p[n + 1] == 0x80 && p[n + 2] == 0 && p[n + 3] == 0x20)) n += 4;
        const uint64_t h = CodeHash(p, n + 4);
        std::ofstream(c->piece) << c->addr << ' ' << c->addr + n + 4 << ' ' << (uint32_t)h << ' ' << (uint32_t)(h >> 32);
    }
    delete c;
    return true;
}
static void MadeUpFunction(PPCContext&, uint8_t*) {}
PPCFunc GameDll_LoadPiece(const fs::path& path, std::string&, const uint32_t** code)
{
    auto* c = new uint32_t[4];
    std::ifstream f(path);
    f >> c[0] >> c[1] >> c[2] >> c[3];
    if (!f) return nullptr;
    if (code) *code = c;
    return MadeUpFunction;
}

// ---------------------------------------------------------------- the tests
// A function of three words at `at` that loads `value`, and what lies behind it
static void Put(uint32_t at, uint16_t value, uint32_t behind)
{
    Write32(at, 0x38600000u | value);   // li r3,value
    Write32(at + 4, 0x60000000);
    Write32(at + 8, 0x4E800020);
    for (uint32_t o = 12; o < 256; o += 4) Write32(at + o, behind + o);
}
static PPCFunc Call(uint32_t at) { return HotCode_FindLoaded(g_base, at, false); }
// Calls until there is a piece, the data behind the function changed before each; false after a minute
static bool Until(uint32_t at, uint16_t value)
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::minutes(1);
    for (uint32_t i = 0; std::chrono::steady_clock::now() < end; i++)
    {
        Put(at, value, 0x1000 * (i + 100));
        if (Call(at)) return true;
        std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
    return false;
}
static bool WaitFor(int compiles)
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::minutes(1);
    while (s_compiles.load() < compiles && std::chrono::steady_clock::now() < end) Platform_SleepMs(1);
    return s_compiles.load() == compiles;
}

int main()
{
    g_base = s_ram.data() - 0x80000000ull;
    s_dir = fs::temp_directory_path() / std::format("recomparch_hot_code_test_{}", std::chrono::steady_clock::now().time_since_epoch().count());

    // the data behind it changes at every call while the piece compiles, and after: one compile, used
    const uint32_t a = 0x80500000;
    s_hold = true;
    for (uint32_t i = 0; i < 20; i++)
    {
        Put(a, 1, 0x1000 * i);
        CHECK(!Call(a));
    }
    CHECK(WaitFor(1));
    s_hold = false;
    CHECK(Until(a, 1));
    for (uint32_t i = 0; i < 20; i++)
    {
        Put(a, 1, 0x7000 * i);
        CHECK(Call(a) != nullptr);
    }
    CHECK(s_compiles == 1);

    // other functions at the same place: a piece each, up to four, and the first ones stay in use
    Put(a, 2, 0);
    CHECK(!Call(a));   // (never the piece of the function that was there)
    CHECK(Until(a, 2) && s_compiles == 2);
    CHECK(Until(a, 3) && Until(a, 4) && s_compiles == 4);
    for (uint32_t i = 5; i < 12; i++)
    {
        Put(a, (uint16_t)i, 0);
        CHECK(!Call(a));
    }
    CHECK(s_compiles == 4);
    Put(a, 3, 77);
    CHECK(Call(a) != nullptr);

    // another program of the disc: its own pieces at the same address
    g_programSlot = 1;
    s_code = &s_level;
    Put(a, 1, 0);
    CHECK(!Call(a));
    CHECK(Until(a, 1) && s_compiles == 5);

    // the next session (nothing remembered): the piece is found by its function, whatever is behind it
    s_entries.clear();
    s_loadedAt.clear();
    s_disc.clear();
    s_discDir.clear();
    Put(a, 1, 0xABC000);
    CHECK(Call(a) != nullptr && s_compiles == 5);
    Put(a, 2, 0xABC000);   // (the first program had a piece for that one; not this program's)
    CHECK(!HotCode_FindLoadedReady(g_base, a));

    // one that can't be compiled isn't asked for again, but another version is
    s_broken = true;
    const uint32_t b = 0x80600000;
    Put(b, 1, 0);
    CHECK(!Call(b) && WaitFor(6));
    for (int i = 0; i < 100; i++)
    {
        Platform_SleepMs(1);
        CHECK(!Call(b));
    }
    CHECK(s_compiles == 6);
    s_broken = false;
    CHECK(Until(b, 2));

    std::error_code ec;
    fs::remove_all(s_dir, ec);
    printf("hot code: %d checks, %d failed\n", g_checks, g_fails);
    fflush(stdout);
    std::_Exit(g_fails ? 1 : 0);   // (the compile threads still wait: no destructors under them)
}
