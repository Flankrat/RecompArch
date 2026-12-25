// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: runs a PSP game's recompiled code inside PPSSPP's console, with PPSSPP's interpreter for what
// isn't compiled. Which steps the interpreter's loop takes (cost after the instruction, a jump and its delay slot
// together, what stops it) follows PPSSPP's RunUntilDowncountZeroFast and MIPSInterpret_RunUntil
// (Core/MIPS/MIPSTables.cpp, GPL-2.0-or-later, commit 06d5847da382336dc93a73b5e5adcd23de2f305d).
//
// WHEN THE TIME IS LOOKED AT decides at which instruction a game's threads change places. So it must not depend on
// who runs an instruction. The rule: before every instruction, but not inside a compiled block. The tables of the
// loaded modules say where blocks are (marks below), also while the interpreter runs everything (Use::Interpret).
// Where a program has written other instructions over a compiled function there are no blocks: each instruction counts.
#include "compiled.h"

#include <algorithm>
#include <climits>
#include <cstddef>
#include <cstring>
#include <set>

#include "Core/Config.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/HLE/HLE.h"
#include "Core/MIPS/InterpreterDispatch.h"
#include "Core/MIPS/MIPS.h"
#include "Core/MIPS/MIPSTables.h"
#include "Core/MemMap.h"

#undef near     // (Windows' headers)
#undef R32
#define PSP_HOST
#include "psp/psp_cpu.h"

static const uint8_t *ram_bytes(uint32_t address, uint32_t size)
{
    return Memory::IsValidRange(address, size) ? Memory::GetPointerUnchecked(address) : nullptr;
}
static const uint32_t RAM = 0x08000000, RAM_MOST = 0x04000000;
static uint32_t in_ram(uint32_t address) { return (address & 0x3FFFFFFF) - RAM; }      // (>= RAM_MOST: not RAM)
#define MIPS_CODE_PTR(s, address, size) ram_bytes(address, size)
#define MIPS_CODE_LINE(address) (((address) - RAM & (RAM_MOST - 1)) >> 4)
#define MIPS_CODE_LINES (RAM_MOST >> 4)
#include "mips/mips_code.h"

// ---- the state is PPSSPP's: psp_cpu.h repeats its layout for the compiled code
static_assert(offsetof(MipsState, f) == offsetof(MIPSState, f) && offsetof(MipsState, v) == offsetof(MIPSState, v));
static_assert(offsetof(MipsState, t) == offsetof(MIPSState, t) && sizeof(MIPSState::t) == 64);
static_assert(offsetof(MipsState, ram_end) + 4 <= offsetof(MipsState, t) + 64);
static_assert(offsetof(MipsState, ctrl) == offsetof(MIPSState, vfpuCtrl) && offsetof(MipsState, vt) == offsetof(MIPSState, vt));
static_assert(offsetof(MipsState, pc) == offsetof(MIPSState, pc) && offsetof(MipsState, lo) == offsetof(MIPSState, lo));
static_assert(offsetof(MipsState, hi) == offsetof(MIPSState, hi) && offsetof(MipsState, fcr31) == offsetof(MIPSState, fcr31));
static_assert(offsetof(MipsState, fcond) == offsetof(MIPSState, fpcond) && offsetof(MipsState, next_pc) == offsetof(MIPSState, nextPC));
static_assert(offsetof(MipsState, down) == offsetof(MIPSState, downcount) && offsetof(MipsState, in_slot) == offsetof(MIPSState, inDelaySlot));
static_assert(offsetof(MipsState, ll) == offsetof(MIPSState, llBit));

static MipsState *state() { return reinterpret_cast<MipsState *>(&mipsr4k); }

namespace
{
struct Place { std::string name; uint32_t base, size, distance; };     // a loaded module that has code (base: as built)

const PspLibrary *g_library;
psp_compiled::Use g_use;
bool g_on;
bool g_first;           // nothing has run yet
MipsCode *g_code;
uint8_t *g_marks;       // per instruction word of RAM: 0, or
enum { BLOCK = 1 /* a compiled block starts here */, INSIDE = 2 };
psp_compiled::Counts g_counts;
int g_from;             // `down` when compiled code went on
uint32_t g_age;         // counts up whenever code has changed
struct { uint32_t from, to, age; bool same; } g_seen;       // the piece of a function as_built() looked at last
std::vector<Place> g_places;
std::set<std::pair<std::string, uint32_t>> g_missed;
}

