// SPDX-License-Identifier: GPL-2.0-or-later
// (the native layer's state about the game's code is kept per program: game_addrs.h)
#define PPC_OVERRIDE_MODE PER_PROGRAM
// The native sound layer's boot (docs/fully-native.md 2b): the SDK's DSPInit, ARInit,
// __ARChecksize and AIInit natively. They run once, at boot, and were the last of the sound
// libraries' code on the hardware's registers: DSPInit clears the DSP's interrupt bits,
// ARInit writes the ARAM's refresh register back as it is, __ARChecksize finds how much ARAM
// there is (test patterns copied in and out of it, a few hundred register accesses) and AIInit
// sets the audio interface's start state.
//
// What the hardware part does is the same in every game (the SDK's own code, the same
// constants), so it is written here, with the register handlers (hw/dsp.cpp, hw/ai): ARAM is
// 16 MB with no expansion (Dolphin's too), so __ARChecksize's answer is that, and the ARAM's
// size register gets the value it writes for it (0x63 after the OS's 0x43).
//
// The rest is the library's own bookkeeping: its variables (the init flag, task lists,
// callbacks, the ARAM sizes, AIInit's timing bounds), small-data words the compiler placed
// differently in every game, and its calls into the OS (its version banner, the interrupt
// handlers). Those are read from the game's own function when the override first runs
// (ScanInit): each small-data store and what it stores (a constant, an argument, a call's
// result, a time in bus ticks), each call and its arguments, each hardware access. The native
// version does those stores and calls in the same order, and the hardware part as above. A
// function that doesn't scan cleanly (an instruction the scan doesn't know, a store of
// something it can't tell, hardware accesses other than the SDK's) keeps the game's own, with
// one line in the log saying why.
//
// RECOMP_NATIVE_VERIFY=1 (test aid): run the game's own function instead and check that every
// value the native one would store is what it stored (logged per function).
#include "../hw/dsp.h"
#include "../hw/hw.h"
#include "../game_addrs.h"
#include "../log.h"
#include "../kernel/memory.h"

#include <cstdlib>
#include <algorithm>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace {

// A register's value as far as the scan can tell
struct Val
{
    enum Kind : uint8_t { Unknown, Const, Arg3, Arg4, Sda, CallRet, Bus, Ticks } kind = Unknown;
    uint32_t v = 0;   // Const: the value; Sda: the r13 offset; CallRet: the call's index; Ticks: nanoseconds
};

// One thing the function does that the native version repeats or replaces
struct Step
{
    enum Kind : uint8_t { Store, Call, Hw } kind = Store;
    int32_t sda = 0;      // Store: the small-data word's r13 offset
    Val val;              // Store: what it stores; Hw: what a write writes
    uint32_t target = 0;  // Call: the function
    Val args[3];          // Call: r3-r5
    uint32_t addr = 0;    // Hw: the register's address
    bool write = false;   // Hw
};

struct Plan
{
    bool ok = false;
    std::string why;            // (when not ok)
    bool hasFlag = false;
    int32_t flag = 0;           // the init flag's r13 offset ("already done" when it is 1)
    bool hasEarly = false;
    uint32_t early = 0;         // what it returns then
    bool hasRet = false;
    int32_t retSda = 0;         // what it returns: a small-data word
    std::vector<Step> steps;
    std::vector<uint32_t> words;   // its code (the constants' checks)
    std::vector<int32_t> lfs;      // its float constants' r2 offsets, in order (the older ARInit's)
};

int32_t Simm(uint32_t w) { return (int16_t)(w & 0xFFFF); }

// rlwinm on a known value
uint32_t Rlwinm(uint32_t v, int sh, int mb, int me)
{
    const uint32_t r = sh ? (v << sh) | (v >> (32 - sh)) : v;
    const uint32_t m1 = 0xFFFFFFFFu >> mb, m2 = 0xFFFFFFFFu << (31 - me);
    return r & (mb <= me ? (m1 & m2) : (m1 | m2));
}

// The hardware registers the boot functions touch: the DSP interface's (0xCC005000) and the
// audio interface's (0xCC006C00, the Wii's 0xCD006C00)
bool IsHw(uint32_t a)
{
    return (a >= 0xCC005000 && a < 0xCC005200) || (a >= 0xCC006C00 && a < 0xCC006C20) || (a >= 0xCD006C00 && a < 0xCD006C20);
}

