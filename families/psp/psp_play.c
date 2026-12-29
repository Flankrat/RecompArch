/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Plays a PSP program without a window, for tests: runs a number of frames and writes down what came out.
 *
 *   psp_play PROGRAM MEMORY_STICK DATA FRAMES [log] [press=FROM-TO:BUTTONS(hex)]... [stick=FROM-TO:X,Y]... [shot=FRAME:FILE.ppm]... [wav=FILE] [each=FILE] [clock=now] [keys=FILE] [twice]
 *            [code=LIBRARY] [interpret] [missed=FILE] [speed] [folder=NAME] [whole] [also=NAME]
 *
 * keys=FILE: the player's PSP key file; with it, a game's secure saves are encrypted as on a PSP (families/psp/save_keys.h).
 * The console's clock always starts at the same moment (Nov 14 2023), so that two runs can be compared; clock=now: the PC's time.
 * each=FILE: a line per frame (console time, checksum of the picture and of all sound so far): where do two systems part?
 * code=LIBRARY: the game's compiled code (tools/psp/recompile.py). interpret: it isn't used, but the time is looked at in the same
 * places: both runs must come out the same. missed=FILE: what wasn't compiled, for the next build. speed: how long it took on this PC.
 * folder=NAME: the program is started from PSP/GAME/NAME on the memory stick; whole: with what lies beside it on the PC; also: another name of
 * that folder.
 * twice: starts it a second time after the first has ended. X and Y: -1 to 1. The exit code is 0 when all frames
 * ran or the program ended by itself, 1 when it wasn't started, 3 when an error stopped it. Prints: frames run, how often the picture changed, a checksum of the last picture, sound pairs, how loud. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#include <time.h>
#endif

#include "psp_base.h"

typedef const void* (*get_game)(uint32_t abi);
static const void* open_code(const char* file)
{
#ifdef _WIN32
    HMODULE library = LoadLibraryA(file);
    get_game get = library ? (get_game)(void*)GetProcAddress(library, "recomp_psp_game") : NULL;
#else
    void* library = dlopen(file, RTLD_NOW | RTLD_LOCAL);
    get_game get = library ? (get_game)dlsym(library, "recomp_psp_game") : NULL;
#endif
    return get ? get(1) : NULL;
}
static double seconds(void)
{
#ifdef _WIN32
    LARGE_INTEGER now, each;
    QueryPerformanceCounter(&now); QueryPerformanceFrequency(&each);
    return (double)now.QuadPart / (double)each.QuadPart;
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + 1e-9 * (double)t.tv_nsec;
#endif
}

static uint32_t picture[480 * 272];

static uint64_t hash(const void* p, size_t n, uint64_t h)
{
    const uint8_t* b = (const uint8_t*)p;
    while (n--) h = (h ^ *b++) * 0x100000001B3ull;
    return h;
}
static void write_ppm(const char* name)
{
    FILE* f = fopen(name, "wb");
    int i;
    if (!f) return;
    fprintf(f, "P6\n480 272\n255\n");
    for (i = 0; i < 480 * 272; i++) { const uint8_t c[3] = { (uint8_t)(picture[i] >> 16), (uint8_t)(picture[i] >> 8), (uint8_t)picture[i] }; fwrite(c, 1, 3, f); }
    fclose(f);
}

/* what this thread itself has used of the processor: says the same on a busy PC (pictures are drawn on it too) */
static double used(void)
{
#ifdef _WIN32
    FILETIME a, b, kernel, user;
    GetThreadTimes(GetCurrentThread(), &a, &b, &kernel, &user);
    return 1e-7 * ((double)kernel.dwLowDateTime + (double)user.dwLowDateTime + 4294967296.0 * ((double)kernel.dwHighDateTime + (double)user.dwHighDateTime));
#else
    struct timespec t;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return (double)t.tv_sec + 1e-9 * (double)t.tv_nsec;
#endif
}

