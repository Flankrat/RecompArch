// SPDX-License-Identifier: GPL-2.0-or-later
// A debugging aid for code the recompiler got wrong: RECOMP_DIFF=<address>[-<end>][,<count>]
// with a game library built by tools/build_game_dll.py --diff-check. (",interp" after the
// count: the watched functions run in the interpreter every time instead, nothing compared, for
// a function whose recompiled code crashes before a comparison could be made. ",args": the
// registers each of the first <count> calls gets, logged, nothing compared: where its buffers
// are.) Each function that starts
// at <address> (or anywhere from <address> up to <end>) is checked the first <count> times the
// game calls it (default 3): it runs twice from the same start, first its recompiled code, then
// the interpreter (runtime/cpu/interpreter.cpp) from the same registers and the same RAM. The
// functions it calls run as recompiled code both times, so only that function's own
// instructions differ. Every register and RAM range the two runs left differently is logged
// ("diff check: ..."), and a function whose checks all ran the same gets one line saying so.
// The interpreter's result is the one that stays (it follows the instruction set as written,
// as tools/recomp.py means to).
//
// Interrupts wait while the checked thread runs (g_diffThread; kernel/threads.cpp
// ppc_check_irq), so both runs see the same. A call in which the guest still switched threads
// or took an exception (kernel/threads.cpp g_guestEvents: a function that waits for another
// thread) isn't compared: the other thread's work would be in one run and not the other. It is
// logged as "not compared" and the function gets another try (at most 4 per check owed). The
// other thread takes interrupts as usual, so a wait for one still ends. Calls with side effects outside RAM (IOS,
// hardware registers) happen twice; check functions that compute (a decoder, a checksum), not
// ones that talk to the hardware. Each check copies MEM1 and MEM2 three times: a few hundred
// checks a run is fine.
//
// The library reaches the two functions below by name (ovr__RecompDiffCheck and
// ovr__RecompDiffTarget, as it reaches the runtime's overrides: game_dll.cpp FindOverride), so
// the program's interface to its libraries doesn't change; it hands over the function's
// address in ctx.ear (ppc_context.h PPC_COUNT_CALL).
#include "ppc_context.h"
#include "../game_addrs.h"
#include "../kernel/memory.h"
#include "../log.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <format>
#include <string>
#include <unordered_map>
#include <vector>

extern "C" PPCFunc ppc_lookup(uint32_t addr);
void Interp_RunRest(PPCContext& ctx, uint8_t* base, uint32_t addr, uint32_t ret);
extern uint64_t g_guestEvents;   // thread switches + exceptions so far (kernel/threads.cpp)
// The guest thread (OS current thread, 800000E4) whose check is running: interrupts wait while
// it runs (kernel/threads.cpp ppc_check_irq), not while another thread does.
uint32_t g_diffThread = 0;

