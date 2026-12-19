// SPDX-License-Identifier: MIT
// Host program of an original Xbox game (cores/xbox): loads the game's default.xbe, sets up
// xboxrecomp's runtime (memory layout, kernel, APU) and calls the recompiled entry point.
//
// Based on xboxrecomp's templates/new-game/src/main.c (github.com/sp00nznet/xboxrecomp,
// v0.18.0, Copyright (c) 2026 sp00nz, MIT licence). RecompArch's changes, under the same
// licence (cores/xbox/LICENSE): the game folder comes from the command line instead of
// constants, output goes to a log file next to the program, the window title is the
// recipe's (RX_TITLE, set by cores/xbox/game.cmake), and the picture can be drawn inside
// RecompArch's own window instead (embed_present.c).
//
//   <program> [--game <folder with default.xbe>]
// Without --game: the current folder if it holds default.xbe (RecompArch's launcher starts
// the program there), else game/<release id> next to the program or the repo (RX_RELEASE).
// Environment: RECOMP_CONSOLE=1 logs to a console instead of <program>.log; RECOMP_MUTE=1
// plays no sound (test runs).

#include <windows.h>
#include <mmsystem.h>   /* waveOutSetVolume (RECOMP_MUTE) */
#include <dbghelp.h>
#pragma comment(lib, "winmm.lib")
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <math.h>

/* xboxrecomp runtime headers */
#include <xbox/xboxrecomp.h>
#include "embed_present.h"   /* the picture inside RecompArch's window */

/*
 * If xboxrecomp.h is not an umbrella header in your setup, include
 * the individual headers directly:
 *
 * #include "kernel.h"
 * #include "xbox_memory_layout.h"
 * #include "d3d8_xbox.h"
 * #include "dsound_xbox.h"
 * #include "xinput_xbox.h"
 */

/* ── Global register state (defined in xbox_memory_layout.c) ── */

/* RECOMP_TLS is not optional here. The runtime defines these thread-local, and
 * a plain `extern` referencing a __declspec(thread) variable does not resolve
 * to the calling thread's copy -- it resolves to the image's TLS template. The
 * host side then writes g_esp somewhere the generated code never reads, so the
 * guest starts with every register at zero and faults immediately, having
 * apparently ignored the setup that visibly ran. */
extern RECOMP_TLS uint32_t g_eax, g_ecx, g_edx, g_esp;
extern RECOMP_TLS uint32_t g_ebx, g_esi, g_edi;
extern RECOMP_TLS uint32_t g_seh_ebp;
/* x87 and SSE state. Global for the same reason the volatile GPRs are: one
 * guest routine can lift to several C functions, so a value written in one
 * body is read in the next. Defined in xbox_memory_layout.c like the rest of
 * the register file. */
extern RECOMP_TLS double g_fp_stack[8];
extern RECOMP_TLS int g_fp_top;
extern RECOMP_TLS uint16_t g_fp_control_word;
extern RECOMP_TLS uint32_t g_mxcsr;
extern RECOMP_TLS int g_fp_cmp;
extern RECOMP_TLS RecompXmm g_xmm0, g_xmm1, g_xmm2, g_xmm3;
extern RECOMP_TLS RecompXmm g_xmm4, g_xmm5, g_xmm6, g_xmm7;
extern ptrdiff_t g_xbox_mem_offset;

/* ── XBE Constants ─────────────────────────────────────────── */

/*
 * TODO: Set these from your xbe_parser output.
 * Run: py -3 -m tools.xbe_parser game/default.xbe
 */
/* the game's folder and its executable (find_game_dir) */
static char s_game_dir[MAX_PATH];
static char s_xbe_path[MAX_PATH];

#ifdef RECOMP_ICALL_FEEDBACK
/* Indirect-call feedback (xboxrecomp src/kernel/icall_feedback.c, on for every game by
 * cores/xbox/CMakeLists.txt): the targets the game's indirect calls reached, written to
 * icall_targets.dump (and icall_sites.dump) in the game's folder, where
 * cores/xbox/generate.py picks them up on the next build: a call into code the static sweep
 * missed becomes a recompiled function. Written at exit, from the crash handler, and every
 * 10 seconds while the game runs (a game ended from outside, as the launcher's Stop or a
 * test run does, never reaches atexit). */
void recomp_icall_feedback_dump(const char *path);
static char s_icall_dump[MAX_PATH];
static void icall_dump(void)
{
    if (s_icall_dump[0]) recomp_icall_feedback_dump(s_icall_dump);
}
static DWORD WINAPI icall_dump_thread(LPVOID unused)
{
    (void)unused;
    for (;;) {
        Sleep(10000);
        icall_dump();
    }
}
#endif