static int play(int argc, char** argv)
{
    static int16_t sound[2 * 8192];
    char error[400] = "";
    PspBaseGame game = { 0 };
    FILE *wav = NULL, *each = NULL;
    int frame, i, n, result = 0, loud = 0, frames, changes = 0, first = -1;
    unsigned long long pairs = 0, sound_hash = 0xCBF29CE484222325ull;
    uint64_t last = 0;
    double began, slowest = 0, spent = 0, second = 0, worst = 0, work, worked = 0, hard = 0, hardest = 0;
    int speed = 0, late = 0;
    const char* missed = NULL;
    PspBaseCounts counts;
    if (argc < 5) { printf("usage: psp_play PROGRAM MEMORY_STICK DATA FRAMES ...\n"); return 2; }
    game.program = argv[1]; game.memory_stick = argv[2]; game.data = argv[3];
    frames = atoi(argv[4]);
    game.clock = 1700000000;
    for (i = 5; i < argc; i++)
    {
        if (!strcmp(argv[i], "log")) game.log = 1;
        if (!strcmp(argv[i], "speed")) speed = 1;
        if (!strncmp(argv[i], "folder=", 7)) game.folder = argv[i] + 7;
        if (!strcmp(argv[i], "whole")) game.whole_folder = 1;
        if (!strncmp(argv[i], "also=", 5)) game.also = argv[i] + 5;
        if (!strcmp(argv[i], "interpret")) game.interpret = 1;
        if (!strncmp(argv[i], "missed=", 7)) missed = argv[i] + 7;
        if (!strncmp(argv[i], "code=", 5) && !(game.code = open_code(argv[i] + 5))) { printf("%s can't be used\n", argv[i] + 5); return 2; }
        if (!strcmp(argv[i], "clock=now")) game.clock = 0;
        if (!strncmp(argv[i], "keys=", 5)) game.key_file = argv[i] + 5;     /* the player's PSP key file: encrypted saves */
        if (!strncmp(argv[i], "each=", 5)) each = fopen(argv[i] + 5, "w");
        if (!strncmp(argv[i], "wav=", 4) && (wav = fopen(argv[i] + 4, "wb")) != NULL) fseek(wav, 44, SEEK_SET);
    }
    if (!psp_base_start(&game, error, sizeof error)) { printf("not started: %s\n", error); return 1; }
    for (frame = 0; frame < frames; frame++)
    {
        uint32_t down = 0;
        float stick_x = 0, stick_y = 0;
        for (i = 5; i < argc; i++)
        {
            int a, b; unsigned buttons; float x, y;
            if (sscanf(argv[i], "stick=%d-%d:%f,%f", &a, &b, &x, &y) == 4 && frame >= a && frame < b) { stick_x = x; stick_y = y; }
            if (sscanf(argv[i], "press=%d-%d:%x", &a, &b, &buttons) == 3 && frame >= a && frame < b) down |= buttons;
        }
        psp_base_buttons(down, stick_x, stick_y);
        began = seconds();
        work = used();
        n = psp_base_frame();
        work = used() - work;
        worked += work;
        hard += work;
        began = seconds() - began;
        spent += began;
        if (began > slowest) slowest = began;
        if (began > 1.001 / 60) late++;
        second += began;
        if (frame % 60 == 59) { if (second > worst) worst = second; if (hard > hardest) hardest = hard; second = hard = 0; }
        if (!n)
        {
            const int end = psp_base_end(error, sizeof error);
            printf("%s after frame %d: %s\n", end == PSP_BASE_ENDED ? "ended" : "stopped", frame, error);
            if (end != PSP_BASE_ENDED) result = 3;
            break;
        }
        if (psp_base_picture(picture))
        {
            const uint64_t h = hash(picture, sizeof picture, 0xCBF29CE484222325ull);
            if (h != last) { changes++; last = h; if (first < 0) first = frame; }
        }
        while ((n = psp_base_sound(sound, 8192)) > 0)
        {
            for (i = 0; i < 2 * n; i++) { const int v = sound[i] < 0 ? -sound[i] : sound[i]; if (v > loud) loud = v; }
            if (wav) fwrite(sound, 4, (size_t)n, wav);
            sound_hash = hash(sound, (size_t)n * 4, sound_hash);     /* (one sum over all of it, however it is handed out) */
            pairs += (unsigned long long)n;
        }
        if (each) fprintf(each, "%d %llu %016llx %016llx\n", frame, (unsigned long long)psp_base_time(), (unsigned long long)last, sound_hash);
        for (i = 5; i < argc; i++)
        {
            int at, skip = 0;
            if (sscanf(argv[i], "shot=%d:%n", &at, &skip) == 1 && skip && at == frame) write_ppm(argv[i] + skip);
        }
    }
    printf("frames %d time %.3f s pictures %d first %d last %016llx sound %llu pairs loudest %d hash %016llx\n", frame, (double)psp_base_time() / 1e6, changes, first,
           (unsigned long long)last, pairs, loud, sound_hash);
    psp_base_counts(&counts);
    printf("modules %u compiled %u cycles compiled %llu interpreted %llu (%llu instructions) base functions %llu system calls %llu\n", counts.modules, counts.modules_compiled,
           (unsigned long long)counts.compiled_cycles, (unsigned long long)counts.interpreted_cycles, (unsigned long long)counts.interpreted, (unsigned long long)counts.replaced,
           (unsigned long long)counts.system_calls);
    if (speed) printf("speed: %d frames in %.3f s, %.1f a second, the slowest %.1f ms, %d took longer than on a PSP; the slowest second %.1f a second\n", frame, spent, spent > 0 ? frame / spent : 0.0,
                      slowest * 1000, late, worst > 0 ? 60 / worst : 0.0);
    if (speed) printf("the game's own thread worked %.3f s: %.1f frames a second on a free processor core, %.1f in the hardest second\n", worked, worked > 0 ? frame / worked : 0.0, hardest > 0 ? 60 / hardest : 0.0);
    if (missed) printf("missed: %d places in %s\n", psp_base_missed(missed), missed);
    if (each) fclose(each);
    if (wav)
    {
        const uint32_t bytes = (uint32_t)(4 * pairs);
        uint32_t h[11] = { 0x46464952, 0, 0x45564157, 0x20746D66, 16, 0x00020001, 44100, 176400, 0x00100004, 0x61746164, 0 };
        h[1] = 36 + bytes; h[10] = bytes;
        rewind(wav); fwrite(h, 4, 11, wav); fclose(wav);
    }
    psp_base_stop();
    return result;
}

int main(int argc, char** argv)
{
    int i, result = play(argc, argv);
    for (i = 5; i < argc && !result; i++) if (!strcmp(argv[i], "twice")) result = play(argc, argv);
    return result;
}