// Reads the function at FUNC up to its blr: see the top of the file
Plan ScanInit(uint32_t func)
{
    Plan p;
    Val r[32];
    r[3] = { Val::Arg3 };
    r[4] = { Val::Arg4 };
    int calls = 0;
    auto fail = [&](uint32_t pc, uint32_t w, const char* what) {
        p.why = std::format("{} at {:08x} ({:08x})", what, pc, w);
        return p;
    };
    // a memory access's address, when its base register is a known constant
    auto ea = [&](int a, uint32_t w, uint32_t& out) {
        if (a == 0 || r[a].kind != Val::Const) return false;
        out = r[a].v + (uint32_t)Simm(w);
        return true;
    };
    for (uint32_t pc = func, n = 0;; pc += 4, n++)
    {
        if (n >= 200) return fail(pc, 0, "no blr in 200 instructions");
        const uint32_t w = Read32(pc);
        p.words.push_back(w);
        if (w == 0x4E800020)   // blr
        {
            if (r[3].kind == Val::Sda) { p.hasRet = true; p.retSda = (int32_t)r[3].v; }
            break;
        }
        const int op = w >> 26, d = (w >> 21) & 31, a = (w >> 16) & 31, b = (w >> 11) & 31;
        uint32_t addr = 0;
        switch (op)
        {
        case 7:   // mulli: a time in nanoseconds times the bus clock's ticks per them
            r[d] = r[a].kind == Val::Bus ? Val{ Val::Ticks, (uint32_t)Simm(w) } : Val{};
            break;
        case 10: case 11: case 16:   // cmplwi, cmpwi, bc (the branches: the "already done" one)
            if (op == 11 && !p.hasFlag && r[a].kind == Val::Sda && Simm(w) == 1)
            {
                p.hasFlag = true;
                p.flag = (int32_t)r[a].v;
                // (and what the function returns then: "bc; li r3,X", ARInit's 0x4000)
                const uint32_t w2 = Read32(pc + 8);
                if ((w2 >> 26) == 14 && ((w2 >> 21) & 31) == 3 && ((w2 >> 16) & 31) == 0)
                {
                    p.hasEarly = true;
                    p.early = (uint32_t)Simm(w2);
                }
            }
            break;
        case 14:   // addi / li
            if (a == 0) r[d] = { Val::Const, (uint32_t)Simm(w) };
            else if (r[a].kind == Val::Const) r[d] = { Val::Const, r[a].v + (uint32_t)Simm(w) };
            else if (Simm(w) == 0) r[d] = r[a];
            else r[d] = {};
            break;
        case 15:   // addis / lis
            if (a == 0) r[d] = { Val::Const, (w & 0xFFFF) << 16 };
            else if (r[a].kind == Val::Const) r[d] = { Val::Const, r[a].v + ((w & 0xFFFF) << 16) };
            else r[d] = {};
            break;
        case 18:   // b / bl
            if (w & 1)
            {
                Step s;
                s.kind = Step::Call;
                s.target = pc + (uint32_t)((int32_t)((w & 0x03FFFFFC) << 6) >> 6);
                // (an argument the scan can't tell is passed as 0: the SDK's calls here that
                // take one pass something it can tell; __ARChecksize takes none)
                for (int i = 0; i < 3; i++) s.args[i] = r[3 + i];
                p.steps.push_back(s);
                for (int i = 0; i <= 12; i++) if (i != 1 && i != 2) r[i] = {};
                r[3] = { Val::CallRet, (uint32_t)calls++ };
            }
            break;   // (b: the "already done" path's jump to the end)
        case 19:   // crxor (a varargs call's), the rest no
            if (((w >> 1) & 0x3FF) != 193) return fail(pc, w, "an instruction the scan doesn't know");
            break;
        case 20:   // rlwimi
            r[a] = {};
            break;
        case 21:   // rlwinm
        {
            const Val s = r[d];
            if (s.kind == Val::Const) r[a] = { Val::Const, Rlwinm(s.v, b, (w >> 6) & 31, (w >> 1) & 31) };
            else if (s.kind == Val::Bus || s.kind == Val::Ticks) r[a] = s;
            else r[a] = {};
            break;
        }
        case 26:   // xori
            r[a] = r[d].kind == Val::Const ? Val{ Val::Const, r[d].v ^ (w & 0xFFFF) } : Val{};
            break;
        case 28:   // andi.
            r[a] = r[d].kind == Val::Const ? Val{ Val::Const, r[d].v & (w & 0xFFFF) } : Val{};
            break;
        case 24:   // ori
            if (r[d].kind == Val::Const) r[a] = { Val::Const, r[d].v | (w & 0xFFFF) };
            else if ((w & 0xFFFF) == 0) r[a] = r[d];
            else r[a] = {};
            break;
        case 31:
            switch ((w >> 1) & 0x3FF)
            {
            case 444:   // or (mr when rS == rB)
            case 28:    // and (the same register twice: a copy)
                r[a] = d == b ? r[d] : Val{};
                break;
            case 235:   // mullw: as mulli
                r[d] = r[a].kind == Val::Bus && r[b].kind == Val::Const ? Val{ Val::Ticks, r[b].v } :
                       r[b].kind == Val::Bus && r[a].kind == Val::Const ? Val{ Val::Ticks, r[a].v } : Val{};
                break;
            case 11:    // mulhwu: the divisions by constants (OSNanosecondsToTicks)
                r[d] = r[a].kind == Val::Ticks ? r[a] : r[b].kind == Val::Ticks ? r[b] :
                       (r[a].kind == Val::Bus || r[b].kind == Val::Bus) ? Val{ Val::Bus } : Val{};
                break;
            case 339: case 467:   // mfspr / mtspr (the link register)
                break;
            default:
                return fail(pc, w, "an instruction the scan doesn't know");
            }
            break;
        case 32:   // lwz
            if (a == 13) r[d] = { Val::Sda, (uint32_t)Simm(w) };
            else if (a == 1) r[d] = {};
            else if (ea(a, w, addr) && IsHw(addr)) { p.steps.push_back({ Step::Hw, 0, {}, 0, {}, addr, false }); r[d] = {}; }
            else if (ea(a, w, addr) && addr == 0x800000F8) r[d] = { Val::Bus };   // (the bus clock)
            else return fail(pc, w, "a load the scan doesn't know");
            break;
        case 40:   // lhz
            if (a == 1) r[d] = {};
            else if (ea(a, w, addr) && IsHw(addr)) { p.steps.push_back({ Step::Hw, 0, {}, 0, {}, addr, false }); r[d] = {}; }
            else return fail(pc, w, "a load the scan doesn't know");
            break;
        case 36:   // stw
            if (a == 13)
            {
                if (r[d].kind == Val::Unknown || r[d].kind == Val::Bus)
                    return fail(pc, w, "a small-data store of something the scan can't tell");
                Step s;
                s.kind = Step::Store;
                s.sda = Simm(w);
                s.val = r[d];
                p.steps.push_back(s);
            }
            else if (a == 1) {}
            else if (ea(a, w, addr) && IsHw(addr)) p.steps.push_back({ Step::Hw, 0, r[d], 0, {}, addr, true });
            else return fail(pc, w, "a store the scan doesn't know");
            break;
        case 48: case 50:   // lfs / lfd: the older ARInit's constants (r2), its stack (r1)
            if (a == 2 && op == 48) p.lfs.push_back(Simm(w));
            else if (a != 1 && a != 2) return fail(pc, w, "a load the scan doesn't know");
            break;
        case 54:   // stfd (the stack)
            if (a != 1) return fail(pc, w, "a store the scan doesn't know");
            break;
        case 59: case 63:   // the older ARInit's float arithmetic (checked by CheckArInit)
            break;
        case 46: case 47:   // lmw / stmw (the stack frame)
            if (a != 1) return fail(pc, w, "a load the scan doesn't know");
            if (op == 46) for (int i = d; i < 32; i++) r[i] = {};
            break;
        case 37:   // stwu (the stack frame)
            if (a != 1) return fail(pc, w, "a store the scan doesn't know");
            break;
        case 44:   // sth
            if (a == 1) {}
            else if (ea(a, w, addr) && IsHw(addr)) p.steps.push_back({ Step::Hw, 0, r[d], 0, {}, addr, true });
            else return fail(pc, w, "a store the scan doesn't know");
            break;
        default:
            return fail(pc, w, "an instruction the scan doesn't know");
        }
    }
    p.ok = true;
    return p;
}