/* Does the XBE have a section of this name? (XBE image header: base address at 0x104,
 * section count at 0x11C, section headers' address at 0x120; each header is 56 bytes with
 * its name's address at +20. Addresses are relative to the base.) The XDK libraries a
 * title links statically are sections of their own: D3D, DSOUND, XGRPH, XPP, ... */
static BOOL xbe_has_section(const void *xbe, size_t size, const char *want)
{
    const uint8_t *d = (const uint8_t *)xbe;
    uint32_t base, n, hdrs, i;
    if (size < 0x124) return FALSE;
    memcpy(&base, d + 0x104, 4);
    memcpy(&n, d + 0x11C, 4);
    memcpy(&hdrs, d + 0x120, 4);
    for (i = 0; i < n && i < 64; i++) {
        uint32_t off = hdrs - base + i * 56, name;
        if (off + 24 > size) return FALSE;
        memcpy(&name, d + off + 20, 4);
        name -= base;
        if (name < size && strncmp((const char *)d + name, want, size - name) == 0)
            return TRUE;
    }
    return FALSE;
}

/* The XDK Direct3D library's global device pointer, found in the XBE: the absolute address
 * the D3D section's code loads most often (mov eax,[abs32] = A1, mov r32,[abs32] = 8B with
 * mod 00 rm 101), among addresses inside the image. Every D3D call starts from the device,
 * so it leads by far (Sonic Riders USA: 0x001DCC78, 134 loads, next 99; toolbox
 * recomp\xbe_d3d_device.py lists the counts). It sits in the D3D section's own data, past its
 * code. 0 if there is no D3D section. (Section headers: +4 virtual address, +8 virtual size,
 * +12 file offset, +16 file size, +20 name address.) */
static uint32_t xbe_d3d_device_ptr(const void *xbe, size_t size)
{
    const uint8_t *d = (const uint8_t *)xbe;
    uint32_t base, n, hdrs, i, lo = 0xFFFFFFFFu, hi = 0, raw = 0, rawsize = 0;
    if (size < 0x124) return 0;
    memcpy(&base, d + 0x104, 4);
    memcpy(&n, d + 0x11C, 4);
    memcpy(&hdrs, d + 0x120, 4);
    for (i = 0; i < n && i < 64; i++) {
        uint32_t off = hdrs - base + i * 56, h[6];
        if (off + 24 > size) return 0;
        memcpy(h, d + off, 24);
        if (h[1] < lo) lo = h[1];
        if (h[1] + h[2] > hi) hi = h[1] + h[2];
        h[5] -= base;
        if (h[5] < size && strncmp((const char *)d + h[5], "D3D", size - h[5]) == 0) {
            raw = h[3];
            rawsize = h[4];
        }
    }
    if (!rawsize || raw + rawsize > size) return 0;
    {
        /* (a small open-addressing count table: a D3D section loads a few hundred addresses) */
        enum { SLOTS = 4096 };
        static uint32_t key[SLOTS], cnt[SLOTS];
        uint32_t best = 0, bestn = 0, j;
        memset(key, 0, sizeof(key));
        memset(cnt, 0, sizeof(cnt));
        for (j = raw; j + 6 <= raw + rawsize; j++) {
            uint32_t a, h;
            if (d[j] == 0xA1) memcpy(&a, d + j + 1, 4);
            else if (d[j] == 0x8B && (d[j + 1] & 0xC7) == 0x05) memcpy(&a, d + j + 2, 4);
            else continue;
            if (a < lo || a >= hi || !a) continue;
            for (h = (a * 2654435761u) % SLOTS; key[h] && key[h] != a; h = (h + 1) % SLOTS) {}
            key[h] = a;
            if (++cnt[h] > bestn) { bestn = cnt[h]; best = a; }
        }
        return best;
    }
}

/* Tells xboxrecomp's pushbuffer executor where the title's D3D keeps its GPU semaphore, so
 * D3D's fence wait sees the GPU make progress. The device keeps, at device+0x30, a pointer to
 * the word the GPU writes as it finishes work (BACK_END_WRITE_SEMAPHORE_RELEASE, NV2A method
 * 0x1D70); the fence wait spins until that word catches up. The executor (RECOMP_PB_EXEC)
 * writes those releases, but only into the word named with nv2a_pb_set_semaphore_target()
 * (xboxrecomp docs/technical/d3d8ltcg-device-context.md). Without it Sonic Riders stopped
 * after its first clear. The device is made at run time and a reset moves device+0x30, so a
 * small thread follows it. (Was Sonic Riders' own hook, recipes/xbox/sonicriders/hooks/
 * d3d_semaphore.c, before it was made generic.) */