// ---- what compiled code asks the console for

// The console stopped (an error, a picture is done, the graphics unit has work): compiled code leaves
static void leave_if_stopped(MipsState *s) { if (coreState != CORE_RUNNING_CPU) s->floor = PSP_NEVER; }

// A call through a stub in the program: "jr ra" with "syscall" in its delay slot, or "j" to another module's function.
// Compiled code has set pc to the return address and charged both instructions
static void call_import(MipsState *s, uint32_t stub)
{
    s->down += 2;
    g_counts.compiled_cycles += (uint64_t)(int64_t)(g_from - s->down);
    g_from = s->down;
    if (s->down < s->floor) { s->pc = stub; return; }      // (the time is over before the stub)
    const uint32_t first = Memory::ReadUnchecked_U32(stub), second = Memory::ReadUnchecked_U32(stub + 4);
    if (first == 0x03E00008 && (second & 0xFC00003F) == 0x0000000C)
    {
        g_counts.system_calls++;
        CallSyscall(MIPSOpcode(second));    // (it sees the time before the stub, as in the interpreter)
        s->down -= 2;
        g_from = s->down;
        leave_if_stopped(s);
    }
    else if (first >> 26 == 2 && second == 0)
    {
        s->pc = (stub & 0xF0000000) | (first & 0x03FFFFFF) << 2;
        s->down -= 2;
    }
    else s->pc = stub;      // (something else is there: the interpreter knows)
}

static void call_raise(MipsState *s, uint32_t code, uint32_t pc, uint32_t slot)
{
    const int own = slot ? 2 : 1;       // (the interpreter charges an instruction, with its jump, when it is done)
    s->down += own;
    g_counts.compiled_cycles += (uint64_t)(int64_t)(g_from - s->down);
    if (code == MIPS_EXC_SYS)
    {
        g_counts.system_calls++;
        CallSyscall(MIPSOpcode(Memory::ReadUnchecked_U32(pc)));
    }
    else Core_BreakException(pc);
    s->down -= own;
    g_from = s->down;
    leave_if_stopped(s);
}

static void call_interpret(MipsState *s, uint32_t word)
{
    g_counts.interpreted++;
    MIPSInterpret(&mipsr4k, MIPSOpcode(word));
    leave_if_stopped(s);
}

static void call_bad_access(MipsState *s, uint32_t address, uint32_t size, uint32_t store, uint32_t pc)
{
    if (s->floor == PSP_NEVER && coreState != CORE_RUNNING_CPU) return;     // (the first one counts)
    if (size <= 4 && Memory::IsMMIOAccess(address)) return;                 // (as PPSSPP: 0, or nothing happens)
    Core_MemoryException(address, size, pc, store ? MemoryExceptionType::WRITE_WORD : MemoryExceptionType::READ_WORD, "compiled");
    leave_if_stopped(s);
}

static void call_code_changed(MipsState *, uint32_t address, uint32_t size) { recomp_psp_code_changed(address, size); }

static const PspCalls CALLS = {
    call_import, call_raise, call_interpret, call_bad_access, call_code_changed, recomp_psp::vfpu_dot,
    { recomp_psp::vfpu_sin, recomp_psp::vfpu_cos, recomp_psp::vfpu_asin, recomp_psp::vfpu_rcp, recomp_psp::vfpu_sqrt, recomp_psp::vfpu_rsqrt,
      recomp_psp::vfpu_exp2, recomp_psp::vfpu_rexp2, recomp_psp::vfpu_log2, recomp_psp::vfpu_h2f, recomp_psp::vfpu_f2h, nullptr },
    recomp_psp::vrnd_init, recomp_psp::vrnd_generate,
};

// ---- the loop

static void note_missed(uint32_t pc)
{
    if (g_missed.size() >= 20000) return;
    const uint32_t first = Memory::ReadUnchecked_U32(pc);
    if (first == 0x03E00008 && (Memory::ReadUnchecked_U32(pc + 4) & 0xFC00003F) == 0x0000000C) return;      // (a stub that leads into the system)
    for (const Place &p : g_places)
        if (pc - p.distance - p.base < p.size)
        {
            g_missed.emplace(p.name, pc - p.distance);
            return;
        }
}