// The function's hardware accesses, as "R0a W0a ..." (register offsets in its block), to check
// against the SDK's
std::string HwShape(const Plan& p)
{
    std::string s;
    for (const Step& st : p.steps)
        if (st.kind == Step::Hw)
            s += std::format("{}{}{:02x}", s.empty() ? "" : " ", st.write ? 'W' : 'R', st.addr & 0xFF);
    return s;
}

bool HasWord(const Plan& p, uint32_t mask, uint32_t want)
{
    for (uint32_t w : p.words)
        if ((w & mask) == want) return true;
    return false;
}

// OSNanosecondsToTicks(ns), as AIInit works it out (the bus clock at 0x800000F8: a quarter of
// it is the timebase; ticks = ns * (tb / 125000) / 8000, both divisions by multiplying)
uint32_t TicksOf(uint32_t ns)
{
    const uint32_t tb = Read32(0x800000F8) >> 2;
    const uint32_t perUs8 = (uint32_t)(((uint64_t)0x431BDE83 * tb) >> 32) >> 15;
    return (uint32_t)(((uint64_t)0x10624DD3 * (uint32_t)(perUs8 * ns)) >> 32) >> 9;
}

// Calls a game function with r3-r5 set, the game's registers kept; its r3 afterwards
uint32_t CallGame3(PPCContext& ctx, uint8_t* base, uint32_t func, uint32_t r3, uint32_t r4, uint32_t r5)
{
    PPCContext saved = ctx;
    ctx.r[1] -= 0x100;
    ctx.r[3] = r3;
    ctx.r[4] = r4;
    ctx.r[5] = r5;
    ctx.lr = 0;
    ppc_call_indirect(ctx, base, func);
    const uint32_t ret = (uint32_t)ctx.r[3];
    ctx = saved;
    return ret;
}

