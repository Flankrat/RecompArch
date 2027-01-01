// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// ppc_context.h: guest CPU state, memory access, compares, integer and floating-point helpers, paired singles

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
// the double fused multiply-adds (fmadd...) round once, as the program's C library fma does:
// ppc_fused_step below (ARM64: always the fused builtin; x86-64 with PPC_GAME_DLL_FMA3: the
// hardware fused instruction; x86-64 without it: inline when the product is exact, else the
// program's fma)
#define fma(a, b, c) ppc_fused_step((a), (b), (c))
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
// clang or gcc (Linux, Android)
#define PPC_FORCEINLINE inline __attribute__((always_inline))
#define ppc_bswap16 __builtin_bswap16
#define ppc_bswap32 __builtin_bswap32
#define ppc_bswap64 __builtin_bswap64
// (both shift counts masked: a count of 0 gives v | v, never a shift by 32)
PPC_FORCEINLINE uint32_t ppc_rotl32(uint32_t v, uint32_t n)
{
    return (v << (n & 31u)) | (v >> ((32u - n) & 31u));
}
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

// one floating-point register: f64 and u64 share the first 8 bytes, ps1 is the paired single's
// second value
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

// The registers of one guest thread. cr: field 0 first, each field LT, GT, EQ, SO (0 or 1
// each). Registers the CPU has only once (L2CR, WPAR, HID0, HID1, HID2, HID4 and the
// locked-cache DMA pair) are not here: runtime/cpu/cpu.cpp keeps them.
// resumed: set when the runtime's OSLoadContext comes back to its caller only because it is
// resuming the thread it loaded (on the console the call doesn't come back; that thread goes
// on from where its OSSaveContext returned, now returning 1). Generated code tests it after
// each OSLoadContext call and then jumps to that OSSaveContext return point with r3 = 1.
struct PPCContext
{
    uint32_t r[32];
    PPCFPR f[32];
    uint32_t lr;
    uint32_t ctr;
    uint8_t cr[32];
    uint8_t xer_so;
    uint8_t xer_ov;
    uint8_t xer_ca;
    uint8_t xer_bc;
    uint32_t msr;
    uint32_t fpscr;
    uint32_t gqr[8];
    uint32_t sr[16];
    uint32_t srr0, srr1;
    uint32_t sprg[4];
    uint32_t dar, dsisr, ear;
    uint32_t mmcr0, mmcr1;
    uint32_t pmc[4];
    uint32_t thrm[3];
    uint32_t ictc;
    uint32_t reserve, reserve_addr;
    uint32_t resumed;
};

// the layout the program and every game library share
static_assert(sizeof(PPCFPR) == 16 && alignof(PPCFPR) == 8, "PPCFPR layout");
static_assert(__builtin_offsetof(PPCFPR, f64) == 0 && __builtin_offsetof(PPCFPR, u64) == 0 &&
              __builtin_offsetof(PPCFPR, ps1) == 8, "PPCFPR layout");
static_assert(sizeof(PPCContext) == 880 && alignof(PPCContext) == 8, "PPCContext layout");
#define PPC_CTX_AT(m, o) static_assert(__builtin_offsetof(PPCContext, m) == (o), "PPCContext::" #m)
PPC_CTX_AT(r, 0);
PPC_CTX_AT(f, 128);
PPC_CTX_AT(lr, 640);
PPC_CTX_AT(ctr, 644);
PPC_CTX_AT(cr, 648);
PPC_CTX_AT(xer_so, 680);
PPC_CTX_AT(xer_ov, 681);
PPC_CTX_AT(xer_ca, 682);
PPC_CTX_AT(xer_bc, 683);
PPC_CTX_AT(msr, 684);
PPC_CTX_AT(fpscr, 688);
PPC_CTX_AT(gqr, 692);
PPC_CTX_AT(sr, 724);
PPC_CTX_AT(srr0, 788);
PPC_CTX_AT(srr1, 792);
PPC_CTX_AT(sprg, 796);
PPC_CTX_AT(dar, 812);
PPC_CTX_AT(dsisr, 816);
PPC_CTX_AT(ear, 820);
PPC_CTX_AT(mmcr0, 824);
PPC_CTX_AT(mmcr1, 828);
PPC_CTX_AT(pmc, 832);
PPC_CTX_AT(thrm, 848);
PPC_CTX_AT(ictc, 860);
PPC_CTX_AT(reserve, 864);
PPC_CTX_AT(reserve_addr, 868);
PPC_CTX_AT(resumed, 872);
#undef PPC_CTX_AT

// a recompiled function: the CPU state and the base of guest memory
typedef void (*PPCFunc)(PPCContext& __restrict, uint8_t* __restrict);
// A continuation the game's library lists (RecompGame_Continuations, tools/recomp.py): the rest
// of a function from a return point of release `release` (its g_ppcRelease index) at `addr`,
// which a longjmp-like jump reaches (runtime/cpu/cpu.cpp Cpu_RunFromReturnPoint). The list ends
// with fn == nullptr.
struct PPCContinuation { uint32_t release, addr; PPCFunc fn; };

// a guest function's address and its recompiled code (lists of these end with { 0, nullptr })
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

// One release's recompiled code (made by tools/recomp.py). Functions a game's releases have in
// common are compiled once and look up their per-release parts through g_ppcRelease and
// g_ppcDelta. Every game has a library to itself (game_code/<game>, loaded by
// runtime/cpu/game_dll.cpp); runtime/region.cpp maps the disc that is installed to a release,
// which also selects the game and that library.
struct PPCRegionCode
{
    const char* gameId;              // e.g. RENE8P
    uint32_t release;                // its g_ppcRelease value (index among its game's releases)
    const PPCFuncMapping* funcs;     // its functions, closed by a zero entry
    const PPCFunc* originals;        // per entry of its game's game_addrs.inc: the recompiled
                                     // original (null when the runtime has no substitute)
    uint32_t addrCount;              // entries in its game's game_addrs.inc
    const char* const* addrNames;    // their names (addrCount)
    const uint32_t* addrs;           // their values in this release (addrCount)
    const uint32_t* deltas;          // its g_ppcDelta
    uint32_t deltaCount;             // how many, at most PPC_MAX_DELTAS
    // rso fields: fixed-load-address Wii HOME menu module (tools/rso.py): code range, FNV-1a-64 hash, else 0
    uint32_t rsoTextBegin, rsoTextEnd;
    uint64_t rsoTextHash;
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
// (the parameters may go unused: an override that only needs ctx)
#define PPC_FUNC(x) \
    extern "C" void x([[maybe_unused]] PPCContext& __restrict ctx, [[maybe_unused]] uint8_t* __restrict base)
// (no C linkage: the recompiled functions sit in a namespace per release)
#define PPC_GEN_FUNC(x) \
    void x([[maybe_unused]] PPCContext& __restrict ctx, [[maybe_unused]] uint8_t* __restrict base)
#define PPC_FUNC_PROLOGUE() [[maybe_unused]] uint32_t ea;
// Per-function call counters, present only when tools/build_game_dll.py runs with
// --call-counts: every main.dol function gets a uint32_t, found from its address. The array
// lives in the library (game_dll_support.cpp) and the TAS "calls" command sees it via
// PPCGameModule::callCounts.
#define PPC_CALL_COUNTS 0x200000
#if defined(PPC_GAME_DLL) && defined(RECOMP_CALL_COUNTS)
extern "C" uint32_t g_callCounts[PPC_CALL_COUNTS];
#define PPC_COUNT_CALL(a)                                                                          \
    do {                                                                                           \
        uint32_t ppc_count_off_ = (uint32_t)(a) - 0x80000000u;                                     \
        if (ppc_count_off_ < 0x00800000u) g_callCounts[ppc_count_off_ >> 2]++;                     \
    } while (0)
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

// ------------------------------------------------------------------ game options, deltas, host calls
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
#define PPC_HOST_API_VERSION 7   // 2: ppc_mmu_translate, ppc_tlbie; 3: gx_pipe_write8/16/32; 4: gx_pipe_flush (the command port staged); 5: hw_ (lowered register accesses); 6: ppc_lr_jump; 7: fma_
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
    double (*fma_)(double, double, double);
    PPCFunc (*override_)(const char* name);   // nullptr if the runtime has none by that name
    const PPCHwAccess* hw_;                   // the hardware register accessors (g_ppcHw)
};

