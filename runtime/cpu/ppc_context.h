// SPDX-License-Identifier: GPL-2.0-only
#pragma once
// Guest CPU state and the primitives used by recompiled code.

#ifdef PPC_GAME_DLL
// The game's code as its own library (tools/build_game_dll.py), built on the player's PC
// with only the bundled clang: no C or C++ library headers (Microsoft's can't be shipped),
// just clang's own. The few library functions the code uses are compiler builtins here,
// and the runtime's functions are called through the table the program hands the library
// when it loads it (PPCHostApi below).
#include <stdint.h>
#include <stddef.h>
#include <limits.h>
#define PPC_FORCEINLINE inline __attribute__((always_inline))
#define ppc_bswap16 __builtin_bswap16
#define ppc_bswap32 __builtin_bswap32
#define ppc_bswap64 __builtin_bswap64
#define ppc_rotl32 __builtin_rotateleft32
// the same instructions MSVC's intrinsics and the C library give (fixed sizes are inlined;
// any other size calls the library's own memcpy/memset, runtime/cpu/game_dll_support.cpp)
#define memcpy(d, s, n) __builtin_memcpy((d), (s), (n))
#define memset(d, v, n) __builtin_memset((d), (v), (n))
#define fabs(x) __builtin_fabs(x)
#define sqrt(x) __builtin_sqrt(x)   // a sqrtsd instruction (built with -fno-math-errno)
// rounding the same way the program's C library does it: its own functions (the table)
#define nearbyint(x) g_ppcHost.nearbyint_(x)
#define trunc(x) g_ppcHost.trunc_(x)
#define ceil(x) g_ppcHost.ceil_(x)
#define floor(x) g_ppcHost.floor_(x)
#else
#include <cstdint>
#include <cstring>
#include <bit>
#include <cmath>
#include <climits>
#include <stdlib.h>
#endif

// The program (the runtime) builds with clang-cl on Windows (MSVC-style: _MSC_VER is defined)
// and clang on Linux; the game's library with clang only (above).
#ifdef PPC_GAME_DLL
// (macros above)
#elif defined(_MSC_VER)
#include <intrin.h>
#define PPC_FORCEINLINE __forceinline
#define ppc_bswap16 _byteswap_ushort
#define ppc_bswap32 _byteswap_ulong
#define ppc_bswap64 _byteswap_uint64
#define ppc_rotl32 _rotl
#else
#define PPC_FORCEINLINE inline __attribute__((always_inline))
#define ppc_bswap16 __builtin_bswap16
#define ppc_bswap32 __builtin_bswap32
#define ppc_bswap64 __builtin_bswap64
inline uint32_t ppc_rotl32(uint32_t v, int n) { n &= 31; return n ? (v << n) | (v >> (32 - n)) : v; }
#endif

// ------------------------------------------------------------------ stack switches
// A game's own task switch that loads r1 with another task's stack and jumps there (blr or
// bctr; tools/recomp.py FuncGen.find_switches). Each guest stack runs on a host fiber: the
// runtime (runtime/kernel/threads.cpp GameStackSwitch) parks this one, to be resumed when
// a switch comes back to its stack at one of the two places it can go on from (after the
// bctr: oldSp/nextPc; or returning from this function: entrySp/entryLr), and goes to the
// fiber parked at the target (r1, target) or starts a new one there. `how` says how this
// one was resumed: 0 = go on after the switch, 1 = return from the function. The struct is
// handed over through r0 (the marker) and f0 (its address), which the runtime puts back.
struct PPCStackSwitch { uint32_t target, oldSp, nextPc, entrySp, entryLr, how, r0; uint64_t f0; };
#define PPC_STACK_SWITCH_MARK 0x53535754u   // "SSWT"
#define PPC_STACK_SWITCH(sw)                                                                    \
    do {                                                                                        \
        (sw).r0 = ctx.r[0]; (sw).f0 = ctx.f[0].u64;                                             \
        ctx.r[0] = PPC_STACK_SWITCH_MARK; ctx.f[0].u64 = (uint64_t)(uintptr_t)&(sw);            \
        ovr_GameStackSwitch(ctx, base);                                                         \
    } while (0)

// ------------------------------------------------------------------ host setjmp
// A game's own setjmp/longjmp (its task switch: runtime/kernel/threads.cpp GameSetjmp): the
// recompiled caller of the game's setjmp takes a host setjmp in its own frame, and the runtime
// jumps back to it. The game's library has no C library (no <setjmp.h>), and clang's
// __builtin_setjmp keeps a frame address that isn't the frame pointer the function uses on
// Win64, so these are written out: they keep the registers a callee must preserve (Win64:
// rbx, rbp, rdi, rsi, r12-r15, xmm6-xmm15; System V: rbx, rbp, r12-r15), the stack pointer
// and the return address, and the jump puts them back and returns there again with `val`.
// No unwinding: the recompiled frames it leaves have nothing to clean up. x86-64 and ARM64
// (clang; the program and the game's library build with clang only).
#if (defined(__clang__) || defined(__GNUC__)) && (defined(__x86_64__) || defined(_M_X64))
#define PPC_HOST_SETJMP 1
struct PPCHostJmpBuf { uint64_t gpr[10]; uint8_t xmm[160]; uint32_t mxcsr, fpcw; };   // 256 bytes
#ifdef _WIN32
#define PPC_SJ_BUF "%rcx"
#define PPC_SJ_VAL "%edx"
#else
#define PPC_SJ_BUF "%rdi"
#define PPC_SJ_VAL "%esi"
#endif
__attribute__((naked, returns_twice, noinline, used)) static int ppc_host_setjmp(PPCHostJmpBuf*)
{
    __asm__ volatile(
        "movq %rbx, 0(" PPC_SJ_BUF ")\n\t"
        "movq %rbp, 8(" PPC_SJ_BUF ")\n\t"
        "movq %rdi, 16(" PPC_SJ_BUF ")\n\t"
        "movq %rsi, 24(" PPC_SJ_BUF ")\n\t"
        "movq %r12, 32(" PPC_SJ_BUF ")\n\t"
        "movq %r13, 40(" PPC_SJ_BUF ")\n\t"
        "movq %r14, 48(" PPC_SJ_BUF ")\n\t"
        "movq %r15, 56(" PPC_SJ_BUF ")\n\t"
        "leaq 8(%rsp), %rdx\n\t"            // the caller's stack pointer after the return
        "movq %rdx, 64(" PPC_SJ_BUF ")\n\t"
        "movq (%rsp), %rdx\n\t"             // the return address
        "movq %rdx, 72(" PPC_SJ_BUF ")\n\t"
        "movdqu %xmm6, 80(" PPC_SJ_BUF ")\n\t"
        "movdqu %xmm7, 96(" PPC_SJ_BUF ")\n\t"
        "movdqu %xmm8, 112(" PPC_SJ_BUF ")\n\t"
        "movdqu %xmm9, 128(" PPC_SJ_BUF ")\n\t"
        "movdqu %xmm10, 144(" PPC_SJ_BUF ")\n\t"
        "movdqu %xmm11, 160(" PPC_SJ_BUF ")\n\t"
        "movdqu %xmm12, 176(" PPC_SJ_BUF ")\n\t"
        "movdqu %xmm13, 192(" PPC_SJ_BUF ")\n\t"
        "movdqu %xmm14, 208(" PPC_SJ_BUF ")\n\t"
        "movdqu %xmm15, 224(" PPC_SJ_BUF ")\n\t"
        "stmxcsr 240(" PPC_SJ_BUF ")\n\t"
        "fnstcw 244(" PPC_SJ_BUF ")\n\t"
        "xorl %eax, %eax\n\t"
        "ret\n\t");
}
__attribute__((naked, noreturn, noinline, used)) static void ppc_host_longjmp(PPCHostJmpBuf*, int)
{
    __asm__ volatile(
        "movl " PPC_SJ_VAL ", %eax\n\t"
        "movq 0(" PPC_SJ_BUF "), %rbx\n\t"
        "movq 8(" PPC_SJ_BUF "), %rbp\n\t"
        "movq 32(" PPC_SJ_BUF "), %r12\n\t"
        "movq 40(" PPC_SJ_BUF "), %r13\n\t"
        "movq 48(" PPC_SJ_BUF "), %r14\n\t"
        "movq 56(" PPC_SJ_BUF "), %r15\n\t"
        "movdqu 80(" PPC_SJ_BUF "), %xmm6\n\t"
        "movdqu 96(" PPC_SJ_BUF "), %xmm7\n\t"
        "movdqu 112(" PPC_SJ_BUF "), %xmm8\n\t"
        "movdqu 128(" PPC_SJ_BUF "), %xmm9\n\t"
        "movdqu 144(" PPC_SJ_BUF "), %xmm10\n\t"
        "movdqu 160(" PPC_SJ_BUF "), %xmm11\n\t"
        "movdqu 176(" PPC_SJ_BUF "), %xmm12\n\t"
        "movdqu 192(" PPC_SJ_BUF "), %xmm13\n\t"
        "movdqu 208(" PPC_SJ_BUF "), %xmm14\n\t"
        "movdqu 224(" PPC_SJ_BUF "), %xmm15\n\t"
        "ldmxcsr 240(" PPC_SJ_BUF ")\n\t"
        "fldcw 244(" PPC_SJ_BUF ")\n\t"
        "movq 64(" PPC_SJ_BUF "), %rsp\n\t"
        "movq 72(" PPC_SJ_BUF "), %rdx\n\t"
        "movq 16(" PPC_SJ_BUF "), %rdi\n\t"   // (last: on System V the buffer is in rdi/rsi)
        "movq 24(" PPC_SJ_BUF "), %rsi\n\t"
        "jmpq *%rdx\n\t");
}
#elif (defined(__clang__) || defined(__GNUC__)) && defined(__aarch64__)
// ARM64 (AAPCS64; Linux and Android): the callee-saved x19-x28, the frame pointer x29, the
// return address x30, the stack pointer, d8-d15 and the FPCR (rounding, flush-to-zero)
#define PPC_HOST_SETJMP 1
struct PPCHostJmpBuf { uint64_t gpr[13]; uint64_t d[8]; uint64_t fpcr; uint8_t pad[72]; };   // 256 bytes, as on x86-64
__attribute__((naked, returns_twice, noinline, used)) static int ppc_host_setjmp(PPCHostJmpBuf*)
{
    __asm__ volatile(
        "stp x19, x20, [x0, #0]\n\t"
        "stp x21, x22, [x0, #16]\n\t"
        "stp x23, x24, [x0, #32]\n\t"
        "stp x25, x26, [x0, #48]\n\t"
        "stp x27, x28, [x0, #64]\n\t"
        "stp x29, x30, [x0, #80]\n\t"     // frame pointer, return address
        "mov x16, sp\n\t"
        "str x16, [x0, #96]\n\t"
        "stp d8, d9, [x0, #104]\n\t"
        "stp d10, d11, [x0, #120]\n\t"
        "stp d12, d13, [x0, #136]\n\t"
        "stp d14, d15, [x0, #152]\n\t"
        "mrs x16, fpcr\n\t"
        "str x16, [x0, #168]\n\t"
        "mov w0, #0\n\t"
        "ret\n\t");
}
__attribute__((naked, noreturn, noinline, used)) static void ppc_host_longjmp(PPCHostJmpBuf*, int)
{
    __asm__ volatile(
        "ldp x19, x20, [x0, #0]\n\t"
        "ldp x21, x22, [x0, #16]\n\t"
        "ldp x23, x24, [x0, #32]\n\t"
        "ldp x25, x26, [x0, #48]\n\t"
        "ldp x27, x28, [x0, #64]\n\t"
        "ldp x29, x30, [x0, #80]\n\t"
        "ldr x16, [x0, #96]\n\t"
        "mov sp, x16\n\t"
        "ldp d8, d9, [x0, #104]\n\t"
        "ldp d10, d11, [x0, #120]\n\t"
        "ldp d12, d13, [x0, #136]\n\t"
        "ldp d14, d15, [x0, #152]\n\t"
        "ldr x16, [x0, #168]\n\t"
        "msr fpcr, x16\n\t"
        "mov w0, w1\n\t"                  // setjmp returns val (as on x86-64: the caller passes 1)
        "ret\n\t");                        // to x30: just after the setjmp call
}
#endif

