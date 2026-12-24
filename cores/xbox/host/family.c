// SPDX-License-Identifier: MIT (cores/xbox/LICENSE)
/* The original Xbox as a console family of RecompArch (runtime/family/family.h, MIT): the game's
 * library recomparch_xbox.dll, which RecompArch's hub child loads and runs in its own process
 * (batch 6 of the Xbox cores plan, Dec 2026; the only way players play since batch 8 retired the
 * pad bridge and the game's own program, main.c, as a player's path). Everything a player sees,
 * hears and touches goes through the host:
 *
 *   pictures     xboxrecomp's framebuffer window stays hidden; each frame it would show (patch
 *                0006) is handed to host->present() as a picture in memory, and RecompArch's
 *                compositor shows it inside the hub's window (or a window of its own)
 *   sound        the APU's final mix (patch 0007) goes to host->audio_push(): RecompArch's
 *                output applies the volume and mute and measures the level; no audio device is
 *                opened here
 *   controllers  xboxrecomp's input layer calls XInputGetState / XInputSetState; this library
 *                defines them, so they answer from host->pad() (the player's mappings) and send
 *                the rumble to host->rumble()
 *   folders      the game's saves go to the host's saves folder (games\<Name>\saves)
 *   settings     the hub's [xbox] rows (xbox_settings.h) become xboxrecomp's switches before
 *                the boot (batch 8)
 *   logs         everything xboxrecomp prints goes into RecompArch's log, line by line
 *   crashes      boot.c's handler takes only the faults that are the emulated hardware's own
 *                (trapped register accesses) and passes every other one on, so RecompArch's
 *                crash handler reports real crashes; on_crash flushes the last lines first
 *   pause        the game's threads are held (suspended) and let go again
 *
 * Only this file and boot.c know about xboxrecomp; the host knows only family.h. The game's
 * recompiled code is linked into this library together with xboxrecomp's runtime: the guest's
 * registers are thread-local variables of the runtime, which the generated code reads directly,
 * and such variables can't be shared across two libraries on Windows, so one library holds
 * both (built per game next to its program, cores/xbox/game.cmake). */
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <xinput.h>
#include <tlhelp32.h>
#include <fcntl.h>
#include <io.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "family.h"
#include "boot.h"
#include "xk_host.h"
#include "xbox_settings.h"
#include "xbox_renderer.h"   /* which renderer draws (the graphics card by default) */

/* xboxrecomp with RecompArch's patches: the framebuffer window's frames (0006, video_player.h)
 * and the APU's final mix (0007, apu_core.c) */
typedef int (*xbox_FramePresentHook)(const uint32_t *pixels, uint32_t width, uint32_t height);
void xbox_FramebufferSetPresentHook(xbox_FramePresentHook hook, int hide_window);
typedef void (*xbox_ApuMixSink)(const int16_t *lr, int frames, int rate);
void xbox_ApuSetMixSink(xbox_ApuMixSink sink);
/* and where the kernel's log file goes (0008, kernel.h) */
void xbox_KernelSetLogPath(const char *utf8_path);
/* frames the game has finished, and the last one's batches (0020) */
uint32_t nv2a_pb_frame_count(uint32_t *draws);
#ifdef RECOMP_XBOX_VULKAN
#include "../gpu/nv2a_vk.h"   /* drawing on the graphics card ([xbox] renderer = gpu) */
ptrdiff_t xbox_GetMemoryOffset(void);
#endif
/* what the toolkit's patches 0022 to 0029 put right: 1 turns it on (0021, nv2a_backend.h) */
extern int nv2a_console_fixes;

struct RaGame
{
    int opened;
};
static struct RaGame s_game;
static const RaHost *s_host;
static char s_save_dir[MAX_PATH * 3];

/* ---------------------------------------------------------------- the log */
/* The runtime prints with printf / fprintf(stderr) everywhere. Both streams of this library's
 * C runtime are pointed at a pipe; a thread reads it and hands each line to host->log(). (The
 * process's own standard handles are left as they were: in a hub child they are the hub's
 * pipe.) */
static HANDLE s_log_read;
static volatile LONG s_log_busy;   /* the reader is handing lines over */
static DWORD s_log_tid;            /* (never held by a pause) */