using HwFn = void (*)(PPCContext& ctx, uint8_t* base);

struct Native
{
    const char* name;
    Plan plan;
    bool scanned = false;
    std::vector<int> skipCalls;   // calls its hardware part makes itself (the Wii AIInit's, inside its "if")
};

const bool s_verify = [] { const char* e = getenv("RECOMP_NATIVE_VERIFY"); return e && *e == '1'; }();

uint32_t Eval(const Val& v, uint32_t r13, uint32_t a3, uint32_t a4, const std::vector<uint32_t>& rets)
{
    switch (v.kind)
    {
    case Val::Const: return v.v;
    case Val::Arg3: return a3;
    case Val::Arg4: return a4;
    case Val::Sda: return Read32(r13 + v.v);
    case Val::CallRet: return v.v < rets.size() ? rets[v.v] : 0;
    case Val::Ticks: return TicksOf(v.v);
    default: return 0;
    }
}

// RECOMP_NATIVE_VERIFY: after the game's own ran, are its small-data words what the native one
// would have stored? (values that came from calls aren't checked)
void Verify(const Native& n, uint32_t r13, uint32_t a3, uint32_t a4, bool wasDone)
{
    if (wasDone) return;   // (a later call: the game's returned at once, nothing to compare)
    int bad = 0, checked = 0;
    for (const Step& s : n.plan.steps)
    {
        if (s.kind != Step::Store || s.val.kind == Val::CallRet) continue;
        const uint32_t want = Eval(s.val, r13, a3, a4, {}), got = Read32(r13 + s.sda);
        checked++;
        if (want != got)
        {
            bad++;
            LOG_WARN("native boot: verify {}: r13{:+} is {:08x}, the native one stores {:08x}", n.name, s.sda, got, want);
        }
    }
    LOG_INFO("native boot: verify {}: {} of {} small-data stores the same", n.name, checked - bad, checked);
}

// Runs the plan: the stores and calls in order, the hardware part (HW) at the first hardware
// access. Returns what the function returns.
uint32_t Run(const Native& n, PPCContext& ctx, uint8_t* base, HwFn hw)
{
    const uint32_t r13 = (uint32_t)ctx.r[13], a3 = (uint32_t)ctx.r[3], a4 = (uint32_t)ctx.r[4];
    const Plan& p = n.plan;
    if (p.hasFlag && Read32(r13 + p.flag) == 1) return p.hasEarly ? p.early : (uint32_t)ctx.r[3];
    std::vector<uint32_t> rets;
    bool hwDone = false;
    int call = 0;
    for (const Step& s : p.steps)
    {
        switch (s.kind)
        {
        case Step::Store:
            Write32(r13 + s.sda, Eval(s.val, r13, a3, a4, rets));
            break;
        case Step::Call:
            if (std::find(n.skipCalls.begin(), n.skipCalls.end(), call++) != n.skipCalls.end())
            {
                rets.push_back(0);
                break;
            }
            rets.push_back(CallGame3(ctx, base, s.target, Eval(s.args[0], r13, a3, a4, rets),
                                     Eval(s.args[1], r13, a3, a4, rets), Eval(s.args[2], r13, a3, a4, rets)));
            break;
        case Step::Hw:
            if (!hwDone && hw) hw(ctx, base);
            hwDone = true;
            break;
        }
    }
    return p.hasRet ? Read32(r13 + p.retSda) : (uint32_t)ctx.r[3];
}

// Scans the function once and checks it against the SDK's (CHECK: its hardware accesses and
// constants); false: run the game's own
bool Ready(Native& n, uint32_t func, bool (*check)(const Plan&, std::string&))
{
    if (!n.scanned)
    {
        n.scanned = true;
        n.plan = ScanInit(func);
        if (n.plan.ok && !n.plan.hasFlag) { n.plan.ok = false; n.plan.why = "no init flag"; }
        if (n.plan.ok && check && !check(n.plan, n.plan.why)) n.plan.ok = false;
        if (n.plan.ok)
        {
            int stores = 0, calls = 0;
            for (const Step& s : n.plan.steps)
            {
                if (s.kind == Step::Store) stores++;
                if (s.kind == Step::Call) calls++;
            }
            LOG_INFO("native boot: {} natively (init flag r13{:+}, {} small-data stores, {} calls, hardware {})", n.name, n.plan.flag,
                     stores, calls, HwShape(n.plan).empty() ? "none" : HwShape(n.plan));
        }
        else
            LOG_INFO("native boot: {} stays the game's: {}", n.name, n.plan.why);
    }
    return n.plan.ok;
}

