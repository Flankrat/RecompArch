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
std::set<uint32> s_interpreted;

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
    FindFunction(address)(cpu, memory_base);
}

void Interpret(PPCContext& __restrict ctx, uint8_t* __restrict base)
{
    uint32 pc = espresso(ctx).target;
    if (!IsCode(pc)) GameFailed(std::format("The game jumped to {:08X}, where there is no code (from {:08X}).", pc, ctx.lr));
    {
        std::lock_guard lock(s_interpretedLock);
        if (s_interpreted.insert(pc).second) LOG_INFO("code at {:08X} was not recompiled: interpreted (called from {:08X})", pc, ctx.lr);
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
            CallGuest(ctx, target);
            if (ctx.lr != pc + 4) return;     // (it returned somewhere else: to our caller)
            pc += 4;
            continue;
        }
        if (step.kind == InterpBranchKind::Bclr) return;
        if (target <= pc && espresso(ctx).cycles_left < 0) StopPoint(ctx);
        if (HasFunction(target))              // on in recompiled code; that returns to our caller
        {
            espresso(ctx).target = target;
            [[clang::musttail]] return FindFunction(target)(ctx, base);
        }
        if (!IsCode(target)) GameFailed(std::format("The game jumped to {:08X}, where there is no code (from {:08X}).", target, pc));
        pc = target;
    }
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
