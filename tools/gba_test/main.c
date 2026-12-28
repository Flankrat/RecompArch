/* SPDX-License-Identifier: GPL-3.0-or-later */
/* recomparch_gba_test: recompiled Game Boy Advance code against mGBA, instruction by instruction.
 *
 * Every program runs on two Advances side by side: one with the recompiled code
 * (runtime/gameboy/gba_exec.c), one with nothing but mGBA's own processor loop (ARMRun). It runs twice:
 *   every   the compiled code stops after EVERY instruction. Both processors must then be equal: all
 *           registers and modes, what was read ahead, the clock, the costs of the next fetch.
 *   run     the code as the program uses it, compared wherever it comes back to the loop, after
 *           the reference has done exactly as many instructions.
 * In both, the whole console (mGBA's save state: all memory, picture and sound units, timers, cartridge)
 * must be byte-equal at every picture and every few thousand instructions, and every picture and all
 * sound must be equal. (One exception on purpose: reference_step below.) No console file is used: both run mGBA's replacement for the system calls.
 *
 * A third run changes one instruction of the ROM and puts it back, again and again, as a cheat does: compiled code must notice.
 *
 * A program that listens to the link cable is sent a GameCube's commands, the same to both.
 *
 * Usage: recomparch_gba_test [--roms <folder>] [--instructions N] [--only text] [--keys]
 *            [--pictures <folder>] [--missed <folder>] [--speed] [--force-fault]
 *   --keys         press random buttons (the same on both)
 *   --pictures     write each program's last picture there (.ppm)
 *   --missed       write each program's list of code that ran uncompiled (<folder>/<name>.txt)
 *   --speed        then time compiled code and the interpreter alone, without comparing
 *   --force-fault  spoil one register once: the test must fail (checks the test itself)
 * Exit code: 0 when everything was equal. */
#include "gba_exec.h"
#include "gba_test.h"

#include <mgba/core/core.h>
#include <mgba/core/log.h>
#include <mgba/internal/arm/arm.h>
#include <mgba/internal/arm/macros.h>
#include <mgba/internal/gba/gba.h>
#include <mgba/internal/gba/io.h>
#include <mgba/internal/gba/memory.h>
#include <mgba/internal/gba/savedata.h>
#include <mgba/internal/gba/serialize.h>
#include <mgba/internal/gba/sio.h>
#include <mgba-util/audio-buffer.h>
#include <mgba-util/vfs.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef GBA_TEST_ROMS
#define GBA_TEST_ROMS "roms"
#endif
#define WIDTH 240
#define HEIGHT 160
#define ASLEEP_PICTURES 120 /* a program that is done may sleep for good, and then no instruction ever comes */

typedef struct Side
{
    struct mCore* core;
    struct GBA* gba;
    struct ARMCore* cpu;
    mColor* pixels;
    uint64_t sound, samples;    /* a running hash of every sample, and how many */
    struct GBASerializedState* state;
    struct GBASIODriver cable;  /* a GameCube's end of the link cable, as in hw/gba_core.cpp */
    void (*events)(struct ARMCore* cpu);    /* mGBA's own */
} Side;

static bool s_left_asleep;      /* reference_events below */

typedef struct Run
{
    Side a, b;                  /* a: compiled code, b: the reference */
    GbaExec* x;
    const char* title;
    uint64_t steps, pictures;
    bool failed;
    uint32_t sent;              /* over the link cable */
    uint64_t commands;
} Run;

static void no_log(struct mLogger* l, int category, enum mLogLevel level, const char* format, va_list args) {}
static struct mLogger s_logger = { .log = no_log };

static bool cable_init(struct GBASIODriver* d) { return true; }
static void cable_nothing(struct GBASIODriver* d) {}
static void cable_mode(struct GBASIODriver* d, enum GBASIOMode mode) {}
static bool cable_handles(struct GBASIODriver* d, enum GBASIOMode mode) { return mode == GBA_SIO_JOYBUS; }
static int cable_devices(struct GBASIODriver* d) { return 1; }