union PPCFPR
{
    struct
    {
        union
        {
            double f64;
            uint64_t u64;
        };
        double ps1;
    };
};

struct PPCContext
{
    uint32_t r[32];
    PPCFPR f[32];
    uint32_t lr;
    uint32_t ctr;
    uint8_t cr[32];        // one byte per CR bit: [4n+0]=LT [4n+1]=GT [4n+2]=EQ [4n+3]=SO
    uint8_t xer_so, xer_ov, xer_ca, xer_bc;
    uint32_t msr;
    uint32_t fpscr;
    uint32_t gqr[8];
    uint32_t sr[16];
    uint32_t srr0, srr1;
    uint32_t sprg[4];
    // (HID0/1/2/4, WPAR, the locked cache DMA and L2CR are the CPU's, not a thread's: one set
    // for every guest thread, in cpu.cpp)
    uint32_t dar, dsisr, ear;
    uint32_t mmcr0, mmcr1, pmc[4], thrm[3], ictc;
    uint32_t reserve, reserve_addr;
    // Set by the runtime's OSLoadContext when it returns because this thread was resumed (its
    // context loaded again). On the hardware OSLoadContext never returns: the resumed thread
    // goes on where its OSSaveContext returned, with 1. tools/recomp.py checks this right
    // after a call to OSLoadContext and goes there (r3 = 1) in the same function.
    uint32_t resumed;
};

typedef void (*PPCFunc)(PPCContext& __restrict ctx, uint8_t* __restrict base);
// A continuation the game's library lists (RecompGame_Continuations, tools/recomp.py): the rest
// of a function from a return point of release `release` (its g_ppcRelease index) at `addr`,
// which a longjmp-like jump reaches (runtime/cpu/cpu.cpp Cpu_RunFromReturnPoint). The list ends
// with fn == nullptr.
struct PPCContinuation { uint32_t release, addr; PPCFunc fn; };

struct PPCFuncMapping
{
    uint32_t guest;
    PPCFunc host;
};

// A function's name from the recipe's symbols (decompilation projects, tools/dtk_symbols.py),
// for crash and hang reports (runtime/cpu/cpu.cpp Cpu_GuestFunctionLabel). Sorted by start;
// only functions that have a real name.
struct PPCFuncName
{
    uint32_t start, end;             // its code (end: after the last instruction)
    const char* name;
};

// The recompiled code of one release (tools/recomp.py). The releases of one game share the
// bodies of the functions they have in common; those pick what differs by
// g_ppcRelease/g_ppcDelta. Each game's code is a library of its own (game_code/<game>,
// runtime/cpu/game_dll.cpp); the installed disc's game ID picks the release, and with it the
// game and its library (runtime/region.cpp).
struct PPCRegionCode
{
    const char* gameId;              // e.g. RENE8P
    uint32_t release;                // its g_ppcRelease value (index among its game's releases)
    const PPCFuncMapping* funcs;     // every function, ends with { 0, nullptr }
    const PPCFunc* originals;        // per entry of its game's game_addrs.inc: the recompiled
                                     // original of a function the runtime overrides, or null
    uint32_t addrCount;              // entries in its game's game_addrs.inc
    const char* const* addrNames;    // their names (addrCount)
    const uint32_t* addrs;           // their values in this release (addrCount)
    const uint32_t* deltas;          // its g_ppcDelta
    uint32_t deltaCount;             // entries in deltas (<= PPC_MAX_DELTAS)
    uint32_t rsoTextBegin, rsoTextEnd;   // HOME menu module recompiled at its link address
    uint64_t rsoTextHash;                // (tools/rso.py), all 0 if not recompiled
    // A game that links one of many modules at the same place (Thousand-Year Door: one
    // .rel per area) has them here, each recompiled at its link address with its own
    // functions; the runtime uses the one whose code is in memory (runtime/cpu/cpu.cpp).
    const struct PPCModuleCode* modules;   // nullptr if none (code generated before these existed)
    uint32_t moduleCount;
    // How the main.dol the code was generated from differs from the installed one (code
    // mods' patches, a replacement main.dol, baked Gecko codes): runs of bytes the program
    // writes into main.dol when it loads it, and the size it has then (0: unchanged).
    const struct PPCDolPatch* dolPatches;
    uint32_t dolPatchCount;
    uint32_t dolSize;
    // The code mods built in, one "folder=fingerprint" line each (tools/code_mods.py), or ""
    const char* codeMods;
    // The game's options (recipe "options", tools/stage.py): Gecko codes compiled both ways,
    // switched while playing (runtime/gecko/gecko.cpp); nullptr if none (or older code)
    const struct PPCGameOption* options;
    uint32_t optionCount;
    // The inserted Gecko codes' (C2) words, put at their cave addresses (from caveBase, in
    // the code handler's area) when the game starts: codes that read data from their own
    // PowerPC find it there; nullptr if none
    const uint32_t* caveWords;
    uint32_t caveBase, caveCount;
    // The versions the launcher offers (recipe options.json "presets"), e.g. Original and
    // Slippi: each a set of options turned on; nullptr if none
    const struct PPCGamePreset* presets;
    uint32_t presetCount;
    // Modules recompiled for any load address (tools/rel_modules.py): the game puts them
    // wherever its memory allows; the runtime finds them in the OS's module list
    // (runtime/cpu/cpu.cpp); nullptr if none
    const struct PPCRelModule* relModules;
    uint32_t relModuleCount;
    // A modded disc's own Gecko code list (built into its main.dol, tools/stage.py), as .gct
    // bytes: its writes into code are compiled in; the code engine runs the rest (data writes,
    // ifs) every frame (runtime/gecko/gecko.cpp); nullptr if none
    const uint8_t* builtinGct;
    uint32_t builtinGctSize;
    // Instructions the game patches while playing that the code checks (tools/patch_sites.py):
    // "<address>" (main.dol) or "<module> <stand-in address>" lines; nullptr if none
    const char* patchSites;
    // main.dol's function names (PPCFuncName); nullptr if the recipe has none
    const PPCFuncName* funcNames;
    uint32_t funcNameCount;
};