// Whether the function this address lies in is still what its code was made from
static bool as_built(MipsState *s, uint32_t pc)
{
    if (pc >= g_seen.from && pc < g_seen.to && g_seen.age == g_age) return g_seen.same;
    for (uint32_t k = 0; k < g_code->pieces; k++)
    {
        const MipsPiece *p = g_code->piece[k];
        const uint32_t built = pc - g_code->move[k];
        const MipsRange *const end = p->sorted + p->range_count;
        const MipsRange *r = std::partition_point(p->sorted, end, [&](const MipsRange &x) { return x.hi <= built; });
        if (r == end || r->lo > built) continue;
        const uint8_t state = g_code->ok[g_code->base[k] + r->func];
        g_seen = { r->lo + g_code->move[k], r->hi + g_code->move[k], g_age, state == 1 || (state == 0 && mips_code_verify(s, k, r->func)) };
        return g_seen.same;
    }
    return false;
}

// Until the time slice is over or the console stops
static void slice(MIPSState *mips, MipsState *s)
{
    bool jumped = false;
    int unseen = 0;         // instructions since the time was looked at
    for (;;)
    {
        const uint32_t pc = mips->pc;
        if (!Memory::IsValid4AlignedAddress(pc))
        {
            Core_ExecException(pc, pc, ExecExceptionType::JUMP);
            return;
        }
        const uint32_t at = in_ram(pc);
        const uint8_t mark = at < RAM_MOST ? g_marks[at >> 2] : 0;
        const MipsFn code = mark == BLOCK ? mips_code_find(s, pc) : nullptr;
        // (no block is longer than 256 instructions: a program that changed its code and told nobody can't hold the console either)
        if (mark != INSIDE || ++unseen > 300 || !as_built(s, pc))
        {
            unseen = 0;
            if (mips->downcount < s->floor) return;
            if (code && g_use == psp_compiled::Use::Compiled && !MIPS_MUST_INTERPRET(s))
            {
                g_from = mips->downcount;
                code(s);
                g_counts.compiled_cycles += (uint64_t)(int64_t)(g_from - mips->downcount);
                if (coreState != CORE_RUNNING_CPU) return;
                jumped = true;
                continue;
            }
        }
        if (mark == 0 && jumped && g_library) note_missed(pc);

        // one instruction, a jump together with its delay slot
        int cycles = 0;
        jumped = false;
        do
        {
            const MIPSOpcode op(Memory::ReadUnchecked_U32(mips->pc));
            const bool in_slot = mips->inDelaySlot;
            const int before = mips->downcount;
            const int cost = ExecInstruction(mips, op);
            if ((op.encoding & 0xFC00003F) != 0x0000000C && op.encoding >> 26 != 0x1A)
                g_counts.interpreted_cycles += (uint64_t)(int64_t)(before - mips->downcount);    // (a skipped delay slot)
            if (cost < 0)
            {
                Core_ExecException(mips->pc, mips->pc, ExecExceptionType::ILLEGAL);
                break;
            }
            cycles += cost;
            if (op.encoding >> 26 == 0x1A) g_counts.replaced++;     // (PPSSPP's own marks for functions it does itself)
            else g_counts.interpreted++;
            if (mips->inDelaySlot && in_slot)
            {
                mips->pc = mips->nextPC;
                mips->inDelaySlot = false;
            }
            jumped |= in_slot;
        } while (mips->inDelaySlot && Memory::IsValid4AlignedAddress(mips->pc));
        mips->downcount -= cycles;
        g_counts.interpreted_cycles += (uint64_t)cycles;
        if (coreState != CORE_RUNNING_CPU) return;
    }
}

