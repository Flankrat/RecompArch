// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_mmu_test: the native layers in a game that pages its memory (Rogue Leader, Rebel Strike,
// Pokemon XD). A made-up page table and pager: a missing page is loaded by a handler that puts the
// page that has been in longest out, as the games' do. A native function must not page fault while it
// works: here a second fault in cbForStateBusy put the page of a field already looked up out,
// and the count of bytes read went into another page's memory. When something it touches isn't in, the
// call has to go to the game's own function, before anything was done.
//
// The walk (runtime/cpu/mmu_lookup.h) is the program's own; the disc natives (runtime/hw/native_dvd.cpp)
// and, in gx.cpp, the graphics ones (runtime/gx/native_gx.cpp) are #included whole. No game code: the
// functions they would recognise by their code are filled in by hand.
#include "hw/native_dvd.cpp"

#include "cpu/mmu_lookup.h"
#include "mmu_test.h"

#include <algorithm>
#include <cstring>

int g_checks = 0, g_fails = 0;

// ---------------------------------------------------------------- stand-ins
static std::vector<uint8_t> s_ram(0x02000000);
uint8_t* g_base = nullptr;
bool g_isGameCube = true;
int g_programSlot = 0;
static uint32_t s_addrs[(size_t)GA::Count + 1];
PPCFunc g_originals[(size_t)GA::Count + 1];
const uint32_t* g_gameAddrs = s_addrs;
const PPCFunc* g_ppcOriginals = g_originals;
std::map<uint32_t, std::function<void(PPCContext&)>> g_functions;
int g_originalCalls = 0;
std::map<uint32_t, uint32_t> g_regs;
int g_regReads = 0, g_regWrites = 0;
static uint32_t RegRead(uint32_t at)
{
    g_regReads++;
    return g_regs[at];
}
static void RegWrite(uint32_t at, uint32_t v)
{
    g_regWrites++;
    g_regs[at] = v;
}
uint32_t DI_Read32(uint32_t off) { return RegRead(0xCC006000 + off); }
void DI_Write32(uint32_t off, uint32_t v) { RegWrite(0xCC006000 + off, v); }
uint32_t PI_Read32(uint32_t off) { return RegRead(0xCC003000 + off); }
void PI_Write32(uint32_t off, uint32_t v) { RegWrite(0xCC003000 + off, v); }
uint16_t CP_Read16(uint32_t off) { return (uint16_t)RegRead(0xCC000000 + off); }
void CP_Write16(uint32_t off, uint16_t v) { RegWrite(0xCC000000 + off, v); }
uint16_t PE_Read16(uint32_t off) { return (uint16_t)RegRead(0xCC001000 + off); }
void PE_Write16(uint32_t off, uint16_t v) { RegWrite(0xCC001000 + off, v); }
uint16_t MI_Read16(uint32_t off) { return (uint16_t)RegRead(0xCC004000 + off); }
void MI_Write16(uint32_t off, uint16_t v) { RegWrite(0xCC004000 + off, v); }
uint32_t EFB_Read32(uint32_t ea) { return RegRead(ea); }
void EFB_Write32(uint32_t ea, uint32_t v) { RegWrite(ea, v); }
// (what the natives not tried here use)
static uint32_t s_noIrq = 0;
extern "C" PPCGuestVars g_ppcGuest{ &s_noIrq };
extern "C" uint32_t mmio_read32(uint32_t ea) { return RegRead(ea); }
extern "C" void mmio_write32(uint32_t ea, uint32_t v) { RegWrite(ea, v); }
extern "C" void gx_pipe_flush() {}
extern "C" void ppc_mtspr(PPCContext&, uint8_t*, uint32_t, uint32_t) {}
void GX_PipeTake() {}
void GPFifo_Write8(uint8_t) {}
void GPFifo_Write32(uint32_t) {}
void GPFifo_WriteBytes(const uint8_t*, uint32_t) {}
bool Cpu_VirtualCode32(uint32_t, uint32_t&) { return false; }
uint64_t Timebase_Now() { return 0; }
void Log_Write(int, const std::string&) {}
[[noreturn]] void Fatal(const std::string& text)
{
    printf("FATAL %s\n", text.c_str());
    exit(3);
}

// ---------------------------------------------------------------- the paging game
constexpr uint32_t kTable = 0x00400000, kFrames = 0x00500000, kSegment = 0x123;   // the page table, the frames, SR7
static MmuLookup s_mmu;
static const uint32_t s_bats[48] = {};
static int s_frames = 1;
struct Page
{
    uint32_t vpage;
    int frame;
};
static std::vector<Page> s_in;                               // the pages that are in, the oldest first
static std::map<uint32_t, std::vector<uint8_t>> s_store;     // the others
static bool s_inGame = false;
int g_faults = 0, g_nativeFaults = 0;

