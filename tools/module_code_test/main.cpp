// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_module_code_test: a module's recompiled code runs only while memory holds that module
// (runtime/cpu/cpu.cpp, #included whole). Made-up modules, linked and unlinked as the SDK's OSLink.c does
// it: the list closes over a module that goes, whose header stays in memory as it was.
//
// Before, what the first comparison found was kept for the id and the place: another module of the same
// id and size linked there ran the first one's code, and so did whatever lay there once it was unlinked.
// A module linked twice at once ran recompiled at both places with the address offset of one.
#include "cpu/cpu.cpp"

static int g_checks = 0, g_fails = 0;

// ---------------------------------------------------------------- stand-ins
static std::vector<uint8_t> s_ram(MEM1_SIZE);
uint8_t* g_base = nullptr;
Config g_config;
bool g_isGameCube = true;
bool g_irqDeferred = false;
static uint32_t s_modDeltas[PPC_MAX_MOD_DELTAS], s_release = 0;
static volatile uint32_t s_irqPending = 0;
extern "C" PPCGuestVars g_ppcGuest{ &s_irqPending, nullptr, nullptr, &s_release, nullptr, s_modDeltas };
extern "C" PPCHwAccess g_ppcHw{};
static uint32_t s_linkAddress = 0x80003200;   // where the game's Link() is; 0: the build didn't find it
const uint32_t* g_gameAddrs = &s_linkAddress;
static void SdkLink(PPCContext& ctx, uint8_t*);
static const PPCFunc s_originals[] = { SdkLink };
const PPCFunc* g_ppcOriginals = s_originals;
static PPCRegionCode s_code{ "TEST01" };
static GameRelease s_gameRelease{};
const PPCRegionCode& Region_Code() { return s_code; }
const GameRelease& Region_Current() { return s_gameRelease; }
bool Region_Selected() { return true; }
void Region_UseCode(const PPCRegionCode&) {}
const std::vector<const PPCRegionCode*>& Region_Executables()
{
    static const std::vector<const PPCRegionCode*> none;
    return none;
}
void Log_Write(int, const std::string&) {}
void Fatal(const std::string& text)
{
    printf("FAIL the program stopped: %s\n", text.c_str());
    exit(1);
}
static const std::string s_noFolder;
const std::string& Disc_DataDir() { return s_noFolder; }   // (no install: the Link() override saves no module)
std::vector<std::filesystem::path> Disc_RecentFiles() { return {}; }
std::filesystem::path Platform_UserDir() { return {}; }
uint64_t Platform_TickMs() { return 0; }
uint64_t Platform_PerfCounter() { return 0; }
uint64_t Platform_PerfFrequency() { return 1; }
void Discovered_Note(uint32_t, uint32_t, DiscoveredKind) {}
void Discovered_NotePatch(uint32_t, uint32_t, const char*) {}
bool Discovered_InMainCode(uint32_t) { return false; }
PPCFunc HotCode_Find(uint32_t, bool) { return nullptr; }
PPCFunc HotCode_FindModule(const char*, uint32_t, bool) { return nullptr; }
PPCFunc HotCode_FindLoaded(uint8_t*, uint32_t, bool) { return nullptr; }
PPCFunc HotCode_FindLoadedReady(uint8_t*, uint32_t) { return nullptr; }
bool Gecko_HandlerCall() { return false; }
void Threads_VectorReturn(uint32_t) {}
bool Threads_TakeISI(PPCContext&, uint8_t*, uint32_t) { return false; }
void Threads_TakeException(PPCContext&, uint8_t*, uint32_t) {}
uint32_t Threads_TakeFpException(PPCContext&, uint8_t*, uint32_t) { return 0; }
void Threads_ProgramSwitched() {}
void WPAD_ProgramSwitched() {}
void GX_ResetGatherPipe() {}
void EFB_Write32(uint32_t, uint32_t) {}
void Sched_Kick() {}
void Sched_TimeResumed() {}
void Platform_SleepMs(uint32_t) {}
const char g_version[] = "test";
namespace Common
{
double ApproximateReciprocal(double value) { return value; }
double ApproximateReciprocalSquareRoot(double value) { return value; }
}
extern "C" void ppc_check_irq(PPCContext&, uint8_t*) {}
extern "C" void Interp_Run(PPCContext&, uint8_t*, uint32_t) {}
bool Interp_RunPatch(PPCContext&, uint8_t*, uint32_t, uint32_t) { return true; }
void Interp_RunRest(PPCContext&, uint8_t*, uint32_t, uint32_t) {}
void Interp_ICacheInvalidate(uint32_t) {}
extern "C" uint32_t mmio_read8(uint32_t) { return 0; }
extern "C" uint32_t mmio_read16(uint32_t) { return 0; }
extern "C" uint32_t mmio_read32(uint32_t) { return 0; }
extern "C" void mmio_write8(uint32_t, uint32_t) {}
extern "C" void mmio_write16(uint32_t, uint32_t) {}
extern "C" void mmio_write32(uint32_t, uint32_t) {}
extern "C" void gx_pipe_flush() {}

