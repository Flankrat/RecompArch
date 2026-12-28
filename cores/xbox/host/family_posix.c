// SPDX-License-Identifier: MIT (cores/xbox/LICENSE)
/* The original Xbox as a console family of RecompArch on Linux: recomparch_xbox.so, the same
 * family as family.c makes on Windows (read its head for what goes where), with what differs on a
 * POSIX system:
 *
 *   pictures     no window at all: xboxrecomp is built hosted (XBOXRECOMP_HOSTED, patch 0012) and
 *                hands each finished frame straight to present_hook
 *   logs         printf and fprintf(stderr) of this library alone are caught when it is linked
 *                (game.cmake: -Wl,--wrap=...); the process has one C library, so pointing its
 *                standard output elsewhere would take the host's own lines to the hub with it
 *   crashes      boot.c's SIGSEGV / SIGBUS handler, in front of RecompArch's
 *   pause        xboxrecomp gives the emulated processor to nobody and its device threads stop
 *                between two pieces of work (xbox_GuestPause, patch 0042): a POSIX program can't
 *                suspend a thread from outside, and this way none stops while it holds a lock
 *
 * It needs only the C library: no SDL2 (the program that loads it has its own SDL3), no OpenGL. */
#ifndef _WIN32
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "platform/win32_compat.h"   /* XINPUT_STATE, DWORD, ERROR_* */
#include "family.h"
#include "boot.h"
#include "xk_host.h"
#include "xbox_settings.h"
#include "xbox_renderer.h"   /* which renderer draws (the graphics card by default) */
#ifdef RECOMP_XBOX_VULKAN
#include "../gpu/nv2a_vk.h"   /* drawing on the graphics card ([xbox] renderer = gpu) */
ptrdiff_t xbox_GetMemoryOffset(void);
#endif

/* xboxrecomp with RecompArch's patches (family.c says which) */
typedef int (*xbox_FramePresentHook)(const uint32_t *pixels, uint32_t width, uint32_t height);
void xbox_FramebufferSetPresentHook(xbox_FramePresentHook hook, int hide_window);
typedef void (*xbox_ApuMixSink)(const int16_t *lr, int frames, int rate);
void xbox_ApuSetMixSink(xbox_ApuMixSink sink);
void xbox_KernelSetLogPath(const char *utf8_path);
int  xbox_GuestPause(int on, unsigned ms);

struct RaGame
{
    int opened;
};
static struct RaGame s_game;
static const RaHost *s_host;
static char s_save_dir[4096];

static void say(RaLogLevel level, const char *text) { s_host->log(s_host, level, "xbox", text); }

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* ---------------------------------------------------------------- the log */
/* Every line xboxrecomp prints goes through a pipe to one thread, which hands it to host->log():
 * a guest thread that prints isn't held up by the host's log. */
static int s_log_fd[2] = { -1, -1 };
static volatile int s_log_busy;

/* "[UNIMPL] ... `cli`" / "`sti`": the first of a burst is logged, the rest counted (family.c) */
#define CLI_STI_WINDOW_MS 3000
static uint64_t s_cs_start;
static unsigned s_cs_hidden;

static void log_line(char *line)
{
    size_t n = strlen(line);
    while (n && (line[n - 1] == '\r' || line[n - 1] == '\n' || line[n - 1] == ' ')) line[--n] = 0;
    if (!n) return;
    if (s_cs_start && now_ms() - s_cs_start >= CLI_STI_WINDOW_MS) {
        if (s_cs_hidden) {
            char text[96];
            snprintf(text, sizeof(text), "%u cli/sti in the last %u s (repeated [UNIMPL] lines left out)", s_cs_hidden,
                     (unsigned)((now_ms() - s_cs_start + 500) / 1000));
            say(RA_LOG_INFO, text);
        }
        s_cs_start = 0;
        s_cs_hidden = 0;
    }
    if (strstr(line, "[UNIMPL]") && (strstr(line, "`cli`") || strstr(line, "`sti`"))) {
        if (s_cs_start) {
            s_cs_hidden++;
            return;
        }
        s_cs_start = now_ms() | 1;
    }
    say(strstr(line, "[CRASH]") ? RA_LOG_ERROR : RA_LOG_INFO, line);
}

