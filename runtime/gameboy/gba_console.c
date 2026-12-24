/* SPDX-License-Identifier: GPL-3.0-or-later */
/* gba_console.c: see gba_console.h */
#include "gba_console.h"
#include "gba_exec.h"

#include <mgba/core/core.h>
#include <mgba/core/interface.h>
#include <mgba/core/log.h>
#include <mgba/core/serialize.h>
#include <mgba/internal/arm/arm.h>
#include <mgba/internal/gba/gba.h>
#include <mgba/internal/gba/savedata.h>
#include <mgba-util/audio-buffer.h>
#include <mgba-util/vfs.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(sizeof(mColor) == 4, "mGBA must draw with 32 bits a point");
_Static_assert(GBA_LARGEST_ROM == GBA_SIZE_ROM0, "the largest cartridge");

/* The most one call of run can make: a picture and one line at the highest rate, one sample every 64 cycles */
#define MOST_SOUND ((VIDEO_TOTAL_LENGTH + 2 * VIDEO_HORIZONTAL_LENGTH) / 64 + 64)
#define LARGEST_SAVE (GBA_SIZE_FLASH1M + sizeof(struct GBASavedataRTCBuffer))

struct GbaConsole
{
    struct mCore* core;
    struct GBA* gba;
    GbaExec* x;
    mColor drawn[GBA_WIDTH * GBA_HEIGHT];       /* by mGBA: red in the lowest byte */
    uint32_t shown[GBA_WIDTH * GBA_HEIGHT];
    bool screen_colors;
    uint32_t light[3][256];                     /* a colour's part of light, see make_light */

    struct mAVStream stream;
    int16_t sound[MOST_SOUND * 2];
    size_t pairs;
    uint32_t rate;
    struct mRumbleIntegrator rumble;
    float motor;

    uint8_t kept[LARGEST_SAVE];                 /* the save when its mark last went up */
    uint64_t mark;
};

static void no_log(struct mLogger* l, int category, enum mLogLevel level, const char* format, va_list args)
{
    (void)l, (void)category, (void)level, (void)format, (void)args;
}
static struct mLogger s_logger = { .log = no_log };     /* (without one mGBA prints) */

static GbaConsole* of_stream(struct mAVStream* s) { return (GbaConsole*)((char*)s - offsetof(GbaConsole, stream)); }
static GbaConsole* of_rumble(struct mRumbleIntegrator* r) { return (GbaConsole*)((char*)r - offsetof(GbaConsole, rumble)); }

/* mGBA's sound so far, into ours */
static void take_sound(GbaConsole* g)
{
    struct mAudioBuffer* from = g->core->getAudioBuffer(g->core);
    g->pairs += mAudioBufferRead(from, g->sound + g->pairs * 2, MOST_SOUND - g->pairs);
    if (g->pairs == MOST_SOUND) mAudioBufferClear(from);    /* (nobody fetched it: the newest is left out) */
}
static void on_full(struct mAVStream* s, struct mAudioBuffer* from)
{
    (void)from;
    take_sound(of_stream(s));
}
/* The rates are each other's doubles, so what is already there is repeated or thinned out */
static void on_rate(struct mAVStream* s, unsigned rate)
{
    GbaConsole* g = of_stream(s);
    take_sound(g);
    if (rate > g->rate)
    {
        const size_t times = rate / g->rate;
        size_t to = g->pairs * times < MOST_SOUND ? g->pairs * times : MOST_SOUND;
        g->pairs = to;
        while (to--)    /* (from the end: it grows in place) */
        {
            g->sound[to * 2 + 1] = g->sound[to / times * 2 + 1];
            g->sound[to * 2] = g->sound[to / times * 2];
        }
    }
    else if (rate && rate < g->rate)
    {
        const size_t each = g->rate / rate;
        g->pairs /= each;
        for (size_t i = 0; i < g->pairs; i++) memcpy(&g->sound[i * 2], &g->sound[i * each * 2], 2 * sizeof(int16_t));
    }
    g->rate = rate;
}
static void on_motor(struct mRumbleIntegrator* r, float value) { of_rumble(r)->motor = value; }

/* What the console's screen makes of a value: darker in the middle, and less pure, as each colour lets some of the
 * others through. The figures are RecompArch's own, chosen by eye; `light` holds what each value gives, before mixing */
static void make_light(GbaConsole* g)
{
    for (int c = 0; c < 3; c++)
        for (int v = 0; v < 256; v++) g->light[c][v] = (uint32_t)(65535.0 * pow(v / 255.0, 1.35) + 0.5);
}
static uint32_t on_screen(const GbaConsole* g, uint32_t red, uint32_t green, uint32_t blue)
{
    const uint32_t r = g->light[0][red], gr = g->light[1][green], b = g->light[2][blue];
    const uint32_t out_r = (r * 208 + gr * 40 + b * 8) >> 16, out_g = (r * 20 + gr * 200 + b * 36) >> 16,
                   out_b = (r * 28 + gr * 40 + b * 188) >> 16;
    return out_r << 16 | out_g << 8 | out_b;
}