// A module recompiled at a stand-in address (tools/rel_modules.py). Its code reads the
// values the game's linker fills in from memory, and adds g_ppcModDelta[deltaIndex] (where
// the module really is, minus the stand-in address) to its own code addresses.
struct PPCRelModule
{
    const char* name;                // file name without .rel
    uint32_t moduleId;               // the .rel's module id
    uint32_t deltaIndex;             // its g_ppcModDelta entry
    uint32_t textBegin, textEnd;     // its code at the stand-in address
    uint64_t hash;                   // FNV-1a 64 of the code with the masked words zeroed
    const uint32_t* masked;          // code words (index from textBegin) the linker fills in
    uint32_t maskedCount;
    const PPCFuncMapping* funcs;     // by stand-in address, ends with { 0, nullptr }
    const PPCFuncName* names;        // its function names by stand-in address, or nullptr
    uint32_t nameCount;
};
#define PPC_MAX_MOD_DELTAS 1024   // (g_ppcModDelta: with the other shared variables below)
// PPCRelModule::moduleId of a Wii .rso module (tools/rel_modules.py RSO_MODULE_ID, 'RSO\0'):
// it has no module id; the runtime finds it by its header in memory (cpu.cpp RsoLookup), not in
// the OS's list of .rel modules
#define PPC_RSO_MODULE_ID 0x52534F00u

struct PPCGamePreset
{
    const char* id;                  // "slippi"
    const char* name;                // shown in the launcher
    const char* about;               // what it is
    const char* options;             // indices of the options it turns on, "3,5,8" (the rest
                                     // go off; options that follow a setting are left alone)
};

struct PPCDolPatch
{
    uint32_t offset, size;           // where in main.dol, how many bytes
    const uint8_t* data;
};

// main.dol's bytes where a game option writes data: put back when it is turned off
struct PPCOptionRestore
{
    uint32_t addr, size;
    const uint8_t* data;
};

struct PPCGameOption
{
    const char* id;                  // config.ini key ("ucf")
    const char* name;                // shown in the settings
    const char* group;               // heading it is listed under ("" = none)
    const char* about;               // what it does (help text)
    const char* credit;              // who made it
    const char* setting;             // a setting it follows instead of its own switch
                                     // ("widescreen": Video > Widescreen), or ""
    bool defaultOn;
    const char* codes;               // its Gecko codes as text: the code engine runs their
                                     // data writes every frame while it is on
    const PPCOptionRestore* restores;
    uint32_t restoreCount;
};

struct PPCModuleCode
{
    const char* name;                // e.g. "gor" (rel/gor.rel)
    uint32_t textBegin, textEnd;     // its code once linked
    uint64_t textHash;               // FNV-1a 64 of that code
    const PPCFuncMapping* funcs;     // its functions, ends with { 0, nullptr }
    const PPCFuncName* names;        // its function names, or nullptr
    uint32_t nameCount;
};