void nv2a_pb_set_semaphore_target(uint32_t guest_va);   /* xboxrecomp src/kernel/nv2a_backend.h */
static uint32_t s_d3d_device_ptr;
static DWORD WINAPI follow_d3d_semaphore(LPVOID unused)
{
    uint32_t told = 0;
    (void)unused;
    for (;;) {
        uint32_t dev, sem;
        Sleep(told ? 100 : 2);   /* often until the device is made; then only a reset moves it */
        dev = *(volatile uint32_t *)(uintptr_t)((ptrdiff_t)s_d3d_device_ptr + g_xbox_mem_offset);
        if (!dev || (dev & 3)) continue;
        sem = *(volatile uint32_t *)(uintptr_t)((ptrdiff_t)dev + 0x30 + g_xbox_mem_offset);
        if (sem && !(sem & 3) && sem != told) {
            nv2a_pb_set_semaphore_target(sem);
            fprintf(stderr, "[D3D] device %08X (global %08X): GPU semaphore at %08X\n", dev, s_d3d_device_ptr, sem);
            told = sem;
        }
    }
}

static BOOL has_xbe(const char *dir)
{
    char p[MAX_PATH];
    snprintf(p, sizeof(p), "%s\\default.xbe", dir);
    return GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES;
}

/* --game <dir>, else the current folder, else game/<release> next to the exe or one or two
 * folders up (out/cores/xbox/ in the repo: <repo>/game/<release>) */
static BOOL find_game_dir(void)
{
    char exe[MAX_PATH], *slash;
    int i;
    for (i = 1; i + 1 < __argc; i++)
        if (strcmp(__argv[i], "--game") == 0) {
            snprintf(s_game_dir, sizeof(s_game_dir), "%s", __argv[i + 1]);
            goto found;
        }
    if (has_xbe(".")) {
        GetCurrentDirectoryA(sizeof(s_game_dir), s_game_dir);
        goto found;
    }
    GetModuleFileNameA(NULL, exe, sizeof(exe));
    if ((slash = strrchr(exe, '\\')) != NULL) *slash = 0;
    {
        static const char *const ups[] = { "", "\\..", "\\..\\..", "\\..\\..\\.." };
        for (i = 0; i < 4; i++) {
            snprintf(s_game_dir, sizeof(s_game_dir), "%s%s\\game\\%s", exe, ups[i], RX_RELEASE);
            if (has_xbe(s_game_dir)) goto found;
        }
    }
    return FALSE;
found:
    snprintf(s_xbe_path, sizeof(s_xbe_path), "%s\\default.xbe", s_game_dir);
    return TRUE;
}

/* stdout and stderr into <program>.log next to the program (a WIN32 program has no
 * console); RECOMP_CONSOLE=1 keeps them on a console instead */
static void open_log(void)
{
    char log[MAX_PATH], *dot;
    if (getenv("RECOMP_CONSOLE")) {
        AllocConsole();
        freopen("CONOUT$", "w", stdout);
        freopen("CONOUT$", "w", stderr);
        return;
    }
    GetModuleFileNameA(NULL, log, sizeof(log));
    if ((dot = strrchr(log, '.')) != NULL) *dot = 0;
    strncat(log, ".log", sizeof(log) - strlen(log) - 1);
    freopen(log, "w", stdout);
    freopen(log, "a", stderr);
}

/* ── Forward declarations ──────────────────────────────────── */

static BOOL load_xbe(const char *path, void **out_data, size_t *out_size);

/* Recompiled entry point (generated by recomp pipeline) */
extern void xbe_entry_point(void);
/* the flat dispatch table (generated recomp_dispatch.c); declared here because clang
 * rejects implicit declarations in C99 and later */
extern int recomp_dispatch_init(void);

/* ── VEH crash handler ─────────────────────────────────────── */

/*
 * Vectored Exception Handler for crash diagnostics.
 *
 * When the recompiled game hits an access violation, this handler prints
 * the faulting address, all Xbox register values, and a native stack trace.
 * This is your primary debugging tool during bring-up.
 *
 * Customize this for your game:
 *   - Add game-specific address checks (GPU register probes, etc.)
 *   - Add dumps of game-specific globals (heap handles, state flags)
 *   - Add SEH simulation if your game uses __try/__except
 */