namespace
{
uint32_t s_lo = 0, s_end = 0, s_count = 3;
bool s_interpOnly = false;   // ",interp": the watched functions only run in the interpreter
bool s_argsOnly = false;     // ",args": log r3-r10 and lr of the first <count> calls, compare nothing

void ReadTarget()
{
    static bool read = false;
    if (read) return;
    read = true;
    const char* e = getenv("RECOMP_DIFF");
    if (!e) return;
    char* p = nullptr;
    s_lo = (uint32_t)strtoul(e, &p, 16);
    s_end = s_lo + 4;
    if (p && *p == '-') s_end = (uint32_t)strtoul(p + 1, &p, 16);
    if (p && *p == ',') s_count = (uint32_t)strtoul(p + 1, &p, 10);
    if (p && !strcmp(p, ",interp")) s_interpOnly = true;
    if (p && !strcmp(p, ",args")) s_argsOnly = true;
    LOG_INFO("diff check: watching the functions from {:08x} to {:08x}, {}", s_lo, s_end,
             s_interpOnly ? "run in the interpreter every time" : std::format("{} calls each", s_count));
}

// one snapshot of the guest: MEM1 and MEM2
struct Ram
{
    std::vector<uint8_t> mem1, mem2;
    void Take()
    {
        mem1.assign(GuestPtr(0x80000000), GuestPtr(0x80000000) + MEM1_SIZE);
        mem2.assign(GuestPtr(0x90000000), GuestPtr(0x90000000) + MEM2_SIZE);
    }
    void Put() const
    {
        memcpy(GuestPtr(0x80000000), mem1.data(), MEM1_SIZE);
        memcpy(GuestPtr(0x90000000), mem2.data(), MEM2_SIZE);
    }
};

// the differing byte ranges of one memory area (ranges a few equal bytes apart count as one),
// at most `room` of them logged
int DiffRange(const uint8_t* a, const uint8_t* b, size_t size, uint32_t guest, int room)
{
    int n = 0;
    for (size_t i = 0; i < size;)
    {
        if (a[i] == b[i]) { i++; continue; }
        size_t j = i;
        while (j < size && (a[j] != b[j] || (j + 4 < size && memcmp(a + j, b + j, 4) != 0))) j++;
        if (n < room)
        {
            std::string ra, rb;
            for (size_t k = i; k < j && k < i + 16; k++)
            {
                ra += std::format("{:02x}", a[k]);
                rb += std::format("{:02x}", b[k]);
            }
            LOG_INFO("diff check:   {:08x} +{}: recompiled {} interpreter {}", guest + (uint32_t)i, j - i, ra, rb);
        }
        n++;
        i = j;
    }
    return n;
}

// logs what differs between the two runs; true if anything did
bool Compare(const PPCContext& c, const PPCContext& i, const Ram& rc, uint32_t addr, uint32_t call)
{
    std::vector<std::string> regs;
    for (int n = 0; n < 32; n++)
        if (c.r[n] != i.r[n]) regs.push_back(std::format("r{}: recompiled {:08x} interpreter {:08x}", n, c.r[n], i.r[n]));
    for (int n = 0; n < 32; n++)
        if (memcmp(&c.f[n], &i.f[n], sizeof(PPCFPR)))
        {
            uint64_t a, b;
            memcpy(&a, &c.f[n], 8);
            memcpy(&b, &i.f[n], 8);
            regs.push_back(std::format("f{}: recompiled {:016x} interpreter {:016x} (or its ps1)", n, a, b));
        }
    for (int n = 0; n < 32; n++)
        if (c.cr[n] != i.cr[n]) regs.push_back(std::format("cr bit {}: recompiled {} interpreter {}", n, c.cr[n], i.cr[n]));
    if (c.xer_ca != i.xer_ca || c.xer_so != i.xer_so || c.xer_ov != i.xer_ov)
        regs.push_back(std::format("xer ca/ov/so: recompiled {}{}{} interpreter {}{}{}", c.xer_ca, c.xer_ov, c.xer_so,
                                   i.xer_ca, i.xer_ov, i.xer_so));
    if (c.ctr != i.ctr) regs.push_back(std::format("ctr: recompiled {:08x} interpreter {:08x}", c.ctr, i.ctr));
    if (c.lr != i.lr) regs.push_back(std::format("lr: recompiled {:08x} interpreter {:08x}", c.lr, i.lr));
    bool memDiff = memcmp(rc.mem1.data(), GuestPtr(0x80000000), MEM1_SIZE) || memcmp(rc.mem2.data(), GuestPtr(0x90000000), MEM2_SIZE);
    if (regs.empty() && !memDiff) return false;
    LOG_INFO("diff check: {:08x} call {} ran differently:", addr, call);
    for (const std::string& s : regs) LOG_INFO("diff check:   {}", s);
    int mem = DiffRange(rc.mem1.data(), GuestPtr(0x80000000), MEM1_SIZE, 0x80000000, 24);
    mem += DiffRange(rc.mem2.data(), GuestPtr(0x90000000), MEM2_SIZE, 0x90000000, std::max(0, 24 - mem));
    LOG_INFO("diff check: {:08x} call {}: {} registers and {} memory ranges differ", addr, call, regs.size(), mem);
    return true;
}

struct Seen { uint32_t calls = 0, tries = 0; bool differed = false; };
std::unordered_map<uint32_t, Seen> s_seen;

// ovr__RecompDiffCheck: a watched function was called (the library calls this in its place,
// with the function's address in ctx.ear)
void DiffCheck(PPCContext& __restrict ctx, uint8_t* __restrict base)
{
    ReadTarget();
    uint32_t addr = ctx.ear;
    PPCFunc fn = ppc_lookup(addr);
    Seen& s = s_seen[addr];
    if (s_argsOnly)
    {
        // where a function is called from and with what (its buffers, say), then run as usual
        if (s.calls++ < s_count)
            LOG_INFO("diff check: {:08x} call {}: r3 {:08x} r4 {:08x} r5 {:08x} r6 {:08x} r7 {:08x} r8 {:08x} r9 {:08x} r10 {:08x} lr {:08x}",
                     addr, s.calls, ctx.r[3], ctx.r[4], ctx.r[5], ctx.r[6], ctx.r[7], ctx.r[8], ctx.r[9], ctx.r[10], ctx.lr);
        ctx.ear = 0;
        return;
    }
    if (s_interpOnly)
    {
        // the function's own code from the interpreter, every call (its callees stay
        // recompiled): the game going on where the recompiled code fails puts the fault in
        // this function's recompiled code
        if (!s.calls++) LOG_INFO("diff check: {:08x} runs in the interpreter from now on", addr);
        Interp_RunRest(ctx, base, addr, ctx.lr);
        return;
    }
    // (a function that keeps switching threads gets a few tries per check it owes, no more)
    if (s.calls >= s_count || s.tries >= s_count * 4 || !fn)
    {
        // checked enough: back to the library, which runs it as usual (ctx.ear 0), so the
        // functions it calls are still checked (they wouldn't be inside a call made from here)
        ctx.ear = 0;
        return;
    }
    s.tries++;
    PPCContext start = ctx;
    Ram before, recompiled;
    before.Take();
    // interrupts wait while this thread runs the check (restored on every way out below)
    struct HoldIrq
    {
        uint32_t prev = g_diffThread;
        HoldIrq() { g_diffThread = Read32(0x800000E4); }
        ~HoldIrq() { g_diffThread = prev; }
    } hold;
    uint64_t events = g_guestEvents;
    fn(ctx, base);                       // 1: the recompiled code
    if (g_guestEvents != events)
    {
        // another thread ran (or an interrupt) in the middle: its work is in RAM now and the
        // interpreter's run would see none of it, so the runs can't be compared. This
        // call's result stays, as without the check.
        LOG_INFO("diff check: {:08x}: a call switched threads or took an interrupt; not compared", addr);
        return;
    }
    PPCContext afterRecompiled = ctx;
    recompiled.Take();
    before.Put();                        // 2: the interpreter, from the same start
    ctx = start;
    events = g_guestEvents;
    Interp_RunRest(ctx, base, addr, start.lr);
    if (g_guestEvents != events)
    {
        LOG_INFO("diff check: {:08x}: the interpreter's run switched threads or took an interrupt; not compared", addr);
        return;
    }
    s.calls++;
    if (Compare(afterRecompiled, ctx, recompiled, addr, s.calls)) s.differed = true;
    else if (s.calls == s_count && !s.differed)
        LOG_INFO("diff check: {:08x} ran the same in all {} checks", addr, s.calls);
}
const PPCOverrideReg s_diffCheckReg("ovr__RecompDiffCheck", DiffCheck);

// ovr__RecompDiffTarget: the watched range, start in r3 and length in r4 (0: none), asked once
// when the library loads
void DiffTarget(PPCContext& __restrict ctx, uint8_t* __restrict)
{
    ReadTarget();
    ctx.r[3] = s_lo;
    ctx.r[4] = s_end > s_lo ? s_end - s_lo : 0;
}
const PPCOverrideReg s_diffTargetReg("ovr__RecompDiffTarget", DiffTarget);
}   // namespace
