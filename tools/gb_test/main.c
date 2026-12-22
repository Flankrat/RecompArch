/* SPDX-License-Identifier: GPL-3.0-or-later */
/* recomparch_gb_test: recompiled Game Boy code against SameBoy, instruction by instruction.
 *
 * Every program runs on two Game Boys side by side: one with the recompiled code
 * (runtime/gameboy/gb_exec.c), one with nothing but SameBoy's own interpreter. After EVERY
 * instruction both must have the same registers, the same clock and the same hardware registers;
 * every few hundred instructions the whole console (SameBoy's save state: all memory, picture and
 * sound units, timers, cartridge) must be byte-equal; every picture and all sound must be equal.
 *
 * Usage: recomparch_gb_test [--roms <folder>] [--instructions N] [--only text] [--model dmg|mgb|cgb]
 *            [--mooneye] [--speed] [--missed <file>] [--force-fault]
 *   --mooneye      also report each program's own verdict (mooneye-test-suite's: `ld b,b` with
 *                  3 5 8 13 21 34 in B C D E H L means passed)
 *   --speed        then time compiled code and the interpreter alone, without comparing
 *   --missed       write the ROM addresses that ran uncompiled, for gb_recomp.py --entries
 *   --force-fault  spoil one register once: the test must fail (checks the test itself)
 * Exit code: 0 when everything was equal. */
#include "gb_exec.h"
#include "gb_test.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef GB_TEST_ROMS
#define GB_TEST_ROMS "roms"
#endif

typedef struct Side
{
    GB_gameboy_t* gb;
    uint32_t pixels[256 * 224];
    uint64_t sound;      /* a running hash of every sample */
    uint64_t samples;
} Side;

typedef struct Run
{
    Side a, b;           /* a: compiled code, b: the reference */
    GbrExec* x;
    uint64_t steps;
    unsigned every;
    bool failed, stop_at_ldbb, done;
    int fault_at;
    uint8_t *sa, *sb;
    size_t state_size;
    const char* title;
} Run;

/* The start-up program: our own. It switches the picture on and leaves the registers as the
 * console's does; it shows nothing and checks nothing. */
static void make_boot(uint8_t* p, size_t size, GB_model_t model)
{
    static const uint8_t code[] = {
        0x31, 0xFE, 0xFF,                   /* ld sp,FFFE                */
        0x3E, 0xFC, 0xE0, 0x47,             /* the background's colours  */
        0x3E, 0x91, 0xE0, 0x40,             /* the picture on            */
        0x01, 0xB0, 0x01, 0xC5, 0xF1,       /* af = 01B0                 */
        0x01, 0x13, 0x00, 0x11, 0xD8, 0x00, /* bc = 0013, de = 00D8      */
        0x21, 0x4D, 0x01,                   /* hl = 014D                 */
        0xC3, 0xFE, 0x00                    /* jp 00FE                   */
    };
    memset(p, 0, size);
    memcpy(p, code, sizeof code);
    if (model >= GB_MODEL_CGB_0) p[12] = 0x80, p[13] = 0x11;   /* af = 1180: "I am a colour one" */
    p[0xFE] = 0xE0;                         /* ldh (50),a: hands over to the game at 0100 */
    p[0xFF] = 0x50;
}

static void boot_rom(GB_gameboy_t* gb, GB_boot_rom_t type)
{
    static uint8_t rom[0x900];
    make_boot(rom, sizeof rom, GB_get_model(gb));
    GB_load_boot_rom_from_buffer(gb, rom, GB_is_cgb(gb) ? 0x900 : 0x100);
}

static uint32_t rgb(GB_gameboy_t* gb, uint8_t r, uint8_t g, uint8_t b) { return (uint32_t)r << 16 | (uint32_t)g << 8 | b; }

static void sample(GB_gameboy_t* gb, GB_sample_t* s)
{
    Side* side = GB_get_user_data(gb);
    side->sound = (side->sound ^ ((uint32_t)(uint16_t)s->left << 16 | (uint16_t)s->right)) * 0x100000001B3ull;
    side->samples++;
}

static void no_log(GB_gameboy_t* gb, const char* text, GB_log_attributes_t attributes) {}

static void side_init(Side* s, GB_model_t model, const uint8_t* rom, size_t size)
{
    s->gb = GB_init(GB_alloc(), model);
    GB_set_user_data(s->gb, s);
    GB_set_boot_rom_load_callback(s->gb, boot_rom);
    GB_set_log_callback(s->gb, no_log);
    GB_set_rgb_encode_callback(s->gb, rgb);
    GB_set_pixels_output(s->gb, s->pixels);
    GB_set_sample_rate(s->gb, 48000);
    GB_apu_set_sample_callback(s->gb, sample);
    GB_set_turbo_mode(s->gb, true, true);
    GB_random_set_enabled(false);           /* memory at power-on: the same on both */
    GB_load_rom_from_buffer(s->gb, rom, size);
    GB_reset(s->gb);
    /* the cartridge clock runs by the console's time from a fixed moment: by default it starts at the
     * PC's, which can tick over between making one side and the other */
    GB_set_rtc_mode(s->gb, GB_RTC_MODE_ACCURATE);
    s->gb->last_rtc_second = 1000000000;
    memset(s->pixels, 0, sizeof s->pixels);
    s->sound = 14695981039346656037ull;
    s->samples = 0;
}