// A runtime override the recompiled code calls (ovr_<NAME>, runtime/game_addrs.h): in the
// game's library, a call through a pointer the program fills in by name when it loads the
// library (tools/recomp.py writes the pointers and their names in ppc_regions.cpp)
struct PPCHostOverride
{
    const char* name;                // "ovr_OSReport"
    PPCFunc* slot;                   // where the library keeps the program's function
};
#define PPC_HOST_OVERRIDE(x) extern "C" PPCFunc g_ppcOvr_##x; \
    PPC_FORCEINLINE void x(PPCContext& __restrict ctx, uint8_t* __restrict base) { g_ppcOvr_##x(ctx, base); }
#define PPC_FUNC(x) extern "C" void x(PPCContext& __restrict ctx, uint8_t* __restrict base)
// a recompiled function, inside its release's namespace
#define PPC_GEN_FUNC(x) void x(PPCContext& __restrict ctx, uint8_t* __restrict base)
#define PPC_FUNC_PROLOGUE() uint32_t ea; (void)ea
// Optional call counting for frame-rate analysis (a game library built with
// tools/build_game_dll.py --call-counts): one counter per main.dol function entry, indexed by
// address. The library owns them (game_dll_support.cpp); the TAS "calls" command reads them
// through PPCGameModule::callCounts.
#define PPC_CALL_COUNTS 0x200000
#if defined(PPC_GAME_DLL) && defined(RECOMP_CALL_COUNTS)
extern "C" uint32_t g_callCounts[PPC_CALL_COUNTS];
#define PPC_COUNT_CALL(a) do { if ((a) - 0x80000000u < 0x00800000u) g_callCounts[((a) - 0x80000000u) >> 2]++; } while (0)
#elif defined(PPC_GAME_DLL) && defined(RECOMP_DIFF_CHECK)
// A library built with tools/build_game_dll.py --diff-check: the functions in the range
// RECOMP_DIFF names are handed to the runtime's check (runtime/cpu/diff_check.cpp), which runs
// them recompiled and in the interpreter and logs what differs. The function's address goes in
// ctx.ear for the call (EAR only matters to eciwx/ecowx, which no game function here uses;
// the game's value is put back after). g_ppcDiffBusy: the guest thread (OS current thread, at
// 800000E4) whose check is running; that thread's calls inside the check run the code, other
// threads' calls are checked as usual (a checked function that waits for another thread would
// otherwise keep every other function from being checked meanwhile). A call the check passes
// back (ctx.ear 0: that function has been checked enough) runs here, outside any check.
extern "C" uint32_t g_ppcDiffLo, g_ppcDiffLen;
extern "C" uint32_t g_ppcDiffBusy;
extern "C" PPCFunc g_ppcDiffCheck;
#define PPC_COUNT_CALL(a)                                                                          \
    do {                                                                                           \
        if ((uint32_t)((a) - g_ppcDiffLo) < g_ppcDiffLen && g_ppcDiffCheck)                        \
        {                                                                                          \
            uint32_t thread_ = __builtin_bswap32(*(uint32_t*)(base + 0x800000E4u)) | 1u;           \
            if (g_ppcDiffBusy != thread_)                                                          \
            {                                                                                      \
                uint32_t ear_ = ctx.ear, busy_ = g_ppcDiffBusy;                                    \
                ctx.ear = (a);                                                                     \
                g_ppcDiffBusy = thread_;                                                           \
                g_ppcDiffCheck(ctx, base);                                                         \
                g_ppcDiffBusy = busy_;                                                             \
                bool declined_ = ctx.ear == 0; /* the check passed it back: run it here */         \
                ctx.ear = ear_;                                                                    \
                if (!declined_) return;                                                            \
            }                                                                                      \
        }                                                                                          \
    } while (0)
#else
#define PPC_COUNT_CALL(a) ((void)0)
#endif
#define PPC_NOP() ((void)0)

// ------------------------------------------------------------------ runtime hooks
#define PPC_MAX_OPTIONS 256
#define PPC_OPTION_ON(n) (g_ppcOptions[n] != 0)
#define PPC_MAX_DELTAS 65536

// The runtime's functions the recompiled code calls, X(return type, name, parameters,
// arguments). Linked directly into the program, or, for the game's code as its own library
// (PPC_GAME_DLL), called through the PPCHostApi table the program hands it.
//   Gecko_HookOn: a Gecko insert-assembly code inside an if-block, compiled in by
//     tools/recomp.py: true once the code engine has reached it with the execution on
//   ppc_icbi: the game made changed code live (a plugin loader's hook): cpu.cpp notes patched
//     main.dol instructions and re-checks a linked module
//   ppc_patch_site: a patch site (tools/recomp.py): the instruction at addr was patched; runs
//     it in the interpreter (ret: the lr the function was called with). True: the function
//     returned there (the recompiled one returns too)
//   ppc_lr_jump: a blr whose LR isn't the function's return address (tools/recomp.py
//     find_lr_jumps): goes on at LR until the code comes back to ret, the function's own
//     return address (the recompiled function returns then)
#define PPC_HOST_FUNCS(X) \
    X(bool, Gecko_HookOn, (uint32_t key), (key)) \
    X(PPCFunc, ppc_lookup, (uint32_t addr), (addr)) \
    X(void, ppc_call_indirect, (PPCContext& ctx, uint8_t* base, uint32_t addr), (ctx, base, addr)) \
    X(void, ppc_check_irq, (PPCContext& ctx, uint8_t* base), (ctx, base)) \
    X(uint32_t, mmio_read8, (uint32_t ea), (ea)) \
    X(uint32_t, mmio_read16, (uint32_t ea), (ea)) \
    X(uint32_t, mmio_read32, (uint32_t ea), (ea)) \
    X(void, mmio_write8, (uint32_t ea, uint32_t v), (ea, v)) \
    X(void, mmio_write16, (uint32_t ea, uint32_t v), (ea, v)) \
    X(void, mmio_write32, (uint32_t ea, uint32_t v), (ea, v)) \
    X(void, gx_pipe_flush, (), ()) \
    X(uint32_t, ppc_mfspr, (PPCContext& ctx, uint32_t spr), (ctx, spr)) \
    X(void, ppc_mtspr, (PPCContext& ctx, uint8_t* base, uint32_t spr, uint32_t v), (ctx, base, spr, v)) \
    X(uint32_t, ppc_mftb, (PPCContext& ctx, uint32_t tbr), (ctx, tbr)) \
    X(void, ppc_mtmsr, (PPCContext& ctx, uint8_t* base, uint32_t v), (ctx, base, v)) \
    X(void, ppc_sc, (PPCContext& ctx, uint8_t* base, uint32_t addr), (ctx, base, addr)) \
    X(void, ppc_rfi, (PPCContext& ctx, uint8_t* base), (ctx, base)) \
    X(void, ppc_trap, (PPCContext& ctx, uint8_t* base, uint32_t addr, uint32_t to, uint32_t a, uint32_t b), (ctx, base, addr, to, a, b)) \
    X(bool, ppc_illegal, (PPCContext& ctx, uint8_t* base, uint32_t addr, uint32_t insn, uint32_t ret), (ctx, base, addr, insn, ret)) \
    X(void, ppc_lswi, (PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t rd, uint32_t nb), (ctx, base, ea, rd, nb)) \
    X(void, ppc_stswi, (PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t rs, uint32_t nb), (ctx, base, ea, rs, nb)) \
    X(void, ppc_lswx, (PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t rd), (ctx, base, ea, rd)) \
    X(void, ppc_stswx, (PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t rs), (ctx, base, ea, rs)) \
    X(double, ppc_fres, (double v), (v)) \
    X(double, ppc_frsqrte, (double v), (v)) \
    X(void, ppc_icbi, (uint8_t* base, uint32_t ea), (base, ea)) \
    X(bool, ppc_patch_site, (PPCContext& ctx, uint8_t* base, uint32_t addr, uint32_t ret), (ctx, base, addr, ret)) \
    X(uint32_t, ppc_mmu_translate, (PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t write), (ctx, base, ea, write)) \
    X(void, ppc_tlbie, (PPCContext& ctx), (ctx)) \
    X(void, ppc_lr_jump, (PPCContext& ctx, uint8_t* base, uint32_t ret), (ctx, base, ret))

// The hardware register blocks the game's own code reaches directly (tools/recomp.py
// hw_target: "lis rX,0xCC00 ... lwz rD,0x3004(rX)"), in hw/mmio.cpp's Block order, and their
// accessors by block and size (hw/mmio.cpp Lowered*): the same steps as the generic path
// (mmio_read32...) without classifying the address, counted as "lowered <block>" in
// native_report.txt. RECOMP_NO_MMIO_LOWER=1 at run time points them all at the generic path.
enum : uint32_t { PPC_HW_CP, PPC_HW_PE, PPC_HW_VI, PPC_HW_PI, PPC_HW_MI, PPC_HW_DSP, PPC_HW_DI, PPC_HW_SI,
                  PPC_HW_EXI, PPC_HW_AI, PPC_HW_BLOCKS };
struct PPCHwAccess
{
    uint32_t (*read16[PPC_HW_BLOCKS])(uint32_t ea);
    uint32_t (*read32[PPC_HW_BLOCKS])(uint32_t ea);
    void (*write16[PPC_HW_BLOCKS])(uint32_t ea, uint32_t v);
    void (*write32[PPC_HW_BLOCKS])(uint32_t ea, uint32_t v);
};

// What the program hands the game's library (PPC_GAME_DLL) when it loads it: its functions,
// the C library's rounding functions (so the library rounds exactly as the program does), and
// the runtime's overrides of game functions by name ("ovr_OSReport", runtime/game_addrs.h).
#define PPC_HOST_API_VERSION 6   // 2: ppc_mmu_translate, ppc_tlbie; 3: gx_pipe_write8/16/32; 4: gx_pipe_flush (the command port staged); 5: hw_ (lowered register accesses); 6: ppc_lr_jump
struct PPCHostApi
{
    uint32_t version, size;          // PPC_HOST_API_VERSION, sizeof(PPCHostApi)
#define PPC_HOST_MEMBER(r, n, p, a) r (*n) p;
    PPC_HOST_FUNCS(PPC_HOST_MEMBER)
#undef PPC_HOST_MEMBER
    double (*nearbyint_)(double);
    double (*trunc_)(double);
    double (*ceil_)(double);
    double (*floor_)(double);
    PPCFunc (*override_)(const char* name);   // nullptr if the runtime has none by that name
    const PPCHwAccess* hw_;                   // the hardware register accessors (g_ppcHw)
};

// The variables the recompiled code shares with the runtime: X(type, name, element count;
// 0 = a single value)
//   g_ppcIrqPending: an interrupt is waiting (PPC_CHECK_IRQ)
//   g_tasProbe: read-only test probes (tools/recomp.py PROBES)
//   g_ppcOptions: game options (PPCGameOption): 1 while option n is on. Written by the code
//     engine at the start of a frame (runtime/gecko/gecko.cpp), read by the code compiled
//     both ways
//   g_ppcRelease, g_ppcDelta: set by Region_Select for the shared code: the release being
//     played, and per address that differs between a game's releases its offset from the
//     first one's (fixed capacity: shared by every game in the program)
//   g_ppcModDelta: per module recompiled for any load address, where it is minus its
//     stand-in address (PPCRelModule)
//   g_cfgFrameRate: the frame rate the game's 60 FPS patches pick
//   g_ppcPipeN, g_ppcPipeBuf: the GPU command port's staging: stores to 0xCC008000 append their
//     bytes here (ppc_pipe_put) and the runtime takes them a burst at a time (gx_pipe_flush)
#define PPC_PIPE_STAGE 32
#define PPC_GUEST_VARS(V) \
    V(volatile uint32_t, g_ppcIrqPending, 0) \
    V(uint32_t, g_tasProbe, 16) \
    V(volatile uint8_t, g_ppcOptions, PPC_MAX_OPTIONS) \
    V(uint32_t, g_ppcRelease, 0) \
    V(uint32_t, g_ppcDelta, PPC_MAX_DELTAS) \
    V(uint32_t, g_ppcModDelta, PPC_MAX_MOD_DELTAS) \
    V(uint32_t, g_cfgFrameRate, 0) \
    V(uint32_t, g_ppcPipeN, 0) \
    V(uint8_t, g_ppcPipeBuf, PPC_PIPE_STAGE + 8)

// Where those variables are: in the game's library they are its own (the recompiled code
// reaches them directly); the program sees them through these pointers, set when it loads
// the library (runtime/cpu/game_dll.cpp)
struct PPCGuestVars
{
#define PPC_GUEST_PTR(t, n, c) t* n;
    PPC_GUEST_VARS(PPC_GUEST_PTR)
#undef PPC_GUEST_PTR
};

// What the game's library gives the program from RecompGame_Init(const PPCHostApi*)
// (runtime/cpu/game_dll_support.cpp): its releases' code and where its shared variables are.
// (4: function names in PPCRegionCode, PPCRelModule and PPCModuleCode)
#define PPC_GAME_MODULE_VERSION 5   // (5: the command port's staging variables)
struct PPCGameModule
{
    uint32_t version, size;              // PPC_GAME_MODULE_VERSION, sizeof(PPCGameModule)
    const PPCRegionCode* const* codes;   // this game's releases, ends with nullptr
    PPCGuestVars vars;
    uint32_t* callCounts;                // PPC_CALL_COUNTS counters, or null (not counting)
    const char* codeStamp;               // what it was made from (tools/code_stamp.py)
    const char* error;                   // why it can't be used (null: it can)
};

#ifdef PPC_GAME_DLL
// The game's library: the table it was handed (runtime/cpu/game_dll_support.cpp), and each
// function under its own name, so the recompiled code calls them as plain functions
extern "C" PPCHostApi g_ppcHost;
#define PPC_HOST_WRAPPER(r, n, p, a) PPC_FORCEINLINE r n p { return g_ppcHost.n a; }
PPC_HOST_FUNCS(PPC_HOST_WRAPPER)
#undef PPC_HOST_WRAPPER
#define PPC_HW (g_ppcHost.hw_)   // (the program's hardware register accessors: PPCHwAccess)
#ifndef PPC_HOT_DLL
// the shared variables are its own (runtime/cpu/game_dll_support.cpp), so the code reaches
// them directly
extern "C" {
extern volatile uint32_t g_ppcIrqPending;
extern uint32_t g_tasProbe[16];
extern volatile uint8_t g_ppcOptions[PPC_MAX_OPTIONS];
extern uint32_t g_ppcRelease;
extern uint32_t g_ppcDelta[PPC_MAX_DELTAS];
extern uint32_t g_ppcModDelta[PPC_MAX_MOD_DELTAS];
extern uint32_t g_cfgFrameRate;
extern uint32_t g_ppcPipeN;
extern uint8_t g_ppcPipeBuf[PPC_PIPE_STAGE + 8];
}
#else
// A piece compiled while the game plays (PPC_HOT_DLL, tools/hot_entry.py, runtime/cpu/
// hot_code.cpp): the variables are the game's library's, reached through the pointers the
// program hands it, as the program itself reaches them (below)
extern "C" PPCGuestVars g_ppcGuest;
#define g_ppcIrqPending (*g_ppcGuest.g_ppcIrqPending)
#define g_tasProbe (g_ppcGuest.g_tasProbe)
#define g_ppcOptions (g_ppcGuest.g_ppcOptions)
#define g_ppcRelease (*g_ppcGuest.g_ppcRelease)
#define g_ppcDelta (g_ppcGuest.g_ppcDelta)
#define g_ppcModDelta (g_ppcGuest.g_ppcModDelta)
#define g_cfgFrameRate (*g_ppcGuest.g_cfgFrameRate)
#define g_ppcPipeN (*g_ppcGuest.g_ppcPipeN)
#define g_ppcPipeBuf (g_ppcGuest.g_ppcPipeBuf)
#endif
#else
// The program: its own functions the library is handed (defined across the runtime), and
// the library's shared variables through the pointers it reported (runtime/cpu/game_dll.cpp;
// before a library is loaded they point at the program's own storage)
extern "C" {
#define PPC_HOST_DECL(r, n, p, a) r n p;
PPC_HOST_FUNCS(PPC_HOST_DECL)
#undef PPC_HOST_DECL
}
extern "C" PPCHwAccess g_ppcHw;   // (hw/mmio.cpp: the hardware register accessors, PPCHwAccess)
#define PPC_HW (&g_ppcHw)
extern "C" PPCGuestVars g_ppcGuest;
#define g_ppcIrqPending (*g_ppcGuest.g_ppcIrqPending)
#define g_tasProbe (g_ppcGuest.g_tasProbe)
#define g_ppcOptions (g_ppcGuest.g_ppcOptions)
#define g_ppcRelease (*g_ppcGuest.g_ppcRelease)
#define g_ppcDelta (g_ppcGuest.g_ppcDelta)
#define g_ppcModDelta (g_ppcGuest.g_ppcModDelta)
#define g_cfgFrameRate (*g_ppcGuest.g_cfgFrameRate)
#define g_ppcPipeN (*g_ppcGuest.g_ppcPipeN)
#define g_ppcPipeBuf (g_ppcGuest.g_ppcPipeBuf)
#endif

#define PPC_CALL_INDIRECT(addr) ppc_call_indirect(ctx, base, (addr))
#define PPC_CHECK_IRQ() do { if (g_ppcIrqPending) ppc_check_irq(ctx, base); } while (0)

// ------------------------------------------------------------------ memory
// Guest addresses map 1:1 into a 4 GiB host reservation at `base`.
// 0xC8000000..0xCDFFFFFF (EFB, hardware registers) is trapped to MMIO handlers.

PPC_FORCEINLINE bool ppc_is_mmio(uint32_t ea) { return (uint32_t)(ea - 0xC8000000u) < 0x06000000u; }

// Address translation, for the games that page memory with the MMU (tools/recomp.py
// needs_mmu: Dolphin's MMU = True; only their generated code calls this): the usual
// BAT-mapped areas (0x8, 0x9, 0xC, 0xD...) go straight through; anything else is looked up
// (the BATs as the game set them, then its page table) and a missing page is a DSI the
// game's own handler fills in (runtime/cpu/cpu.cpp ppc_mmu_translate). The result is the
// address in the cached mirror of physical memory.
PPC_FORCEINLINE uint32_t ppc_mmu_ea(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t write)
{
    uint32_t top = ea >> 28;
    if (top == 0x8 || top == 0x9 || top == 0xC || top == 0xD) [[likely]] return ea;
    return ppc_mmu_translate(ctx, base, ea, write);
}

PPC_FORCEINLINE uint32_t ld8n(uint8_t* base, uint32_t ea) { return base[ea]; }
PPC_FORCEINLINE uint32_t ld16n(uint8_t* base, uint32_t ea) { return ppc_bswap16(*(uint16_t*)(base + ea)); }
PPC_FORCEINLINE uint32_t ld32n(uint8_t* base, uint32_t ea) { return ppc_bswap32(*(uint32_t*)(base + ea)); }
PPC_FORCEINLINE void st8n(uint8_t* base, uint32_t ea, uint32_t v) { base[ea] = (uint8_t)v; }
PPC_FORCEINLINE void st16n(uint8_t* base, uint32_t ea, uint32_t v) { *(uint16_t*)(base + ea) = ppc_bswap16((uint16_t)v); }
PPC_FORCEINLINE void st32n(uint8_t* base, uint32_t ea, uint32_t v) { *(uint32_t*)(base + ea) = ppc_bswap32(v); }

PPC_FORCEINLINE uint32_t ld8(uint8_t* base, uint32_t ea)
{
    if (ppc_is_mmio(ea)) [[unlikely]] return mmio_read8(ea);
    return base[ea];
}
PPC_FORCEINLINE uint32_t ld16(uint8_t* base, uint32_t ea)
{
    if (ppc_is_mmio(ea)) [[unlikely]] return mmio_read16(ea);
    return ppc_bswap16(*(uint16_t*)(base + ea));
}
PPC_FORCEINLINE uint32_t ld32(uint8_t* base, uint32_t ea)
{
    if (ppc_is_mmio(ea)) [[unlikely]] return mmio_read32(ea);
    return ppc_bswap32(*(uint32_t*)(base + ea));
}
// The GPU's command port (the write-gather pipe, 0xCC008000): GX's command and vertex writes,
// inlined into game code by its macros and in the library itself, go straight to the runtime's
// command stream, not through the hardware register dispatch (docs/fully-native.md section 3):
// appended to the staging buffer inline (ppc_pipe_put), the runtime taking a whole burst at a
// time (gx_pipe_flush, hw/mmio.cpp; it takes what is staged before anything that could look at
// the pipe too). One call per 32 bytes instead of one per store, and no per-store hardware
// model: the gather pipe acts on whole bursts (Dolphin's JIT does the same: its inlined
// gather-pipe writes, Jit64 optimizeGatherPipe)
// Every address of the port's 4 KB page is the pipe (the hardware ignores the offset; Dolphin's
// MMU: (address & 0xFFFFF000) == 0x0C008000): a paired-single store of two floats writes its
// second word at 0xCC008004, which went through the hardware register dispatch before
#define PPC_PIPE_EA 0xCC008000u
#define PPC_IS_PIPE(ea) (((ea) & 0xFFFFF000u) == PPC_PIPE_EA)
PPC_FORCEINLINE void ppc_pipe_put(uint64_t v, uint32_t bytes)
{
    uint32_t n = g_ppcPipeN;
    uint8_t* b = g_ppcPipeBuf + n;
    switch (bytes)
    {
    case 1: b[0] = (uint8_t)v; break;
    case 2: { uint16_t x = ppc_bswap16((uint16_t)v); memcpy(b, &x, 2); break; }
    case 4: { uint32_t x = ppc_bswap32((uint32_t)v); memcpy(b, &x, 4); break; }
    default: { uint64_t x = ppc_bswap64(v); memcpy(b, &x, 8); break; }
    }
    n += bytes;
    g_ppcPipeN = n;
    if (n >= PPC_PIPE_STAGE) gx_pipe_flush();
}

PPC_FORCEINLINE void st8(uint8_t* base, uint32_t ea, uint32_t v)
{
    if (ppc_is_mmio(ea)) [[unlikely]] { if (PPC_IS_PIPE(ea)) ppc_pipe_put(v, 1); else mmio_write8(ea, v); return; }
    base[ea] = (uint8_t)v;
}
PPC_FORCEINLINE void st16(uint8_t* base, uint32_t ea, uint32_t v)
{
    if (ppc_is_mmio(ea)) [[unlikely]] { if (PPC_IS_PIPE(ea)) ppc_pipe_put(v, 2); else mmio_write16(ea, v); return; }
    *(uint16_t*)(base + ea) = ppc_bswap16((uint16_t)v);
}
PPC_FORCEINLINE void st32(uint8_t* base, uint32_t ea, uint32_t v)
{
    if (ppc_is_mmio(ea)) [[unlikely]] { if (PPC_IS_PIPE(ea)) ppc_pipe_put(v, 4); else mmio_write32(ea, v); return; }
    *(uint32_t*)(base + ea) = ppc_bswap32(v);
}
PPC_FORCEINLINE uint64_t ld64(uint8_t* base, uint32_t ea)
{
    if (ppc_is_mmio(ea)) [[unlikely]] return ((uint64_t)mmio_read32(ea) << 32) | mmio_read32(ea + 4);
    return ppc_bswap64(*(uint64_t*)(base + ea));
}
PPC_FORCEINLINE void st64(uint8_t* base, uint32_t ea, uint64_t v)
{
    if (ppc_is_mmio(ea)) [[unlikely]]
    {
        // (a double or paired store to the pipe: two words, both into the stream)
        if (PPC_IS_PIPE(ea)) { ppc_pipe_put(v, 8); return; }
        mmio_write32(ea, (uint32_t)(v >> 32)); mmio_write32(ea + 4, (uint32_t)v); return;
    }
    *(uint64_t*)(base + ea) = ppc_bswap64(v);
}
PPC_FORCEINLINE float ldf32(uint8_t* base, uint32_t ea)
{
    uint32_t u = ld32(base, ea);
    float f;
    memcpy(&f, &u, 4);
    return f;
}
PPC_FORCEINLINE void stf32(uint8_t* base, uint32_t ea, float f)
{
    uint32_t u;
    memcpy(&u, &f, 4);
    st32(base, ea, u);
}

PPC_FORCEINLINE void ppc_dcbz(uint8_t* base, uint32_t ea)
{
    ea &= ~31u;
    if (ppc_is_mmio(ea)) return;
    memset(base + ea, 0, 32);
}

// The paging games' accesses of more than a byte (tools/recomp.py needs_mmu): one that runs
// over the end of a 4 KiB page of translated memory has its bytes past the page somewhere
// else in physical memory (the next page of the game's virtual memory is wherever its page
// table puts it), so those bytes are looked up through the page table too, one by one. The
// CPU allows unaligned loads and stores, and games use them on packed data: Rogue Squadron
// III's level data has nodes at 2-byte offsets whose child pointers run over a page end,
// and translated once, their second half came from the wrong page.
PPC_FORCEINLINE bool ppc_mmu_split(uint32_t ea, uint32_t n)
{
    uint32_t top = ea >> 28;
    return (ea & 0xFFF) > 0x1000 - n && !(top == 0x8 || top == 0x9 || top == 0xC || top == 0xD);
}
static inline uint64_t ppc_mmu_ld_split(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t n)
{
    uint64_t v = 0;
    for (uint32_t k = 0; k < n; k++) v = v << 8 | base[ppc_mmu_ea(ctx, base, ea + k, 0)];
    return v;
}
static inline void ppc_mmu_st_split(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t n, uint64_t v)
{
    for (uint32_t k = 0; k < n; k++) base[ppc_mmu_ea(ctx, base, ea + k, 1)] = (uint8_t)(v >> (8 * (n - 1 - k)));
}
PPC_FORCEINLINE uint32_t ppc_mmu_ld16(PPCContext& ctx, uint8_t* base, uint32_t ea)
{
    if (ppc_mmu_split(ea, 2)) [[unlikely]] return (uint32_t)ppc_mmu_ld_split(ctx, base, ea, 2);
    return ld16(base, ppc_mmu_ea(ctx, base, ea, 0));
}
PPC_FORCEINLINE uint32_t ppc_mmu_ld32(PPCContext& ctx, uint8_t* base, uint32_t ea)
{
    if (ppc_mmu_split(ea, 4)) [[unlikely]] return (uint32_t)ppc_mmu_ld_split(ctx, base, ea, 4);
    return ld32(base, ppc_mmu_ea(ctx, base, ea, 0));
}
PPC_FORCEINLINE uint64_t ppc_mmu_ld64(PPCContext& ctx, uint8_t* base, uint32_t ea)
{
    if (ppc_mmu_split(ea, 8)) [[unlikely]] return ppc_mmu_ld_split(ctx, base, ea, 8);
    return ld64(base, ppc_mmu_ea(ctx, base, ea, 0));
}
PPC_FORCEINLINE float ppc_mmu_ldf32(PPCContext& ctx, uint8_t* base, uint32_t ea)
{
    uint32_t u = ppc_mmu_ld32(ctx, base, ea);
    float f;
    memcpy(&f, &u, 4);
    return f;
}
PPC_FORCEINLINE void ppc_mmu_st16(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t v)
{
    if (ppc_mmu_split(ea, 2)) [[unlikely]] { ppc_mmu_st_split(ctx, base, ea, 2, v); return; }
    st16(base, ppc_mmu_ea(ctx, base, ea, 1), v);
}
PPC_FORCEINLINE void ppc_mmu_st32(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t v)
{
    if (ppc_mmu_split(ea, 4)) [[unlikely]] { ppc_mmu_st_split(ctx, base, ea, 4, v); return; }
    st32(base, ppc_mmu_ea(ctx, base, ea, 1), v);
}
PPC_FORCEINLINE void ppc_mmu_st64(PPCContext& ctx, uint8_t* base, uint32_t ea, uint64_t v)
{
    if (ppc_mmu_split(ea, 8)) [[unlikely]] { ppc_mmu_st_split(ctx, base, ea, 8, v); return; }
    st64(base, ppc_mmu_ea(ctx, base, ea, 1), v);
}
PPC_FORCEINLINE void ppc_mmu_stf32(PPCContext& ctx, uint8_t* base, uint32_t ea, float f)
{
    uint32_t u;
    memcpy(&u, &f, 4);
    ppc_mmu_st32(ctx, base, ea, u);
}
PPC_FORCEINLINE void ppc_dcbi(uint8_t* base, uint32_t ea) { (void)base; (void)ea; }
// dcbf: as Dolphin's (Interpreter_LoadStore.cpp dcbf: the JIT's instruction-cache line is
// dropped too), the line is made live as icbi does (cpu.cpp ppc_icbi: the interpreter's cached
// copy is dropped). Games by Artificial Mind and Movement (Monster House, Scooby-Doo! Mystery
// Mayhem and Unmasked) load code and run it after only a dcbf, no icbi; their loader is in
// main.dol (recompiled), so the interpreter's dcbf alone (interpreter.cpp) didn't cover them.
// Except a line that is all zero now, as in the interpreter: the Ocarina of Time / Master
// Quest exec loader clears memory up through its own code with dcbz + dcbf and goes on
// running from the cache. (Through the existing ppc_icbi host function: no new one, so the
// host API and the libraries built before stay as they are.)
// Whether guest address a is RAM the program maps (kernel/memory.h and platform/*/memory.cpp):
// MEM1 and its mirrors at 0x0, 0x8 and 0xC (0x?0000000-0x?7FFFFFF), MEM2 at 0x1, 0x9 and
// 0xD (64 MiB), the fake virtual memory at 0x7E000000 (32 MiB) and the locked cache at
// 0xE0000000 (64 KiB mapped). For the cache instructions, which on the console only touch the cache: a game
// may give them any address, and reading one that isn't mapped would crash the host.
PPC_FORCEINLINE bool ppc_ram_mapped(uint32_t a)
{
    const uint32_t seg = a >> 28, off = a & 0x0FFFFFFFu;
    if (seg == 0x0 || seg == 0x8 || seg == 0xC) return off < 0x08000000u;
    if (seg == 0x1 || seg == 0x9 || seg == 0xD) return off < 0x04000000u;
    if (seg == 0x7) return off >= 0x0E000000u;            // 0x7E000000-0x7FFFFFFF
    if (seg == 0xE) return off < 0x00010000u;             // the locked cache
    return false;
}
PPC_FORCEINLINE void ppc_dcbf(uint8_t* base, uint32_t ea)
{
    uint32_t line = ea & ~31u;
    // (an address that isn't RAM: nothing to make live. Super Mario Sunshine flushes 64 MiB from
    // 0x08000000 at boot; reading it crashed the game in its first second, v0.1.41)
    if (!ppc_ram_mapped(line)) return;
    const uint64_t* w = (const uint64_t*)(base + line);
    if ((w[0] | w[1] | w[2] | w[3]) != 0) ppc_icbi(base, line);
}

// ------------------------------------------------------------------ integer helpers
#define PPC_CMPS(f, a, b) do { int32_t a_ = (a), b_ = (b); ctx.cr[4*(f)] = a_ < b_; ctx.cr[4*(f)+1] = a_ > b_; ctx.cr[4*(f)+2] = a_ == b_; ctx.cr[4*(f)+3] = ctx.xer_so; } while (0)
#define PPC_CMPU(f, a, b) do { uint32_t a_ = (a), b_ = (b); ctx.cr[4*(f)] = a_ < b_; ctx.cr[4*(f)+1] = a_ > b_; ctx.cr[4*(f)+2] = a_ == b_; ctx.cr[4*(f)+3] = ctx.xer_so; } while (0)
#define PPC_CR0(v) PPC_CMPS(0, (int32_t)(v), 0)
#define PPC_CR1() do { ctx.cr[4] = (ctx.fpscr >> 31) & 1; ctx.cr[5] = (ctx.fpscr >> 30) & 1; ctx.cr[6] = (ctx.fpscr >> 29) & 1; ctx.cr[7] = (ctx.fpscr >> 28) & 1; } while (0)
#define PPC_FCMP(f, a, b) do { double a_ = (a), b_ = (b); ctx.cr[4*(f)] = a_ < b_; ctx.cr[4*(f)+1] = a_ > b_; ctx.cr[4*(f)+2] = a_ == b_; ctx.cr[4*(f)+3] = (a_ != a_) || (b_ != b_); \
    ctx.fpscr = (ctx.fpscr & ~0xF000u) | ((uint32_t)ctx.cr[4*(f)] << 15) | ((uint32_t)ctx.cr[4*(f)+1] << 14) | ((uint32_t)ctx.cr[4*(f)+2] << 13) | ((uint32_t)ctx.cr[4*(f)+3] << 12); } while (0)