// ---- DSPInit: the DSP's interrupt bits written as 0 (left pending), its init bit (0x800) set,
// then halt and init cleared; the interrupt handler (__DSPHandler) and mask, the task lists
Native s_dspInit{ "DSPInit" };
bool CheckDspInit(const Plan& p, std::string& why)
{
    if (HwShape(p) != "R0a W0a R0a W0a") { why = "hardware " + HwShape(p); return false; }
    // (the masks: li -169 = 0xFF57, li -173 = 0xFF53, ori 0x800)
    if (!HasWord(p, 0xFC1FFFFF, 0x3800FF57) || !HasWord(p, 0xFC1FFFFF, 0x3800FF53) || !HasWord(p, 0xFC00FFFF, 0x60000800))
    {
        why = "not the SDK's masks";
        return false;
    }
    return true;
}
void DspInitRegs()
{
    DSP_Write16(0x0A, (uint16_t)((DSP_Read16(0x0A) & 0xFF57) | 0x800));
    DSP_Write16(0x0A, (uint16_t)(DSP_Read16(0x0A) & 0xFF53));
}
void DspInitHw(PPCContext&, uint8_t*) { DspInitRegs(); }

// ---- ARInit: the ARAM's refresh register (0x1A) written back as it was (its low byte kept),
// which changes nothing; then __ARChecksize (the override below, called like the game's).
// The older SDK's (Pikmin, Luigi's Mansion, Animal Crossing) works the refresh count out from
// the bus clock instead: (float)bus / A * B, truncated, as its low byte, A and B its two float
// constants (r2), its high byte kept.
Native s_arInit{ "ARInit" };
bool s_arInitOld = false;
float s_refreshDiv = 0, s_refreshMul = 0;
bool CheckArInit(const Plan& p, std::string& why)
{
    if (!p.hasEarly || !p.hasRet) { why = "not the SDK's returns"; return false; }
    if (HwShape(p) == "R1a R1a W1a" && p.lfs.empty()) return true;
    // (the older one: fsubs f1,f1,f2; fdivs f0,f1,f0; fmuls f0,f3,f0; fctiwz f0,f0, its constants
    // f0 and f3 loaded in that order)
    if (HwShape(p) == "R1a W1a" && p.lfs.size() == 2 && HasWord(p, ~0u, 0xEC211028) && HasWord(p, ~0u, 0xEC010024) &&
        HasWord(p, ~0u, 0xEC030032) && HasWord(p, ~0u, 0xFC00001E) && HasWord(p, ~0u, 0xC0020000 | (p.lfs[0] & 0xFFFF)) &&
        HasWord(p, ~0u, 0xC0620000 | (p.lfs[1] & 0xFFFF)))
    {
        s_arInitOld = true;
        return true;
    }
    why = "hardware " + HwShape(p);
    return false;
}
uint32_t ArInitOldRefresh(uint32_t r2)
{
    auto f = [](uint32_t bits) { float v; memcpy(&v, &bits, 4); return v; };
    const float div = f(Read32(r2 + s_arInit.plan.lfs[0])), mul = f(Read32(r2 + s_arInit.plan.lfs[1]));
    const float bus = (float)(double)Read32(0x800000F8);
    return (uint32_t)(int32_t)(mul * (bus / div)) & 0xFF;
}
void ArInitOldHw(PPCContext& ctx, uint8_t*)
{
    DSP_Write16(0x1A, (uint16_t)((DSP_Read16(0x1A) & 0xFF00) | ArInitOldRefresh((uint32_t)ctx.r[2])));
}