// The variables the recompiled code shares with the runtime: X(type, name, element count;
// 0 = a single value)
//   g_ppcIrqPending: an interrupt is waiting (PPC_CHECK_IRQ)
//   g_tasProbe: values tests may look at but never change (tools/recomp.py PROBES)
//   g_ppcOptions: game options (PPCGameOption): 1 while option n is on. Written by the code
//     engine at the start of a frame (runtime/gecko/gecko.cpp), read by the code compiled
//     both ways
//   g_ppcRelease, g_ppcDelta: written by Region_Select for code that releases share: which
//     release is running, and for each address that moves between a game's releases, how far
//     it sits from the first release's (fixed size, one table for all games)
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
// function under its own name (after the fused step), so the recompiled code calls them as
// plain functions
extern "C" PPCHostApi g_ppcHost;

// The fused step x * y + z with a single rounding, for fma and FLOATRULES_FMA (for numbers, bit
// for bit the C library's fma; a NaN result is replaced afterwards by the generated code's NaN
// rule). The result never depends on the machine; only how it is
// reached does, chosen by the machine the library is compiled for:
// - ARM64: always the compiler's fused multiply-add builtin, one instruction that every ARMv8
//   CPU has. Nothing else is looked at (PPC_GAME_DLL_FMA3 changes nothing there).
// - x86-64 with PPC_GAME_DLL_FMA3 (the hardware variant, compiled with the FMA flag): the same
//   builtin, one FMA3 instruction. The build decides per machine: it gives this variant only
//   to a library built for a PC whose CPU has FMA3.
// - x86-64 without it: when x * y fits in a double without rounding, the plain x * y + z already
//   rounds just once, so it is used inline. That holds when x keeps at most 24 significant bits
//   (its low 29 fraction bits are zero), y at most 26 (low 27 zero) and both biased exponents lie
//   in 523..1522: the product then has at most 50 bits and stays a normal double. Every other
//   case (zeros, subnormals, infinities and NaNs among them) goes to the program's fma.
//   The test is plain bit arithmetic with no branch of its own.
#if defined(PPC_GAME_DLL_FMA3) && !defined(__aarch64__) && !defined(__FMA__)
#error "PPC_GAME_DLL_FMA3 (the hardware fused multiply-add variant) needs the FMA flag (-mfma) on x86-64: without it __builtin_fma would call a library function"
#endif
PPC_FORCEINLINE double ppc_fused_step(double x, double y, double z)
{
#if defined(__aarch64__) || defined(PPC_GAME_DLL_FMA3)
    return __builtin_fma(x, y, z);
#else
    const uint64_t multiplier_bits = __builtin_bit_cast(uint64_t, x);
    const uint64_t multiplicand_bits = __builtin_bit_cast(uint64_t, y);
    const uint64_t multiplier_exponent = (multiplier_bits >> 52) & 0x7FFu;
    const uint64_t multiplicand_exponent = (multiplicand_bits >> 52) & 0x7FFu;
    // (an exponent below 523 wraps around to a huge value, so one unsigned compare covers both ends)
    const bool product_is_exact = ((multiplier_bits & 0x1FFFFFFFull) == 0)
                                & ((multiplicand_bits & 0x7FFFFFFull) == 0)
                                & (multiplier_exponent - 523u <= 1522u - 523u)
                                & (multiplicand_exponent - 523u <= 1522u - 523u);
    return product_is_exact ? x * y + z : g_ppcHost.fma_(x, y, z);
#endif
}