// FPSCR FPRF (bits 12-16: C, <, >, =, ?) after a floating-point result, for the games whose
// generated code sets it (tools/recomp.py needs_fprf): the class of the value, as the
// PowerPC defines it and Dolphin's UpdateFPRFDouble/Single compute it. A single-precision
// result is classified as a float (a value too small for a normal float is "subnormal").
PPC_FORCEINLINE uint32_t ppc_fprf_double(double v)
{
    union { double d; uint64_t u; } x{ v };
    bool neg = (x.u >> 63) != 0;
    uint32_t exp = (uint32_t)(x.u >> 52) & 0x7FF;
    uint64_t man = x.u & 0xFFFFFFFFFFFFFull;
    if (exp == 0x7FF) return man ? 0x11 : (neg ? 0x09 : 0x05);   // NaN / -inf / +inf
    if (exp == 0) return man ? (neg ? 0x18 : 0x14) : (neg ? 0x12 : 0x02);   // subnormal / zero
    return neg ? 0x08 : 0x04;   // normal
}
PPC_FORCEINLINE uint32_t ppc_fprf_single(double v)
{
    union { float f; uint32_t u; } x{ (float)v };
    bool neg = (x.u >> 31) != 0;
    uint32_t exp = (x.u >> 23) & 0xFF, man = x.u & 0x7FFFFF;
    if (exp == 0xFF) return man ? 0x11 : (neg ? 0x09 : 0x05);
    if (exp == 0) return man ? (neg ? 0x18 : 0x14) : (neg ? 0x12 : 0x02);
    return neg ? 0x08 : 0x04;
}
#define PPC_FPRF_D(v) (ctx.fpscr = (ctx.fpscr & ~0x1F000u) | (ppc_fprf_double(v) << 12))
#define PPC_FPRF_S(v) (ctx.fpscr = (ctx.fpscr & ~0x1F000u) | (ppc_fprf_single(v) << 12))

