// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_mmu_test, the graphics natives (runtime/gx/native_gx.cpp, #included whole): called with
// pointers into a paging game's virtual memory, its pages in and out (mmu_test.h). See main.cpp.
#include "gx/native_gx.cpp"

#include "mmu_test.h"

std::unique_lock<std::mutex> GX_SyncGPUFor(GameWait) { return {}; }
bool GX_GpBehind() { return false; }

// a FIFO object with its base, end and size on one page and the rest on the next
constexpr uint32_t kFifo = kVirtual + 0x1000 - 12, kOut = kVirtual + 0x5000 - 4;   // (two outputs on two more pages)
constexpr uint32_t kCpuFifoAt = kSmallData + 0x10, kGpFifoAt = kSmallData + 0x14, kLinkedAt = kSmallData + 0x18,
                   kGxDataAt = kSmallData + 0x1C, kGxData = 0x80101000;

static void Regs()
{
    g_regs.clear();
    g_regs[0xCC000000] = 0x0E;   // (the GP idle, under its low watermark)
    g_regs[0xCC000030] = 0x40, g_regs[0xCC000032] = 1;         // (distance 0x10040)
    g_regs[0xCC000038] = 0x2000, g_regs[0xCC00003A] = 0x60;    // (read pointer 0x602000)
    g_regs[0xCC00300C] = 0x600000, g_regs[0xCC003010] = 0x61FFE0, g_regs[0xCC003014] = 0x612040;
}
static void SetFifo(uint32_t f)
{
    for (uint32_t o = 0; o < 0x24; o += 4) Poke(f + o, 0xAA000000 | o);
    Poke(f + 0x08, 0x20000);
    Poke(f + 0x14, 0x80610000);
    Poke(f + 0x18, 0x80604000);
}

static void Original(PPCContext&, uint8_t*)
{
    InGame game;
    g_originalCalls++;
    CHECK(g_regReads == 0 && g_regWrites == 0);   // (nothing of the call was done before it came here)
}
static uint32_t s_auxArgument = 0;
static void OriginalAux(PPCContext& ctx, uint8_t*)
{
    InGame game;
    g_originalCalls++;
    s_auxArgument = (uint32_t)ctx.r[3];
    Store(ctx, s_auxArgument, 0x80600000);
}

// One native: with every page in it does the work, with any one out the game's own function runs;
// a native never page faults
template <class Setup, class Check>
static void InAndOut(PPCFunc native, std::vector<uint32_t> pages, Setup setup, Check check)
{
    for (int out = -1; out < (int)pages.size(); out++)
    {
        ResetPager((int)pages.size());
        Regs();
        PPCContext ctx = NewContext();
        setup(ctx);
        for (uint32_t p : pages) PageIn(p);
        if (out >= 0) PageOut(pages[(size_t)out]);
        native(ctx, g_base);
        CHECK(g_nativeFaults == 0);
        CHECK(g_originalCalls == (out >= 0));
        if (out < 0) check(ctx);
    }
}