#define PPC_HOST_WRAPPER(r, n, p, a) PPC_FORCEINLINE r n p { return g_ppcHost.n a; }
PPC_HOST_FUNCS(PPC_HOST_WRAPPER)
#undef PPC_HOST_WRAPPER
#define PPC_HW (g_ppcHost.hw_)   // (the program's hardware register accessors: PPCHwAccess)
#ifndef PPC_HOT_DLL
// the shared variables are its own (runtime/cpu/game_dll_support.cpp), so the code reaches
// them directly
extern "C"
{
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
#define PPC_CHECK_IRQ() ((void)(g_ppcIrqPending && (ppc_check_irq(ctx, base), true)))

// ------------------------------------------------------------------ guest memory access
// base + X is guest address X (all of it inside a 4 GiB reservation of host address space);
// [0xC8000000, 0xCE000000): framebuffer and I/O registers, accessed via mmio_read* / mmio_write*
PPC_FORCEINLINE bool ppc_is_mmio(uint32_t ea)
{
    return ea - 0xC8000000u < 0x06000000u;
}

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

// plain big-endian accesses for addresses known to be RAM (no MMIO test)
PPC_FORCEINLINE uint32_t ld8n(uint8_t* base, uint32_t ea)
{
    return *(base + ea);
}
PPC_FORCEINLINE uint32_t ld16n(uint8_t* base, uint32_t ea)
{
    uint16_t x;
    memcpy(&x, base + ea, 2);
    return ppc_bswap16(x);
}
PPC_FORCEINLINE uint32_t ld32n(uint8_t* base, uint32_t ea)
{
    uint32_t x;
    memcpy(&x, base + ea, 4);
    return ppc_bswap32(x);
}
PPC_FORCEINLINE void st32n(uint8_t* base, uint32_t ea, uint32_t v)
{
    uint32_t x = ppc_bswap32(v);
    memcpy(base + ea, &x, 4);
}
PPC_FORCEINLINE void st16n(uint8_t* base, uint32_t ea, uint32_t v)
{
    uint16_t x = ppc_bswap16((uint16_t)v);
    memcpy(base + ea, &x, 2);
}
PPC_FORCEINLINE void st8n(uint8_t* base, uint32_t ea, uint32_t v)
{
    *(base + ea) = static_cast<uint8_t>(v);
}

// What an access does when its address isn't plain memory (a hardware register; for the paging games an address that has to be
// looked up) is rare, but it is the most of its code, and games have hundreds of thousands of accesses. In a game's library it
// stands once, out of line (the library's support file defines PPC_ACCESS_HERE), and every access has only the test and its
// plain way: clang has a fifth to a third less to compile, and the game's code is smaller. The program itself (the interpreter)
// has all of it inline, as before.
// PPC_RARE: such a function keeps nearly all registers, so the code around its call needn't put its own away.
// PPC_KNOWN: the address is a constant to the compiler (GX's writes to the command port): then its way stays inline.
#ifdef PPC_GAME_DLL
#define PPC_RARE __attribute__((preserve_most, cold, noinline))
#define PPC_KNOWN(ea) __builtin_constant_p(ea)
extern "C"
{
PPC_RARE uint32_t ppc_rare_ld8(uint32_t ea);
PPC_RARE uint32_t ppc_rare_ld16(uint32_t ea);
PPC_RARE uint32_t ppc_rare_ld32(uint32_t ea);
PPC_RARE uint64_t ppc_rare_ld64(uint32_t ea);
PPC_RARE void ppc_rare_st8(uint32_t ea, uint32_t v);
PPC_RARE void ppc_rare_st16(uint32_t ea, uint32_t v);
PPC_RARE void ppc_rare_st32(uint32_t ea, uint32_t v);
PPC_RARE void ppc_rare_st64(uint32_t ea, uint64_t v);
PPC_RARE uint64_t ppc_rare_mmu_ld(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t n);
PPC_RARE void ppc_rare_mmu_st(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t n, uint64_t v);
}
#endif

// loads: hardware registers through the MMIO handlers, anything else from memory
PPC_FORCEINLINE uint32_t ld8(uint8_t* base, uint32_t ea)
{
    if (!ppc_is_mmio(ea)) [[likely]] return ld8n(base, ea);
#ifdef PPC_GAME_DLL
    return ppc_rare_ld8(ea);
#else
    return mmio_read8(ea);
#endif
}
PPC_FORCEINLINE uint32_t ld16(uint8_t* base, uint32_t ea)
{
    if (!ppc_is_mmio(ea)) [[likely]] return ld16n(base, ea);
#ifdef PPC_GAME_DLL
    return ppc_rare_ld16(ea);
#else
    return mmio_read16(ea);
#endif
}
PPC_FORCEINLINE uint32_t ld32(uint8_t* base, uint32_t ea)
{
    if (!ppc_is_mmio(ea)) [[likely]] return ld32n(base, ea);
#ifdef PPC_GAME_DLL
    return ppc_rare_ld32(ea);
#else
    return mmio_read32(ea);
#endif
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

// stores: the command port goes to the staging buffer, other hardware registers to the MMIO
// handlers (memory untouched), anything else to memory
PPC_FORCEINLINE void st8(uint8_t* base, uint32_t ea, uint32_t v)
{
    if (!ppc_is_mmio(ea)) [[likely]]
    {
        st8n(base, ea, v);
        return;
    }
#ifdef PPC_GAME_DLL
    if (PPC_KNOWN(ea) && PPC_IS_PIPE(ea)) ppc_pipe_put(v, 1);
    else ppc_rare_st8(ea, v);
#else
    if (PPC_IS_PIPE(ea)) ppc_pipe_put(v, 1);
    else mmio_write8(ea, v);
#endif
}
PPC_FORCEINLINE void st16(uint8_t* base, uint32_t ea, uint32_t v)
{
    if (!ppc_is_mmio(ea)) [[likely]]
    {
        st16n(base, ea, v);
        return;
    }
#ifdef PPC_GAME_DLL
    if (PPC_KNOWN(ea) && PPC_IS_PIPE(ea)) ppc_pipe_put(v, 2);
    else ppc_rare_st16(ea, v);
#else
    if (PPC_IS_PIPE(ea)) ppc_pipe_put(v, 2);
    else mmio_write16(ea, v);
#endif
}
PPC_FORCEINLINE void st32(uint8_t* base, uint32_t ea, uint32_t v)
{
    if (!ppc_is_mmio(ea)) [[likely]]
    {
        st32n(base, ea, v);
        return;
    }
#ifdef PPC_GAME_DLL
    if (PPC_KNOWN(ea) && PPC_IS_PIPE(ea)) ppc_pipe_put(v, 4);
    else ppc_rare_st32(ea, v);
#else
    if (PPC_IS_PIPE(ea)) ppc_pipe_put(v, 4);
    else mmio_write32(ea, v);
#endif
}

// 64-bit accesses: a hardware register pair is two word accesses, the high word (at ea) first
PPC_FORCEINLINE uint64_t ld64(uint8_t* base, uint32_t ea)
{
    if (!ppc_is_mmio(ea)) [[likely]]
    {
        uint64_t raw;
        memcpy(&raw, base + ea, 8);
        return ppc_bswap64(raw);
    }
#ifdef PPC_GAME_DLL
    return ppc_rare_ld64(ea);
#else
    uint64_t word0 = mmio_read32(ea);   // (read before the word at ea + 4)
    return (word0 << 32) | mmio_read32(ea + 4);
#endif
}
PPC_FORCEINLINE void st64(uint8_t* base, uint32_t ea, uint64_t v)
{
    if (!ppc_is_mmio(ea)) [[likely]]
    {
        uint64_t swapped = ppc_bswap64(v);
        memcpy(base + ea, &swapped, 8);
        return;
    }
    // (a store of a double or a pair to the pipe puts both of its words into the stream)
#ifdef PPC_GAME_DLL
    if (PPC_KNOWN(ea) && PPC_IS_PIPE(ea)) ppc_pipe_put(v, 8);
    else ppc_rare_st64(ea, v);
#else
    if (PPC_IS_PIPE(ea))
    {
        ppc_pipe_put(v, 8);
        return;
    }
    uint32_t hi = (uint32_t)(v >> 32);
    uint32_t lo = (uint32_t)v;
    mmio_write32(ea, hi);
    mmio_write32(ea + 4, lo);
#endif
}

// single-precision values move as their raw 32-bit pattern (no conversion)
PPC_FORCEINLINE float ldf32(uint8_t* base, uint32_t ea)
{
    return __builtin_bit_cast(float, ld32(base, ea));
}
PPC_FORCEINLINE void stf32(uint8_t* base, uint32_t ea, float f)
{
    st32(base, ea, __builtin_bit_cast(uint32_t, f));
}

// dcbz: the 32-byte line holding ea becomes zero (a line in the MMIO range is left alone)
PPC_FORCEINLINE void ppc_dcbz(uint8_t* base, uint32_t ea)
{
    uint32_t line = ea & ~31u;
    if (ppc_is_mmio(line)) [[unlikely]] return;
    memset(base + line, 0, 32);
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
// Memory that every game reaches without a lookup: 0x8, 0x9, 0xC and 0xD but for the registers (then no page's end matters either)
PPC_FORCEINLINE bool ppc_mmu_plain(uint32_t ea)
{
    return (ea & 0xA0000000u) == 0x80000000u && !ppc_is_mmio(ea);
}
#ifdef PPC_GAME_DLL
PPC_FORCEINLINE uint32_t ppc_mmu_ld16(PPCContext& ctx, uint8_t* base, uint32_t ea)
{
    if (ppc_mmu_plain(ea)) [[likely]] return ld16n(base, ea);
    return (uint32_t)ppc_rare_mmu_ld(ctx, base, ea, 2);
}
PPC_FORCEINLINE uint32_t ppc_mmu_ld32(PPCContext& ctx, uint8_t* base, uint32_t ea)
{
    if (ppc_mmu_plain(ea)) [[likely]] return ld32n(base, ea);
    return (uint32_t)ppc_rare_mmu_ld(ctx, base, ea, 4);
}
PPC_FORCEINLINE uint64_t ppc_mmu_ld64(PPCContext& ctx, uint8_t* base, uint32_t ea)
{
    if (ppc_mmu_plain(ea)) [[likely]]
    {
        uint64_t raw;
        memcpy(&raw, base + ea, 8);
        return ppc_bswap64(raw);
    }
    return ppc_rare_mmu_ld(ctx, base, ea, 8);
}
PPC_FORCEINLINE void ppc_mmu_st16(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t v)
{
    if (ppc_mmu_plain(ea)) [[likely]] st16n(base, ea, v);
    else if (PPC_KNOWN(ea) && PPC_IS_PIPE(ea)) ppc_pipe_put(v, 2);
    else ppc_rare_mmu_st(ctx, base, ea, 2, v);
}
PPC_FORCEINLINE void ppc_mmu_st32(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t v)
{
    if (ppc_mmu_plain(ea)) [[likely]] st32n(base, ea, v);
    else if (PPC_KNOWN(ea) && PPC_IS_PIPE(ea)) ppc_pipe_put(v, 4);
    else ppc_rare_mmu_st(ctx, base, ea, 4, v);
}
PPC_FORCEINLINE void ppc_mmu_st64(PPCContext& ctx, uint8_t* base, uint32_t ea, uint64_t v)
{
    if (ppc_mmu_plain(ea)) [[likely]]
    {
        uint64_t swapped = ppc_bswap64(v);
        memcpy(base + ea, &swapped, 8);
    }
    else if (PPC_KNOWN(ea) && PPC_IS_PIPE(ea)) ppc_pipe_put(v, 8);
    else ppc_rare_mmu_st(ctx, base, ea, 8, v);
}
#else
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
#endif
PPC_FORCEINLINE float ppc_mmu_ldf32(PPCContext& ctx, uint8_t* base, uint32_t ea)
{
    return __builtin_bit_cast(float, ppc_mmu_ld32(ctx, base, ea));
}
PPC_FORCEINLINE void ppc_mmu_stf32(PPCContext& ctx, uint8_t* base, uint32_t ea, float f)
{
    ppc_mmu_st32(ctx, base, ea, __builtin_bit_cast(uint32_t, f));
}
// dcbi: nothing to do (there is no data cache to drop)
PPC_FORCEINLINE void ppc_dcbi(uint8_t*, uint32_t) {}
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
    if (w[0] | w[1] | w[2] | w[3]) ppc_icbi(base, line);
}

// ------------------------------------------------------------------ compares and integer operations
// CR field f from a signed (CMPS) or unsigned (CMPU) word compare, SO copied from XER
#define PPC_CMPS(f, a, b)                                                                          \
    do {                                                                                           \
        int32_t ppc_ca_ = (int32_t)(a), ppc_cb_ = (int32_t)(b);                                    \
        uint8_t* ppc_cf_ = &ctx.cr[4 * (f)];                                                       \
        ppc_cf_[0] = ppc_ca_ < ppc_cb_;                                                            \
        ppc_cf_[1] = ppc_ca_ > ppc_cb_;                                                            \
        ppc_cf_[2] = ppc_ca_ == ppc_cb_;                                                           \
        ppc_cf_[3] = ctx.xer_so;                                                                   \
    } while (0)
#define PPC_CMPU(f, a, b)                                                                          \
    do {                                                                                           \
        uint32_t ppc_ca_ = (uint32_t)(a), ppc_cb_ = (uint32_t)(b);                                 \
        uint8_t* ppc_cf_ = &ctx.cr[4 * (f)];                                                       \
        ppc_cf_[0] = ppc_ca_ < ppc_cb_;                                                            \
        ppc_cf_[1] = ppc_ca_ > ppc_cb_;                                                            \
        ppc_cf_[2] = ppc_ca_ == ppc_cb_;                                                           \
        ppc_cf_[3] = ctx.xer_so;                                                                   \
    } while (0)
// the record form of an integer instruction: its result against 0 into field 0
#define PPC_CR0(v) PPC_CMPS(0, v, 0)
// the record form of a floating-point instruction: FX, FEX, VX, OX into field 1
#define PPC_CR1()                                                                                  \
    do {                                                                                           \
        uint32_t ppc_top4_ = ctx.fpscr >> 28;                                                      \
        ctx.cr[4] = (uint8_t)(ppc_top4_ >> 3);                                                     \
        ctx.cr[5] = (uint8_t)((ppc_top4_ >> 2) & 1u);                                              \
        ctx.cr[6] = (uint8_t)((ppc_top4_ >> 1) & 1u);                                              \
        ctx.cr[7] = (uint8_t)(ppc_top4_ & 1u);                                                     \
    } while (0)
// fcmpu/fcmpo: field f and FPSCR's FPCC get <, >, = and unordered (either a NaN); nothing else
#define PPC_FCMP(f, a, b)                                                                          \
    do {                                                                                           \
        double ppc_fa_ = (a), ppc_fb_ = (b);                                                       \
        uint32_t ppc_fpcc_ = (ppc_fa_ != ppc_fa_ || ppc_fb_ != ppc_fb_) ? 1u                       \
                             : ppc_fa_ < ppc_fb_                         ? 8u                       \
                             : ppc_fa_ > ppc_fb_                         ? 4u                       \
                                                                         : 2u;                      \
        uint8_t* ppc_cf_ = &ctx.cr[4 * (f)];                                                       \
        ppc_cf_[0] = (uint8_t)(ppc_fpcc_ >> 3);                                                    \
        ppc_cf_[1] = (uint8_t)((ppc_fpcc_ >> 2) & 1u);                                             \
        ppc_cf_[2] = (uint8_t)((ppc_fpcc_ >> 1) & 1u);                                             \
        ppc_cf_[3] = (uint8_t)(ppc_fpcc_ & 1u);                                                    \
        ctx.fpscr = (ctx.fpscr & ~0xF000u) | (ppc_fpcc_ << 12);                                    \
    } while (0)

// (the FPRF classes, NaN quieting, default NaN and FPSCR exception update are defined once,
// shared with the ported interpreter: runtime/cpu/interp/FloatRules.h)
#ifdef PPC_GAME_DLL
// (no C library in the game's library: the rules' fused step is ppc_fused_step, as fma above)
#define FLOATRULES_FMA(x, y, z) ppc_fused_step((x), (y), (z))
#endif
#include "interp/FloatRules.h"

// The Gekko's single-precision fused multiply-add (fmadds, fmsubs, their negated forms and the
// paired-single multiply-adds): the interpreter's own rule, FloatRules::MaddMsubSingle, called
// as it is. a * c + b and a * c - b; the caller rounds the result to single, picks the NaN and
// negates.
PPC_FORCEINLINE double ppc_madd_single(double a, double c, double b)
{
    return FloatRules::MaddMsubSingle(a, c, b, false);
}
PPC_FORCEINLINE double ppc_msub_single(double a, double c, double b)
{
    return FloatRules::MaddMsubSingle(a, c, b, true);
}

// FPSCR FPRF (bits 12-16: C, <, >, =, ?) after a floating-point result, for the games whose
// generated code sets it (tools/recomp.py needs_fprf): the class of the value, as the
// PowerPC defines it and Dolphin's UpdateFPRFDouble/Single compute it. A single-precision
// result is classified as a float (a value too small for a normal float is "subnormal").
PPC_FORCEINLINE uint32_t ppc_fprf_double(double v)
{
    return FloatRules::ClassifyDouble(v);
}
PPC_FORCEINLINE uint32_t ppc_fprf_single(double v)
{
    return FloatRules::ClassifyFloat((float)v);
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
    constexpr uint32_t FEX = 0x40000000u, ZX = 0x04000000u, ZE = 0x10u;
    constexpr uint32_t MSR_FE0 = 0x800u, MSR_FE1 = 0x100u;
    bool write;
    do
    {
        // the shared FPSCR update for ZX (FloatRules.h SetException: FX when ZX is new, then VX
        // and FEX recomputed); always recorded, whatever the interpreter's build switches
        ctx.fpscr = FloatRules::SetException(ctx.fpscr, ZX);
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
    return FloatRules::MakeQuiet(v);
}
PPC_FORCEINLINE double ppc_nan_result(double r, double a, double b, double c)
{
    if (r == r) return r;   // (not a NaN: as computed)
    if (a != a) return ppc_quiet(a);
    if (b != b) return ppc_quiet(b);
    if (c != c) return ppc_quiet(c);
    return FloatRules::DefaultNaN();
}
// add, sub, mul, div and sum forms outside accurate_nans: the same NaN on every machine
PPC_FORCEINLINE double ppc_plain_variant_nan(double preferred, double other)
{
    if (preferred != preferred) return ppc_quiet(preferred);
    return other != other ? ppc_quiet(other) : __builtin_bit_cast(double, 0xFFF8000000000000ull);
}

// divw: a signed quotient toward zero; for x/0 and 0x80000000/-1 the Gekko leaves all ones
// when the dividend is negative, else 0
PPC_FORCEINLINE uint32_t ppc_divw(uint32_t a, uint32_t b)
{
    // (0u - sign bit: all ones for a negative dividend, 0 otherwise)
    if (b == 0u || (a == 0x80000000u && b == 0xFFFFFFFFu)) [[unlikely]] return 0u - (a >> 31);
    return (uint32_t)((int32_t)a / (int32_t)b);
}
// divwu: an unsigned quotient, 0 for x/0
PPC_FORCEINLINE uint32_t ppc_divwu(uint32_t a, uint32_t b)
{
    return b ? a / b : 0u;
}
// cntlzw: leading zero bits of v (32 when v is 0)
PPC_FORCEINLINE uint32_t ppc_cntlzw(uint32_t v)
{
    return v == 0u ? 32u : (uint32_t)__builtin_clz(v);   // (__builtin_clz(0) is undefined)
}
// sraw: an arithmetic shift by the low 6 bits of b (32 and up fill with the sign); CA is set
// when s is negative and a 1 bit was shifted out
PPC_FORCEINLINE uint32_t ppc_sraw(PPCContext& ctx, uint32_t s, uint32_t b)
{
    uint32_t count = b & 63u;
    // the bits that fall off the right end: none for 0, the low count bits, all 32 from 32 on
    uint32_t lost = (uint32_t)((1ull << count) - 1u);
    ctx.xer_ca = (uint8_t)((s >> 31) & (uint32_t)((s & lost) != 0u));
    return (uint32_t)((int32_t)s >> (count > 31u ? 31u : count));
}

// XER as one word: SO bit 31, OV bit 30, CA bit 29, the byte count in bits 0-6
PPC_FORCEINLINE uint32_t ppc_get_xer(PPCContext& ctx)
{
    return ((uint32_t)(ctx.xer_so & 1u) << 31) | ((uint32_t)(ctx.xer_ov & 1u) << 30) |
           ((uint32_t)(ctx.xer_ca & 1u) << 29) | (ctx.xer_bc & 0x7Fu);
}
PPC_FORCEINLINE void ppc_set_xer(PPCContext& ctx, uint32_t v)
{
    ctx.xer_so = (uint8_t)((v >> 31) & 1u);
    ctx.xer_ov = (uint8_t)((v >> 30) & 1u);
    ctx.xer_ca = (uint8_t)((v >> 29) & 1u);
    ctx.xer_bc = (uint8_t)(v & 0x7Fu);
}
// CR as one word: cr[0] is bit 31, cr[31] bit 0 (bit 0 of each byte counts)
PPC_FORCEINLINE uint32_t ppc_get_cr(PPCContext& ctx)
{
    uint32_t word = ctx.cr[0] & 1u;
    for (uint32_t i = 1; i < 32; i++) word = (word << 1) | (ctx.cr[i] & 1u);
    return word;
}
PPC_FORCEINLINE void ppc_set_cr(PPCContext& ctx, uint32_t v)
{
    for (uint32_t i = 0; i < 32; i++) ctx.cr[i] = (uint8_t)((v >> (31 - i)) & 1u);
}
// mtcrf: the CR fields picked by crm (0x80 = field 0 ... 0x01 = field 7) take their bits of v
PPC_FORCEINLINE void ppc_mtcrf(PPCContext& ctx, uint32_t v, uint32_t crm)
{
    for (uint32_t n = 0; n < 8; n++)
    {
        if (!(crm & (0x80u >> n))) continue;
        for (uint32_t k = 0; k < 4; k++)
        {
            uint32_t i = 4 * n + k;
            ctx.cr[i] = (uint8_t)((v >> (31 - i)) & 1u);
        }
    }
}

// the 32-bit integer of a conversion toward zero (NaN and too-small values give 0x80000000,
// too-large ones 0x7FFFFFFF)
PPC_FORCEINLINE uint32_t ppc_fctiw_word(double v)
{
    if (v != v) return 0x80000000u;
    if (v >= 2147483647.0) return 0x7FFFFFFFu;
    if (v <= -2147483648.0) return 0x80000000u;
    return (uint32_t)(int32_t)v;
}
// the register image of a converted word: high word 0xFFF80000, and when the word is 0 and the
// instruction's input has its sign bit set, bit 32 too (0xFFF80001_00000000), as the
// interpreter's ConvertToInteger and Dolphin give it
PPC_FORCEINLINE uint64_t ppc_fctiw_image(uint32_t word, double input)
{
    const uint64_t negativeZero = (uint64_t)(word == 0u && (__builtin_bit_cast(uint64_t, input) >> 63) != 0u);
    return 0xFFF8000000000000ull | (negativeZero << 32) | word;
}
// fctiwz: the register image of a conversion to a 32-bit integer toward zero; FPSCR is left
// alone
PPC_FORCEINLINE uint64_t ppc_fctiwz(double v)
{
    return ppc_fctiw_image(ppc_fctiw_word(v), v);
}
// fctiw: rounded first by FPSCR[RN] (0 nearest-even, 1 toward zero, 2 up, 3 down), through
// the four rounding names (in the game's library, the program's own functions)
PPC_FORCEINLINE uint64_t ppc_fctiw(PPCContext& ctx, double v)
{
    uint32_t rn = ctx.fpscr & 3u;
    double rounded = rn == 3u ? floor(v) : rn == 2u ? ceil(v) : rn == 1u ? trunc(v) : nearbyint(v);
    return ppc_fctiw_image(ppc_fctiw_word(rounded), v);
}
// mtfsf: each set bit i of fm replaces FPSCR bits 4i..4i+3 with v's; nothing is recomputed
PPC_FORCEINLINE void ppc_mtfsf(PPCContext& ctx, uint32_t fm, uint32_t v)
{
    // move fm bit k to bit 4k in three halving steps, then widen each bit to a nibble
    uint32_t spread = fm & 0xFFu;
    spread = (spread | (spread << 12)) & 0x000F000Fu;   // bits 4-7 to 16-19
    spread = (spread | (spread << 6)) & 0x03030303u;    // pairs to the bottom of each byte
    spread = (spread | (spread << 3)) & 0x11111111u;    // one bit per nibble
    uint32_t mask = spread * 0xFu;
    ctx.fpscr = (ctx.fpscr & ~mask) | (v & mask);
}

// Paired-single quantisation (psq_l / psq_st). A GQR gives the load type and scale in bits
// 16-18 and 24-29, the store type and scale in bits 0-2 and 8-13. Types 4-7 are u8, u16, s8,
// s16; 0-3 are plain singles. The scale is a signed 6-bit power of two: integers are
// multiplied by 2^-scale when loaded and by 2^scale when stored (exact factors, built from
// the exponent bits).

// the element format a 16-bit GQR half describes (bits 0-2 type, 8-13 signed scale): its
// type, the bytes per element and the scale factor, 2^-scale for a load or 2^scale for a store
struct PPCGqrHalf
{
    uint32_t type;
    uint32_t size;
    float factor;
};
PPC_FORCEINLINE PPCGqrHalf ppc_gqr_half(uint32_t half, bool forLoad)
{
    uint32_t type = half & 7u;
    int32_t s = (int32_t)(half << 18) >> 26;                      // (sign-extended)
    uint32_t exponent = (uint32_t)(127 + (forLoad ? -s : s));
    return PPCGqrHalf{ type, type < 4u ? 4u : 1u + (type & 1u), __builtin_bit_cast(float, exponent << 23) };
}

// one element of a psq_l: an integer type read (MMIO honoured) and scaled in single
// precision, a single taken as its bits
PPC_FORCEINLINE float ppc_dequant(uint8_t* base, uint32_t ea, uint32_t type, float scale)
{
    switch (type)
    {
    case 4: return (float)(uint8_t)ld8(base, ea) * scale;
    case 5: return (float)(uint16_t)ld16(base, ea) * scale;
    case 6: return (float)(int8_t)(uint8_t)ld8(base, ea) * scale;
    case 7: return (float)(int16_t)(uint16_t)ld16(base, ea) * scale;
    default: return ldf32(base, ea);
    }
}

// one element of a psq_st: a single stored as it is, or scaled in single precision and
// clamped to the integer type (NaN and anything at or below the minimum give the minimum,
// above the maximum the maximum, the rest truncated toward zero)
PPC_FORCEINLINE void ppc_quant(uint8_t* base, uint32_t ea, uint32_t type, float scale, float v)
{
    if (type < 4)
    {
        stf32(base, ea, v);
        return;
    }
    float x = v * scale;
    // type bit 0: a 16-bit integer (5, 7), else 8-bit; type bit 1: signed (6, 7)
    uint32_t wide = type & 1u, isSigned = (type >> 1) & 1u;
    int32_t span = (int32_t)(1u << (8u << wide));                  // 256 or 65536 values
    int32_t lo = -(int32_t)(isSigned * (uint32_t)(span >> 1));     // 0, -128 or -32768
    int32_t hi = lo + span - 1;
    int32_t q;
    if (!(x > (float)lo)) q = lo;
    else if (x > (float)hi) q = hi;
    else q = (int32_t)x;
    if (wide) st16(base, ea, (uint32_t)q);
    else st8(base, ea, (uint32_t)q);
}

// psq_st: FPR s's two values, each made single first, at ea and after it (only the first
// when w is set)
#ifdef PPC_GAME_DLL
// (in a game's library only memory's way stands in place, for the reason above "loads"; the registers' is a function of the library's
// own. That one takes and gives the two singles' bits, the first one low)
extern "C"
{
PPC_RARE uint64_t ppc_rare_psq_load(uint8_t* base, uint32_t ea, uint32_t w, uint32_t half);
PPC_RARE void ppc_rare_psq_store(uint8_t* base, uint32_t ea, uint32_t w, uint32_t half, uint64_t pair);
PPC_RARE void ppc_rare_mmu_psq_load(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t w, uint32_t i, uint32_t d);
PPC_RARE void ppc_rare_mmu_psq_store(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t w, uint32_t i, uint32_t s);
}
// a pair of integers in memory (games keep packed vertices and animations so, and go through them in loops): what ppc_dequant and
// ppc_quant do, with the type asked once for both
PPC_FORCEINLINE void ppc_psq_load_int(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t w, uint32_t half, uint32_t d)
{
    const PPCGqrHalf q = ppc_gqr_half(half, true);
    uint32_t x0, x1 = 0;
    if (q.type & 1u)
    {
        x0 = ld16n(base, ea);
        if (!w) x1 = ld16n(base, ea + 2);
    }
    else
    {
        x0 = ld8n(base, ea);
        if (!w) x1 = ld8n(base, ea + 1);
    }
    const uint32_t sign = ((q.type >> 1) & 1u) << (8 * q.size - 1);         // (types 6 and 7 are signed)
    ctx.f[d].ps1 = w ? 1.0f : (float)(int32_t)(x1 - ((x1 & sign) << 1)) * q.factor;
    ctx.f[d].f64 = (float)(int32_t)(x0 - ((x0 & sign) << 1)) * q.factor;
}
PPC_FORCEINLINE uint32_t ppc_quant_int(float v, uint32_t type, float scale)
{
    const float x = v * scale;
    const int32_t span = (int32_t)(1u << (8u << (type & 1u)));              // 256 or 65536 values
    const int32_t lo = -(int32_t)(((type >> 1) & 1u) * (uint32_t)(span >> 1)), hi = lo + span - 1;
    return (uint32_t)(!(x > (float)lo) ? lo : x > (float)hi ? hi : (int32_t)x);
}
PPC_FORCEINLINE void ppc_psq_store_int(uint8_t* base, uint32_t ea, uint32_t w, uint32_t half, float v0, float v1)
{
    const PPCGqrHalf q = ppc_gqr_half(half, false);
    const uint32_t x0 = ppc_quant_int(v0, q.type, q.factor), x1 = w ? 0u : ppc_quant_int(v1, q.type, q.factor);
    if (q.type & 1u)
    {
        st16n(base, ea, x0);
        if (!w) st16n(base, ea + 2, x1);
    }
    else
    {
        st8n(base, ea, x0);
        if (!w) st8n(base, ea + 1, x1);
    }
}
PPC_FORCEINLINE void ppc_psq_store(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t w, uint32_t i, uint32_t s)
{
    const uint32_t half = ctx.gqr[i] & 0xFFFFu;
    const float v0 = (float)ctx.f[s].f64, v1 = w ? 0.0f : (float)ctx.f[s].ps1;
    if (!ppc_is_mmio(ea) && !ppc_is_mmio(ea + 4)) [[likely]]
    {
        if ((half & 7u) < 4u) [[likely]]
        {
            st32n(base, ea, __builtin_bit_cast(uint32_t, v0));
            if (!w) st32n(base, ea + 4, __builtin_bit_cast(uint32_t, v1));
        }
        else ppc_psq_store_int(base, ea, w, half, v0, v1);
    }
    else if (PPC_KNOWN(ea) && PPC_IS_PIPE(ea) && (half & 7u) < 4u)
    {
        ppc_pipe_put(__builtin_bit_cast(uint32_t, v0), 4);
        if (!w) ppc_pipe_put(__builtin_bit_cast(uint32_t, v1), 4);
    }
    else ppc_rare_psq_store(base, ea, w, half, (uint64_t)__builtin_bit_cast(uint32_t, v1) << 32 | __builtin_bit_cast(uint32_t, v0));
}
PPC_FORCEINLINE void ppc_psq_load(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t w, uint32_t i, uint32_t d)
{
    const uint32_t half = ctx.gqr[i] >> 16;
    uint32_t v0, v1;
    if (!ppc_is_mmio(ea) && !ppc_is_mmio(ea + 4)) [[likely]]
    {
        if ((half & 7u) >= 4u) [[unlikely]]
        {
            ppc_psq_load_int(ctx, base, ea, w, half, d);
            return;
        }
        v0 = ld32n(base, ea);
        v1 = w ? 0x3F800000u : ld32n(base, ea + 4);
    }
    else
    {
        const uint64_t pair = ppc_rare_psq_load(base, ea, w, half);
        v0 = (uint32_t)pair;
        v1 = (uint32_t)(pair >> 32);
    }
    auto& reg = ctx.f[d];
    reg.ps1 = __builtin_bit_cast(float, v1);
    reg.f64 = __builtin_bit_cast(float, v0);
}
#else
PPC_FORCEINLINE void ppc_psq_store(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t w, uint32_t i, uint32_t s)
{
    const PPCGqrHalf q = ppc_gqr_half(ctx.gqr[i] & 0xFFFFu, false);
    ppc_quant(base, ea, q.type, q.factor, (float)ctx.f[s].f64);
    if (!w) ppc_quant(base, ea + q.size, q.type, q.factor, (float)ctx.f[s].ps1);
}

// psq_l: element 0 at ea and element 1 after it (1.0 when w is set) into FPR d as doubles
PPC_FORCEINLINE void ppc_psq_load(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t w, uint32_t i, uint32_t d)
{
    const PPCGqrHalf q = ppc_gqr_half(ctx.gqr[i] >> 16, true);
    float e0 = ppc_dequant(base, ea, q.type, q.factor);
    float e1 = w ? 1.0f : ppc_dequant(base, ea + q.size, q.type, q.factor);
    auto& reg = ctx.f[d];
    reg.ps1 = e1;
    reg.f64 = e0;
}
#endif

// psq_l / psq_st for the paging games: a pair whose second value is on the next page of
// translated memory is loaded or stored a value at a time, each through the page table
// (ppc_mmu_split above)
PPC_FORCEINLINE uint32_t ppc_psq_size(uint32_t type) { return type == 4 || type == 6 ? 1 : type == 5 || type == 7 ? 2 : 4; }
#ifdef PPC_GAME_DLL
PPC_FORCEINLINE void ppc_mmu_psq_load(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t w, uint32_t i, uint32_t d)
{
    if (ppc_mmu_plain(ea) && ppc_mmu_plain(ea + 4)) [[likely]]
    {
        const uint32_t half = ctx.gqr[i] >> 16;
        if ((half & 7u) < 4u) [[likely]]
        {
            const uint32_t v0 = ld32n(base, ea), v1 = w ? 0x3F800000u : ld32n(base, ea + 4);
            ctx.f[d].ps1 = __builtin_bit_cast(float, v1);
            ctx.f[d].f64 = __builtin_bit_cast(float, v0);
        }
        else ppc_psq_load_int(ctx, base, ea, w, half, d);
    }
    else ppc_rare_mmu_psq_load(ctx, base, ea, w, i, d);
}
PPC_FORCEINLINE void ppc_mmu_psq_store(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t w, uint32_t i, uint32_t s)
{
    if (ppc_mmu_plain(ea) && ppc_mmu_plain(ea + 4)) [[likely]]
    {
        const uint32_t half = ctx.gqr[i] & 0xFFFFu;
        const float v0 = (float)ctx.f[s].f64, v1 = w ? 0.0f : (float)ctx.f[s].ps1;
        if ((half & 7u) < 4u) [[likely]]
        {
            st32n(base, ea, __builtin_bit_cast(uint32_t, v0));
            if (!w) st32n(base, ea + 4, __builtin_bit_cast(uint32_t, v1));
        }
        else ppc_psq_store_int(base, ea, w, half, v0, v1);
    }
    else ppc_rare_mmu_psq_store(ctx, base, ea, w, i, s);
}
#endif

#if !defined(PPC_GAME_DLL)
#define PPC_PAGED static inline
#define PPC_PAGED_NAME(x) ppc_mmu_##x
#elif defined(PPC_ACCESS_HERE)
#define PPC_PAGED extern "C" PPC_RARE
#define PPC_PAGED_NAME(x) ppc_rare_mmu_##x
#endif
#ifdef PPC_PAGED
PPC_PAGED void PPC_PAGED_NAME(psq_load)(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t w, uint32_t i, uint32_t d)
{
    uint32_t n = ppc_psq_size((ctx.gqr[i] >> 16) & 7);
    if (w || !ppc_mmu_split(ea, 2 * n)) [[likely]] { ppc_psq_load(ctx, base, ppc_mmu_ea(ctx, base, ea, 0), w, i, d); return; }
    ppc_psq_load(ctx, base, ppc_mmu_ea(ctx, base, ea + n, 0), 1, i, d);
    double p1 = ctx.f[d].f64;
    ppc_psq_load(ctx, base, ppc_mmu_ea(ctx, base, ea, 0), 1, i, d);
    ctx.f[d].ps1 = p1;
}
PPC_PAGED void PPC_PAGED_NAME(psq_store)(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t w, uint32_t i, uint32_t s)
{
    uint32_t n = ppc_psq_size(ctx.gqr[i] & 7);
    if (w || !ppc_mmu_split(ea, 2 * n)) [[likely]] { ppc_psq_store(ctx, base, ppc_mmu_ea(ctx, base, ea, 1), w, i, s); return; }
    ppc_psq_store(ctx, base, ppc_mmu_ea(ctx, base, ea, 1), 1, i, s);
    double p0 = ctx.f[s].f64;
    ctx.f[s].f64 = ctx.f[s].ps1;
    ppc_psq_store(ctx, base, ppc_mmu_ea(ctx, base, ea + n, 1), 1, i, s);
    ctx.f[s].f64 = p0;
}
#endif

#ifdef PPC_ACCESS_HERE
// ------------------------------------------------------------------ the library's own functions for the rare ways
// (game_dll_support.cpp, hot_dll_support.cpp)
PPC_RARE uint32_t ppc_rare_ld8(uint32_t ea) { return mmio_read8(ea); }
PPC_RARE uint32_t ppc_rare_ld16(uint32_t ea) { return mmio_read16(ea); }
PPC_RARE uint32_t ppc_rare_ld32(uint32_t ea) { return mmio_read32(ea); }
PPC_RARE uint64_t ppc_rare_ld64(uint32_t ea)
{
    uint64_t word0 = mmio_read32(ea);   // (read before the word at ea + 4)
    return (word0 << 32) | mmio_read32(ea + 4);
}
PPC_RARE void ppc_rare_st8(uint32_t ea, uint32_t v)
{
    if (PPC_IS_PIPE(ea)) ppc_pipe_put(v, 1);
    else mmio_write8(ea, v);
}
PPC_RARE void ppc_rare_st16(uint32_t ea, uint32_t v)
{
    if (PPC_IS_PIPE(ea)) ppc_pipe_put(v, 2);
    else mmio_write16(ea, v);
}
PPC_RARE void ppc_rare_st32(uint32_t ea, uint32_t v)
{
    if (PPC_IS_PIPE(ea)) ppc_pipe_put(v, 4);
    else mmio_write32(ea, v);
}
PPC_RARE void ppc_rare_st64(uint32_t ea, uint64_t v)
{
    // (a store of a double or a pair to the pipe puts both of its words into the stream)
    if (PPC_IS_PIPE(ea))
    {
        ppc_pipe_put(v, 8);
        return;
    }
    mmio_write32(ea, (uint32_t)(v >> 32));
    mmio_write32(ea + 4, (uint32_t)v);
}
// an access of n bytes of a paging game: over a page's end byte by byte, else translated as a whole
PPC_RARE uint64_t ppc_rare_mmu_ld(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t n)
{
    if (ppc_mmu_split(ea, n)) return ppc_mmu_ld_split(ctx, base, ea, n);
    const uint32_t at = ppc_mmu_ea(ctx, base, ea, 0);
    return n == 2 ? ld16(base, at) : n == 4 ? ld32(base, at) : ld64(base, at);
}
PPC_RARE void ppc_rare_mmu_st(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t n, uint64_t v)
{
    if (ppc_mmu_split(ea, n))
    {
        ppc_mmu_st_split(ctx, base, ea, n, v);
        return;
    }
    const uint32_t at = ppc_mmu_ea(ctx, base, ea, 1);
    if (n == 2) st16(base, at, (uint32_t)v);
    else if (n == 4) st32(base, at, (uint32_t)v);
    else st64(base, at, v);
}
// (the scale is worked out here too: a single has none)
PPC_RARE uint64_t ppc_rare_psq_load(uint8_t* base, uint32_t ea, uint32_t w, uint32_t half)
{
    const PPCGqrHalf q = ppc_gqr_half(half, true);
    const float e0 = ppc_dequant(base, ea, q.type, q.factor);
    const float e1 = w ? 1.0f : ppc_dequant(base, ea + q.size, q.type, q.factor);
    return (uint64_t)__builtin_bit_cast(uint32_t, e1) << 32 | __builtin_bit_cast(uint32_t, e0);
}
PPC_RARE void ppc_rare_psq_store(uint8_t* base, uint32_t ea, uint32_t w, uint32_t half, uint64_t pair)
{
    const PPCGqrHalf q = ppc_gqr_half(half, false);
    ppc_quant(base, ea, q.type, q.factor, __builtin_bit_cast(float, (uint32_t)pair));
    if (!w) ppc_quant(base, ea + q.size, q.type, q.factor, __builtin_bit_cast(float, (uint32_t)(pair >> 32)));
}
#endif