static void *log_thread(void *unused)
{
    static char buf[8192];
    size_t have = 0;
    (void)unused;
    for (;;) {
        char *start = buf, *nl;
        ssize_t n;
        __atomic_store_n(&s_log_busy, 0, __ATOMIC_SEQ_CST);
        n = read(s_log_fd[0], buf + have, sizeof(buf) - 1 - have);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return NULL;
        __atomic_store_n(&s_log_busy, 1, __ATOMIC_SEQ_CST);
        have += (size_t)n;
        buf[have] = 0;
        while ((nl = memchr(start, '\n', (size_t)(buf + have - start))) != NULL) {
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

static int log_start(void)
{
    pthread_t th;
    if (pipe2(s_log_fd, O_CLOEXEC) != 0) return 0;
    if (pthread_create(&th, NULL, log_thread, NULL) != 0) {
        close(s_log_fd[0]);
        close(s_log_fd[1]);
        s_log_fd[0] = s_log_fd[1] = -1;
        return 0;
    }
    pthread_detach(th);
    return 1;
}

/* Until the lines printed so far have reached the host's log (a third of a second at most) */
static void log_drain(void)
{
    int i, idle = 0;
    if (s_log_fd[0] < 0) return;
    for (i = 0; i < 33 && idle < 2; i++) {
        int waiting = 0;
        const struct timespec ms10 = { 0, 10 * 1000000L };
        ioctl(s_log_fd[0], FIONREAD, &waiting);
        idle = waiting || __atomic_load_n(&s_log_busy, __ATOMIC_SEQ_CST) ? 0 : idle + 1;
        nanosleep(&ms10, NULL);
    }
}

/* What the linker sends here instead of the C library's functions (only this library's own calls:
 * game.cmake). A thread's text is gathered until its line ends, so two threads' lines don't mix. */
int __real_vfprintf(FILE *f, const char *fmt, va_list ap);
size_t __real_fwrite(const void *p, size_t size, size_t n, FILE *f);
int __real_fflush(FILE *f);
int __real_setvbuf(FILE *f, char *buf, int mode, size_t size);

static __thread char t_line[1024];
static __thread size_t t_have;

static void print_flush(void)
{
    size_t done = 0;
    while (done < t_have) {
        ssize_t n = write(s_log_fd[1], t_line + done, t_have - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        done += (size_t)n;
    }
    t_have = 0;
}

static void print_text(const char *s, size_t n)
{
    const int saved = errno;
    while (n) {
        const char *nl = memchr(s, '\n', n);
        size_t part = nl ? (size_t)(nl - s) + 1 : n;
        if (part > sizeof(t_line) - t_have) part = sizeof(t_line) - t_have;
        memcpy(t_line + t_have, s, part);
        t_have += part;
        s += part;
        n -= part;
        if (t_line[t_have - 1] == '\n' || t_have == sizeof(t_line)) print_flush();
    }
    errno = saved;
}

static int ours(FILE *f) { return (f == stdout || f == stderr) && s_log_fd[1] >= 0; }

int __wrap_vfprintf(FILE *f, const char *fmt, va_list ap)
{
    char small[1024], *text = small;
    va_list again;
    int n;
    if (!ours(f)) return __real_vfprintf(f, fmt, ap);
    va_copy(again, ap);
    n = vsnprintf(small, sizeof(small), fmt, ap);
    if (n >= (int)sizeof(small) && (text = malloc((size_t)n + 1)) != NULL) vsnprintf(text, (size_t)n + 1, fmt, again);
    else if (n >= (int)sizeof(small)) { text = small; n = (int)sizeof(small) - 1; }
    va_end(again);
    if (n > 0) print_text(text, (size_t)n);
    if (text != small) free(text);
    return n;
}

int __wrap_fprintf(FILE *f, const char *fmt, ...)
{
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = __wrap_vfprintf(f, fmt, ap);
    va_end(ap);
    return n;
}

int __wrap_printf(const char *fmt, ...)
{
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = __wrap_vfprintf(stdout, fmt, ap);
    va_end(ap);
    return n;
}

int __wrap_vprintf(const char *fmt, va_list ap) { return __wrap_vfprintf(stdout, fmt, ap); }

size_t __wrap_fwrite(const void *p, size_t size, size_t n, FILE *f)
{
    if (!ours(f)) return __real_fwrite(p, size, n, f);
    print_text(p, size * n);
    return n;
}

int __wrap_fputs(const char *s, FILE *f)
{
    return __wrap_fwrite(s, 1, strlen(s), f) == strlen(s) ? 1 : EOF;
}

int __wrap_fputc(int c, FILE *f)
{
    const char ch = (char)c;
    return __wrap_fwrite(&ch, 1, 1, f) == 1 ? (unsigned char)c : EOF;
}

int __wrap_putchar(int c) { return __wrap_fputc(c, stdout); }

int __wrap_puts(const char *s)
{
    __wrap_fputs(s, stdout);
    return __wrap_fputc('\n', stdout);
}

int __wrap_fflush(FILE *f)
{
    if (!ours(f)) return __real_fflush(f);
    if (t_have) print_flush();
    return 0;
}

/* (the boot makes its streams unbuffered: not the host's) */
int __wrap_setvbuf(FILE *f, char *buf, int mode, size_t size)
{
    return f == stdout || f == stderr ? 0 : __real_setvbuf(f, buf, mode, size);
}

/* ---------------------------------------------------------------- pictures */
/* (on xboxrecomp's frame thread; the compositor copies the pixels before it returns) */
static int present_hook(const uint32_t *pixels, uint32_t width, uint32_t height)
{
    RaFrame f;
    struct timespec ts;
    memset(&f, 0, sizeof(f));
    f.struct_size = sizeof(f);
    f.kind = RA_FRAME_CPU_BGRA8;
    f.width = width;
    f.height = height;
    f.aspect = 0;
    f.pixels = pixels;
    f.pitch = width * 4;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    f.done_us = (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
    s_host->present(s_host, &f);
    return 0;
}

/* ---------------------------------------------------------------- sound */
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
DWORD XInputGetState(DWORD idx, XINPUT_STATE *state)
{
    static DWORD packet[4];
    static RaPad last[4];
    RaPad p;
    if (!state || !s_host || idx >= 4) return ERROR_DEVICE_NOT_CONNECTED;
    memset(&p, 0, sizeof(p));
    p.struct_size = sizeof(p);
    if (s_host->pad(s_host, idx, &p) != RA_OK || !p.connected) return ERROR_DEVICE_NOT_CONNECTED;
    if (memcmp(&p, &last[idx], sizeof(p)) != 0) {   /* (XInput's rule: a new number when anything changed) */
        packet[idx]++;
        last[idx] = p;
    }
    memset(state, 0, sizeof(*state));
    state->dwPacketNumber = packet[idx];
    state->Gamepad.wButtons = p.buttons;
    state->Gamepad.bLeftTrigger = p.lt;
    state->Gamepad.bRightTrigger = p.rt;
    state->Gamepad.sThumbLX = p.lx;
    state->Gamepad.sThumbLY = p.ly;
    state->Gamepad.sThumbRX = p.rx;
    state->Gamepad.sThumbRY = p.ry;
    return ERROR_SUCCESS;
}

DWORD XInputSetState(DWORD idx, XINPUT_VIBRATION *v)
{
    if (!v || !s_host || idx >= 4) return ERROR_DEVICE_NOT_CONNECTED;
    s_host->rumble(s_host, idx, v->wLeftMotorSpeed, v->wRightMotorSpeed);
    return ERROR_SUCCESS;
}

/* ---------------------------------------------------------------- pause */
static volatile int s_paused;

static int family_pause(RaGame *game, int paused)
{
    char line[128];
    uint64_t started = now_ms();
    int held;
    (void)game;
    if (!!paused == !!s_paused) return RA_OK;
    held = xbox_GuestPause(paused, 1500);
    if (held < 0) {
        say(RA_LOG_WARN, "could not pause: the game didn't come to a stop within 1.5 s");
        return RA_ERR_FAILED;
    }
    s_paused = !!paused;
    if (paused) snprintf(line, sizeof(line), "paused (%d threads held; %llu ms)", held, (unsigned long long)(now_ms() - started));
    else snprintf(line, sizeof(line), "resumed");
    say(RA_LOG_INFO, line);
    return RA_OK;
}

static RaRunState family_state(RaGame *game)
{
    (void)game;
    return s_paused ? RA_STATE_PAUSED : RA_STATE_RUNNING;
}

/* ---------------------------------------------------------------- test aid */
/* RECOMP_XBOX_TEST_CRASH_AFTER=<seconds> (family.c) */
static void *crash_later(void *secs)
{
    sleep((unsigned)(uintptr_t)secs);
    say(RA_LOG_INFO, "RECOMP_XBOX_TEST_CRASH_AFTER: crashing on purpose now");
    log_drain();
    *(volatile int *)(uintptr_t)8 = 0;
    return NULL;
}

/* ---------------------------------------------------------------- settings */
static const char *row_value(const char *key, const char *def)
{
    char full[64];
    const char *v;
    snprintf(full, sizeof(full), "xbox.%s", key);
    v = s_host->setting(s_host, full);
    return v ? v : def;
}

static void set_switch(const char *name, const char *value, const char *row)
{
    char line[320];
    const char *had = getenv(name);
    if (had) {
        snprintf(line, sizeof(line), "settings: %s=%s is set in the environment; it is used instead of xbox.%s", name, had, row);
        say(RA_LOG_INFO, line);
        return;
    }
    if (!value) return;
    setenv(name, value, 1);
    snprintf(line, sizeof(line), "settings: %s=%s (xbox.%s)", name, value, row);
    say(RA_LOG_INFO, line);
}

static void apply_switches(void)
{
    char threads[32];
    const char *filter = row_value("texture_filter", "nearest");
    const char *aniso = strcmp(filter, "aniso8") == 0 ? "8" : strcmp(filter, "aniso16") == 0 ? "16" : NULL;
    set_switch("RECOMP_XBOX_GPU", xbox_renderer_switch(row_value("renderer", XBOX_RENDERER_DEFAULT)), "renderer");
    set_switch("RECOMP_TEX_BILINEAR", strcmp(filter, "bilinear") == 0 ? "1" : NULL, "texture_filter");
    set_switch("RECOMP_TEX_ANISO", aniso, "texture_filter");
    set_switch("RECOMP_VIDEO_WIDESCREEN", strcmp(row_value("widescreen", "0"), "1") == 0 ? "1" : NULL, "widescreen");
    snprintf(threads, sizeof(threads), "%d", atoi(row_value("raster_threads", "0")));
    set_switch("RECOMP_RASTER_THREADS", atoi(threads) > 0 ? threads : NULL, "raster_threads");
    set_switch("RECOMP_APU_HRTF", strcmp(row_value("hrtf", "1"), "0") == 0 ? "0" : NULL, "hrtf");
}

/* The game ends itself through a kernel function of our own: the process goes right after this */
static void last_words(void)
{
    ra_xbox_boot_icall_dump();
    log_drain();
}

/* Who draws (xbox_renderer.h), as in family.c: RecompArch's renderer on the graphics card, the
 * default, unless the player chose software (RECOMP_XBOX_GPU=0); xboxrecomp's software rasteriser
 * also when the graphics card can't be used here (no Vulkan 1.3 driver: the log line says why).
 * Both leave the finished picture in the game's framebuffer in guest memory, so present_hook and
 * the hub see the same either way. (A failure later on hands back to software: nv2a_vk.c.) */
#ifdef RECOMP_XBOX_VULKAN
static int start_gpu(void *unused)
{
    (void)unused;
    if (!nv2a_vk_start((uint8_t *)xbox_GetMemoryOffset())) return 0;
    nv2a_vk_write_back(1);
    return 1;
}
#endif

/* what the toolkit's patches 0021 to 0029 put right: 1 turns it on (nv2a_backend.h) */
extern int nv2a_console_fixes;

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
        say(RA_LOG_INFO, "renderer: software (chosen)");
        return;
    }
    if (got == XBOX_RENDERER_GPU) {
        say(RA_LOG_INFO, "renderer: graphics card (Vulkan)");
        return;
    }
#ifdef RECOMP_XBOX_VULKAN
    snprintf(line, sizeof(line), "renderer: software, the graphics card can't be used here: %s", nv2a_vk_why());
#else
    snprintf(line, sizeof(line), "renderer: software, the graphics card can't be used here: this build has no graphics-card renderer");
#endif
    say(RA_LOG_WARN, line);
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
    s_host = host;
    if (!log_start()) host->log(host, RA_LOG_WARN, "xbox", "its own log lines can't be redirected; they go to standard output");
    /* (no older program kept saves elsewhere on Linux: nothing to copy) */
    if (host->path(host, RA_PATH_SAVES, s_save_dir, sizeof(s_save_dir)) != RA_OK) s_save_dir[0] = 0;
    apply_switches();
    setenv("RECOMP_FB_WINDOW", "1", 1);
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

static int family_start(RaGame *game)
{
    const char *crash = getenv("RECOMP_XBOX_TEST_CRASH_AFTER");
    char folder[4096];
    (void)game;
    xk_host_on_end(last_words);
    xbox_FramebufferSetPresentHook(present_hook, 1);
    choose_renderer();
    xbox_ApuSetMixSink(mix_sink);
    if (s_host->path(s_host, RA_PATH_GAME, folder, sizeof(folder)) == RA_OK && folder[0]) {
        char file[4096 + 32];
        size_t n = strlen(folder);
        while (n > 1 && folder[n - 1] == '/') folder[--n] = 0;
        snprintf(file, sizeof(file), "%s/xbox_kernel.log", folder);
        xbox_KernelSetLogPath(file);
    }
    if (crash && atoi(crash) > 0) {
        pthread_t th;
        if (pthread_create(&th, NULL, crash_later, (void *)(uintptr_t)atoi(crash)) == 0) pthread_detach(th);
    }
    say(RA_LOG_INFO, s_save_dir[0] ? s_save_dir : "saves: xboxrecomp's default folder");
    ra_xbox_boot_run(s_save_dir[0] ? s_save_dir : NULL);   /* (the game; normally never returns) */
    log_drain();
    return RA_OK;
}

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
    kRaXboxSettings, RA_XBOX_SETTING_COUNT,
    family_probe, family_open, family_start, family_pause, family_state,
    NULL,             /* reset: the hub starts the game again (xboxrecomp can't start it over in a process) */
    NULL,             /* apply_settings: every row is read once, at the start */
    family_stop,
    NULL,             /* status */
    NULL,             /* audio_pull: it pushes */
    family_on_crash,
};

RA_FAMILY_EXPORT const RaFamily *ra_family_get(uint32_t host_abi)
{
    return host_abi == RA_FAMILY_ABI ? &s_family : NULL;
}
#endif /* !_WIN32 */