/* Name the guest function a fault happened in, and recover the call chain.
 *
 * Recompiled code faults as ordinary native code, so the exception record
 * carries a host RIP and nothing else -- there is no guest program counter to
 * report, and the host address changes every build. Two things recover the
 * guest view:
 *
 *   - every generated function is a real symbol in the image (sub_005A03C0
 *     and so on), so the linker's PDB already maps host address back to guest
 *     function. dbghelp turns an anonymous RIP into that name.
 *
 *   - every lifted call pushes its guest return address onto the guest stack
 *     before jumping, so the stack still holds the chain. Scanning up from esp
 *     for values inside the code sections recovers it.
 *
 * ponytail: the stack scan is a scan, not a frame walk -- these are FPO frames
 * with no reliable ebp chain, so there is nothing to walk. It over-reports,
 * since addresses from returned-from calls linger below esp, but naming the
 * guest function is the whole question at a fault.
 *
 * Requires linking dbghelp and keeping the .pdb beside the .exe.
 */
static void print_guest_context(void *rip)
{
    /* SYMBOL_INFO is variable-length: the name is written past the struct, so
     * it must be over-allocated with MaxNameLen set to the slack. */
    char buf[sizeof(SYMBOL_INFO) + 256];
    SYMBOL_INFO *sym = (SYMBOL_INFO *)buf;
    DWORD64 disp = 0;

    memset(buf, 0, sizeof(buf));
    sym->SizeOfStruct = sizeof(SYMBOL_INFO);
    sym->MaxNameLen = 255;
    if (SymFromAddr(GetCurrentProcess(), (DWORD64)(uintptr_t)rip, &disp, sym))
        fprintf(stderr, "  in %s+0x%llX\n",
                sym->Name, (unsigned long long)disp);

    if (g_xbox_mem_offset && g_esp) {
        const uint32_t *sp =
            (const uint32_t *)((uintptr_t)g_xbox_mem_offset + g_esp);
        int shown = 0, i;
        fprintf(stderr, "  guest stack (return addresses, innermost first):\n");
        for (i = 0; i < 256 && shown < 24; i++) {
            uint32_t v = sp[i];
            if (v > g_xbox_code_lo && v < g_xbox_code_hi) {
                fprintf(stderr, "    [esp+%-4d] 0x%08X\n", i * 4, v);
                shown++;
            }
        }
        /* When the frame is gone, say so, and fall back on what is left.
         *
         * A fault inside a block copy leaves no return address in range: the
         * copy is a host memmove and its caller's frame is further up than
         * this reaches. Worse, a copy that ran past its buffer overwrites the
         * stack itself, so the list comes out empty exactly when it is most
         * needed -- and an empty list under a promising heading reads like
         * "nothing to see" rather than "the evidence is destroyed". */
        if (!shown)
            fprintf(stderr, "    (no return addresses in range)\n");

        /* Everything below only pays for itself when the scan came back
         * empty. A crash where the chain was recovered already says what
         * happened, and burying that under another twenty lines makes the
         * common report worse to read. */
        if (!shown) {
            uint32_t k;

            /* The indirect-call history, which the stack cannot overwrite.
             * recomp_manual.c prints this too, but only from
             * recomp_icall_fail_log -- a page fault inside a block copy
             * never reaches that path, and this is the same information by
             * the route the fault actually took.
             *
             * Declared here rather than included: main.c does not pull in
             * recomp_types.h, and recomp_manual.c spells it the same way. */
            extern volatile uint32_t g_icall_trace[16];
            extern volatile uint32_t g_icall_trace_idx;

            fprintf(stderr, "  recent ICALL targets:");
            for (k = 0; k < 16; k++)
                fprintf(stderr, " %08X",
                        g_icall_trace[(g_icall_trace_idx + k) & 15]);
            fprintf(stderr, "\n");

            /* The frame unfiltered. The pointers and lengths handed to
             * whatever faulted live here and look nothing like code, so the
             * filter above drops exactly what is wanted. On the crash this
             * was written for, one of these words was the end of the mapped
             * RAM mirror -- which is what identified the fault as a copy
             * running off its buffer rather than a stray pointer. */
            for (i = 0; i < 20; i++)
                fprintf(stderr, "    raw[esp+%-4d] 0x%08X\n", i * 4, sp[i]);
        }
    }
}

/* The emulated APU.
 *
 * Two entry points that had no callers anywhere in the tree. apu_mmio_hook.c
 * documents apu_hook_handle_mmio as "called from VEH in main.c" and no main.c
 * called it; apu_decode_and_handle's first line is `if (!g_apu_state) return
 * false` and nothing assigned g_apu_state. So with RECOMP_AC97_READY set the
 * APU's registers were unmapped to be trapped, and every trap was then
 * declined and surfaced as an access violation on the first register
 * DirectSound touched. The VEH below now reaches apu_hook_handle_mmio
 * through the toolkit's xbox_VehMmioFault.
 *
 * Declared rather than included so this does not depend on src/apu being on
 * the include path. */