/* "[UNIMPL] untranslated instruction REACHED: `cli` at 0x..." comes from the game's own code
 * (the lifter has no translation for cli and sti, which are no-ops here), once per time the game
 * runs one, and a game's interrupt-masking code runs them many times a second. The first of a
 * burst is logged as it is; the rest are only counted, and a summary line ("N cli/sti in the last
 * 3 s") follows once the 3 s window is over (checked as each next line arrives; the game logs
 * constantly), so the host's log and the hub's pipe stay small. Only this reader thread touches
 * these, so no lock; a burst still open when the game stops is not summarised. */
#define CLI_STI_WINDOW_MS 3000
static DWORD s_cs_start;      /* tick of the window's first line; 0 = no window open */
static unsigned s_cs_hidden;  /* lines left out in the window */

static int is_cli_sti_line(const char *line)
{
    return strstr(line, "[UNIMPL]") && (strstr(line, "`cli`") || strstr(line, "`sti`"));
}

/* Ends the window with its summary once it is over */
static void cli_sti_flush(void)
{
    char text[80];
    if (!s_cs_start || GetTickCount() - s_cs_start < CLI_STI_WINDOW_MS) return;
    if (s_cs_hidden) {
        _snprintf(text, sizeof(text), "%u cli/sti in the last %u s (repeated [UNIMPL] lines left out)",
                  s_cs_hidden, (unsigned)((GetTickCount() - s_cs_start + 500) / 1000));
        text[sizeof(text) - 1] = 0;
        s_host->log(s_host, RA_LOG_INFO, "xbox", text);
    }
    s_cs_start = 0;
    s_cs_hidden = 0;
}

static void log_line(char *line)
{
    size_t n = strlen(line);
    while (n && (line[n - 1] == '\r' || line[n - 1] == '\n' || line[n - 1] == ' ')) line[--n] = 0;
    if (!n) return;
    cli_sti_flush();
    if (is_cli_sti_line(line)) {
        if (s_cs_start) {   /* inside a window: counted only */
            s_cs_hidden++;
            return;
        }
        s_cs_start = GetTickCount() | 1;   /* (never 0) */
    }
    s_host->log(s_host, strstr(line, "[CRASH]") ? RA_LOG_ERROR : RA_LOG_INFO, "xbox", line);
}

static DWORD WINAPI log_thread(LPVOID unused)
{
    static char buf[8192];
    size_t have = 0;
    (void)unused;
    for (;;) {
        DWORD n = 0;
        char *start, *nl;
        InterlockedExchange(&s_log_busy, 0);
        if (!ReadFile(s_log_read, buf + have, (DWORD)(sizeof(buf) - 1 - have), &n, NULL) || !n) return 0;
        InterlockedExchange(&s_log_busy, 1);
        have += n;
        buf[have] = 0;
        start = buf;
        while ((nl = strchr(start, '\n')) != NULL) {
            *nl = 0;
            log_line(start);
            start = nl + 1;
        }
        have = (size_t)(buf + have - start);
        memmove(buf, start, have);
        if (have == sizeof(buf) - 1) {   /* (a line longer than the buffer: in pieces) */
            buf[have] = 0;
            log_line(buf);
            have = 0;
        }
    }
}

/* The process's standard handle h kept open while this library's C runtime lets go of it:
 * pointing a descriptor elsewhere (_dup2) closes the Windows handle it had, and the host's own
 * C runtime writes to that same handle (in a hub child: the pipe its log lines and "@@hub"
 * status lines reach the hub through). Marked "protect from close" for the moment of _dup2, the
 * handle survives it. (Found Dec 19 2026: without this the hub saw no line of the game at all,
 * no frame rate, no "paused".) */
static DWORD protect_handle(HANDLE h)
{
    DWORD was = 0;
    if (!h || h == INVALID_HANDLE_VALUE || !GetHandleInformation(h, &was)) return (DWORD)-1;
    SetHandleInformation(h, HANDLE_FLAG_PROTECT_FROM_CLOSE, HANDLE_FLAG_PROTECT_FROM_CLOSE);
    return was;
}

static void unprotect_handle(HANDLE h, DWORD was)
{
    if (was != (DWORD)-1) SetHandleInformation(h, HANDLE_FLAG_PROTECT_FROM_CLOSE, was & HANDLE_FLAG_PROTECT_FROM_CLOSE);
}