// ---------------------------------------------------------------- made-up modules
constexpr uint32_t STAND_IN = 0x81000000, WORDS = 64, CODE = 0x100, TABLE = 0x48;
constexpr uint32_t LIST = 0x800030C8, LIST_END = 0x800030CC;   // the OS's list: head and tail
constexpr uint32_t P = 0x80400000, Q = 0x80408000;             // two places

static uint32_t Word(int which, uint32_t i) { return i == WORDS - 1 ? 0x4E800020u : 0x38600000u | (uint32_t)(which * 256 + i); }
static uint64_t Hash(int which)
{
    uint64_t h = 0xCBF29CE484222325ull;
    for (uint32_t i = 0; i < WORDS; i++)
        for (int shift = 24; shift >= 0; shift -= 8) h = (h ^ ((Word(which, i) >> shift) & 0xFF)) * 0x100000001B3ull;
    return h;
}
static void PutCode(uint32_t at, int which)
{
    for (uint32_t i = 0; i < WORDS; i++) Write32(at + 4 * i, Word(which, i));
}
static void Invalidate(uint32_t at)
{
    for (uint32_t i = 0; i < 4 * WORDS; i += 32) ppc_icbi(g_base, at + i);
}
// A module's file as the game loads it: section offsets, no addresses
static void Load(uint32_t m, uint32_t id, int which, uint32_t code = CODE)
{
    for (uint32_t i = 0; i < CODE; i += 4) Write32(m + i, 0);
    Write32(m, id);
    Write32(m + 0x0C, 1);
    Write32(m + 0x10, TABLE);
    Write32(m + 0x1C, 2);
    Write32(m + TABLE, code | 1);
    Write32(m + TABLE + 4, 4 * WORDS);
    PutCode(m + code, which);
}
static void SdkLink(PPCContext& ctx, uint8_t*)
{
    const uint32_t m = ctx.r[3], tail = Read32(LIST_END);
    Write32(tail ? tail + 4 : LIST, m);
    Write32(LIST_END, m);
    Write32(m + 4, 0);
    Write32(m + 8, tail);
    Write32(m + 0x10, m + TABLE);
    Write32(m + TABLE, Read32(m + TABLE) + m);
    Invalidate(Read32(m + TABLE) & ~1u);
}
static bool s_throughHook = true;   // the build found Link(): the game's calls come through the override
static void Link(uint32_t m)
{
    static PPCContext ctx{};
    ctx.r[3] = m;
    s_throughHook ? ovr_Link(ctx, g_base) : SdkLink(ctx, g_base);
}
static void Unlink(uint32_t m)
{
    const uint32_t next = Read32(m + 4), prev = Read32(m + 8);
    Write32(prev ? prev + 4 : LIST, next);
    Write32(next ? next + 8 : LIST_END, prev);
}

static void A_Code(PPCContext&, uint8_t*) {}
static void B_Code(PPCContext&, uint8_t*) {}
static void Expect(const char* what, uint32_t addr, PPCFunc right)
{
    const auto name = [](PPCFunc f) { return f == A_Code ? "A's code" : f == B_Code ? "B's code" : f ? "something else" : "the interpreter"; };
    const PPCFunc f = ppc_lookup(addr);
    g_checks++;
    if (f == right) return;
    g_fails++;
    printf("FAIL %s: %s runs, not %s\n", what, name(f), name(right));
}
static void ExpectOffset(const char* what, uint32_t module, uint32_t code)
{
    g_checks++;
    if (s_modDeltas[module] == code - STAND_IN) return;
    g_fails++;
    printf("FAIL %s: its addresses are those of %08x\n", what, s_modDeltas[module] + STAND_IN);
}

