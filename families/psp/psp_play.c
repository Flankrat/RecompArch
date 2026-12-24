/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Plays a PSP program without a window, for tests: runs a number of frames and writes down what came out.
 *
 *   psp_play PROGRAM MEMORY_STICK DATA FRAMES [log] [press=FROM-TO:BUTTONS(hex)]... [stick=FROM-TO:X,Y]... [shot=FRAME:FILE.ppm]... [wav=FILE] [each=FILE] [clock=now] [keys=FILE] [twice]
 *
 * keys=FILE: the player's PSP key file; with it, a game's secure saves are encrypted as on a PSP (families/psp/save_keys.h).
 * The console's clock always starts at the same moment (Nov 14 2023), so that two runs can be compared; clock=now: the PC's time.
 * each=FILE: a line per frame (console time, checksum of the picture and of all sound so far): where do two systems part?
 * twice: starts it a second time after the first has ended. X and Y: -1 to 1. The exit code is 0 when all frames
 * ran or the program ended by itself, 1 when it wasn't started, 3 when an error stopped it. Prints: frames run, how often the picture changed, a checksum of the last picture, sound pairs, how loud. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "psp_base.h"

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

static int play(int argc, char** argv)
{
    static int16_t sound[2 * 8192];
    char error[400] = "";
    PspBaseGame game = { 0 };
    FILE *wav = NULL, *each = NULL;
    int frame, i, n, result = 0, loud = 0, frames, changes = 0, first = -1;
    unsigned long long pairs = 0, sound_hash = 0xCBF29CE484222325ull;
    uint64_t last = 0;
    if (argc < 5) { printf("usage: psp_play PROGRAM MEMORY_STICK DATA FRAMES ...\n"); return 2; }
    game.program = argv[1]; game.memory_stick = argv[2]; game.data = argv[3];
    frames = atoi(argv[4]);
    game.clock = 1700000000;
    for (i = 5; i < argc; i++)
    {
        if (!strcmp(argv[i], "log")) game.log = 1;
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
        if (!psp_base_frame())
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