InGame::InGame() : before(s_inGame) { s_inGame = true; }
InGame::~InGame() { s_inGame = before; }

static uint32_t FrameAt(int frame) { return 0x80000000u | (kFrames + (uint32_t)frame * 0x1000); }
static uint32_t Pte(uint32_t vpage)
{
    const uint32_t hash = kSegment ^ (vpage & 0xFFFF);
    return 0x80000000u | kTable | ((hash & 0x3FF) << 6);
}
static std::vector<uint8_t>& Stored(uint32_t vpage)
{
    auto& page = s_store[vpage];
    page.resize(0x1000);
    return page;
}
void PageOut(uint32_t ea)
{
    const auto it = std::find_if(s_in.begin(), s_in.end(), [&](const Page& p) { return p.vpage == ea >> 12; });
    if (it == s_in.end()) return;
    memcpy(Stored(it->vpage).data(), GuestPtr(FrameAt(it->frame)), 0x1000);
    Write32(Pte(it->vpage), 0);
    s_in.erase(it);
    s_mmu.Flush();   // (tlbie)
}
void PageIn(uint32_t ea)
{
    const uint32_t vpage = ea >> 12;
    if (std::any_of(s_in.begin(), s_in.end(), [&](const Page& p) { return p.vpage == vpage; })) return;
    if ((int)s_in.size() == s_frames) PageOut(s_in.front().vpage << 12);
    int frame = 0;
    while (std::any_of(s_in.begin(), s_in.end(), [&](const Page& p) { return p.frame == frame; })) frame++;
    memcpy(GuestPtr(FrameAt(frame)), Stored(vpage).data(), 0x1000);
    Write32(Pte(vpage), 0x80000000u | kSegment << 7 | ((vpage >> 10) & 0x3F));
    Write32(Pte(vpage) + 4, (FrameAt(frame) & 0x1FFFFFFF) | 2);
    s_in.push_back({ vpage, frame });
}
void ResetPager(int frames)
{
    while (!s_in.empty()) PageOut(s_in.front().vpage << 12);
    s_store.clear();
    s_frames = frames;
    g_faults = g_nativeFaults = g_originalCalls = g_regReads = g_regWrites = 0;
}
static uint8_t* Byte(uint32_t ea)
{
    if (ea >> 28 == 8) return GuestPtr(ea);
    for (const Page& p : s_in)
        if (p.vpage == ea >> 12) return GuestPtr(FrameAt(p.frame) + (ea & 0xFFF));
    return Stored(ea >> 12).data() + (ea & 0xFFF);
}
uint32_t Peek(uint32_t ea) { return (uint32_t)Byte(ea)[0] << 24 | Byte(ea)[1] << 16 | Byte(ea)[2] << 8 | Byte(ea)[3]; }
void Poke(uint32_t ea, uint32_t v)
{
    for (uint32_t i = 0; i < 4; i++) *Byte(ea + i) = (uint8_t)(v >> (24 - 8 * i));
}

extern "C" uint32_t ppc_mmu_translate(PPCContext&, uint8_t*, uint32_t ea, uint32_t write)
{
    for (int i = 0; i < 2; i++)
    {
        uint32_t at;
        if (s_mmu.Find(s_bats, kTable, kSegment, ea, write != 0, at)) return at;
        g_faults++;
        if (!s_inGame) g_nativeFaults++;
        PageIn(ea);   // (the game's page fault handler)
    }
    printf("FATAL %08x isn't mapped\n", ea);
    exit(3);
}
bool Cpu_MmuLookup(const PPCContext&, uint32_t ea, uint32_t bytes, bool write, uint32_t& at)
{
    if (ea >> 28 == 8)
    {
        at = ea;
        return true;
    }
    if (((ea & 0xFFF) + bytes) > 0x1000) return false;
    return s_mmu.Find(s_bats, kTable, kSegment, ea, write, at);
}
uint32_t Load(PPCContext& ctx, uint32_t ea) { return Read32(ppc_mmu_ea(ctx, g_base, ea, 0)); }
void Store(PPCContext& ctx, uint32_t ea, uint32_t v) { Write32(ppc_mmu_ea(ctx, g_base, ea, 1), v); }

extern "C" void ppc_call_indirect(PPCContext& ctx, uint8_t*, uint32_t addr)
{
    InGame game;
    const auto it = g_functions.find(addr);
    if (it != g_functions.end()) it->second(ctx);
}
PPCContext NewContext()
{
    PPCContext ctx{};
    ctx.r[13] = kSmallData;
    ctx.r[1] = kStack;
    ctx.msr = 0x10;
    return ctx;
}