static void FifoTests()
{
    Write32(kGxDataAt, kGxData);
    s_shadow = { true, true, 13, 0x1C, 4 };
    g_originals[(size_t)GA::GXGetGPStatus] = Original;
    InAndOut(
        ovr_GXGetGPStatus, { kOut, kOut + 4 },
        [](PPCContext& ctx) {
            for (uint32_t i = 0; i < 5; i++) ctx.r[3 + i] = kOut + 1 + i;
            Poke(kOut, 0x55555555);
            Poke(kOut + 4, 0x55555555);
        },
        [](PPCContext&) { CHECK(Peek(kOut) == 0x55000101 && Peek(kOut + 4) == 0x01005555 && Read32(kGxData + 4) == 0x0E); });

    s_fifoPtrs = { true, true, 0x10, 0x14 };
    g_originals[(size_t)GA::GXGetFifoPtrs] = Original;
    // the GP's and the CPU's, neither's, the CPU's alone
    for (int kind = 0; kind < 3; kind++)
    {
        Write32(kCpuFifoAt, kind == 1 ? 0 : kFifo);
        Write32(kGpFifoAt, kind == 0 ? kFifo : 0);
        InAndOut(
            ovr_GXGetFifoPtrs, { kFifo, kFifo + 0x14, kOut, kOut + 4 },
            [](PPCContext& ctx) {
                SetFifo(kFifo);
                ctx.r[3] = kFifo;
                ctx.r[4] = kOut;
                ctx.r[5] = kOut + 4;
            },
            [&](PPCContext&) {
                const uint32_t rd = kind == 0 ? 0x80602000 : 0x80610000, wr = kind == 1 ? 0x80604000 : 0x80612040;
                CHECK(Peek(kOut) == rd && Peek(kOut + 4) == wr);
                CHECK(Peek(kFifo + 0x14) == rd && Peek(kFifo + 0x18) == wr);
                CHECK(Peek(kFifo + 0x1C) == (kind == 0 ? 0x10040u : kind == 1 ? 0x14000u : 0x2040u));
                CHECK(Peek(kFifo) == 0xAA000000 && Peek(kFifo + 0x20) == 0xAA000020);
            });
    }

    s_saveGp = { true, true, 0, 0x18, 0 };
    g_originals[(size_t)GA::GXSaveGPFifo] = Original;
    s_saveCpu = { true, true, 0, 0x18, 0, 0 };
    g_originals[(size_t)GA::__GXSaveCPUFifoAux] = Original;
    for (int linked = 0; linked < 2; linked++)
    {
        Write8(kLinkedAt, (uint8_t)linked);
        const auto setup = [](PPCContext& ctx) {
            SetFifo(kFifo);
            ctx.r[3] = kFifo;
        };
        InAndOut(ovr_GXSaveGPFifo, { kFifo, kFifo + 0x14 }, setup, [&](PPCContext&) {
            CHECK(Peek(kFifo + 0x14) == 0x80602000 && Peek(kFifo + 0x1C) == 0x10040);
            CHECK(Peek(kFifo) == (linked ? 0x80600000 : 0xAA000000) && Peek(kFifo + 4) == (linked ? 0x8061FFE0 : 0xAA000004));
            CHECK(Peek(kFifo + 0x18) == (linked ? 0x80612040 : 0x80604000) && Peek(kFifo + 8) == 0x20000);
        });
        InAndOut(ovr___GXSaveCPUFifoAux, { kFifo, kFifo + 0x14 }, setup, [&](PPCContext&) {
            CHECK(Peek(kFifo) == 0x80600000 && Peek(kFifo + 4) == 0x8061FFE0 && Peek(kFifo + 0x18) == 0x80612040);
            CHECK(Peek(kFifo + 0x14) == (linked ? 0x80602000 : 0x80610000) && Peek(kFifo + 0x1C) == (linked ? 0x10040u : 0x2040u));
        });
    }

    // the first SDK's, whose GXFlush (game code) puts the object's page out, or doesn't
    constexpr uint32_t kFlush = 0x80014000;
    s_saveCpu.flush = kFlush;
    g_originals[(size_t)GA::__GXSaveCPUFifoAux] = OriginalAux;
    for (int gone = 0; gone < 2; gone++)
    {
        ResetPager(2);
        Regs();
        SetFifo(kFifo);
        PageIn(kFifo);
        PageIn(kFifo + 0x14);
        g_functions[kFlush] = [gone](PPCContext& c) {
            c.r[3] = 0x1234;
            if (gone) PageOut(kFifo);
        };
        PPCContext ctx = NewContext();
        ctx.r[3] = kFifo;
        ovr___GXSaveCPUFifoAux(ctx, g_base);
        CHECK(g_nativeFaults == 0);
        CHECK(g_originalCalls == gone);
        CHECK(!gone || s_auxArgument == kFifo);
        CHECK(Peek(kFifo) == 0x80600000);
        CHECK(gone || Peek(kFifo + 0x18) == 0x80612040);
    }
}

static void PeekTests()
{
    s_peekArgb = s_peekZ = 1;
    g_originals[(size_t)GA::GXPeekARGB] = g_originals[(size_t)GA::GXPeekZ] = Original;
    const auto setup = [](PPCContext& ctx) {
        g_regs[0xC8000000 | 5 << 2 | 7 << 12] = 0x11223344;
        g_regs[0xC8400000 | 5 << 2 | 7 << 12] = 0x00ABCDEF;
        ctx.r[3] = 5, ctx.r[4] = 7, ctx.r[5] = kOut;
    };
    InAndOut(ovr_GXPeekARGB, { kOut }, setup, [](PPCContext&) { CHECK(Peek(kOut) == 0x11223344); });
    InAndOut(ovr_GXPeekZ, { kOut }, setup, [](PPCContext&) { CHECK(Peek(kOut) == 0x00ABCDEF); });
    // (over a page's end: the game's own)
    ResetPager(2);
    Regs();
    PPCContext ctx = NewContext();
    setup(ctx);
    ctx.r[5] = kOut + 2;
    PageIn(kOut);
    PageIn(kOut + 4);
    ovr_GXPeekARGB(ctx, g_base);
    CHECK(g_originalCalls == 1 && g_nativeFaults == 0);
}