static bool side_init(Side* s, uint8_t* rom, size_t size)
{
    memset(s, 0, sizeof *s);
    s->core = mCoreCreate(mPLATFORM_GBA);
    if (!s->core) return false;
    s->core->init(s->core);
    mCoreInitConfig(s->core, "recomparch");
    mCoreConfigSetIntValue(&s->core->config, "useBios", 0);
    mCoreConfigSetIntValue(&s->core->config, "skipBios", 1);
    mCoreConfigSetIntValue(&s->core->config, "volume", 0x100);
    mCoreConfigSetValue(&s->core->config, "idleOptimization", "detect");    /* as the program sets it (hw/gba_core.cpp) */
    mCoreLoadForeignConfig(s->core, &s->core->config);      /* (mCoreLoadConfig would read an installed mGBA's settings too) */
    /* (without this the file's own size decides, and the program could be compared with itself on the wrong ROM) */
    if (!s->core->loadROM(s->core, VFileFromConstMemory(rom, size))) return false;
    s->pixels = calloc(WIDTH * HEIGHT, sizeof *s->pixels);
    s->core->setVideoBuffer(s->core, s->pixels, WIDTH);
    s->core->setAudioBufferSize(s->core, 2048);
    s->core->rtc.override = RTC_FIXED;          /* the cartridge's clock: the same moment on both */
    s->core->rtc.value = 1000000000000ll;
    s->core->reset(s->core);
    s->gba = s->core->board;
    s->cpu = s->core->cpu;
    s->cable = (struct GBASIODriver){ .init = cable_init, .deinit = cable_nothing, .reset = cable_nothing, .setMode = cable_mode,
                                      .handlesMode = cable_handles, .connectedDevices = cable_devices };
    GBASIOSetDriver(&s->gba->sio, &s->cable);
    s->sound = 14695981039346656037ull;
    s->state = calloc(1, sizeof *s->state);
    return true;
}

static void side_free(Side* s)
{
    if (!s->core) return;
    mCoreConfigDeinit(&s->core->config);
    s->core->deinit(s->core);
    free(s->pixels);
    free(s->state);
}

static void side_listen(Side* s)
{
    int16_t samples[2048 * 2];
    struct mAudioBuffer* b = s->core->getAudioBuffer(s->core);
    size_t n;
    while ((n = mAudioBufferRead(b, samples, 2048)) > 0)
    {
        for (size_t i = 0; i < n * 2; i++) s->sound = (s->sound ^ (uint16_t)samples[i]) * 0x100000001B3ull;
        s->samples += n;
    }
}

/* Is it asleep with nothing switched on that could wake it? mGBA's processEvents then comes back after each event, with the
 * clock already at the next one; else it stays inside until an interrupt or a picture's end. */
static bool sleeps(const struct ARMCore* cpu)
{
    const struct GBA* gba = (const struct GBA*)cpu->master;
    return cpu->halted && !(gba->memory.io[GBA_REG(IME)] && gba->memory.io[GBA_REG(IE)]);
}

/* What is due on the compiled side, up to one event if it sleeps like that */
static void due_events(Side* s)
{
    while (s->cpu->cycles >= s->cpu->nextEvent)
    {
        s->events(s->cpu);
        if (sleeps(s->cpu)) break;
    }
}

/* The same for the reference: ARMRun has its own loop, "while the clock is at the next event", which would never end in that
 * sleep. So it is shown a clock one short of the event, and reference_step puts the right one back. */
static void (*s_mgba_events)(struct ARMCore* cpu);
static void reference_events(struct ARMCore* cpu)
{
    s_mgba_events(cpu);
    if (!sleeps(cpu) || cpu->cycles != cpu->nextEvent) return;
    cpu->cycles--;
    s_left_asleep = true;
}

/* One instruction by mGBA's own loop. The one place where compiled code differs on purpose (gba_exec.c): C after
 * MULS and MLAS stays as it was. */