// A division by zero, for the games whose generated code checks for it (tools/recomp.py
// needs_div_by_zero: Dolphin's DivByZeroExceptions, True Crime: New York City and Call of Duty:
// Finest Hour). As Dolphin's interpreter (SetFPException(FPSCR_ZX), fdivx, fresx, frsqrtex):
// FPSCR ZX set (FX too when it wasn't, FEX when the game enabled the exception with ZE), and
// with ZE set the destination register keeps its value. true: write the result.
// With FEX and MSR FE0/FE1 on too, the instruction then takes a program exception, as Dolphin's
// interpreter (Interpreter_FPUtils.h CheckFPExceptions; its JIT hands these instructions to the
// interpreter for DivByZeroExceptions games): the game's handler runs now (cpu.cpp
// FpProgramException) with SRR0 = this instruction. The SDK's handler calls the game's
// error handler and clears FX/ZX itself, and the game's handler moves SRR0 past the
// instruction (Call of Duty: Finest Hour: srr0 += 4). Back at the same instruction, it runs
// again, as on the hardware. (The write decision is the one the instruction made: a handler
// that turns ZE off doesn't make the skipped result appear.)
// The exception goes through a pseudo SPR of the existing host calls (as the segment
// registers, cpu.cpp PPC_SPR_SR), so the host table stays as it is and other games' code
// libraries need no rebuild: writing the instruction's address takes the exception, and
// reading it back says whether the handler went back to that instruction (run it again).
#define PPC_SPR_FP_EXCEPTION 0x20000u
PPC_FORCEINLINE bool ppc_fp_program_exception(PPCContext& ctx, uint8_t* base, uint32_t pc)
{
    ppc_mtspr(ctx, base, PPC_SPR_FP_EXCEPTION, pc);
    return ppc_mfspr(ctx, PPC_SPR_FP_EXCEPTION) != 0;
}
PPC_FORCEINLINE bool ppc_zero_divide(PPCContext& ctx, uint8_t* base, uint32_t pc)
{
    constexpr uint32_t FX = 0x80000000u, FEX = 0x40000000u, ZX = 0x04000000u, ZE = 0x10u;
    constexpr uint32_t ANY_E = 0xF8u;   // the enables VE OE UE ZE XE
    constexpr uint32_t MSR_FE0 = 0x800u, MSR_FE1 = 0x100u;
    bool write;
    do
    {
        // Dolphin's SetFPException(FPSCR_ZX): FX when ZX is new, then UpdateFPExceptionSummary:
        // FEX = an exception whose enable bit is on (VX..XX, bits 29-25, lined up with their
        // enables, bits 7-3, by >> 22)
        if (!(ctx.fpscr & ZX)) ctx.fpscr |= FX;
        ctx.fpscr |= ZX;
        if ((ctx.fpscr >> 22) & ctx.fpscr & ANY_E) ctx.fpscr |= FEX;
        else ctx.fpscr &= ~FEX;
        write = !(ctx.fpscr & ZE);
    } while ((ctx.fpscr & FEX) && (ctx.msr & (MSR_FE0 | MSR_FE1)) && ppc_fp_program_exception(ctx, base, pc));
    return write;
}