static int log_start(void)
{
    HANDLE w = NULL, out = GetStdHandle(STD_OUTPUT_HANDLE), err = GetStdHandle(STD_ERROR_HANDLE);
    DWORD out_was, err_was;
    int fd;
    if (!CreatePipe(&s_log_read, &w, NULL, 1 << 16)) return 0;
    fd = _open_osfhandle((intptr_t)w, _O_WRONLY | _O_BINARY);
    if (fd < 0) return 0;
    fflush(stdout);
    fflush(stderr);
    /* (a stream with no file behind it, as in a program started without standard handles,
     * gets one first, so there is a descriptor to point at the pipe) */
    if (_fileno(stdout) < 0) freopen("NUL", "w", stdout);
    if (_fileno(stderr) < 0) freopen("NUL", "w", stderr);
    out_was = protect_handle(out);
    err_was = protect_handle(err);
    _dup2(fd, _fileno(stdout));
    _dup2(fd, _fileno(stderr));
    unprotect_handle(out, out_was);
    unprotect_handle(err, err_was);
    _close(fd);
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    SetStdHandle(STD_OUTPUT_HANDLE, out);   /* (the process's handles stay the hub's pipe) */
    SetStdHandle(STD_ERROR_HANDLE, err);
    CloseHandle(CreateThread(NULL, 0, log_thread, NULL, 0, &s_log_tid));
    return 1;
}

/* Waits (a third of a second at most) until the lines printed so far have reached the host's
 * log: until the reader has been seen idle (waiting in ReadFile, so it has taken everything
 * that was in the pipe) twice, 10 ms apart. It never touches the pipe itself: an anonymous
 * pipe's I/O is serialised, so PeekNamedPipe on it would wait for the reader's ReadFile, which
 * waits for the next line, and a quiet game would hold this up for good (a Stop the hub then
 * had to end by force). No fflush either: both streams are unbuffered, and fflush would wait
 * for a stream's lock, which a game thread writing into a full pipe can hold. */
static void log_drain(void)
{
    int i, idle = 0;
    if (!s_log_read) return;
    for (i = 0; i < 33 && idle < 2; i++) {
        idle = s_log_busy ? 0 : idle + 1;
        Sleep(10);
    }
}

/* ---------------------------------------------------------------- pictures */
/* (on the framebuffer window's thread; the pixels are only valid during the call, and the
 * compositor copies them before it returns) */
static int present_hook(const uint32_t *pixels, uint32_t width, uint32_t height)
{
    RaFrame f;
    LARGE_INTEGER now, freq;
    memset(&f, 0, sizeof(f));
    f.struct_size = sizeof(f);
    f.kind = RA_FRAME_CPU_BGRA8;   /* X8R8G8B8: B, G, R, X in memory */
    f.width = width;
    f.height = height;
    f.aspect = 0;                  /* the frame's own shape (640x480: 4:3), as before */
    f.pixels = pixels;
    f.pitch = width * 4;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    f.done_us = (uint64_t)(now.QuadPart / freq.QuadPart * 1000000 + now.QuadPart % freq.QuadPart * 1000000 / freq.QuadPart);
    s_host->present(s_host, &f);
    return 0;   /* (not paced by a display: the window's loop keeps its own pace) */
}

/* ---------------------------------------------------------------- sound */
/* (on the APU's thread, every 256 samples: 5.3 ms) */
static void mix_sink(const int16_t *lr, int frames, int rate)
{
    RaAudioBlock b;
    memset(&b, 0, sizeof(b));
    b.struct_size = sizeof(b);
    b.format = RA_SAMPLES_S16;
    b.samples = lr;
    b.frames = (uint32_t)frames;
    b.channels = 2;
    b.rate = (uint32_t)rate;
    s_host->audio_push(s_host, &b);
}

/* ---------------------------------------------------------------- controllers */
/* Test aid, not for players. RECOMP_XBOX_TEST_FRAMES=<file>: controller 1 follows a script counted in
 * the game's own frames, so a game that moves one step per frame plays the same whatever the speed, and
 * two renderers can be compared at the same place. First line: "start <seconds> <batches>": frame 0 is
 * the first frame with that many batches or more, that many seconds after the start or later (a level
 * that has loaded). Then "<frame> <buttons, hex> [lx ly lt rt]", held until the next line. Until frame 0
 * the host's controller counts. */
typedef struct { uint32_t frame; unsigned buttons; int lx, ly, lt, rt; } TestStep;
static TestStep *s_test;
static int s_test_n;
static unsigned s_test_secs, s_test_batches;