static void Cases(bool hook, uint32_t modules)
{
    static const PPCFuncMapping none[] = { { 0, nullptr } }, a[] = { { STAND_IN, A_Code }, { 0, nullptr } }, b[] = { { STAND_IN, B_Code }, { 0, nullptr } };
    static const uint32_t masked[] = { 0 };
    static const PPCRelModule compiled[] = {
        { "A", 7, 0, STAND_IN, STAND_IN + 4 * WORDS, Hash(1), masked, 0, a, nullptr, 0 },
        { "B", 7, 1, STAND_IN, STAND_IN + 4 * WORDS, Hash(2), masked, 0, b, nullptr, 0 },
    };
    printf("Link() %s, %s\n", hook ? "found" : "not found", modules == 2 ? "A and B recompiled" : "only A recompiled");
    const PPCFunc other = modules == 2 ? B_Code : nullptr;   // what runs for B
    s_throughHook = hook;
    s_linkAddress = hook ? 0x80003200 : 0;
    s_code.funcs = none;
    s_code.relModules = compiled;
    s_code.relModuleCount = modules;
    const auto start = [] {
        std::fill(s_ram.begin(), s_ram.end(), (uint8_t)0);
        UseCodeTable(s_code);
        UseModules(s_code);
    };

    start();
    Load(P, 7, 1); Link(P);
    Expect("A linked", P + CODE, A_Code);
    ExpectOffset("A linked", 0, P + CODE);
    Unlink(P); Load(P, 7, 2); Link(P);
    Expect("B in A's place, with A's id and size, nobody looked between", P + CODE, other);
    Unlink(P); Load(P, 7, 1); Link(P);
    Expect("and A there again", P + CODE, A_Code);
    Unlink(P);
    Expect("A unlinked, all of it still in memory", P + CODE, nullptr);
    Load(P, 7, 2); Link(P);
    Expect("B in A's place, looked at between", P + CODE, other);

    start();
    Load(P, 7, 1); Link(P);
    Expect("A linked", P + CODE, A_Code);
    Unlink(P); PutCode(P + CODE, 3); Invalidate(P + CODE);
    Expect("other code where A's was, A's old header still there", P + CODE, nullptr);

    start();
    Load(P, 7, 1); Link(P);
    Expect("A linked", P + CODE, A_Code);
    Unlink(P); Load(P + 0x80, 9, 3, 0x80); Link(P + 0x80);
    Expect("module 9 whose code lies where A's was, A's old header still there", P + CODE, nullptr);

    // the same module twice at once: one runs recompiled, with its own offset
    start();
    Load(P, 7, 1); Link(P);
    Expect("the first copy", P + CODE, A_Code);
    Load(Q, 7, 1); Link(Q);
    Expect("the second copy", Q + CODE, nullptr);
    Expect("the first copy, with a second one there", P + CODE, A_Code);
    ExpectOffset("the first copy, with a second one there", 0, P + CODE);
    Unlink(P);
    Expect("the second copy, once it is the only one", Q + CODE, A_Code);
    ExpectOffset("the second copy, once it is the only one", 0, Q + CODE);

    // moved, among others
    start();
    Load(Q, 9, 3); Link(Q);
    Load(P, 7, 1); Link(P);
    Expect("A after another module", P + CODE, A_Code);
    Unlink(Q);
    Expect("A, the module before it unlinked", P + CODE, A_Code);
    Unlink(P); Load(P + 0x4000, 7, 1); Link(P + 0x4000);
    Expect("A at another place", P + 0x4000 + CODE, A_Code);
    ExpectOffset("A at another place", 0, P + 0x4000 + CODE);
    Expect("A's old place", P + CODE, nullptr);

    // a linker that keeps no way back in the headers: the whole list decides
    start();
    Load(Q, 9, 3); Link(Q);
    Load(P, 7, 1); Link(P);
    Write32(P + 8, 0);
    Expect("A, its header without the module before it", P + CODE, A_Code);
    Write32(Q + 4, 0);
    Expect("and unlinked", P + CODE, nullptr);

    // Data a code list keeps in a module's code (Project+): it stays recompiled while it is linked,
    // also when another module comes. (Where Link() is known; otherwise it may be another module.)
    start();
    Load(P, 7, 1); Link(P);
    Expect("A linked", P + CODE, A_Code);
    Write32(P + CODE + 40, 0x12345678);
    Expect("data written into A, nothing invalidated", P + CODE, A_Code);
    ppc_icbi(g_base, P + CODE + 40);
    Expect("data written into A", P + CODE, hook ? A_Code : nullptr);
    if (hook)
    {
        Load(Q, 9, 3); Link(Q);
        Expect("data in A, another module linked", P + CODE, A_Code);
        Write32(P + CODE + 44, 0x48100000);   // a branch out of it: a hook
        ppc_icbi(g_base, P + CODE + 44);
        Expect("a hook in A the build doesn't check", P + CODE, nullptr);
        Unlink(P); Load(P, 7, 1); Link(P);
        Expect("A loaded anew, without the hook", P + CODE, A_Code);
    }
}

int main()
{
    g_base = s_ram.data() - 0x80000000ull;
    for (bool hook : { true, false })
        for (uint32_t modules : { 1u, 2u }) Cases(hook, modules);
    printf("%d checks, %d failed\n", g_checks, g_fails);
    return g_fails != 0;
}