// ---- AIInit: the sample counter reset, both stream volumes 0, the stream trigger 0 (the
// rate converter's sync and the sample rates are its calls, native already). The Wii's (RVL
// SDK): its control register's bits 0, 2 and 4 cleared, volumes and trigger 0, the counter
// reset, and when the DSP's 32 kHz bit (0x40) is clear, the rate converter synced
// (__AI_SRC_INIT, native already) and the bit set.
Native s_aiInit{ "AIInit" };
bool s_aiInitWii = false;
uint32_t s_aiSrcInit = 0;   // (the Wii's: the call it makes in its "if")
bool CheckAiInitWii(const Plan& p, std::string& why)
{
    std::vector<const Step*> calls;
    for (const Step& s : p.steps)
        if (s.kind == Step::Call) calls.push_back(&s);
    if (calls.size() != 6 || !GameAddr(GA::__AI_SRC_INIT) || calls[2]->target != GameAddr(GA::__AI_SRC_INIT))
    {
        why = "not the RVL SDK's calls";
        return false;
    }
    // (li -22; rlwinm 0,27,25 and ori 0x20 (the counter's reset); rlwinm 26,31,31 and xori 1
    // (the 32 kHz bit, clear?); rlwinm 0,26,24 and ori 0x40; OSNanosecondsToTicks's constants)
    if (!HasWord(p, 0xFC1FFFFF, 0x3800FFEA) || !HasWord(p, 0xFC00FFFF, 0x540006F2) || !HasWord(p, 0xFC00FFFF, 0x60000020) ||
        !HasWord(p, 0xFC00FFFF, 0x5400D7FE) || !HasWord(p, 0xFC00FFFF, 0x68000001) || !HasWord(p, 0xFC00FFFF, 0x540006B0) ||
        !HasWord(p, 0xFC00FFFF, 0x60000040) || !HasWord(p, 0xFC1FFFFF, 0x3C00431C) || !HasWord(p, 0xFC1FFFFF, 0x3C001062))
    {
        why = "not the RVL SDK's masks";
        return false;
    }
    s_aiInitWii = true;
    s_aiSrcInit = calls[2]->target;
    s_aiInit.skipCalls = { 1, 2, 3 };   // (OSDisableInterrupts, __AI_SRC_INIT, OSRestoreInterrupts: AiInitWiiHw's)
    return true;
}
bool CheckAiInit(const Plan& p, std::string& why)
{
    if (HwShape(p) == "R00 W00 W04 W0c R00 W00 R00 R00 W00 R00 W00") return CheckAiInitWii(p, why);
    std::map<std::string, int> have;
    for (const Step& s : p.steps)
        if (s.kind == Step::Hw) have[std::format("{}{:02x}", s.write ? 'W' : 'R', s.addr & 0xFF)]++;
    const std::map<std::string, int> want{ { "R00", 1 }, { "W00", 1 }, { "R04", 2 }, { "W04", 2 }, { "W0c", 1 } };
    if (have != want) { why = "hardware " + HwShape(p); return false; }
    for (const Step& s : p.steps)
        if (s.kind == Step::Hw && s.write && (s.addr & 0xFF) == 0x0C && !(s.val.kind == Val::Const && s.val.v == 0))
        {
            why = "a trigger that isn't 0";
            return false;
        }
    // (the masks: rlwinm 0,27,25 and ori 0x20 (the counter's reset bit), rlwinm 0,24,15 and
    // 0,0,23 (the volumes); OSNanosecondsToTicks's 0x431BDE83 and 0x10624DD3)
    if (!HasWord(p, 0xFC00FFFF, 0x540006F2) || !HasWord(p, 0xFC00FFFF, 0x60000020) || !HasWord(p, 0xFC00FFFF, 0x5400061E) ||
        !HasWord(p, 0xFC00FFFF, 0x5400002E) || !HasWord(p, 0xFC1FFFFF, 0x3C00431C) || !HasWord(p, 0xFC1FFFFF, 0x3C001062))
    {
        why = "not the SDK's masks";
        return false;
    }
    return true;
}
void AiInitHw(PPCContext& ctx, uint8_t* base)
{
    if (s_aiInitWii)
    {
        AI_Write32(0x00, AI_Read32(0x00) & 0xFFFFFFEA);
        AI_Write32(0x04, 0);
        AI_Write32(0x0C, 0);
        AI_Write32(0x00, (AI_Read32(0x00) & ~0x20u) | 0x20);
        if (!(AI_Read32(0x00) & 0x40))
        {
            AI_Write32(0x00, AI_Read32(0x00) & ~0x40u);
            CallGame3(ctx, base, s_aiSrcInit, 0, 0, 0);
            AI_Write32(0x00, AI_Read32(0x00) | 0x40);
        }
        return;
    }
    AI_Write32(0x00, (AI_Read32(0x00) & ~0x20u) | 0x20);
    AI_Write32(0x04, AI_Read32(0x04) & 0xFFFF00FF);
    AI_Write32(0x04, AI_Read32(0x04) & 0xFFFFFF00);
    AI_Write32(0x0C, 0);
}