typedef struct MCPXAPUState MCPXAPUState;
extern MCPXAPUState *mcpx_apu_init_standalone(uint8_t *ram_ptr);
extern MCPXAPUState *g_apu_state;
void xbox_OhciInit(void);   /* xboxrecomp src/usb/ohci.h: the USB host controller model */

static LONG CALLBACK veh_handler(PEXCEPTION_POINTERS ep)
{
    if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION) {
        uintptr_t fault_addr = ep->ExceptionRecord->ExceptionInformation[1];

        /*
         * GPU register probe at 0xFD000000 range.
         * Some games probe NV2A registers directly. On real hardware this
         * returns GPU state; here we just skip the instruction.
         * TODO: Implement mini x86-64 decoder for instruction skipping,
         * or connect to the xbox_nv2a library for proper handling.
         */
        if (fault_addr >= 0xFD000000 && fault_addr < 0xFE000000) {
            return EXCEPTION_CONTINUE_SEARCH;
        }

        /* Trapped hardware registers (APU, USB OHCI) -> their models.
         *
         * The other half of RECOMP_AC97_READY: reporting the codec ready is
         * what lets DirectSoundCreate past its first gate, and from there it
         * drives the APU directly, so the registers have to fault to be seen.
         * "Handled" means the access was decoded and the instruction stepped
         * over, so execution resumes instead of unwinding. */
        if (xbox_VehMmioFault(ep))
            return EXCEPTION_CONTINUE_EXECUTION;

        fprintf(stderr, "[CRASH] Access violation at RIP=0x%llX, fault addr=0x%llX (%s)\n",
            (unsigned long long)ep->ContextRecord->Rip,
            (unsigned long long)fault_addr,
            ep->ExceptionRecord->ExceptionInformation[0] ? "write" : "read");
        fprintf(stderr, "  Xbox regs: eax=0x%08X ecx=0x%08X edx=0x%08X esp=0x%08X\n",
            g_eax, g_ecx, g_edx, g_esp);
        fprintf(stderr, "  Xbox regs: ebx=0x%08X esi=0x%08X edi=0x%08X\n",
            g_ebx, g_esi, g_edi);
        fprintf(stderr, "  Xbox VA of fault: 0x%08X\n",
            (uint32_t)(fault_addr - (uintptr_t)g_xbox_mem_offset));
        print_guest_context((void *)ep->ContextRecord->Rip);

        /*
         * TODO: Add game-specific diagnostics here. Examples:
         *
         * Dump CRT heap handle:
         *   uint32_t heap = *(uint32_t *)((uint8_t *)g_xbox_mem_offset + HEAP_HANDLE_VA);
         *   fprintf(stderr, "  CRT heap handle: 0x%08X\n", heap);
         *
         * Dump game state:
         *   uint32_t state = *(uint32_t *)((uint8_t *)g_xbox_mem_offset + GAME_STATE_VA);
         *   fprintf(stderr, "  Game state: %u\n", state);
         */

        /* Print native stack return addresses for debugging */
        {
            uintptr_t *sp = (uintptr_t *)ep->ContextRecord->Rsp;
            fprintf(stderr, "  Native stack (first 8 return addrs):\n");
            for (int i = 0; i < 64 && sp[i]; i++) {
                if (sp[i] >= 0x140000000ULL && sp[i] < 0x150000000ULL) {
                    fprintf(stderr, "    [%d] 0x%llX\n", i, (unsigned long long)sp[i]);
                }
            }
        }
#ifdef RECOMP_ICALL_FEEDBACK
        icall_dump();   /* a game that dies is the one whose targets are wanted */
#endif
        fflush(stderr);
    }

    return EXCEPTION_CONTINUE_SEARCH;
}