// The PowerPC's NaN results, for the games whose generated code asks for them
// (tools/recomp.py needs_accurate_nans: Dolphin's AccurateNaNs, Dragon Ball: Revenge of King
// Piccolo and Jeep Thrills, whose screen went blue): when an operation gives NaN, the result is
// the first NaN operand in the PowerPC's order (frA, then frB, then frC), made quiet, and a NaN
// made from numbers (0/0, inf-inf...) is the PowerPC's positive default NaN 0x7FF8000000000000,
// where an x86 processor gives the negative one (Dolphin's Interpreter_FPUtils NI_add etc.)
PPC_FORCEINLINE double ppc_quiet(double v)
{
    union { double d; uint64_t u; } x{ v };
    x.u |= 0x0008000000000000ull;
    return x.d;
}
PPC_FORCEINLINE double ppc_nan_result(double r, double a, double b, double c)
{
    if (r == r) return r;   // (not a NaN: as computed)
    if (a != a) return ppc_quiet(a);
    if (b != b) return ppc_quiet(b);
    if (c != c) return ppc_quiet(c);
    union { uint64_t u; double d; } n{ 0x7FF8000000000000ull };
    return n.d;
}

PPC_FORCEINLINE uint32_t ppc_divw(uint32_t a, uint32_t b)
{
    int32_t sa = (int32_t)a, sb = (int32_t)b;
    if (sb == 0 || (sa == INT32_MIN && sb == -1))
        return (sa < 0) ? 0xFFFFFFFFu : 0;
    return (uint32_t)(sa / sb);
}
PPC_FORCEINLINE uint32_t ppc_divwu(uint32_t a, uint32_t b)
{
    return b == 0 ? 0 : a / b;
}
PPC_FORCEINLINE uint32_t ppc_cntlzw(uint32_t v)
{
#ifdef PPC_GAME_DLL
    return v ? (uint32_t)__builtin_clz(v) : 32u;   // (std::countl_zero: 32 for 0)
#else
    return (uint32_t)std::countl_zero(v);
#endif
}
PPC_FORCEINLINE uint32_t ppc_sraw(PPCContext& ctx, uint32_t s, uint32_t b)
{
    uint32_t n = b & 0x3F;
    int32_t v = (int32_t)s;
    if (n >= 32)
    {
        ctx.xer_ca = v < 0;
        return (uint32_t)(v >> 31);
    }
    if (n == 0)
    {
        ctx.xer_ca = 0;
        return s;
    }
    ctx.xer_ca = (v < 0) && (s & ((1u << n) - 1));
    return (uint32_t)(v >> n);
}