static void test_frames_load(void)
{
    const char *path = getenv("RECOMP_XBOX_TEST_FRAMES");
    char line[128];
    FILE *f = path && *path ? fopen(path, "r") : NULL;
    if (!f) return;
    s_test = (TestStep *)calloc(4096, sizeof *s_test);
    while (s_test && s_test_n < 4096 && fgets(line, sizeof(line), f)) {
        TestStep t = { 0 };
        if (sscanf(line, "start %u %u", &s_test_secs, &s_test_batches) == 2) continue;
        if (sscanf(line, "%u %x %d %d %d %d", &t.frame, &t.buttons, &t.lx, &t.ly, &t.lt, &t.rt) >= 2) s_test[s_test_n++] = t;
    }
    fclose(f);
    snprintf(line, sizeof(line), "RECOMP_XBOX_TEST_FRAMES: %d steps", s_test_n);
    s_host->log(s_host, RA_LOG_INFO, "xbox", line);
}

static int test_frames(RaPad *p)
{
    static uint32_t zero, began;
    static int at;
    uint32_t batches, now;
    if (!s_test_n) return 0;
    if (!began) began = GetTickCount() | 1;
    now = nv2a_pb_frame_count(&batches);
    if (!zero) {
        char line[128];
        if (GetTickCount() - began < s_test_secs * 1000 || batches < s_test_batches) return 0;
        zero = now;
        snprintf(line, sizeof(line), "RECOMP_XBOX_TEST_FRAMES: frame 0 is the game's frame %u", now);
        s_host->log(s_host, RA_LOG_INFO, "xbox", line);
    }
    while (at + 1 < s_test_n && now - zero >= s_test[at + 1].frame) at++;
    p->connected = 1;
    p->buttons = (uint16_t)s_test[at].buttons;
    p->lx = (int16_t)s_test[at].lx; p->ly = (int16_t)s_test[at].ly;
    p->lt = (uint8_t)s_test[at].lt; p->rt = (uint8_t)s_test[at].rt;
    return 1;
}

/* xboxrecomp's input layer (src/input/xinput_device.c, and the emulated USB controller that
 * feeds an XPP title's own XInput from it) calls these two. Defined here, in the library's own
 * objects, they are taken before xinput.lib's (as the pad bridge's host/pad_bridge.c did for the
 * program until batch 8). Ports 0-3 are the host's mapped pads. */
DWORD WINAPI XInputGetState(DWORD dwUserIndex, XINPUT_STATE *pState)
{
    static DWORD packet[4];
    static RaPad last[4];
    RaPad p;
    if (!pState) return ERROR_BAD_ARGUMENTS;
    if (!s_host || dwUserIndex >= 4) return ERROR_DEVICE_NOT_CONNECTED;
    memset(&p, 0, sizeof(p));
    p.struct_size = sizeof(p);
    if ((s_host->pad(s_host, dwUserIndex, &p) != RA_OK || !p.connected) && !(dwUserIndex == 0 && s_test_n))
        return ERROR_DEVICE_NOT_CONNECTED;
    if (dwUserIndex == 0) test_frames(&p);
    /* the packet number goes up when anything changed (XInput's rule; games skip equal ones) */
    if (memcmp(&p, &last[dwUserIndex], sizeof(p)) != 0) {
        packet[dwUserIndex]++;
        last[dwUserIndex] = p;
    }
    ZeroMemory(pState, sizeof(*pState));
    pState->dwPacketNumber = packet[dwUserIndex];
    pState->Gamepad.wButtons = p.buttons;
    pState->Gamepad.bLeftTrigger = p.lt;
    pState->Gamepad.bRightTrigger = p.rt;
    pState->Gamepad.sThumbLX = p.lx;
    pState->Gamepad.sThumbLY = p.ly;
    pState->Gamepad.sThumbRX = p.rx;
    pState->Gamepad.sThumbRY = p.ry;
    return ERROR_SUCCESS;
}

DWORD WINAPI XInputSetState(DWORD dwUserIndex, XINPUT_VIBRATION *pVibration)
{
    if (!pVibration || dwUserIndex >= 4) return ERROR_BAD_ARGUMENTS;
    if (!s_host) return ERROR_DEVICE_NOT_CONNECTED;
    s_host->rumble(s_host, dwUserIndex, pVibration->wLeftMotorSpeed, pVibration->wRightMotorSpeed);
    return ERROR_SUCCESS;
}

/* ---------------------------------------------------------------- folders */
/* The saves went to %LOCALAPPDATA%\xboxrecomp (xboxrecomp's default, shared by every Xbox
 * game) while the game ran as its own program. The first time it plays here, that folder is
 * copied into the game's saves folder. Copied, never moved, also since batch 8 retired the
 * program as a player's path: the folder is xboxrecomp's for every Xbox game at once, so a move
 * would take the other games' saves too (and the program, a developer's tool now, still uses it). */