static void show(GbaConsole* g)
{
    for (size_t i = 0; i < GBA_WIDTH * GBA_HEIGHT; i++)
    {
        const uint32_t p = g->drawn[i], r = p & 0xFF, gr = p >> 8 & 0xFF, b = p >> 16 & 0xFF;
        g->shown[i] = 0xFF000000u | (g->screen_colors ? on_screen(g, r, gr, b) : r << 16 | gr << 8 | b);
    }
}

/* Where the save is: mGBA works in a file in memory, whatever kind the cartridge turns out to have */
static struct VFile* save_file(const GbaConsole* g) { return g->gba->memory.savedata.vf; }

GbaConsole* gba_console_new(const uint8_t* rom, size_t size, const GbaGame* code, const char** why)
{
    *why = NULL;
    if (size < 0xC0) *why = "This file is too small to be a Game Boy Advance game.";
    else if (size > GBA_LARGEST_ROM) *why = "This file is too big to be a Game Boy Advance game (more than 32 MB).";
    else if (rom[0xB2] != 0x96)
        *why = "This isn't a Game Boy Advance game: the mark every one has in its header is missing. Is the file damaged or packed?";
    if (*why) return NULL;

    GbaConsole* g = (GbaConsole*)calloc(1, sizeof *g);
    struct mCore* core = g ? mCoreCreate(mPLATFORM_GBA) : NULL;
    if (!core || !core->init(core))
    {
        if (core) free(core);
        free(g);
        *why = "There isn't enough memory to start the game.";
        return NULL;
    }
    mLogSetDefaultLogger(&s_logger);
    g->core = core;
    g->gba = (struct GBA*)core->board;
    make_light(g);
    mCoreInitConfig(core, "recomparch");
    /* (no console file, also none that lies about: with useBios mGBA would look for one in its own folder) */
    mCoreConfigSetIntValue(&core->config, "useBios", 0);
    mCoreConfigSetIntValue(&core->config, "skipBios", 1);
    mCoreConfigSetIntValue(&core->config, "volume", GBA_AUDIO_VOLUME_MAX);
    mCoreConfigSetValue(&core->config, "idleOptimization", "detect");   /* as hw/gba_core.cpp and recomparch_gba_test set it */
    /* (not mCoreLoadConfig: that reads the settings of an mGBA the player has installed on top, its useBios with them) */
    mCoreLoadForeignConfig(core, &core->config);

    struct VFile* file = VFileFromConstMemory(rom, size);
    if (!file || !core->loadROM(core, file))
    {
        if (file && g->gba->romVf != file && g->gba->mbVf != file) file->close(file);
        gba_console_free(g);
        *why = "This Game Boy Advance game can't be started: the file is damaged, or there isn't enough memory.";
        return NULL;
    }
    core->loadSave(core, VFileMemChunk(NULL, 0));
    memset(g->kept, 0xFF, sizeof g->kept);
    core->setVideoBuffer(core, g->drawn, GBA_WIDTH);
    core->setAudioBufferSize(core, 1024);       /* (when on_full is called; mGBA has room for twice that) */
    g->rate = core->audioSampleRate(core);
    g->stream.audioRateChanged = on_rate;
    g->stream.postAudioBuffer = on_full;
    core->setAVStream(core, &g->stream);
    mRumbleIntegratorInit(&g->rumble);
    g->rumble.setRumble = on_motor;
    core->setPeripheral(core, mPERIPH_RUMBLE, &g->rumble.d);
    core->reset(core);
    g->x = GbaExec_Create(g->gba, code, why);
    if (!g->x)
    {
        /* (the code is another file's: played without it) */
        const char* gone = NULL;
        g->x = GbaExec_Create(g->gba, NULL, &gone);
    }
    if (!g->x)
    {
        gba_console_free(g);
        *why = "There isn't enough memory to start the game.";
        return NULL;
    }
    show(g);
    return g;
}

void gba_console_free(GbaConsole* g)
{
    if (!g) return;
    GbaExec_Destroy(g->x);
    mCoreConfigDeinit(&g->core->config);
    g->core->deinit(g->core);
    free(g);
}

void gba_console_run(GbaConsole* g, unsigned pads)
{
    g->pairs = 0;       /* (what nobody fetched is let go, also what mGBA still holds of it) */
    mAudioBufferClear(g->core->getAudioBuffer(g->core));
    g->motor = 0;
    g->core->setKeys(g->core, pads & 0x3FF);
    /* as mGBA runs a picture (_GBACoreRunFrame), with compiled code; the time limit is for a game that switches the picture's
     * own clock about: it must come back all the same */
    const uint32_t picture = g->gba->video.frameCounter;
    const uint32_t start = (uint32_t)mTimingCurrentTime(&g->gba->timing);
    while ((uint32_t)g->gba->video.frameCounter == picture &&
           (uint32_t)mTimingCurrentTime(&g->gba->timing) - start < VIDEO_TOTAL_LENGTH + VIDEO_HORIZONTAL_LENGTH)
        GbaExec_RunLoop(g->x);
    show(g);
}