// ---- __ARChecksize: the ARAM's size. Natively: 16 MB of its own, no expansion. Its three
// small-data words are found by their stores: the internal size stored first (once), the
// expansion's in each of its cases, the total last (once); the older SDK's (Pikmin's) keeps the
// total only. The total also goes to the OS's word at 0x800000D0 (the ARAM's size).
struct ArSizes
{
    bool scanned = false, ok = false, three = false;   // three: the internal and expansion sizes too
    int32_t internal = 0, expansion = 0, total = 0;
} s_arSizes;
void ScanArChecksize(uint32_t func)
{
    s_arSizes.scanned = true;
    std::vector<int32_t> stores;
    for (uint32_t pc = func, n = 0; n < 4000; pc += 4, n++)
    {
        const uint32_t w = Read32(pc);
        if (w == 0x4E800020) break;
        if ((w >> 26) == 36 && ((w >> 16) & 31) == 13) stores.push_back(Simm(w));
    }
    std::map<int32_t, int> count;
    for (int32_t s : stores) count[s]++;
    // (both end with the total stored to the OS's word at 0x800000D0 too, uncached: lis 0xC000,
    // stw rX,0xD0(it))
    bool osWord = false;
    for (uint32_t pc = func, n = 0; n < 4000; pc += 4, n++)
    {
        const uint32_t w = Read32(pc);
        if (w == 0x4E800020) break;
        if ((w & 0xFC1FFFFF) == 0x3C00C000 && (Read32(pc + 4) & 0xFC00FFFF) == 0x900000D0) osWord = true;
    }
    if (osWord && stores.size() >= 3 && count.size() == 3 && count[stores.front()] == 1 && count[stores.back()] == 1 &&
        stores.front() != stores.back())
    {
        s_arSizes.internal = stores.front();
        s_arSizes.total = stores.back();
        for (auto& [off, c] : count)
            if (off != stores.front() && off != stores.back()) s_arSizes.expansion = off;
        s_arSizes.ok = s_arSizes.three = true;
        LOG_INFO("native boot: __ARChecksize natively (sizes at r13{:+}, r13{:+}, r13{:+})", s_arSizes.internal,
                 s_arSizes.expansion, s_arSizes.total);
    }
    else if (osWord && stores.size() == 1)
    {
        // (the older SDK's, Pikmin's: the total only)
        s_arSizes.total = stores.front();
        s_arSizes.ok = true;
        LOG_INFO("native boot: __ARChecksize natively (size at r13{:+})", s_arSizes.total);
    }
    else
        LOG_INFO("native boot: __ARChecksize stays the game's: {} small-data stores, {} words{}", stores.size(), count.size(),
                 osWord ? "" : ", no store to 0x800000D0");
}

// ---- DSPInit2: JAudio's own (Pikmin, Luigi's Mansion, Animal Crossing): the DSP's interrupt
// unmasked and its control register as DSPInit's, then JAudio's DSP boot with its argument (a
// panic if that fails). Read like the others (ScanInit) and checked against JAudio's: five
// calls (interrupts off, unmask, interrupts back, the boot, the panic), the control register's
// two read-modify-writes with DSPInit's masks, the boot's result compared with 1, the panic's
// line number (357) and message (lis r4 / addi r3,r2 / addi r5,r4).
struct
{
    bool scanned = false, ok = false;
    uint32_t unmask = 0, boot = 0, panic = 0, msgHi = 0;
    int32_t msgR2 = 0, fileLo = 0;
} s_dspInit2;
void ScanDspInit2(uint32_t f)
{
    s_dspInit2.scanned = true;
    Plan p = ScanInit(f);
    std::vector<uint32_t> calls;
    for (const Step& s : p.steps)
        if (s.kind == Step::Call) calls.push_back(s.target);
    std::string why = !p.ok ? p.why : calls.size() != 5 ? "not five calls" : HwShape(p) != "R0a W0a R0a W0a" ? "hardware " + HwShape(p) :
                      (!HasWord(p, 0xFC1FFFFF, 0x3800FF57) || !HasWord(p, 0xFC1FFFFF, 0x3800FF53) || !HasWord(p, 0xFC00FFFF, 0x60000800) ||
                       !HasWord(p, ~0u, 0x3C600100) || !HasWord(p, ~0u, 0x2C030001) || !HasWord(p, ~0u, 0x38800165)) ? "not JAudio's" : "";
    for (uint32_t w : p.words)
    {
        if ((w & 0xFFFF0000) == 0x3C800000 && !s_dspInit2.msgHi) s_dspInit2.msgHi = (w & 0xFFFF) << 16;
        if ((w & 0xFFFF0000) == 0x38620000) s_dspInit2.msgR2 = Simm(w);
        if ((w & 0xFFFF0000) == 0x38A40000) s_dspInit2.fileLo = Simm(w);
    }
    if (why.empty() && (!s_dspInit2.msgHi || !s_dspInit2.msgR2)) why = "no panic message";
    if (!why.empty())
    {
        LOG_INFO("native boot: DSPInit2 stays the game's: {}", why);
        return;
    }
    s_dspInit2.unmask = calls[1];
    s_dspInit2.boot = calls[3];
    s_dspInit2.panic = calls[4];
    s_dspInit2.ok = true;
    LOG_INFO("native boot: DSPInit2 natively (JAudio's)");
}

} // namespace

PPC_OVERRIDE(DSPInit2)
{
    if (!s_dspInit2.scanned) ScanDspInit2(GameAddr(GA::DSPInit2));
    if (!s_dspInit2.ok)
    {
        PPC_ORIGINAL(DSPInit2);
        return;
    }
    CallGame3(ctx, base, s_dspInit2.unmask, 0x01000000, 0, 0);
    DspInitRegs();
    // (its argument goes on to the boot: mr r30,r3 at the start, mr r3,r30 before the call)
    if (CallGame3(ctx, base, s_dspInit2.boot, (uint32_t)ctx.r[3], 0, 0) != 1)
        CallGame3(ctx, base, s_dspInit2.panic, (uint32_t)ctx.r[2] + s_dspInit2.msgR2, 357, s_dspInit2.msgHi + s_dspInit2.fileLo);
}