// ---------------------------------------------------------------- the walk
static void WalkTests()
{
    ResetPager(1);
    const uint32_t a = kVirtual + 0x10, b = kVirtual + 0x1010;
    PageIn(a);
    uint32_t at = 0;
    CHECK(s_mmu.Find(s_bats, kTable, kSegment, a, false, at) && at == FrameAt(0) + 0x10);
    CHECK((Read32(Pte(a >> 12) + 4) & 0x180) == 0x100);   // (referenced, not changed)
    // (a page looked up by a read before: a write still marks it changed)
    CHECK(s_mmu.Find(s_bats, kTable, kSegment, a, true, at) && (Read32(Pte(a >> 12) + 4) & 0x180) == 0x180);
    CHECK(!s_mmu.Find(s_bats, kTable, kSegment, b, false, at));   // (not in: a "no", nothing run)
    CHECK(g_faults == 0);
    PageIn(b);   // (which puts a out)
    CHECK(!s_mmu.Find(s_bats, kTable, kSegment, a, false, at));
    CHECK(s_mmu.Find(s_bats, kTable, kSegment, b, false, at) && at == FrameAt(0) + 0x10);
    // the secondary group
    Write32(Pte(b >> 12), 0);
    s_mmu.Flush();
    const uint32_t second = 0x80000000u | kTable | ((~(kSegment ^ ((b >> 12) & 0xFFFF)) & 0x3FF) << 6);
    Write32(second, 0x80000000u | kSegment << 7 | 0x40 | ((b >> 22) & 0x3F));
    Write32(second + 4, (FrameAt(3) & 0x1FFFFFFF) | 2);
    CHECK(s_mmu.Find(s_bats, kTable, kSegment, b, false, at) && at == FrameAt(3) + 0x10);
    Write32(second, 0);
    s_mmu.Flush();
    // the BATs: DBAT3 over the locked cache (left as it is), DBAT5 over 1 MB of main memory
    uint32_t bats[48] = {};
    bats[14] = 0xE0000002, bats[15] = 0xE0000002;
    bats[26] = 0x7000001E, bats[27] = 0x00100002;
    CHECK(s_mmu.Find(bats, kTable, kSegment, 0xE0000040, true, at) && at == 0xE0000040);
    CHECK(s_mmu.Find(bats, kTable, kSegment, 0x700FFFF0, true, at) && at == 0x801FFFF0);
    CHECK(!s_mmu.Find(bats, kTable, kSegment, 0x70100000, true, at));
}

// ---------------------------------------------------------------- the disc natives
constexpr uint32_t kExecuting = kSmallData + 0x100, kCurCmd = kSmallData + 0x104, kRetry = kSmallData + 0x108,
                   kCanceling = kSmallData + 0x10C, kLastState = kSmallData + 0x110, kDummy = 0x80120000;
constexpr uint32_t kStateBusyFn = 0x80010000, kStateReady = 0x80010100, kLowReadFn = 0x80010200, kUserCb = 0x80010300,
                   kBusyAt = 0x80011000, kJumpTable = 0x80012000, kCbBusyFn = 0x80013000;
static std::vector<uint32_t> s_reads, s_ended;   // DVDLowRead's arguments; the user's callback's

// the block with its first 32 bytes on one page and the count of bytes read on the next
constexpr uint32_t kBlock = kVirtual + 0x1000 - 32;

static void OriginalStateBusy(PPCContext& ctx, uint8_t*)
{
    InGame game;
    g_originalCalls++;
    const uint32_t block = (uint32_t)ctx.r[3];
    const uint32_t left = Load(ctx, block + 20) - Load(ctx, block + 32);
    Store(ctx, block + 28, std::min(left, 0x80000u));
    s_reads = { Load(ctx, block + 24) + Load(ctx, block + 32), Load(ctx, block + 28), Load(ctx, block + 16) + Load(ctx, block + 32) };
}
static void OriginalCbForStateBusy(PPCContext& ctx, uint8_t*)
{
    InGame game;
    g_originalCalls++;
    const uint32_t block = Read32(kExecuting);
    const uint32_t done = Load(ctx, block + 32) + Load(ctx, block + 28) - DI_Read32(0x18);
    Store(ctx, block + 32, done);
    Write32(kRetry, 0);
    Write32(kExecuting, kDummy);
    Store(ctx, block + 12, 0);
    const uint32_t cb = Load(ctx, block + 40);
    ctx.r[3] = Load(ctx, block + 32);
    ppc_call_indirect(ctx, g_base, cb);
}