const uint32_t* gba_console_picture(const GbaConsole* g) { return g->shown; }
size_t gba_console_sound(GbaConsole* g, const int16_t** samples)
{
    take_sound(g);
    const size_t n = g->pairs;
    g->pairs = 0;       /* (the samples stay where they are until the next run) */
    *samples = g->sound;
    return n;
}
uint32_t gba_console_sound_rate(const GbaConsole* g) { return g->rate; }
double gba_console_rate(void) { return (double)GBA_ARM7TDMI_FREQUENCY / VIDEO_TOTAL_LENGTH; }
double gba_console_rumble(const GbaConsole* g) { return g->motor; }
void gba_console_screen_colors(GbaConsole* g, bool on)
{
    g->screen_colors = on;
    show(g);
}

static void restart(GbaConsole* g)
{
    g->core->reset(g->core);
    GbaExec_RomChanged(g->x);   /* (compared again before compiled code goes on) */
    mAudioBufferClear(g->core->getAudioBuffer(g->core));
    g->pairs = 0;
    g->motor = 0;
}
void gba_console_reset(GbaConsole* g) { restart(g); }

size_t gba_console_save_size(const GbaConsole* g)
{
    struct VFile* f = save_file(g);
    const ssize_t n = f ? f->size(f) : 0;
    return n < 0 ? 0 : (size_t)n;
}

size_t gba_console_save_read(GbaConsole* g, uint8_t* out, size_t size)
{
    struct GBASavedata* s = &g->gba->memory.savedata;
    if (s->data) GBASavedataRTCWrite(s);        /* (a cartridge's clock; else mGBA adds it some pictures after a change) */
    struct VFile* f = save_file(g);
    if (!f || f->seek(f, 0, SEEK_SET) != 0) return 0;
    const ssize_t n = f->read(f, out, size);
    return n < 0 ? 0 : (size_t)n;
}

bool gba_console_save_write(GbaConsole* g, const uint8_t* data, size_t size)
{
    /* (nothing larger exists; what is longer isn't this cartridge's, nor are its next bytes a clock's, and mGBA would carry them along) */
    if (size > LARGEST_SAVE) size = GBA_SIZE_FLASH1M;
    static const size_t kinds[] = { GBA_SIZE_EEPROM512, GBA_SIZE_EEPROM, GBA_SIZE_SRAM, GBA_SIZE_FLASH512, GBA_SIZE_FLASH1M };
    const size_t clock = sizeof(struct GBASavedataRTCBuffer);
    size_t whole = GBA_SIZE_FLASH1M;
    for (size_t i = sizeof kinds / sizeof *kinds; i-- > 0;)
    {
        if (size == kinds[i] + clock) { whole = size; break; }  /* a clock's bytes behind it */
        if (size <= kinds[i]) whole = kinds[i];
    }
    /* A file cut short: mGBA fills some kinds up with 0, which a game takes for something it wrote */
    if (size > whole) size = whole;
    uint8_t* all = (uint8_t*)malloc(whole);
    if (!all) return false;
    memset(all, 0xFF, whole);
    if (size) memcpy(all, data, size);
    struct VFile* f = VFileMemChunk(all, whole);
    if (f)
    {
        g->core->loadSave(g->core, f);
        memset(g->kept, 0xFF, sizeof g->kept);
        memcpy(g->kept, all, whole);
        g->mark++;
        restart(g);
        /* (a cartridge mGBA knows by its code has its memory by now, made as large as it should be with 0) */
        struct GBASavedata* s = &g->gba->memory.savedata;
        const size_t n = s->type == GBA_SAVEDATA_AUTODETECT ? 0 : GBASavedataSize(s);
        if (s->data && n > whole) memset(s->data + whole, 0xFF, n - whole);
    }
    free(all);
    return f != NULL;
}

uint64_t gba_console_save_mark(GbaConsole* g)
{
    struct GBASavedata* s = &g->gba->memory.savedata;
    /* (the bytes are looked at, not mGBA's own "dirty": that one is also set when nothing changed. Unused memory is FF here and
     * there, so a cartridge whose kind has just shown itself still compares equal) */
    const size_t n = GBASavedataSize(s);
    if (s->data && s->type != GBA_SAVEDATA_AUTODETECT && n <= sizeof g->kept && memcmp(s->data, g->kept, n))
    {
        memcpy(g->kept, s->data, n);
        g->mark++;
    }
    return g->mark;
}

RetroCounts gba_console_counts(const GbaConsole* g)
{
    const GbaStats* s = GbaExec_Stats(g->x);
    return (RetroCounts){ .compiled = s->compiled, .missed_rom = s->interp_rom, .missed_ram = s->interp_ram,
                          .events = s->handed + s->interp_bios };
}
RetroCode* gba_console_code(GbaConsole* g) { return GbaExec_Code(g->x); }

uint64_t gba_console_state_sum(GbaConsole* g)
{
    const size_t size = g->core->stateSize(g->core);
    uint8_t* state = (uint8_t*)calloc(1, size);
    uint64_t sum = 14695981039346656037ull;
    if (state && g->core->saveState(g->core, state))
        for (size_t i = 0; i < size; i++) sum = (sum ^ state[i]) * 0x100000001B3ull;
    free(state);
    return sum;
}