PPC_OVERRIDE(DSPInit)
{
    const bool ready = Ready(s_dspInit, GameAddr(GA::DSPInit), CheckDspInit);
    if (s_verify || !ready)
    {
        const uint32_t r13 = (uint32_t)ctx.r[13], a3 = (uint32_t)ctx.r[3], a4 = (uint32_t)ctx.r[4];
        const bool wasDone = ready && Read32(r13 + s_dspInit.plan.flag) == 1;
        PPC_ORIGINAL(DSPInit);
        if (s_verify && ready) Verify(s_dspInit, r13, a3, a4, wasDone);
        return;
    }
    Run(s_dspInit, ctx, base, DspInitHw);
}

PPC_OVERRIDE(ARInit)
{
    const bool ready = Ready(s_arInit, GameAddr(GA::ARInit), CheckArInit);
    if (s_verify || !ready)
    {
        const uint32_t r13 = (uint32_t)ctx.r[13], a3 = (uint32_t)ctx.r[3], a4 = (uint32_t)ctx.r[4];
        const bool wasDone = ready && Read32(r13 + s_arInit.plan.flag) == 1;
        PPC_ORIGINAL(ARInit);
        if (s_verify && ready) Verify(s_arInit, r13, a3, a4, wasDone);
        if (s_verify && ready && s_arInitOld && !wasDone)
            LOG_INFO("native boot: verify ARInit: refresh register {:04x}, the native one's low byte {:02x}", DSP_Read16(0x1A),
                     ArInitOldRefresh((uint32_t)ctx.r[2]));
        return;
    }
    // (the refresh register: unchanged, or the older SDK's count)
    ctx.r[3] = Run(s_arInit, ctx, base, s_arInitOld ? ArInitOldHw : nullptr);
}

PPC_OVERRIDE(AIInit)
{
    const bool ready = Ready(s_aiInit, GameAddr(GA::AIInit), CheckAiInit);
    if (s_verify || !ready)
    {
        const uint32_t r13 = (uint32_t)ctx.r[13], a3 = (uint32_t)ctx.r[3], a4 = (uint32_t)ctx.r[4];
        const bool wasDone = ready && Read32(r13 + s_aiInit.plan.flag) == 1;
        PPC_ORIGINAL(AIInit);
        if (s_verify && ready) Verify(s_aiInit, r13, a3, a4, wasDone);
        return;
    }
    Run(s_aiInit, ctx, base, AiInitHw);
}

PPC_OVERRIDE(__ARChecksize)
{
    if (!s_arSizes.scanned) ScanArChecksize(GameAddr(GA::__ARChecksize));
    const uint32_t r13 = (uint32_t)ctx.r[13];
    if (s_verify || !s_arSizes.ok)
    {
        PPC_ORIGINAL(__ARChecksize);
        if (s_verify && s_arSizes.ok)
            LOG_INFO("native boot: verify __ARChecksize: total {:08x}, internal {:08x}, expansion {:08x}, OS word {:08x} "
                     "(native 01000000 01000000 00000000 01000000), size register {:04x} (native 63 after 43)",
                     Read32(r13 + s_arSizes.total), s_arSizes.three ? Read32(r13 + s_arSizes.internal) : 0x01000000,
                     s_arSizes.three ? Read32(r13 + s_arSizes.expansion) : 0, Read32(0x800000D0), DSP_Read16(0x12));
        return;
    }
    // (the size register: 16 MB of its own, no expansion; the bits above its low six kept)
    DSP_Write16(0x12, (uint16_t)((DSP_Read16(0x12) & ~0x3F) | 0x23));
    if (s_arSizes.three)
    {
        Write32(r13 + s_arSizes.internal, 0x01000000);
        Write32(r13 + s_arSizes.expansion, 0);
    }
    Write32(r13 + s_arSizes.total, 0x01000000);
    Write32(0x800000D0, 0x01000000);
}

// Another program in main.dol's place (game_addrs.h): its boot functions are looked at again
ON_PROGRAM_SWITCH(NativeInitProgramSwitched)
{
    s_dspInit = Native{ "DSPInit" };
    s_arInit = Native{ "ARInit" };
    s_aiInit = Native{ "AIInit" };
    s_arInitOld = false;
    s_refreshDiv = s_refreshMul = 0;
    s_aiInitWii = false;
    s_aiSrcInit = 0;
}

// Another program in main.dol's place (game_addrs.h): its __ARChecksize and second DSPInit build are checked again there, not
// called at the old program's addresses
ON_PROGRAM_SWITCH(NativeInitSizesProgramSwitched)
{
    s_arSizes = decltype(s_arSizes){};
    s_dspInit2 = decltype(s_dspInit2){};
}