int recomp_psp_run(MIPSState *mips, uint64_t until)
{
    MipsState *s = state();
    while (coreState == CORE_RUNNING_CPU)
    {
        // (compiled code also leaves when code has changed; then the slice isn't over, and looking for events now would
        // be a different moment from the interpreter's)
        if (mips->downcount < 0 || g_first) CoreTiming::Advance();
        g_first = false;
        if (coreState != CORE_RUNNING_CPU) return 1;    // (an event has finished a picture: nothing runs before the caller has it)
        // the slice ends when `down` is below 0, or when `until` passes. (PPSSPP asks again and again with an `until` that has
        // passed already, until a picture is done: then whole slices)
        const int64_t left = (int64_t)(until - CoreTiming::GetTicks(mips));
        s->floor = left < 0 ? 0 : (int32_t)std::max<int64_t>((int64_t)mips->downcount - left, 0);
        s->mem = Memory::base;
        s->ram_end = RAM + Memory::g_MemorySize;
        slice(mips, s);
        if (CoreTiming::GetTicks(mips) > until && (mips->downcount < 0 || left >= 0)) return 1;
    }
    return 1;
}

// ---- code comes and goes

void recomp_psp_code_changed(uint32_t address, uint32_t size)
{
    if (!g_on || !size) return;
    MipsState *s = state();
    g_age++;
    const uint32_t first = in_ram(address);
    if (size >= RAM_MOST / 4 || first >= RAM_MOST || size > RAM_MOST - first)
    {
        if (g_code->ok) memset(g_code->ok, 0, g_code->funcs);
        MIPS_CODE_STOP(s);
        return;
    }
    for (uint32_t a = first & ~15u; a < first + size; a += 16) MIPS_CODE_WRITTEN(s, RAM + a);
}

void recomp_psp_module_loaded(const char *name, uint32_t info, uint32_t block, uint32_t block_size)
{
    if (!g_on) return;
    MipsState *s = state();
    const uint32_t from = in_ram(block);
    if (from >= RAM_MOST || block_size > RAM_MOST - from) return;
    g_age++;
    memset(g_marks + (from >> 2), 0, (block_size + 3) >> 2);
    g_places.erase(std::remove_if(g_places.begin(), g_places.end(), [&](const Place &p) {
        const uint32_t start = p.base + p.distance;
        return start < block + block_size && start + p.size > block;
    }), g_places.end());
    char own[29] = {};
    strncpy(own, name, 28);
    g_counts.modules++;
    for (uint32_t i = 0; g_library && i < g_library->count; i++)
    {
        const PspModuleCode &m = g_library->modules[i];
        // (the system may round the size up to 256 bytes)
        if (strcmp(m.name, own) || ((m.size + 255) ^ (block_size + 255)) & ~255u) continue;
        const uint32_t distance = info - m.info;
        if (!mips_code_add_at(s, m.piece, distance)) return;
        for (uint32_t k = 0; k < m.piece->range_count; k++)
            for (uint32_t a = m.piece->ranges[k].lo; a < m.piece->ranges[k].hi; a += 4)
                if (in_ram(a + distance) < RAM_MOST) g_marks[in_ram(a + distance) >> 2] = INSIDE;
        for (uint32_t k = 0; k < m.piece->entry_count; k++)
            if (in_ram(m.piece->entries[k].addr + distance) < RAM_MOST) g_marks[in_ram(m.piece->entries[k].addr + distance) >> 2] = BLOCK;
        g_places.push_back({ own, m.start, m.size, distance });
        g_counts.modules_compiled++;
        return;
    }
}

namespace psp_compiled
{
void begin(const PspLibrary *library, Use use)
{
    end();
    MipsState *s = state();
    g_library = library && library->abi == PSP_LIBRARY_ABI ? library : nullptr;
    g_use = use;
    g_first = true;
    g_seen = {};
    g_counts = {};
    g_missed.clear();
    g_places.clear();
    g_marks = (uint8_t *)calloc(RAM_MOST >> 2, 1);
    s->calls = &CALLS;
    s->floor = PSP_NEVER;
    g_on = g_marks && mips_code_init(s);
    g_code = g_on ? s->code : nullptr;
    if (!g_on) g_library = nullptr;
}

void end()
{
    if (g_on) mips_code_free(state());
    free(g_marks);
    g_marks = nullptr;
    g_code = nullptr;
    g_library = nullptr;
    g_on = false;
}

Counts counts() { return g_counts; }

std::vector<std::string> missed()
{
    std::vector<std::string> out;
    char text[16];
    for (const auto &[name, address] : g_missed)
    {
        snprintf(text, sizeof text, " %08x", address);
        out.push_back(name + text);
    }
    return out;
}
}