/* ── WinMain ───────────────────────────────────────────────── */

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance,
                   LPSTR lpCmdLine, int nCmdShow)
{
    void *xbe_data = NULL;
    size_t xbe_size = 0;

    (void)hInstance;
    (void)hPrevInstance;
    (void)lpCmdLine;
    (void)nCmdShow;

    open_log();
    /* RECOMP_MUTE=1: silent, for test runs. Since Windows Vista, waveOutSetVolume on no
     * particular device sets this program's audio session volume, which the APU's XAudio2
     * (or waveOut) output plays through, so the whole program is muted from here on. */
    /* (--mute on the command line is the same: a muted hub passes it, runtime/external.cpp) */
    for (int a = 1; a < __argc; a++)
        if (strcmp(__argv[a], "--mute") == 0) _putenv("RECOMP_MUTE=1");
    if (getenv("RECOMP_MUTE") && getenv("RECOMP_MUTE")[0] == '1') {
        /* The toolkit's APU opens no audio device at all under RECOMP_MUTE=1 (patches/0004) but
         * still mixes, and logs the mix's loudest sample every 3 s (patches/0005);
         * this stays as a second belt for anything else that plays. */
        waveOutSetVolume(NULL, 0);
        printf("[host] muted (RECOMP_MUTE)\n");   /* (stdout: the log's start; stderr appends) */
    }
    /* Unbuffered output for immediate visibility during debugging */
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);

    printf("=== %s ===\n", RX_TITLE);
    printf("Loading XBE...\n");

    /* Install VEH handler (first handler in chain) */
    /* Load symbols up front rather than from inside the handler: at fault
     * time the process is already in a bad way, and SymInitialize
     * allocates. Failure is not fatal -- the handler prints no name. */
    SymSetOptions(SYMOPT_DEFERRED_LOADS | SYMOPT_UNDNAME);
    SymInitialize(GetCurrentProcess(), NULL, TRUE);
    AddVectoredExceptionHandler(1, veh_handler);

    /* Step 1: Load XBE */
    if (!find_game_dir() || !load_xbe(s_xbe_path, &xbe_data, &xbe_size)) {
        MessageBoxA(NULL, "Cannot find the game: no default.xbe.\n\n"
                    "Install the game with RecompArch's launcher, or start this program with "
                    "--game <folder of the installed game>.",
                    RX_TITLE, MB_ICONERROR);
        return 1;
    }
    printf("Game folder: %s\n", s_game_dir);
    printf("XBE loaded: %zu bytes\n", xbe_size);
#ifdef RECOMP_ICALL_FEEDBACK
    /* the indirect-call feedback goes next to the game's default.xbe (icall_dump) */
    snprintf(s_icall_dump, sizeof(s_icall_dump), "%s\\icall_targets.dump", s_game_dir);
    atexit(icall_dump);
    CloseHandle(CreateThread(NULL, 0, icall_dump_thread, NULL, 0, NULL));