static void reference_one(struct ARMCore* cpu)
{
    const uint32_t opcode = cpu->prefetch[0];
    if (cpu->executionMode == MODE_ARM && (opcode & 0x0FD000F0) == 0x00100090 && opcode >> 28 != 0xF)
    {
        const unsigned carry = cpu->cpsr.c, mode = cpu->cpsr.priv;
        const uint32_t next = (uint32_t)cpu->gprs[ARM_PC] + WORD_SIZE_ARM;
        ARMRun(cpu);
        if (cpu->cpsr.priv == mode && (uint32_t)cpu->gprs[ARM_PC] == next) cpu->cpsr.c = carry;
        else cpu->spsr.c = cpu->cpsr.c = carry;     /* (an interrupt came at once: it goes in with the flags as they were) */
        return;
    }
    ARMRun(cpu);
}

static void reference_step(struct ARMCore* cpu)
{
    s_left_asleep = false;
    reference_one(cpu);
    if (s_left_asleep) cpu->cycles++;
}

static void show(const char* who, const struct ARMCore* c)
{
    printf("    %-9s", who);
    for (int i = 0; i < 16; i++) printf(" %08x", (unsigned)c->gprs[i]);
    printf("\n              cpsr %08x spsr %08x cycles %d of %d halted %d ahead %08x %08x costs %u %u %u %u\n", (unsigned)c->cpsr.packed,
           (unsigned)c->spsr.packed, c->cycles, c->nextEvent, c->halted, (unsigned)c->prefetch[0], (unsigned)c->prefetch[1],
           c->memory.activeSeqCycles32, c->memory.activeSeqCycles16, c->memory.activeNonseqCycles32, c->memory.activeNonseqCycles16);
}

static void fail(Run* r, const char* what)
{
    if (r->failed) return;
    r->failed = true;
    printf("  %s: %s differs after instruction %llu\n", r->title, what, (unsigned long long)r->steps);
    show("compiled", r->a.cpu);
    show("mGBA", r->b.cpu);
}

static void compare_cpu(Run* r)
{
    const struct ARMCore *a = r->a.cpu, *b = r->b.cpu;
    const struct GBA *g = r->a.gba, *h = r->b.gba;
    if (memcmp(a->gprs, b->gprs, sizeof a->gprs)) fail(r, "a register");
    else if (a->cpsr.packed != b->cpsr.packed || a->spsr.packed != b->spsr.packed) fail(r, "a flag");
    else if (a->cycles != b->cycles || a->nextEvent != b->nextEvent || g->timing.masterCycles != h->timing.masterCycles) fail(r, "the clock");
    else if (a->prefetch[0] != b->prefetch[0] || a->prefetch[1] != b->prefetch[1]) fail(r, "what was read ahead");
    else if (a->halted != b->halted || a->executionMode != b->executionMode || a->privilegeMode != b->privilegeMode ||
             memcmp(a->bankedRegisters, b->bankedRegisters, sizeof a->bankedRegisters) || memcmp(a->bankedSPSRs, b->bankedSPSRs, sizeof a->bankedSPSRs))
        fail(r, "the processor's mode");
    else if (a->memory.activeMask != b->memory.activeMask || a->memory.activeSeqCycles32 != b->memory.activeSeqCycles32 ||
             a->memory.activeSeqCycles16 != b->memory.activeSeqCycles16 || a->memory.activeNonseqCycles32 != b->memory.activeNonseqCycles32 ||
             a->memory.activeNonseqCycles16 != b->memory.activeNonseqCycles16)
        fail(r, "where the code is, or what fetching costs");
    else if (g->memory.lastPrefetchedPc != h->memory.lastPrefetchedPc || g->memory.activeRegion != h->memory.activeRegion ||
             g->memory.biosPrefetch != h->memory.biosPrefetch || g->bus != h->bus || g->dmaPC != h->dmaPC || g->lastJump != h->lastJump ||
             g->haltPending != h->haltPending || g->idleLoop != h->idleLoop || g->idleDetectionStep != h->idleDetectionStep ||
             g->idleDetectionFailures != h->idleDetectionFailures)
        fail(r, "what the memory remembers");
}