PPC_FORCEINLINE uint32_t ppc_get_xer(PPCContext& ctx)
{
    return ((uint32_t)ctx.xer_so << 31) | ((uint32_t)ctx.xer_ov << 30) | ((uint32_t)ctx.xer_ca << 29) | ctx.xer_bc;
}
PPC_FORCEINLINE void ppc_set_xer(PPCContext& ctx, uint32_t v)
{
    ctx.xer_so = (v >> 31) & 1;
    ctx.xer_ov = (v >> 30) & 1;
    ctx.xer_ca = (v >> 29) & 1;
    ctx.xer_bc = v & 0x7F;
}
PPC_FORCEINLINE uint32_t ppc_get_cr(PPCContext& ctx)
{
    uint32_t v = 0;
    for (int i = 0; i < 32; i++)
        v |= (uint32_t)(ctx.cr[i] & 1) << (31 - i);
    return v;
}
PPC_FORCEINLINE void ppc_set_cr(PPCContext& ctx, uint32_t v)
{
    for (int i = 0; i < 32; i++)
        ctx.cr[i] = (v >> (31 - i)) & 1;
}
PPC_FORCEINLINE void ppc_mtcrf(PPCContext& ctx, uint32_t v, uint32_t crm)
{
    for (int f = 0; f < 8; f++)
        if (crm & (0x80 >> f))
            for (int b = 0; b < 4; b++)
                ctx.cr[4 * f + b] = (v >> (31 - (4 * f + b))) & 1;
}

// ------------------------------------------------------------------ floating point helpers
PPC_FORCEINLINE uint64_t ppc_fctiwz(double v)
{
    int32_t r;
    if (v != v) r = INT32_MIN;
    else if (v >= 2147483647.0) r = INT32_MAX;
    else if (v <= -2147483648.0) r = INT32_MIN;
    else r = (int32_t)v;
    return 0xFFF8000000000000ull | (uint32_t)r;
}
PPC_FORCEINLINE uint64_t ppc_fctiw(PPCContext& ctx, double v)
{
    double rv;
    switch (ctx.fpscr & 3)
    {
    case 0: rv = nearbyint(v); break;      // assumes host round-to-nearest-even
    case 1: rv = trunc(v); break;
    case 2: rv = ceil(v); break;
    default: rv = floor(v); break;
    }
    return ppc_fctiwz(rv);
}
PPC_FORCEINLINE void ppc_mtfsf(PPCContext& ctx, uint32_t fm, uint32_t v)
{
    uint32_t m = 0;
    for (int i = 0; i < 8; i++)
        if (fm & (1u << i))
            m |= 0xFu << (4 * i);
    ctx.fpscr = (ctx.fpscr & ~m) | (v & m);
}

// ------------------------------------------------------------------ paired singles
PPC_FORCEINLINE float ppc_dequant(uint32_t raw, uint32_t type, int scale_bits, uint32_t /*unused*/ = 0)
{
    static const float kScale[64] = {
#define S(n) (1.0f / (float)(1ull << (n)))
        1.0f, S(1), S(2), S(3), S(4), S(5), S(6), S(7), S(8), S(9), S(10), S(11), S(12), S(13), S(14), S(15),
        S(16), S(17), S(18), S(19), S(20), S(21), S(22), S(23), S(24), S(25), S(26), S(27), S(28), S(29), S(30), S(31),
#undef S
#define L(n) ((float)(1ull << (n)))
        L(32), L(31), L(30), L(29), L(28), L(27), L(26), L(25), L(24), L(23), L(22), L(21), L(20), L(19), L(18), L(17),
        L(16), L(15), L(14), L(13), L(12), L(11), L(10), L(9), L(8), L(7), L(6), L(5), L(4), L(3), L(2), L(1),
#undef L
    };
    float f;
    switch (type)
    {
    case 4: f = (float)(uint8_t)raw; break;
    case 5: f = (float)(uint16_t)raw; break;
    case 6: f = (float)(int8_t)raw; break;
    case 7: f = (float)(int16_t)raw; break;
    default: memcpy(&f, &raw, 4); return f;
    }
    return f * kScale[scale_bits & 63];
}

PPC_FORCEINLINE uint32_t ppc_quant(float v, uint32_t type, int scale_bits)
{
    static const float kScale[64] = {
#define L(n) ((float)(1ull << (n)))
        1.0f, L(1), L(2), L(3), L(4), L(5), L(6), L(7), L(8), L(9), L(10), L(11), L(12), L(13), L(14), L(15),
        L(16), L(17), L(18), L(19), L(20), L(21), L(22), L(23), L(24), L(25), L(26), L(27), L(28), L(29), L(30), L(31),
#undef L
#define S(n) (1.0f / (float)(1ull << (n)))
        S(32), S(31), S(30), S(29), S(28), S(27), S(26), S(25), S(24), S(23), S(22), S(21), S(20), S(19), S(18), S(17),
        S(16), S(15), S(14), S(13), S(12), S(11), S(10), S(9), S(8), S(7), S(6), S(5), S(4), S(3), S(2), S(1),
#undef S
    };
    if (type == 0)
    {
        uint32_t u;
        memcpy(&u, &v, 4);
        return u;
    }
    float s = v * kScale[scale_bits & 63];
    float lo, hi;
    switch (type)
    {
    case 4: lo = 0; hi = 255; break;
    case 5: lo = 0; hi = 65535; break;
    case 6: lo = -128; hi = 127; break;
    case 7: lo = -32768; hi = 32767; break;
    default: lo = 0; hi = 0; break;
    }
    if (!(s > lo)) s = lo;   // also catches NaN
    if (s > hi) s = hi;
    return (uint32_t)(int32_t)s;
}

PPC_FORCEINLINE void ppc_psq_load(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t w, uint32_t i, uint32_t d)
{
    uint32_t gqr = ctx.gqr[i];
    uint32_t type = (gqr >> 16) & 7;
    int scale = (gqr >> 24) & 0x3F;
    float p0, p1;
    switch (type)
    {
    case 4: case 6:
        p0 = ppc_dequant(ld8(base, ea), type, scale);
        p1 = w ? 1.0f : ppc_dequant(ld8(base, ea + 1), type, scale);
        break;
    case 5: case 7:
        p0 = ppc_dequant(ld16(base, ea), type, scale);
        p1 = w ? 1.0f : ppc_dequant(ld16(base, ea + 2), type, scale);
        break;
    default:
        p0 = ldf32(base, ea);
        p1 = w ? 1.0f : ldf32(base, ea + 4);
        break;
    }
    ctx.f[d].f64 = (double)p0;
    ctx.f[d].ps1 = (double)p1;
}

PPC_FORCEINLINE void ppc_psq_store(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t w, uint32_t i, uint32_t s)
{
    uint32_t gqr = ctx.gqr[i];
    uint32_t type = gqr & 7;
    int scale = (gqr >> 8) & 0x3F;
    float p0 = (float)ctx.f[s].f64;
    float p1 = (float)ctx.f[s].ps1;
    switch (type)
    {
    case 4: case 6:
        st8(base, ea, ppc_quant(p0, type, scale));
        if (!w) st8(base, ea + 1, ppc_quant(p1, type, scale));
        break;
    case 5: case 7:
        st16(base, ea, ppc_quant(p0, type, scale));
        if (!w) st16(base, ea + 2, ppc_quant(p1, type, scale));
        break;
    default:
        stf32(base, ea, p0);
        if (!w) stf32(base, ea + 4, p1);
        break;
    }
}

// psq_l / psq_st for the paging games: a pair whose second value is on the next page of
// translated memory is loaded or stored a value at a time, each through the page table
// (ppc_mmu_split above)
PPC_FORCEINLINE uint32_t ppc_psq_size(uint32_t type) { return type == 4 || type == 6 ? 1 : type == 5 || type == 7 ? 2 : 4; }
static inline void ppc_mmu_psq_load(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t w, uint32_t i, uint32_t d)
{
    uint32_t n = ppc_psq_size((ctx.gqr[i] >> 16) & 7);
    if (w || !ppc_mmu_split(ea, 2 * n)) [[likely]] { ppc_psq_load(ctx, base, ppc_mmu_ea(ctx, base, ea, 0), w, i, d); return; }
    ppc_psq_load(ctx, base, ppc_mmu_ea(ctx, base, ea + n, 0), 1, i, d);
    double p1 = ctx.f[d].f64;
    ppc_psq_load(ctx, base, ppc_mmu_ea(ctx, base, ea, 0), 1, i, d);
    ctx.f[d].ps1 = p1;
}
static inline void ppc_mmu_psq_store(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t w, uint32_t i, uint32_t s)
{
    uint32_t n = ppc_psq_size(ctx.gqr[i] & 7);
    if (w || !ppc_mmu_split(ea, 2 * n)) [[likely]] { ppc_psq_store(ctx, base, ppc_mmu_ea(ctx, base, ea, 1), w, i, s); return; }
    ppc_psq_store(ctx, base, ppc_mmu_ea(ctx, base, ea, 1), 1, i, s);
    double p0 = ctx.f[s].f64;
    ctx.f[s].f64 = ctx.f[s].ps1;
    ppc_psq_store(ctx, base, ppc_mmu_ea(ctx, base, ea + n, 1), 1, i, s);
    ctx.f[s].f64 = p0;
}
