/* SPDX-License-Identifier: GPL-3.0-or-later */
/* gb_console.c: see gb_console.h */
#include "gb_console.h"
#include "gb_exec.h"

#include <stdlib.h>
#include <string.h>

struct GbConsole
{
    GB_gameboy_t* gb;
    GbrExec* x;
    uint32_t pixels[GB_WIDTH * GB_HEIGHT];
    GB_palette_t shades;
    int16_t* sound;
    size_t sound_count, sound_room, sound_given;
    double rumble;
    uint64_t clock_writes;   /* how often the game set the cartridge's clock */
    GbModel model;
    RetroCounts before;   /* what ran in the start-up program: not the game's */
};

static void boot_rom(GB_gameboy_t* gb, GB_boot_rom_t type)
{
    (void)type;
    const GbConsole* g = GB_get_user_data(gb);
    uint8_t program[0x900];
    gb_start_program(program, g->model, gb->rom && gb->rom_size > 0x143 ? gb->rom[0x143] : 0);
    GB_load_boot_rom_from_buffer(gb, program, g->model == GB_CONSOLE_COLOR ? 0x900 : 0x100);
}

static uint32_t encode(GB_gameboy_t* gb, uint8_t r, uint8_t g, uint8_t b)
{
    (void)gb;
    return 0xFF000000u | (uint32_t)r << 16 | (uint32_t)g << 8 | b;
}

static void on_sample(GB_gameboy_t* gb, GB_sample_t* s)
{
    GbConsole* g = GB_get_user_data(gb);
    if (g->sound_given) g->sound_count = g->sound_given = 0;   /* (what gb_console_sound gave is used up) */
    if (g->sound_count == g->sound_room)
    {
        const size_t room = g->sound_room ? g->sound_room * 2 : 4096;
        int16_t* bigger = realloc(g->sound, room * 2 * sizeof *bigger);
        if (!bigger) return;
        g->sound = bigger;
        g->sound_room = room;
    }
    g->sound[g->sound_count * 2] = s->left;
    g->sound[g->sound_count * 2 + 1] = s->right;
    g->sound_count++;
}

static void on_rumble(GB_gameboy_t* gb, double strength) { ((GbConsole*)GB_get_user_data(gb))->rumble = strength; }
static void no_log(GB_gameboy_t* gb, const char* text, GB_log_attributes_t a) { (void)gb; (void)text; (void)a; }

/* A cartridge's clock belongs to its save, but it goes on by itself, so its value can't tell whether the
 * game changed something. The game's own writes to it are counted instead (the places are those of SameBoy's
 * Core/memory.c write_mbc_ram, write_huc3 and TPP1's commands). Only watches: the write always goes on. */
static bool on_write(GB_gameboy_t* gb, uint16_t address, uint8_t value)
{
    const int type = gb->cartridge_type->mbc_type;
    bool clock = false;
    if (address >= 0xA000 && address < 0xC000)
        clock = type == GB_HUC3 ? gb->huc3.mode == 0xB && (value >> 4 == 2 || value >> 4 == 3)
                                : gb->mbc_ram_enable && gb->mbc3.rtc_mapped && gb->mbc_ram_bank <= 4;
    else if (type == GB_TPP1 && address < 0x4000 && (address & 3) == 3) clock = value == 0x11 || value == 0x18 || value == 0x19;
    if (clock) ((GbConsole*)GB_get_user_data(gb))->clock_writes++;
    return true;
}

/* SameBoy knows multi-game cartridges by the header's picture appearing a second time further on.
 * Home-made games often leave that area empty, and a big one is empty in both places: it was taken
 * for a multi-game cartridge and got the wrong banks. So an empty area is filled with something
 * that appears nowhere else while the cartridge is recognised, then put back. */
static void load_rom(GbConsole* g, const uint8_t* rom, size_t size)
{
    enum { AT = 0x104, LEN = 0x30 };
    int blank = 1;
    for (int i = 1; i < LEN; i++) blank &= rom[AT + i] == rom[AT];
    uint8_t* copy = blank ? malloc(size) : NULL;
    if (copy)
    {
        memcpy(copy, rom, size);
        for (int i = 0; i < LEN; i++) copy[AT + i] = (uint8_t)(0xA5 ^ i * 7);
    }
    GB_load_rom_from_buffer(g->gb, copy ? copy : rom, size);
    if (copy) memcpy(g->gb->rom + AT, rom + AT, LEN);
    free(copy);
}

/* Tests: a byte of the console's memory as the program sees it */
uint8_t gb_console_peek(GbConsole* g, uint16_t address) { return GB_safe_read_memory(g->gb, address); }

/* The start-up program's run: nothing of it is shown or heard. One instruction at a time, so it ends
 * exactly where the game begins: the game must not run a single instruction before its save is in
 * (gb_family loads it after this). */
static void start(GbConsole* g)
{
    const GbrStats was = *GbrExec_Stats(g->x);
    for (int i = 0; i < 2000000 && !g->gb->boot_rom_finished; i++) GbrExec_Run(g->x, 1);
    if (g->model == GB_CONSOLE_COLOR) g->gb->io_registers[GB_IO_DMA] = 0;   /* (gb_start.c) */
    memset(g->pixels, 0xFF, sizeof g->pixels);
    g->sound_count = g->sound_given = 0;
    const GbrStats* s = GbrExec_Stats(g->x);
    g->before.compiled += s->compiled - was.compiled;
    g->before.missed_rom += s->interp_rom - was.interp_rom;
    g->before.missed_ram += s->interp_ram - was.interp_ram;
    g->before.events += s->interp_event - was.interp_event;
}