static void copy_tree(const wchar_t *from, const wchar_t *to, int *files)
{
    wchar_t pattern[MAX_PATH * 3];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    CreateDirectoryW(to, NULL);
    swprintf(pattern, MAX_PATH * 3, L"%ls\\*", from);
    h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        wchar_t a[MAX_PATH * 3], b[MAX_PATH * 3];
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;   /* (no links followed) */
        swprintf(a, MAX_PATH * 3, L"%ls\\%ls", from, fd.cFileName);
        swprintf(b, MAX_PATH * 3, L"%ls\\%ls", to, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) copy_tree(a, b, files);
        else if (CopyFileW(a, b, TRUE)) (*files)++;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

static void saves_folder(void)
{
    wchar_t saves[MAX_PATH * 3], old[MAX_PATH * 3], probe[MAX_PATH * 3];
    const char *local = getenv("LOCALAPPDATA");
    char u[MAX_PATH * 3];
    if (s_host->path(s_host, RA_PATH_SAVES, s_save_dir, sizeof(s_save_dir)) != RA_OK) {
        s_save_dir[0] = 0;   /* (xboxrecomp's default then) */
        return;
    }
    MultiByteToWideChar(CP_UTF8, 0, s_save_dir, -1, saves, MAX_PATH * 3);
    swprintf(probe, MAX_PATH * 3, L"%ls\\UserData", saves);
    if (!local || GetFileAttributesW(probe) != INVALID_FILE_ATTRIBUTES) return;
    MultiByteToWideChar(CP_ACP, 0, local, -1, old, MAX_PATH * 3);
    wcscat_s(old, MAX_PATH * 3, L"\\xboxrecomp");
    swprintf(probe, MAX_PATH * 3, L"%ls\\UserData", old);
    if (GetFileAttributesW(probe) == INVALID_FILE_ATTRIBUTES) return;
    {
        int files = 0;
        copy_tree(old, saves, &files);
        snprintf(u, sizeof(u), "saves: copied %d files of %%LOCALAPPDATA%%\\xboxrecomp (where the game's own program keeps them) into %s",
                 files, s_save_dir);
        s_host->log(s_host, RA_LOG_INFO, "xbox", u);
    }
}

/* ---------------------------------------------------------------- pause */
/* The game's threads are the one that runs the entry point (the host's main thread, which
 * called start) and every thread whose code starts inside this library (the guest's threads,
 * the APU, the framebuffer window, the USB controller...); the log reader is left running. A
 * thread held in the middle of taking the process heap's lock (or the host's controller
 * mappings' lock, which the game's controller reads take) would stop the host too, so after
 * holding them all a helper thread takes and lets go of those: if it can't within 200 ms,
 * every thread is let go again and it is tried once more, up to 20 times. */
#define MAX_HELD 512
static DWORD s_main_tid;
static HANDLE s_held[MAX_HELD];
static int s_held_n;
static volatile LONG s_paused;
static uintptr_t s_lib_lo, s_lib_hi;

typedef LONG(NTAPI *NtQueryInformationThreadFn)(HANDLE, int, PVOID, ULONG, PULONG);

static uintptr_t thread_start(HANDLE t)
{
    static NtQueryInformationThreadFn q;
    PVOID start = NULL;
    if (!q) q = (NtQueryInformationThreadFn)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread");
    if (!q || q(t, 9 /* ThreadQuerySetWin32StartAddress */, &start, sizeof(start), NULL) != 0) return 0;
    return (uintptr_t)start;
}

static volatile LONG s_probe_stage;   /* how far the last probe got: 1 started, 2 heap, 3 mappings */

static DWORD WINAPI heap_probe(LPVOID unused)
{
    RaPad p;
    (void)unused;
    InterlockedExchange(&s_probe_stage, 1);
    HeapLock(GetProcessHeap());
    HeapUnlock(GetProcessHeap());
    InterlockedExchange(&s_probe_stage, 2);
    memset(&p, 0, sizeof(p));
    p.struct_size = sizeof(p);
    s_host->pad(s_host, 0, &p);   /* (the controller mappings' locks, as a game read takes them) */
    InterlockedExchange(&s_probe_stage, 3);
    return 0;
}

static void let_go(void)
{
    int i;
    for (i = 0; i < s_held_n; i++) {
        ResumeThread(s_held[i]);
        CloseHandle(s_held[i]);
    }
    s_held_n = 0;
}

static int hold_all(void)
{
    const DWORD self = GetCurrentThreadId(), pid = GetCurrentProcessId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 te;
    if (snap == INVALID_HANDLE_VALUE) return 0;
    te.dwSize = sizeof(te);
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
        HANDLE t;
        uintptr_t start;
        if (te.th32OwnerProcessID != pid || te.th32ThreadID == self || te.th32ThreadID == s_log_tid) continue;
        t = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
        if (!t) continue;
        start = thread_start(t);
        if (te.th32ThreadID != s_main_tid && !(start >= s_lib_lo && start < s_lib_hi)) {
            CloseHandle(t);
            continue;
        }
        if (s_held_n >= MAX_HELD || SuspendThread(t) == (DWORD)-1) {
            CloseHandle(t);
            continue;
        }
        {
            /* (GetThreadContext returns once the thread has really stopped) */
            CONTEXT c;
            c.ContextFlags = CONTEXT_CONTROL;
            GetThreadContext(t, &c);
        }
        s_held[s_held_n++] = t;
    }
    CloseHandle(snap);
    return 1;
}