static void compare_state(Run* r)
{
    /* (the save isn't part of mGBA's state) */
    const struct GBASavedata *p = &r->a.gba->memory.savedata, *q = &r->b.gba->memory.savedata;
    if (p->type != q->type) fail(r, "the save's kind");
    else if (p->data && q->data && memcmp(p->data, q->data, GBASavedataSize(p))) fail(r, "what is saved");
    r->a.core->saveState(r->a.core, r->a.state);
    r->b.core->saveState(r->b.core, r->b.state);
    if (!memcmp(r->a.state, r->b.state, sizeof *r->a.state)) return;
    const uint8_t *a = (const uint8_t*)r->a.state, *b = (const uint8_t*)r->b.state;
    size_t at = 0;
    while (a[at] == b[at]) at++;
    char what[64];
    snprintf(what, sizeof what, "the console's state (byte %zx)", at);
    fail(r, what);
}

static void compare_picture(Run* r)
{
    r->pictures++;
    if (memcmp(r->a.pixels, r->b.pixels, WIDTH * HEIGHT * sizeof(mColor))) fail(r, "the picture");
    side_listen(&r->a);
    side_listen(&r->b);
    if (r->a.sound != r->b.sound || r->a.samples != r->b.samples) fail(r, "the sound");
    compare_state(r);
}

static uint32_t next_random(uint32_t* s)
{
    *s ^= *s << 13;
    *s ^= *s >> 17;
    *s ^= *s << 5;
    return *s;
}

/* What a GameCube game does over the link cable, for a program that listens: send a word, fetch the program's answer,
 * ask for the status. Both Advances must say the same, and the answer must be the one make_tests.py's program works out. */
static void talk(Run* r, uint32_t* seed)
{
    if (r->b.gba->sio.mode != GBA_SIO_JOYBUS) return;
    static const enum GBASIOJOYCommand order[3] = { JOY_RECV, JOY_TRANS, JOY_POLL };
    const enum GBASIOJOYCommand command = order[r->commands % 3];
    if (command == JOY_RECV) r->sent = next_random(seed);
    uint8_t a[8] = { (uint8_t)r->sent, (uint8_t)(r->sent >> 8), (uint8_t)(r->sent >> 16), (uint8_t)(r->sent >> 24) }, b[8];
    memcpy(b, a, sizeof b);
    const int n = GBASIOJOYSendCommand(&r->a.cable, command, a), m = GBASIOJOYSendCommand(&r->b.cable, command, b);
    if (n != m || memcmp(a, b, sizeof a)) fail(r, "what comes over the link cable");
    const uint32_t mixed = r->sent ^ 0x5A, answer = a[0] | (uint32_t)a[1] << 8 | (uint32_t)a[2] << 16 | (uint32_t)a[3] << 24;
    if (command == JOY_TRANS && answer != (mixed >> 8 | mixed << 24)) fail(r, "the answer over the link cable from the right one, which");
    r->commands++;
}

/* An instruction every program of ours runs again and again: add r11, r11, #1 (random ones) or add r4, r4, #1 -> its place, 0: none */
static uint32_t counter_in(const uint8_t* rom, size_t size)
{
    for (size_t at = 0xC0; at + 4 <= size; at += 4)
    {
        const uint32_t w = rom[at] | (uint32_t)rom[at + 1] << 8 | (uint32_t)rom[at + 2] << 16 | (uint32_t)rom[at + 3] << 24;
        if (w == 0xE28BB001 || w == 0xE2844001) return (uint32_t)at;
    }
    return 0;
}

