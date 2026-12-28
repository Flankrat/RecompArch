// SPDX-License-Identifier: GPL-3.0-or-later
#include "cafe_cpu.h"

#include <set>

#include "../cpu/interp/interp_exec.h"
#include "cafe_loader.h"

namespace cafe
{
namespace
{
constexpr uint32 kUserQuantization = 896, kCoreNumber = 1007;   // UGQR0-7, UPIR

std::mutex s_interpretedLock;
std::set<uint32> s_interpreted, s_jumpedTo;

bool IsCode(uint32 address)
{
    // (below MEM2 lie the modules' code and the stubs; code a game makes itself lies in its data)
    return !(address & 3) && ((address >= MEMORY_CODE_AREA_ADDR && address < kSystemArea) ||
                              (address >= MEMORY_MEM2_AREA_ADDR && address < MEMORY_MEM2_AREA_END));
}
// The instructions that mean something else here than on a GameCube or Wii; false: not one of them
bool RunOwn(PPCContext& cpu, uint8_t* base, uint32 word)
{
    const uint32 d = word >> 21 & 31, a = word >> 16 & 31, b = word >> 11 & 31, extended = word >> 1 & 0x3FF;
    if (word >> 26 == 19 && extended == 150) { ESPRESSO_ISYNC(); return true; }
    if (word >> 26 != 31) return false;
    const uint32 ea = (a ? cpu.r[a] : 0) + cpu.r[b], number = b << 5 | a;
    switch (extended)
    {
    case 20: cpu.r[d] = espresso_lwarx(cpu, base, ea); return true;
    case 150: espresso_stwcx(cpu, base, ea, cpu.r[d]); return true;
    case 598: if (d == 1) ESPRESSO_LWSYNC(); else ESPRESSO_SYNC(); return true;
    case 854: ESPRESSO_LWSYNC(); return true;
    case 1014: espresso_dcbz(base, ea); return true;
    case 54: case 86: case 470: case 982: return true;       // dcbst dcbf dcbi icbi: nothing is kept
    case 339:
        if (number - kUserQuantization < 8) { cpu.r[d] = cpu.gqr[number - kUserQuantization]; return true; }
        if (number == kCoreNumber) { cpu.r[d] = espresso(cpu).core; return true; }
        return false;
    case 467:
        if (number - kUserQuantization >= 8) return false;
        cpu.gqr[number - kUserQuantization] = cpu.r[d];
        return true;
    default: return false;
    }
}
}

void CallGuest(PPCContext& cpu, uint32 address)
{
    espresso(cpu).target = address;
    const uint32 lr = cpu.lr, sp = cpu.r[1];
    FindFunction(address)(cpu, memory_base);
    // (a jump that goes on in this very function, but in a part of it that a compiler put elsewhere: that one
    // stands as a function of its own, and leaves through here)
    if (cpu.lr != lr && cpu.r[1] < sp) GoOnAtLr(cpu, sp);
    if (cpu.lr != lr) GameFailed(std::format("The game jumped to {:08X}, out of the function at {:08X} that the system had called.", cpu.lr, address));
}

// For the log, when a game goes where nothing is: what the processor held says which pointer was wrong
static void LogRegisters(const PPCContext& cpu)
{
    std::string text;
    for (int i = 0; i < 32; i++) text += std::format(" r{}={:08X}", i, (uint32)cpu.r[i]);
    LOG_INFO("registers:{} lr={:08X} ctr={:08X}", text, (uint32)cpu.lr, (uint32)cpu.ctr);
}

void SayPlace(const PPCContext* cpu, const char* who, void (*say)(const char* line))
{
    if (!cpu) return;
    char line[1024];
    int at = snprintf(line, sizeof line, "the game's registers, %s:", who);
    for (int i = 0; i < 32; i++) at += snprintf(line + at, sizeof line - at, " r%d=%08X", i, (uint32)cpu->r[i]);
    snprintf(line + at, sizeof line - at, " lr=%08X ctr=%08X", (uint32)cpu->lr, (uint32)cpu->ctr);
    say(line);
    // Each function's part of the stack begins with the address of its caller's, and the word after that one is where the
    // function goes back to. Only where stacks lie: whatever crashed may have left anything here
    const auto there = [](uint32 a) { return !(a & 3) && a >= MEMORY_CODE_AREA_ADDR && a < MEMORY_MEM2_AREA_END - 8; };     // (the first threads': behind the code)
    const auto word = [](uint32 a) { return (uint32)*(const uint32be*)(memory_base + a); };
    at = snprintf(line, sizeof line, "the game's functions, by where each goes back to:");
    uint32 sp = (uint32)cpu->r[1];
    for (int i = 0; i < 40 && there(sp); i++)
    {
        const uint32 caller = word(sp);
        if (caller <= sp || !there(caller)) break;
        at += snprintf(line + at, sizeof line - at, " %08X", word(caller + 4));
        sp = caller;
    }
    say(line);
}
void SayWhereGuestIs(void (*say)(const char* line))
{
    if (!memory_base) return;
    char line[64];
    snprintf(line, sizeof line, "the game's memory lies at %llx", (unsigned long long)(uintptr_t)memory_base);
    say(line);
    static const char* const kCores[] = { "core 0", "core 1", "core 2" };
    for (int core = 0; core < 3; core++) SayPlace(CpuOfCore(core), kCores[core], say);
}

// Runs a function from pc on. Gives back the recompiled function it ends with a jump to, null when it returned.
static PPCFunc Run(PPCContext& __restrict ctx, uint8_t* __restrict base, uint32 pc, uint32 entrySp)
{
    if (!IsCode(pc))
    {
        LogRegisters(ctx);
        GameFailed(std::format("The game jumped to {:08X}, where there is no code (from {:08X}).", pc, ctx.lr));
    }
    Interpreter interpreter(ctx, base, 0);
    for (;;)
    {
        const uint32 word = ld32n(base, pc);
        espresso(ctx).cycles_left--;
        if (RunOwn(ctx, base, word)) { pc += 4; continue; }
        const InterpStep step = Interp_Execute(interpreter, pc, word);
        switch (step.outcome)
        {
        case InterpOutcome::Next: pc += 4; continue;
        case InterpOutcome::Again: continue;
        case InterpOutcome::Branch: break;
        default: GameFailed(std::format("The game ran into {:08X} at {:08X}, which is no instruction of its processor (from {:08X}).", word, pc, ctx.lr));
        }
        const uint32 target = step.target & ~3u;
        if (step.link)
        {
            espresso(ctx).target = target;
            FindFunction(target)(ctx, base);
            // (as ESPRESSO_CAME_BACK: right after the call, elsewhere in this function, or further out)
            if (ctx.lr != pc + 4 && ctx.r[1] >= entrySp) return nullptr;
            pc = ctx.lr & ~3u;
            continue;
        }
        if (step.kind == InterpBranchKind::Bclr)
        {
            // (after a jump out of open functions this can be the return of a function that was called
            // by the one we stand for, not that one's own: a compiler puts part of a function elsewhere)
            if (ctx.r[1] >= entrySp) return nullptr;
            pc = target;
            continue;
        }
        if (target <= pc && espresso(ctx).cycles_left < 0) StopPoint(ctx);
        if (HasFunction(target))              // on in recompiled code; that returns to our caller
        {
            espresso(ctx).target = target;
            return FindFunction(target);
        }
        if (!IsCode(target)) GameFailed(std::format("The game jumped to {:08X}, where there is no code (from {:08X}).", target, pc));
        pc = target;
    }
}
void Interpret(PPCContext& __restrict ctx, uint8_t* __restrict base) 
{
    const uint32 pc = espresso(ctx).target;
    {
        std::lock_guard lock(s_interpretedLock);
        if (s_interpreted.insert(pc).second) LOG_INFO("code at {:08X} was not recompiled: interpreted (called from {:08X})", pc, ctx.lr);
    }
    // (a real jump: two functions of a loop that jump to each other mustn't fill the stack)
    if (const PPCFunc next = Run(ctx, base, pc, ctx.r[1])) [[clang::musttail]] return next(ctx, base);
}
void GoOnAtLr(PPCContext& cpu, uint32 entrySp) 
{
    {
        std::lock_guard lock(s_interpretedLock);
        const uint32 to = cpu.lr & ~3u;
        if (s_jumpedTo.insert(to).second) LOG_INFO("a jump out of open functions to {:08X}: the rest of that function is interpreted", to);
    }
    do
        if (const PPCFunc next = Run(cpu, memory_base, cpu.lr & ~3u, entrySp)) next(cpu, memory_base);
    while (cpu.r[1] < entrySp);
}
std::vector<uint32> InterpretedCode()
{
    std::lock_guard lock(s_interpretedLock);
    return { s_interpreted.begin(), s_interpreted.end() };
}

namespace host
{
void Trap(PPCContext& cpu, uint32 address, uint32 conditions, uint32 a, uint32 b)
{
    const sint32 sa = (sint32)a, sb = (sint32)b;
    const uint32 held = (sa < sb ? 16 : 0) | (sa > sb ? 8 : 0) | (a == b ? 4 : 0) | (a < b ? 2 : 0) | (a > b ? 1 : 0);
    if (held & conditions) GameFailed(std::format("The game stopped itself at {:08X} (a trap; from {:08X}).", address, cpu.lr));
}
bool Illegal(PPCContext& cpu, uint32 address, uint32 word)
{
    // The word can have become an instruction since the build (code the game writes over itself).
    if (ld32n(memory_base, address) == word)
        GameFailed(std::format("The game ran into {:08X} at {:08X}, which is no instruction of its processor (from {:08X}).", word, address, cpu.lr));
    espresso(cpu).target = address;
    Interpret(cpu, memory_base);
    return true;
}
// lswi, stswi, lswx, stswx: count bytes, four to a register, the first one highest; after r31 comes r0
void LoadString(PPCContext& cpu, uint8* base, uint32 address, uint32 firstRegister, uint32 count)
{
    for (uint32 i = 0; i < count; i++)
    {
        uint32& r = cpu.r[(firstRegister + i / 4) & 31];
        if (i % 4 == 0) r = 0;
        r |= (uint32)base[address + i] << (24 - 8 * (i % 4));
    }
}
void StoreString(PPCContext& cpu, uint8* base, uint32 address, uint32 firstRegister, uint32 count)
{
    for (uint32 i = 0; i < count; i++) base[address + i] = (uint8)(cpu.r[(firstRegister + i / 4) & 31] >> (24 - 8 * (i % 4)));
}
uint32 ReadRegister(PPCContext& cpu, uint32 number)
{
    if (number == 268) return (uint32)Ticks();
    if (number == 269) return (uint32)(Ticks() >> 32);
    LOG_WARN("the game reads special register {}, which a game's own code can't on the console (from {:08X})", number, cpu.lr);
    return 0;
}
void WriteRegister(PPCContext& cpu, uint32 number, uint32 value)
{
    LOG_WARN("the game writes {:08X} to special register {}, which a game's own code can't on the console (from {:08X})", value, number, cpu.lr);
}
}
}