static int family_pause(RaGame *game, int paused)
{
    int attempt;
    ULONGLONG started;
    (void)game;
    if (!!paused == !!s_paused) return RA_OK;
    if (!paused) {
        let_go();
        InterlockedExchange(&s_paused, 0);
        s_host->log(s_host, RA_LOG_INFO, "xbox", "resumed");
        return RA_OK;
    }
    log_drain();
    started = GetTickCount64();
    for (attempt = 0; attempt < 20; attempt++) {
        HANDLE probe;
        DWORD waited;
        if (!hold_all()) return RA_ERR_FAILED;
        InterlockedExchange(&s_probe_stage, 0);
        probe = CreateThread(NULL, 64 << 10, heap_probe, NULL, 0, NULL);
        waited = probe ? WaitForSingleObject(probe, 200) : WAIT_FAILED;
        if (waited != WAIT_OBJECT_0) {
            char line[128];
            snprintf(line, sizeof(line), "pause: try %d let go again (%d threads held; the check stopped at step %ld of 3)",
                     attempt + 1, s_held_n, (long)s_probe_stage);
            s_host->log(s_host, RA_LOG_INFO, "xbox", line);
        }
        if (waited == WAIT_OBJECT_0) {
            CloseHandle(probe);
            InterlockedExchange(&s_paused, 1);
            {
                char line[128];
                snprintf(line, sizeof(line), "paused (%d threads held; %d tries, %llu ms)", s_held_n, attempt + 1,
                         (unsigned long long)(GetTickCount64() - started));
                s_host->log(s_host, RA_LOG_INFO, "xbox", line);
            }
            return RA_OK;
        }
        /* a held thread had the heap: let everything go, and try again a moment later */
        let_go();
        if (probe) {
            WaitForSingleObject(probe, 2000);
            CloseHandle(probe);
        }
        Sleep(5);
    }
    s_host->log(s_host, RA_LOG_WARN, "xbox", "could not pause: a game thread kept the heap's lock");
    return RA_ERR_FAILED;
}

static RaRunState family_state(RaGame *game)
{
    (void)game;
    return s_paused ? RA_STATE_PAUSED : RA_STATE_RUNNING;
}

/* ---------------------------------------------------------------- test aid */
/* RECOMP_XBOX_TEST_CRASH_AFTER=<seconds>: a real access violation inside this library after
 * that long, to prove that RecompArch's crash handler reports it (the fault isn't the emulated
 * hardware's, so boot.c's handler passes it on) and that the hub survives. Not for players. */
static DWORD WINAPI crash_later(LPVOID secs)
{
    Sleep((DWORD)(uintptr_t)secs * 1000);
    s_host->log(s_host, RA_LOG_INFO, "xbox", "RECOMP_XBOX_TEST_CRASH_AFTER: crashing on purpose now");
    log_drain();
    *(volatile int *)(uintptr_t)8 = 0;
    return 0;
}

/* ---------------------------------------------------------------- settings */
/* The hub's [xbox] rows (xbox_settings.h) as the xboxrecomp switches they stand for, set before
 * the boot: xboxrecomp reads each switch once. A switch already in the environment (a
 * developer's) wins over the row, and the log says so. */
static const char *row_value(const char *key, const char *def)
{
    char full[64];
    const char *v;
    snprintf(full, sizeof(full), "xbox.%s", key);
    v = s_host->setting(s_host, full);
    return v ? v : def;
}