/* It adds 2 for some pictures, then 1 again */
static void change_rom(Run* r, uint32_t place)
{
    const uint32_t phase = (uint32_t)(r->pictures % 4);
    if (phase != 1 && phase != 3) return;
    uint32_t w;
    LOAD_32(w, place, r->a.gba->memory.rom);
    w = (w & ~3u) | (phase == 1 ? 2 : 1);
    GBAPatch32(r->a.cpu, GBA_BASE_ROM0 + place, (int32_t)w, NULL);
    GBAPatch32(r->b.cpu, GBA_BASE_ROM0 + place, (int32_t)w, NULL);
}

/* When code is taken, with a ROM mGBA has changed already (the cartridge's clock does), and when it isn't */
static bool check_create(Side* s, const GbaGame* game, uint32_t place, const char* title)
{
    const char* wrong = NULL;
    GbaGame other = *game;
    GbaExec* x;
    other.rom_crc32 ^= 1;
    if ((x = GbaExec_Create(s->gba, &other, NULL))) wrong = "code with another checksum is taken";
    GbaExec_Destroy(x);
    int8_t old;
    int32_t code;
    GBAPatch8(s->cpu, GBA_BASE_ROM0 + 0xA0, 'X', &old);                 /* (its title: no code) */
    x = GbaExec_Create(s->gba, game, NULL);
    if (!x) wrong = "the code is refused because the ROM's data changed";
    else if (GbaExec_RomIsOther(x)) wrong = "the ROM's data taken for code";
    GbaExec_Destroy(x);
    LOAD_32(code, place, s->gba->memory.rom);
    GBAPatch32(s->cpu, GBA_BASE_ROM0 + place, code + 1, NULL);
    x = GbaExec_Create(s->gba, game, NULL);
    if (!x) wrong = "the code is refused because the ROM was patched before";
    else if (!GbaExec_RomIsOther(x)) wrong = "a patched ROM isn't noticed at the start";
    else
    {
        GBAPatch32(s->cpu, GBA_BASE_ROM0 + place, code, NULL);
        GbaExec_RomChanged(x);
        if (GbaExec_RomIsOther(x)) wrong = "the old ROM isn't taken back";
    }
    GbaExec_Destroy(x);
    GBAPatch8(s->cpu, GBA_BASE_ROM0 + 0xA0, old, NULL);
    if (wrong) printf("FAIL %s: %s\n", title, wrong);
    return !wrong;
}

static uint8_t* read_file(const char* folder, const char* name, size_t* size)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", folder, name);
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *size = (size_t)ftell(f);
    rewind(f);
    uint8_t* p = malloc(*size);
    if (p && fread(p, 1, *size, f) != *size) { free(p); p = NULL; }
    fclose(f);
    return p;
}

static double seconds(void)
{
    struct timespec t;
    timespec_get(&t, TIME_UTC);
    return (double)t.tv_sec + t.tv_nsec / 1e9;
}

static double time_run(uint8_t* rom, size_t size, const GbaGame* code, bool own_loop, int pictures)
{
    Side s;
    if (!side_init(&s, rom, size)) return 0;
    GbaExec* x = GbaExec_Create(s.gba, code, NULL);
    const double t = seconds();
    const int last = s.gba->video.frameCounter + pictures;
    while (s.gba->video.frameCounter < last)
        if (own_loop) ARMRunLoop(s.cpu);
        else GbaExec_RunLoop(x);
    const double took = seconds() - t;
    GbaExec_Destroy(x);
    side_free(&s);
    return pictures / took;
}

static void write_picture(const Side* s, const char* folder, const char* name)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s.ppm", folder, name);
    FILE* f = fopen(path, "wb");
    if (!f) { printf("  can't write %s\n", path); return; }
    fprintf(f, "P6 %d %d 255\n", WIDTH, HEIGHT);
    for (int i = 0; i < WIDTH * HEIGHT; i++)
    {
        const uint32_t p = s->pixels[i];
        const uint8_t rgb[3] = { (uint8_t)p, (uint8_t)(p >> 8), (uint8_t)(p >> 16) };
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
}