static void SetBlock(uint32_t block)
{
    Poke(block + 0, 0);
    Poke(block + 8, 1);              // (a read)
    Poke(block + 12, 1);             // (busy)
    Poke(block + 16, 0x2000);        // (the disc's offset)
    Poke(block + 20, 0x100000);      // (its length)
    Poke(block + 24, 0x80800000);    // (where to)
    Poke(block + 28, 0x80000);       // (this piece)
    Poke(block + 32, 0x80000);       // (done before)
    Poke(block + 40, kUserCb);
}

static void DvdTests()
{
    s_busy.state = s_cbBusy.state = 1;
    s_busy.build = &kBusyBuilds[1];
    s_busy.at = s_busy.self = kBusyAt;
    s_busy.lastState = kLastState;
    s_busy.jumpTable = kJumpTable;
    s_busy.lowRead = kLowReadFn;
    s_busy.cb = kCbBusyFn;
    Write32(kJumpTable + 4, kBusyAt + 4 * s_busy.build->readAt);
    s_cbBusy.executing = kExecuting;
    s_cbBusy.curCmd = kCurCmd;
    s_cbBusy.retry = kRetry;
    s_cbBusy.canceling = kCanceling;
    s_cbBusy.dummy = kDummy;
    s_cbBusy.stateBusy = kStateBusyFn;
    s_cbBusy.stateReady = kStateReady;
    g_originals[(size_t)GA::stateBusy] = OriginalStateBusy;
    g_originals[(size_t)GA::cbForStateBusy] = OriginalCbForStateBusy;
    g_functions[kLowReadFn] = [](PPCContext& c) { s_reads = { (uint32_t)c.r[3], (uint32_t)c.r[4], (uint32_t)c.r[5] }; };
    g_functions[kUserCb] = [](PPCContext& c) { s_ended.push_back((uint32_t)c.r[3]); };

    // the end of a read's last piece. 0: both pages in; 1: the first, 2: the second, 3: none, and
    // room for one, so that each page fault puts out the page of what was looked up before it;
    // 4: a block in main memory
    for (int which = 0; which < 5; which++)
    {
        const uint32_t block = which == 4 ? 0x80130000 : kBlock;
        ResetPager(which == 0 ? 2 : 1);
        SetBlock(block);
        if (which == 0 || which == 1) PageIn(kBlock);
        if (which == 0 || which == 2) PageIn(kBlock + 32);
        Write32(kExecuting, block);
        Write32(kCurCmd, 1);
        Write32(kRetry, 7);
        Write32(kCanceling, 0);
        g_regs[0xCC006018] = 0;
        s_ended.clear();
        PPCContext ctx = NewContext();
        ctx.r[3] = 1;   // (the transfer ended well)
        ovr_cbForStateBusy(ctx, g_base);
        CHECK(g_nativeFaults == 0);
        CHECK(g_originalCalls == (which >= 1 && which <= 3));
        CHECK(Peek(block + 32) == 0x100000);
        CHECK(Peek(block + 28) == 0x80000);
        CHECK(Peek(block + 20) == 0x100000);
        CHECK(Peek(block + 12) == 0);
        CHECK(Peek(block + 8) == 1);
        CHECK(Peek(block + 0) == 0);
        CHECK(s_ended == std::vector<uint32_t>{ 0x100000 });
        CHECK(Read32(kExecuting) == kDummy && Read32(kRetry) == 0);
    }

    // the next piece issued
    for (int which = 0; which < 5; which++)
    {
        const uint32_t block = which == 4 ? 0x80130000 : kBlock;
        ResetPager(which == 0 ? 2 : 1);
        SetBlock(block);
        Poke(block + 28, 0);
        if (which == 0 || which == 1) PageIn(kBlock);
        if (which == 0 || which == 2) PageIn(kBlock + 32);
        Write32(kLastState, 0);
        s_reads.clear();
        PPCContext ctx = NewContext();
        ctx.r[3] = block;
        ovr_stateBusy(ctx, g_base);
        CHECK(g_nativeFaults == 0);
        const bool original = which >= 1 && which <= 3;
        CHECK(g_originalCalls == original);
        CHECK((g_regWrites == 0 && Read32(kLastState) == 0) == original);   // (left to the game's before anything was done)
        CHECK(Peek(block + 28) == 0x80000);
        CHECK((s_reads == std::vector<uint32_t>{ 0x80880000, 0x80000, 0x82000 }));
        CHECK((uint32_t)ctx.r[1] == kStack);
    }
}

int main()
{
    g_base = s_ram.data() - 0x80000000ull;
    g_mmuGame = g_mmuDolphin = true;
    WalkTests();
    DvdTests();
    GxTests();
    printf("mmu: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