/* value NULL: the switch stays unset (xboxrecomp's default) */
static void set_switch(const char *name, const char *value, const char *row)
{
    char line[320];
    const char *had = getenv(name);
    if (had) {
        snprintf(line, sizeof(line), "settings: %s=%s is set in the environment; it is used instead of xbox.%s", name, had, row);
        s_host->log(s_host, RA_LOG_INFO, "xbox", line);
        return;
    }
    if (!value) return;
    _putenv_s(name, value);
    snprintf(line, sizeof(line), "settings: %s=%s (xbox.%s)", name, value, row);
    s_host->log(s_host, RA_LOG_INFO, "xbox", line);
}

static void apply_switches(void)
{
    char threads[32];
    const char *filter = row_value("texture_filter", "nearest");
    const int bilinear = strcmp(filter, "bilinear") == 0;
    const char *aniso = strcmp(filter, "aniso8") == 0 ? "8" : strcmp(filter, "aniso16") == 0 ? "16" : NULL;
    set_switch("RECOMP_XBOX_GPU", xbox_renderer_switch(row_value("renderer", XBOX_RENDERER_DEFAULT)), "renderer");
    set_switch("RECOMP_TEX_BILINEAR", bilinear ? "1" : NULL, "texture_filter");
    set_switch("RECOMP_TEX_ANISO", aniso, "texture_filter");   /* (implies bilinear in xboxrecomp) */
    set_switch("RECOMP_VIDEO_WIDESCREEN", strcmp(row_value("widescreen", "0"), "1") == 0 ? "1" : NULL, "widescreen");
    snprintf(threads, sizeof(threads), "%d", atoi(row_value("raster_threads", "0")));
    set_switch("RECOMP_RASTER_THREADS", atoi(threads) > 0 ? threads : NULL, "raster_threads");
    set_switch("RECOMP_APU_HRTF", strcmp(row_value("hrtf", "1"), "0") == 0 ? "0" : NULL, "hrtf");
}

/* ---------------------------------------------------------------- the family table */

static int family_probe(const RaHost *host, const RaGameInfo *game)
{
    (void)host;
    return game && game->core && strcmp(game->core, "core_xbox") == 0 ? 1 : 0;
}

static RaGame *family_open(const RaHost *host, const RaGameInfo *game, char *err, size_t err_size)
{
    int booted;
    HMODULE self = NULL;
    s_host = host;
    if (!log_start()) host->log(host, RA_LOG_WARN, "xbox", "its own log lines can't be redirected; they go to standard output");
    /* (where this library lies: the threads whose code starts in it are the game's) */
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCWSTR)(void *)family_open, &self)) {
        const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)((const uint8_t *)self + ((const IMAGE_DOS_HEADER *)self)->e_lfanew);
        s_lib_lo = (uintptr_t)self;
        s_lib_hi = s_lib_lo + nt->OptionalHeader.SizeOfImage;
    }
    saves_folder();
    apply_switches();   /* (the hub's [xbox] rows, before anything of xboxrecomp reads them) */
    /* the framebuffer window's thread is what hands over the frames: it runs only with this */
    _putenv_s("RECOMP_FB_WINDOW", "1");
    booted = ra_xbox_boot_load(game->install_dir, 0);
    if (booted != RA_XBOX_BOOT_OK) {
        snprintf(err, err_size, booted == RA_XBOX_BOOT_NO_XBE ? "no readable default.xbe in %s"
                                                              : "the Xbox's memory layout could not be set up (the addresses it needs are taken)",
                 game->install_dir);
        log_drain();
        return NULL;
    }
    s_game.opened = 1;
    return &s_game;
}

/* The game ends itself through a kernel function of our own: the process goes right after this */
static void last_words(void)
{
    ra_xbox_boot_icall_dump();
    log_drain();
}

/* Who draws (xbox_renderer.h): RecompArch's renderer on the graphics card, the default, unless the
 * player chose software (RECOMP_XBOX_GPU=0); xboxrecomp's software rasteriser also when the graphics
 * card can't be used here. Its finished pictures go into the game's framebuffer in guest memory, so
 * everything after it (the window path, the hub) is the same for both. (If the graphics card fails
 * later on, nv2a_vk.c says so and hands back to the software rasteriser.) */
#ifdef RECOMP_XBOX_VULKAN
static int start_gpu(void *unused)
{
    (void)unused;
    if (!nv2a_vk_start((uint8_t *)xbox_GetMemoryOffset())) return 0;
    nv2a_vk_write_back(1);
    return 1;
}
#endif