static void side_free(Side* s)
{
    GB_free(s->gb);
    GB_dealloc(s->gb);
}

static void fail(Run* r, const char* what)
{
    if (r->failed) return;
    r->failed = true;
    const GB_registers_t* a = GB_get_registers(r->a.gb);
    const GB_registers_t* b = GB_get_registers(r->b.gb);
    printf("  %s: %s differs after instruction %llu\n", r->title, what, (unsigned long long)r->steps);
    printf("    compiled  af %04x bc %04x de %04x hl %04x sp %04x pc %04x\n", a->af, a->bc, a->de, a->hl, a->sp, a->pc);
    printf("    SameBoy   af %04x bc %04x de %04x hl %04x sp %04x pc %04x\n", b->af, b->bc, b->de, b->hl, b->sp, b->pc);
}

static void compare_state(Run* r)
{
    GB_save_state_to_buffer(r->a.gb, r->sa);
    GB_save_state_to_buffer(r->b.gb, r->sb);
    if (!memcmp(r->sa, r->sb, r->state_size)) return;
    size_t at = 0;
    while (r->sa[at] == r->sb[at]) at++;
    char what[64];
    snprintf(what, sizeof what, "the console's state (byte %zu)", at);
    fail(r, what);
}

/* After each instruction of the compiled side: the reference does one too, then both are compared */
static void after_instruction(void* user, int compiled)
{
    Run* r = user;
    if (r->failed || r->done) return;
    r->steps++;
    GB_run(r->b.gb);
    GB_gameboy_t *a = r->a.gb, *b = r->b.gb;
    if (r->fault_at && r->steps > (uint64_t)r->fault_at && compiled)
    {
        a->registers[GB_REGISTER_DE] ^= 1;
        r->fault_at = 0;
    }
    if (memcmp(a->registers, b->registers, sizeof a->registers)) fail(r, "a register");
    else if (a->ime != b->ime || a->ime_toggle != b->ime_toggle || a->halted != b->halted) fail(r, "the interrupt switch");
    else if (a->double_speed_alignment != b->double_speed_alignment || a->div_counter != b->div_counter) fail(r, "the clock");
    else if (memcmp(a->io_registers, b->io_registers, sizeof a->io_registers)) fail(r, "a hardware register");
    else if (a->joyp_accessed != b->joyp_accessed) fail(r, "the note that the buttons were read");
    else if (r->steps % r->every == 0) compare_state(r);
    if (r->stop_at_ldbb && GB_safe_read_memory(b, b->pc) == 0x40) r->done = true;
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

typedef struct MissedOut { FILE* f; unsigned count; } MissedOut;
static void on_missed(void* user, uint32_t bank, uint16_t addr)
{
    MissedOut* m = user;
    m->count++;
    if (m->f) fprintf(m->f, "%02x:%04x\n", bank, addr);
}

static double seconds(void)
{
    struct timespec t;
    timespec_get(&t, TIME_UTC);
    return (double)t.tv_sec + t.tv_nsec / 1e9;
}

static double time_run(GB_model_t model, const uint8_t* rom, size_t size, const GbrGame* code, int pictures)
{
    static Side s;
    side_init(&s, model, rom, size);
    GbrExec* x = GbrExec_Create(s.gb, code, NULL);
    const double t = seconds();
    for (int i = 0; i < pictures; i++) GbrExec_Run(x, 0);
    const double took = seconds() - t;
    GbrExec_Destroy(x);
    side_free(&s);
    return pictures / took;
}

int main(int argc, char** argv)
{
    const char *roms = GB_TEST_ROMS, *only = NULL, *missed_file = NULL;
    uint64_t instructions = 400000;
    GB_model_t model = GB_MODEL_DMG_B;
    bool mooneye = false, speed = false, fault = false;
    for (int i = 1; i < argc; i++)
    {
        const char* v = i + 1 < argc ? argv[i + 1] : "";
        if (!strcmp(argv[i], "--roms")) roms = v, i++;
        else if (!strcmp(argv[i], "--instructions")) instructions = strtoull(v, NULL, 10), i++;
        else if (!strcmp(argv[i], "--only")) only = v, i++;
        else if (!strcmp(argv[i], "--missed")) missed_file = v, i++;
        else if (!strcmp(argv[i], "--mooneye")) mooneye = true;
        else if (!strcmp(argv[i], "--speed")) speed = true;
        else if (!strcmp(argv[i], "--force-fault")) fault = true;
        else if (!strcmp(argv[i], "--model"))
            model = !strcmp(v, "cgb") ? GB_MODEL_CGB_E : !strcmp(v, "mgb") ? GB_MODEL_MGB : GB_MODEL_DMG_B, i++;
        else { printf("unknown option %s\n", argv[i]); return 2; }
    }
    FILE* mf = missed_file ? fopen(missed_file, "w") : NULL;
    int ran = 0, bad = 0, passed = 0;
    uint64_t total = 0;
    GbrStats sum = { 0 };
    static Run r;
    for (const GbTestGame* g = g_games; g->title; g++)
    {
        if (only && !strstr(g->title, only)) continue;
        size_t size = 0;
        uint8_t* rom = read_file(roms, g->file, &size);
        if (!rom) { printf("  %s: can't read %s/%s\n", g->title, roms, g->file); bad++; continue; }
        memset(&r, 0, sizeof r);
        r.title = g->title;
        r.every = 499;
        r.stop_at_ldbb = mooneye;
        r.fault_at = fault ? 5000 : 0;
        side_init(&r.a, model, rom, size);
        side_init(&r.b, model, rom, size);
        r.state_size = GB_get_save_state_size(r.a.gb);
        r.sa = calloc(1, r.state_size);
        r.sb = calloc(1, r.state_size);
        const char* why;
        r.x = GbrExec_Create(r.a.gb, g->code(), &why);
        if (!r.x) { printf("  %s: %s\n", g->title, why); return 1; }
        GbrExec_OnInstruction(r.x, after_instruction, &r);
        unsigned pictures = 0;
        while (r.steps < instructions && !r.failed && !r.done)
        {
            if (!GbrExec_Run(r.x, instructions - r.steps)) continue;
            pictures++;
            if (r.failed || r.done) break;
            if (memcmp(r.a.pixels, r.b.pixels, sizeof r.a.pixels)) fail(&r, "the picture");
            if (r.a.sound != r.b.sound || r.a.samples != r.b.samples) fail(&r, "the sound");
        }
        if (!r.failed && !r.done) compare_state(&r);
        const GbrStats* s = GbrExec_Stats(r.x);
        const uint64_t all = s->compiled + s->interp_ram + s->interp_rom + s->interp_event;
        MissedOut m = { mf, 0 };
        if (mf) fprintf(mf, "# %s\n", g->title);
        GbrExec_Missed(r.x, on_missed, &m);
        const GB_registers_t* q = GB_get_registers(r.b.gb);
        const bool ok = r.done && q->bc == 0x0305 && q->de == 0x080D && q->hl == 0x1522;
        printf("%s %s: %llu steps (%.0f %% asleep), %u pictures; of the instructions: compiled %.2f %%, RAM code %.2f %%, events %.2f %%, "
               "not found %.2f %% (%u places)%s\n",
               r.failed ? "FAIL" : "same", g->title, (unsigned long long)r.steps, 100.0 * s->waiting / (all + s->waiting), pictures,
               100.0 * s->compiled / all, 100.0 * s->interp_ram / all, 100.0 * s->interp_event / all,
               100.0 * s->interp_rom / all, m.count, !mooneye ? "" : ok ? "; mooneye: passed" : "; mooneye: not passed");
        if (speed && !r.failed)
        {
            const double c = time_run(model, rom, size, g->code(), 600), p = time_run(model, rom, size, NULL, 600);
            printf("     600 pictures: compiled %.0f a second, interpreter %.0f (%.2f times)\n", c, p, c / p);
        }
        ran++;
        bad += r.failed;
        passed += ok;
        total += r.steps;
        sum.compiled += s->compiled;
        sum.interp_ram += s->interp_ram;
        sum.interp_rom += s->interp_rom;
        sum.interp_event += s->interp_event;
        GbrExec_Destroy(r.x);
        side_free(&r.a);
        side_free(&r.b);
        free(r.sa);
        free(r.sb);
        free(rom);
        fflush(stdout);
    }
    if (mf) fclose(mf);
    const double all = (double)(sum.compiled + sum.interp_ram + sum.interp_rom + sum.interp_event) + 1e-9;
    printf("%d programs, %d different; %llu steps compared; of the instructions %.2f %% compiled (RAM code %.2f, events %.2f, not found %.2f)\n",
           ran, bad, (unsigned long long)total, 100.0 * sum.compiled / all, 100.0 * sum.interp_ram / all,
           100.0 * sum.interp_event / all, 100.0 * sum.interp_rom / all);
    if (mooneye) printf("mooneye's own verdict: %d of %d passed\n", passed, ran);
    return bad || !ran ? 1 : 0;
}