GbConsole* gb_console_new(const uint8_t* rom, size_t size, const GbrGame* code, GbModel model, const char** why)
{
    *why = NULL;
    if (size < 0x150)
    {
        *why = "the file is too small to be a Game Boy game";
        return NULL;
    }
    GbConsole* g = calloc(1, sizeof *g);
    if (!g)
    {
        *why = "out of memory";
        return NULL;
    }
    if (model == GB_CONSOLE_AUTO) model = rom[0x143] & 0x80 ? GB_CONSOLE_COLOR : GB_CONSOLE_DMG;
    g->model = model;
    g->gb = GB_init(GB_alloc(), model == GB_CONSOLE_COLOR ? GB_MODEL_CGB_E : model == GB_CONSOLE_POCKET ? GB_MODEL_MGB : GB_MODEL_DMG_B);
    GB_set_user_data(g->gb, g);
    GB_set_log_callback(g->gb, no_log);
    GB_set_boot_rom_load_callback(g->gb, boot_rom);
    GB_set_rgb_encode_callback(g->gb, encode);
    GB_set_pixels_output(g->gb, g->pixels);
    GB_set_sample_rate(g->gb, GB_SOUND_RATE);
    GB_set_highpass_filter_mode(g->gb, GB_HIGHPASS_ACCURATE);
    GB_apu_set_sample_callback(g->gb, on_sample);
    GB_set_rumble_callback(g->gb, on_rumble);
    GB_set_rumble_mode(g->gb, GB_RUMBLE_CARTRIDGE_ONLY);
    GB_set_turbo_mode(g->gb, true, true);
    static const uint32_t grey[4] = { 0xFFFFFF, 0xAAAAAA, 0x555555, 0x000000 };
    gb_console_colors(g, grey);
    load_rom(g, rom, size);
    if (g->gb->cartridge_type->has_rtc) GB_set_write_memory_callback(g->gb, on_write);
    GB_reset(g->gb);
    g->x = GbrExec_Create(g->gb, code, why);
    if (!g->x && code) g->x = GbrExec_Create(g->gb, NULL, NULL);   /* (*why stays: it doesn't fit) */
    if (!g->x)
    {
        gb_console_free(g);
        return NULL;
    }
    start(g);
    return g;
}

void gb_console_free(GbConsole* g)
{
    if (!g) return;
    GbrExec_Destroy(g->x);
    GB_free(g->gb);
    GB_dealloc(g->gb);
    free(g->sound);
    free(g);
}

void gb_console_reset(GbConsole* g)
{
    GB_reset(g->gb);
    start(g);
}

void gb_console_run(GbConsole* g, unsigned buttons)
{
    g->rumble = 0;
    GB_set_key_mask(g->gb, (GB_key_mask_t)(buttons & 0xFF));
    GbrExec_Run(g->x, 0);   /* (SameBoy ends a picture's time also while the picture is switched off) */
}

const uint32_t* gb_console_picture(const GbConsole* g) { return g->pixels; }
size_t gb_console_sound(GbConsole* g, const int16_t** samples)
{
    const size_t n = g->sound_given ? 0 : g->sound_count;
    *samples = g->sound;
    g->sound_given = g->sound_count;
    return n;
}
double gb_console_rumble(const GbConsole* g) { return g->rumble; }
double gb_console_rate(const GbConsole* g) { return GB_get_usual_frame_rate(g->gb); }
int gb_console_is_color(const GbConsole* g) { return g->model == GB_CONSOLE_COLOR; }

void gb_console_colors(GbConsole* g, const uint32_t shades[4])
{
    for (int i = 0; i < 5; i++)
    {
        const uint32_t c = shades[i < 4 ? 3 - i : 0];   /* SameBoy's order: dark to light, then "screen off" */
        g->shades.colors[i].r = (uint8_t)(c >> 16);
        g->shades.colors[i].g = (uint8_t)(c >> 8);
        g->shades.colors[i].b = (uint8_t)c;
    }
    GB_set_palette(g->gb, &g->shades);
}
void gb_console_screen_colors(GbConsole* g, int real)
{
    GB_set_color_correction_mode(g->gb, real ? GB_COLOR_CORRECTION_MODERN_BALANCED : GB_COLOR_CORRECTION_DISABLED);
}

size_t gb_console_save_size(const GbConsole* g) { return (size_t)GB_save_battery_size(g->gb); }
size_t gb_console_save_read(GbConsole* g, uint8_t* out, size_t size)
{
    const size_t n = gb_console_save_size(g);
    if (!n || size < n || GB_save_battery_to_buffer(g->gb, out, n)) return 0;
    return n;
}
void gb_console_save_write(GbConsole* g, const uint8_t* data, size_t size) { GB_load_battery_from_buffer(g->gb, data, size); }
uint64_t gb_console_save_mark(const GbConsole* g)
{
    uint64_t h = 14695981039346656037ull;
    for (uint32_t i = 0; i < g->gb->mbc_ram_size; i++) h = (h ^ g->gb->mbc_ram[i]) * 1099511628211ull;
    h = (h ^ g->clock_writes) * 1099511628211ull;
    return h;
}

RetroCounts gb_console_counts(const GbConsole* g)
{
    const GbrStats* s = GbrExec_Stats(g->x);
    const RetroCounts* b = &g->before;
    return (RetroCounts){ s->compiled - b->compiled, s->interp_rom - b->missed_rom, s->interp_ram - b->missed_ram,
                          s->interp_event - b->events };
}
RetroCode* gb_console_code(GbConsole* g) { return GbrExec_Code(g->x); }