int main(int argc, char** argv)
{
    const char *roms = GBA_TEST_ROMS, *only = NULL, *missed_dir = NULL, *pictures_dir = NULL;
    uint64_t instructions = 400000;
    bool speed = false, fault = false, keys = false;
    for (int i = 1; i < argc; i++)
    {
        const char* v = i + 1 < argc ? argv[i + 1] : "";
        if (!strcmp(argv[i], "--roms")) roms = v, i++;
        else if (!strcmp(argv[i], "--instructions")) instructions = strtoull(v, NULL, 10), i++;
        else if (!strcmp(argv[i], "--only")) only = v, i++;
        else if (!strcmp(argv[i], "--missed")) missed_dir = v, i++;
        else if (!strcmp(argv[i], "--pictures")) pictures_dir = v, i++;
        else if (!strcmp(argv[i], "--keys")) keys = true;
        else if (!strcmp(argv[i], "--speed")) speed = true;
        else if (!strcmp(argv[i], "--force-fault")) fault = true;
        else { printf("unknown option %s\n", argv[i]); return 2; }
    }
    mLogSetDefaultLogger(&s_logger);
    int ran = 0, bad = 0;
    uint64_t total = 0;
    GbaStats sum = { 0 };
    for (const GbaTestGame* g = g_games; g->title; g++)
    {
        if (only && !strstr(g->title, only)) continue;
        size_t size = 0;
        uint8_t* rom = read_file(roms, g->file, &size);
        if (!rom) { printf("  %s: can't read %s/%s\n", g->title, roms, g->file); bad++; continue; }
        char name[256];
        snprintf(name, sizeof name, "%.*s", (int)(strlen(g->file) - 4), g->file);
        const uint32_t counter = counter_in(rom, size);
        enum { CHANGED = -1 };
        for (int every = 1; every >= (counter ? CHANGED : 0); every--)
        {
            static Run r;
            memset(&r, 0, sizeof r);
            r.title = g->title;
            const char* why = "mGBA can't load it";
            if (side_init(&r.a, rom, size) && side_init(&r.b, rom, size)) r.x = GbaExec_Create(r.a.gba, every > 0 ? g->every() : g->code(), &why);
            if (!r.x) { printf("  %s: %s\n", g->title, why); return 1; }
            r.a.events = r.b.events = s_mgba_events = r.b.cpu->irqh.processEvents;
            r.b.cpu->irqh.processEvents = reference_events;
            uint64_t compare_at = 5000, talk_at = 5000, awake = 0;
            uint32_t seed = 0x2545F491;
            int picture = r.a.gba->video.frameCounter;
            bool spoil = fault;
            uint64_t changes = 0, compiled_since = 0;
            while (r.steps < instructions && r.pictures - awake < ASLEEP_PICTURES && !r.failed)
            {
                const uint32_t n = GbaExec_RunSome(r.x);
                due_events(&r.a);
                if (spoil && r.steps > 5000 && GbaExec_Stats(r.x)->compiled > 5000)
                {
                    r.a.cpu->gprs[4] ^= 1;
                    spoil = false;
                }
                /* (the clock first, as in the loop: right after the start it has something to do) */
                if (!n) due_events(&r.b);
                else awake = r.pictures;
                for (uint32_t k = 0; k < n; k++) reference_step(r.b.cpu);
                r.steps += n;
                compare_cpu(&r);
                if (r.failed) break;
                if (r.a.gba->video.frameCounter != picture)
                {
                    picture = r.a.gba->video.frameCounter;
                    compare_picture(&r);
                    if (every == CHANGED)
                    {
                        const bool was = GbaExec_RomIsOther(r.x);
                        const uint64_t compiled = GbaExec_Stats(r.x)->compiled;
                        if (was && compiled != compiled_since) fail(&r, "nothing: compiled code ran with a changed ROM, which");
                        change_rom(&r, counter);
                        changes += was && r.pictures % 4 == 3;
                        compiled_since = compiled;
                    }
                    if (keys && r.pictures % 7 == 0)
                    {
                        const uint32_t pressed = next_random(&seed) & next_random(&seed) & 0x3FF;
                        r.a.core->setKeys(r.a.core, pressed);
                        r.b.core->setKeys(r.b.core, pressed);
                    }
                }
                else if (r.steps >= compare_at) compare_state(&r), compare_at = r.steps + 5000;
                if (r.steps >= talk_at) talk(&r, &seed), talk_at = r.steps + 500 + next_random(&seed) % 1500;
            }
            if (!r.failed) compare_state(&r);
            const GbaStats* s = GbaExec_Stats(r.x);
            if (!r.failed && every == CHANGED && r.pictures > 3 && !changes) fail(&r, "nothing: the ROM wasn't changed often enough, which");
            /* (a run without any compiled code compares mGBA with itself: that is no test) */
            if (!r.failed && !s->compiled) fail(&r, "nothing: no compiled code ran, which");
            if (!r.failed && !strcmp(g->title, "link") && r.commands < 10) fail(&r, "nothing: the program didn't listen to the cable, which");
            if (r.commands) printf("     %llu commands over the link cable\n", (unsigned long long)r.commands);
            const double all = (double)(s->compiled + s->handed + s->interp_rom + s->interp_ram + s->interp_bios) + 1e-9;
            printf("%s %s, %s: %llu instructions, %llu pictures; compiled %.2f %%, handed over %.2f %%, RAM code %.2f %%, system %.2f %%, "
                   "not found %.2f %% (%u places); %.1f instructions a stay\n",
                   r.failed ? "FAIL" : "same", g->title, every > 0 ? "every" : every ? "changed ROM" : "run", (unsigned long long)r.steps, (unsigned long long)r.pictures,
                   100 * s->compiled / all, 100 * s->handed / all, 100 * s->interp_ram / all, 100 * s->interp_bios / all, 100 * s->interp_rom / all,
                   retro_code_missed_count(GbaExec_Code(r.x)), (double)(s->compiled + s->handed) / ((double)s->entered + 1e-9));
            bad += r.failed;
            total += r.steps;
            if (!every)
            {
                sum.compiled += s->compiled;
                sum.handed += s->handed;
                sum.interp_rom += s->interp_rom;
                sum.interp_ram += s->interp_ram;
                sum.interp_bios += s->interp_bios;
                if (pictures_dir) write_picture(&r.a, pictures_dir, name);
                if (missed_dir)
                {
                    char path[1024];
                    snprintf(path, sizeof path, "%s/%s.txt", missed_dir, name);
                    if (retro_code_write_missed(GbaExec_Code(r.x), path) < 0) printf("  can't write %s\n", path);
                }
                if (speed && !r.failed)
                {
                    const double c = time_run(rom, size, g->code(), false, 600), p = time_run(rom, size, NULL, true, 600);
                    printf("     600 pictures: compiled %.0f a second, mGBA alone %.0f (%.2f times)\n", c, p, c / p);
                }
            }
            GbaExec_Destroy(r.x);
            if (every == 1 && counter && !check_create(&r.a, g->code(), counter, g->title)) bad++;
            side_free(&r.a);
            side_free(&r.b);
            fflush(stdout);
        }
        free(rom);
        ran++;
    }
    const double all = (double)(sum.compiled + sum.handed + sum.interp_rom + sum.interp_ram + sum.interp_bios) + 1e-9;
    printf("%d programs, %d runs different; %llu instructions compared; of the instructions %.2f %% compiled (handed over %.2f, RAM code %.2f, "
           "system %.2f, not found %.2f)\n",
           ran, bad, (unsigned long long)total, 100 * sum.compiled / all, 100 * sum.handed / all, 100 * sum.interp_ram / all,
           100 * sum.interp_bios / all, 100 * sum.interp_rom / all);
    return bad || !ran ? 1 : 0;
}