static void choose_renderer(void)
{
    char line[256];
    nv2a_console_fixes = 1; /* (for both renderers, also when the software one is chosen or has to take over) */
#ifdef RECOMP_XBOX_VULKAN
    const int got = xbox_renderer_pick(getenv("RECOMP_XBOX_GPU"), start_gpu, NULL);
#else
    const int got = xbox_renderer_pick(getenv("RECOMP_XBOX_GPU"), NULL, NULL);
#endif
    if (got == XBOX_RENDERER_SOFTWARE_CHOSEN) {
        s_host->log(s_host, RA_LOG_INFO, "xbox", "renderer: software (chosen)");
        return;
    }
    if (got == XBOX_RENDERER_GPU) {
        s_host->log(s_host, RA_LOG_INFO, "xbox", "renderer: graphics card (Vulkan)");
        return;
    }
#ifdef RECOMP_XBOX_VULKAN
    snprintf(line, sizeof(line), "renderer: software, the graphics card can't be used here: %s", nv2a_vk_why());
#else
    snprintf(line, sizeof(line), "renderer: software, the graphics card can't be used here: this build has no graphics-card renderer");
#endif
    s_host->log(s_host, RA_LOG_WARN, "xbox", line);
}

static int family_start(RaGame *game)
{
    const char *crash = getenv("RECOMP_XBOX_TEST_CRASH_AFTER");
    (void)game;
    s_main_tid = GetCurrentThreadId();
    xk_host_on_end(last_words);
    /* every frame to the host's compositor, the window hidden; the final mix to its output */
    xbox_FramebufferSetPresentHook(present_hook, 1);
    choose_renderer();
    test_frames_load();
    xbox_ApuSetMixSink(mix_sink);
    /* xbox_kernel.log in the game's own folder (games\<Name>\), not the hub's (patch 0008; the
     * child's current folder is the hub's). Before the boot: the kernel opens it at its start. */
    {
        char folder[MAX_PATH * 3], file[MAX_PATH * 3 + 32];
        if (s_host->path(s_host, RA_PATH_GAME, folder, sizeof(folder)) == RA_OK && folder[0]) {
            size_t n = strlen(folder);
            while (n && (folder[n - 1] == '\\' || folder[n - 1] == '/')) folder[--n] = 0;
            _snprintf(file, sizeof(file), "%s\\xbox_kernel.log", folder);
            file[sizeof(file) - 1] = 0;
            xbox_KernelSetLogPath(file);
        }
    }
    if (crash && atoi(crash) > 0) CloseHandle(CreateThread(NULL, 0, crash_later, (LPVOID)(uintptr_t)atoi(crash), 0, NULL));
    s_host->log(s_host, RA_LOG_INFO, "xbox", s_save_dir[0] ? s_save_dir : "saves: xboxrecomp's default folder");
    ra_xbox_boot_run(s_save_dir[0] ? s_save_dir : NULL);   /* (the game; normally never returns) */
    log_drain();
    return RA_OK;
}

/* Quick: the hub ends the process 2 s after it asked. (The indirect-call feedback is already
 * written every 10 s while the game runs, boot.c; writing its 8 MB table here as well could
 * take long enough for the hub to end the process by force, which then counts as an unclean
 * end.) */
static int family_stop(RaGame *game)
{
    (void)game;
    xk_host_finish();   /* (a line or two, and only with kernel functions of our own) */
    log_drain();
    return RA_OK;
}

static void family_on_crash(RaGame *game)
{
    (void)game;
    log_drain();
}

static const RaFamily s_family = {
    sizeof(RaFamily), RA_FAMILY_ABI, "xbox", "Original Xbox",
    kRaXboxSettings, RA_XBOX_SETTING_COUNT,   /* (xbox_settings.h: the hub draws the same rows) */
    family_probe, family_open, family_start, family_pause, family_state,
    NULL,             /* reset: the hub starts the game again (xboxrecomp can't start it over in a process) */
    NULL,             /* apply_settings: every row is read once, at the start */
    family_stop,
    NULL,             /* status: the host's status line says it all */
    NULL,             /* audio_pull: it pushes */
    family_on_crash,
};

RA_FAMILY_EXPORT const RaFamily *ra_family_get(uint32_t host_abi)
{
    return host_abi == RA_FAMILY_ABI ? &s_family : NULL;
}
#endif /* _WIN32 */