#endif

    /* The XDK libraries the game linked into its own XBE decide what the runtime must emulate
     * (the toolkit's switches are all opt-in; set by the player's environment, they win):
     * - DSOUND: the title's own DirectSound drives the APU's hardware registers, so the AC'97
     *   codec has to read ready and the registers be trapped into the emulated APU
     *   (RECOMP_AC97_READY). Without it Sonic Riders waits in DirectSoundCreate forever.
     * - D3D: the title's own Direct3D writes NV2A pushbuffers, which only show anything
     *   when the toolkit's pushbuffer executor runs them (RECOMP_PB_EXEC), and its frame
     *   pacing waits for vertical blanks (RECOMP_VBLANK=paced: the 60 Hz schedule). Its
     *   BlockUntilVerticalBlank waits on a KEVENT inside the D3D device that the title builds
     *   itself (no KeInitializeEvent), which the runtime only backs with a real event when
     *   RECOMP_TITLE_KEVENTS=1; without it every such wait failed at once, and Sonic Riders'
     *   CRI middleware threads, paced by that wait, spun 20,000 times a second instead of 60. */
    /* One CPU, as on the Xbox (a single Pentium III). Titles are written for one processor
     * and its priority scheduling: Sonic Riders' loader parks its reader and decompressor
     * threads with NtSuspendThread(-2) and wakes them with NtResumeThread, which only works
     * when the woken thread has parked first. With the title's threads spread over the
     * host's cores a resume could come too early and be lost, and loading never finished;
     * pinned to one core it plays its opening movie and goes on. A host core other than the
     * first is used when there is one (RECOMP_GUEST_CPUS=all undoes it). */
    if (!getenv("RECOMP_GUEST_CPUS")) {
        char core[8];
        snprintf(core, sizeof(core), "%u", GetActiveProcessorCount(ALL_PROCESSOR_GROUPS) > 2 ? 2u : 0u);
        _putenv_s("RECOMP_GUEST_CPUS", core);
    }
    /* XPP: the title's own Xbox Peripheral Port library (XInput) talks to the USB host
     * controller directly, so the controller model (RECOMP_USB=1, started below) is what
     * lets such a game see a pad. Three settings make it work (Sonic Riders, Dec 9 2026):
     *  - RECOMP_CONTIG_AVOID_IMAGE: the toolkit's contiguous memory started at physical
     *    0x1000, inside the XBE image's range, and ohci.c's bus_resolve read the HCCA and
     *    endpoint descriptors out of the image instead, so the USB stack never sent a setup
     *    packet; with the contiguous memory past the image the pad enumerates.
     *  - RECOMP_DISPATCH_GATE: without it the controller thread held the USB interrupt off
     *    while any guest thread was at raised IRQL, so each transfer waited out the hold-off
     *    (~3 transfers in 5 s, 1/6 of the frames). With the one-CPU gate (interrupts run at
     *    safe points; titles run on one core, above) ~110 transfers a second, and the frame
     *    rate is the same as with USB off (title screen 13.5 vs 13.2 fps).
     * With these the pad's Start skips the opening movie and the game shows its first menu.
     * A setting given by hand wins. To leave all three off for a title, set
     * RECOMP_NO_XPP_DEFAULTS=1 (RECOMP_USB=0 wouldn't do it: the toolkit and the host only
     * look whether RECOMP_USB is there). */
    if (xbe_has_section(xbe_data, xbe_size, "XPP") && !getenv("RECOMP_NO_XPP_DEFAULTS")) {
        if (!getenv("RECOMP_USB")) _putenv_s("RECOMP_USB", "1");
        if (!getenv("RECOMP_CONTIG_AVOID_IMAGE")) _putenv_s("RECOMP_CONTIG_AVOID_IMAGE", "1");
        if (!getenv("RECOMP_DISPATCH_GATE")) _putenv_s("RECOMP_DISPATCH_GATE", "1");
    }
    if (xbe_has_section(xbe_data, xbe_size, "DSOUND") && !getenv("RECOMP_AC97_READY"))
        _putenv_s("RECOMP_AC97_READY", "1");
    if (xbe_has_section(xbe_data, xbe_size, "D3D")) {
        if (!getenv("RECOMP_PB_EXEC")) _putenv_s("RECOMP_PB_EXEC", "1");
        if (!getenv("RECOMP_VBLANK")) _putenv_s("RECOMP_VBLANK", "paced");
        if (!getenv("RECOMP_TITLE_KEVENTS")) _putenv_s("RECOMP_TITLE_KEVENTS", "1");
        /* its device pointer, for the GPU semaphore (follow_d3d_semaphore, started below);
         * RECOMP_D3D_DEVICE=<hex address> names it by hand, =0 turns this off */
        {
            const char *e = getenv("RECOMP_D3D_DEVICE");
            s_d3d_device_ptr = e ? (uint32_t)strtoul(e, NULL, 16) : xbe_d3d_device_ptr(xbe_data, xbe_size);
            fprintf(stderr, "[BOOT] D3D device pointer: %08X%s\n", s_d3d_device_ptr, e ? " (RECOMP_D3D_DEVICE)" : "");
        }
    }

    /* Step 2: Initialize Xbox memory layout */
    printf("Initializing Xbox memory layout...\n");
    if (!xbox_MemoryLayoutInit(xbe_data, xbe_size)) {
        MessageBoxA(NULL, "Failed to initialize Xbox memory layout.\n"
                    "The required virtual address range may be unavailable.",
                    RX_TITLE, MB_ICONERROR);
        free(xbe_data);
        return 1;
    }

    g_xbox_mem_offset = xbox_GetMemoryOffset();
    printf("Xbox memory mapped. Offset: 0x%llX\n", (unsigned long long)g_xbox_mem_offset);
    /* Display > Render to the main window (RecompArch's bridge set RECOMP_EMBED): the picture
     * goes into the hub's window (embed_present.c). Only now, after the guest's fixed addresses
     * are reserved: the Direct3D 11 device loads the graphics driver's DLLs, which must not land
     * where the guest's memory goes. */
    ra_xbox_embed_start();
    /* (guest memory is there now: follow the D3D device's GPU semaphore, found above) */
    if (s_d3d_device_ptr && getenv("RECOMP_PB_EXEC"))
        CloseHandle(CreateThread(NULL, 0, follow_d3d_semaphore, NULL, 0, NULL));

    /* Bring up the emulated APU.
     *
     * Gated on the same variable that unmaps its registers, because the two
     * halves are useless apart: a trap with no model declines every access,
     * and a model nothing traps into never sees a register. The APU walks
     * Xbox physical RAM to find voice buffers, so it gets the guest RAM
     * base. */
    if (getenv("RECOMP_AC97_READY")) {
        g_apu_state = mcpx_apu_init_standalone((uint8_t *)xbox_GetMemoryBase());
        fprintf(stderr, "[BOOT] emulated APU %s\n",
                g_apu_state ? "up" : "FAILED to initialise");
    }
    /* The emulated USB host controller (xboxrecomp src/usb/ohci.c), for titles whose own
     * XInput drives it (RECOMP_USB=1, opt-in for now: see XPP above). Nothing in the toolkit
     * starts it: only its test called xbox_OhciInit, so RECOMP_USB alone changed nothing
     * and Sonic Riders never saw a pad. The trapped registers reach it through
     * xbox_VehMmioFault in the crash handler, like the APU's. */
    if (getenv("RECOMP_USB")) {
        xbox_OhciInit();
        fprintf(stderr, "[BOOT] emulated USB controller up\n");
    }

    /* Step 3: Initialize Xbox kernel */
    printf("Initializing Xbox kernel replacement...\n");
    xbox_kernel_init();

    /* Step 4: Set game directory for file I/O path translation */
    {
        extern void xbox_path_init(const char *game_dir, const char *save_dir);
        xbox_path_init(s_game_dir, NULL);
    }

    /* Step 5: Initialize kernel bridge (thunk table in Xbox memory) */
    printf("Initializing kernel bridge...\n");
    xbox_kernel_bridge_init();

    /* Step 6: Initialize stack */
    g_esp = XBOX_STACK_TOP;

    /*
     * TODO: Pre-initialize CRT globals if needed.
     *
     * Many Xbox games use the MSVC CRT. The CRT's __heap_init sets up a
     * heap descriptor at a game-specific address. You may need to
     * pre-initialize __active_heap to avoid small-block heap issues:
     *
     *   uint32_t *active_heap = (uint32_t *)((uint8_t *)g_xbox_mem_offset + ACTIVE_HEAP_VA);
     *   *active_heap = 1;  // 1 = system heap (HeapAlloc), avoids SBH init
     *
     * Find ACTIVE_HEAP_VA by searching the disassembly for __heap_init
     * or by looking for the CRT's __active_heap global in the data section.
     */

    printf("\n=== Initialization complete ===\n");
    printf("ESP: 0x%08X\n", g_esp);

    /* Build the flat dispatch table before the guest runs.
     *
     * Without this recomp_lookup falls back to a binary search over the
     * whole function table -- roughly log2(n) branches on *every*
     * indirect call, which for a 45,000-function C++ title is about 16
     * every time the game goes through a vtable. Half-Life 2 spent most
     * of its static initialisation inside recomp_lookup for exactly this
     * reason, and it read as a hang.
     *
     * Optional by design: if the allocation fails the search still works,
     * so a failure is worth one line and not a fatal error. */
    if (!recomp_dispatch_init())
        fprintf(stderr, "[BOOT] flat dispatch unavailable; "
                        "indirect calls will use the binary search\n");

    /* Arm the hang watchdog. Does nothing unless RECOMP_WATCHDOG_SECS is set,
     * and must be called from this thread -- the guest registers it samples are
     * thread-local, so it has to be handed the copies belonging to the thread
     * that runs guest code.
     *
     * Not optional boilerplate: without this call RECOMP_WATCHDOG_SECS is
     * silently inert, and the one diagnostic that tells a hang from slowness
     * does nothing while appearing to be set. */
    xbox_WatchdogStart();

    /* Step 7: Call the recompiled entry point */
    printf("\nStarting game...\n");
    fflush(stdout);

    xbe_entry_point();

    printf("\nGame returned. Cleaning up...\n");

    /* Cleanup */
    xbox_kernel_shutdown();
    xbox_MemoryLayoutShutdown();
    free(xbe_data);

    return 0;
}

/* ── XBE Loading ───────────────────────────────────────────── */

static BOOL load_xbe(const char *path, void **out_data, size_t *out_size)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "Cannot open XBE: %s\n", path);
        return FALSE;
    }

    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);

    if (size <= 0) {
        fclose(f);
        return FALSE;
    }

    void *data = malloc((size_t)size);
    if (!data) {
        fclose(f);
        return FALSE;
    }

    if (fread(data, 1, (size_t)size, f) != (size_t)size) {
        free(data);
        fclose(f);
        return FALSE;
    }

    fclose(f);
    *out_data = data;
    *out_size = (size_t)size;
    return TRUE;
}

/* Console entry point (for debugging -- lets you see printf output) */
int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    return WinMain(GetModuleHandle(NULL), NULL, GetCommandLineA(), SW_SHOW);
}