// Pokemon XD's FIFO check in its paging program: natively while the record and the stack are in main
// memory, the game's own when either is paged
static void XdTests()
{
    constexpr uint32_t kRecord = 0x80140000, kOffAt = kSmallData + 0x40, kRecordAt = kSmallData + 0x44;
    enum : uint32_t { SaveCpu = 0x80015000, Other = 0x80015100, SetCpu = 0x80015200, Report = 0x80015300,
                      Sync = 0x80015400, Start = 0x80015500, Step = 0x80015600, End = 0x80015700 };
    g_originals[(size_t)GA::XDFifoWrapCheck] = Original;
    std::vector<uint32_t> calls;
    uint32_t saved = 0;   // (what GXSaveCPUFifo leaves as the write pointer)
    g_functions[SaveCpu] = [&](PPCContext& c) {
        CHECK((uint32_t)c.r[3] == kRecord + 8 && (uint32_t)c.r[1] == kStack - 48 && Read32(kStack - 48) == kStack);
        calls.push_back(SaveCpu);
        Write32(kRecord + 0x20, saved);
    };
    for (uint32_t f : { (uint32_t)Other, (uint32_t)SetCpu, (uint32_t)Report, (uint32_t)Sync, (uint32_t)Start, (uint32_t)End })
        g_functions[f] = [&calls, f](PPCContext&) { calls.push_back(f); };
    g_functions[Step] = [&](PPCContext&) {
        calls.push_back(Step);
        Write32(kRecord + 0x1C, Read32(kRecord + 0x1C) + 0x1000);
    };
    const auto run = [&](uint32_t record, uint32_t stack) {
        ResetPager(2);
        Regs();
        s_xdFifo = {};
        s_xdFifo.scanned = s_xdFifo.ok = true;
        s_xdFifo.off = 0x40, s_xdFifo.record = 0x44;
        s_xdFifo.saveCpu = SaveCpu, s_xdFifo.otherFifo = Other, s_xdFifo.setCpu = SetCpu, s_xdFifo.report = Report;
        s_xdFifo.pipeSync = Sync, s_xdFifo.timerStart = Start, s_xdFifo.timerStep = Step, s_xdFifo.timerEnd = End;
        Write32(kRecordAt, record);
        for (uint32_t o = 0; o < 0xC0; o += 4) Write32(kRecord + o, 0);
        Write32(kRecord + 0x00, 0x80600000);
        Write32(kRecord + 0x04, 0x20000);      // (the FIFO's size)
        Write32(kRecord + 0x08, 0x80600000);   // (the FIFO object: base, end, high watermark, pointers)
        Write32(kRecord + 0x0C, 0x80620000);
        Write32(kRecord + 0x14, 0x4000);
        Write32(kRecord + 0x1C, 0x80601000);
        Write32(kRecord + 0x88, 0x80600800);   // (its start)
        calls.clear();
        PPCContext ctx = NewContext();
        ctx.r[1] = stack;
        ovr_XDFifoWrapCheck(ctx, g_base);
        CHECK(g_nativeFaults == 0);
        CHECK((uint32_t)ctx.r[1] == stack);
    };
    Write32(kOffAt, 0);
    saved = 0x80606000;
    run(kRecord, kStack);
    CHECK(g_originalCalls == 0);
    CHECK((calls == std::vector<uint32_t>{ SaveCpu, Sync, Start, Step, Step, End }));   // (0x5000 behind: two steps to under 0x4000)
    CHECK(Read32(kRecord + 0xB4) == 0x5800 && Read32(kRecord + 0xB8) == 0x5800 && Read16(kRecord + 0xAE) == 0);
    // (the write pointer behind the start: four messages and a wrap counted)
    saved = 0x80600400;
    run(kRecord, kStack);
    CHECK(g_originalCalls == 0 && std::count(calls.begin(), calls.end(), (uint32_t)Report) == 4);
    CHECK(Read32(kRecord + 0xB4) == 0x1FC00 && Read16(kRecord + 0xAC) == 1);
    run(kVirtual, kStack);            // the record paged
    CHECK(g_originalCalls == 1 && calls.empty());
    run(kRecord, kVirtual + 0x800);   // the stack paged
    CHECK(g_originalCalls == 1 && calls.empty());
    run(0, kStack);                   // no record
    CHECK(g_originalCalls == 0 && calls.empty());
    Write32(kOffAt, 1);               // switched off
    run(kRecord, kStack);
    CHECK(g_originalCalls == 0 && calls.empty());
}

void GxTests()
{
    FifoTests();
    PeekTests();
    XdTests();
}
