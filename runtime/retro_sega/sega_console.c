/* The Genesis / Mega Drive: opening a game, one picture at a time, saves; and the services BlastEm
 * expects of the program around it.
 *
 * BlastEm - Copyright 2013-2024 Michael Pavone and contributors.
 * Derived from BlastEm's libblastem.c (pictures, sound, the save file's layout), util.c and config.c
 * (small helpers, the reader of its lists) - github.com/libretro/blastem, commit
 * b910633a2564a167939891c1c66b8b8de0c6f22f, GPL-3.0-or-later.
 * Modified for RecompArch, Dec 22 2026: a plain interface instead of libretro's; no files, windows,
 * threads or settings; a reset that comes at the same moment every time.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include <ctype.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "blastem.h"
#include "config.h"
#include "genesis.h"
#include "io.h"
#include "render.h"
#include "render_audio.h"
#include "sega_console.h"
#include "sega_cpu.h"
#include "sega_crc.h"
#include "sega_mapper.h"
#include "util.h"

/* ---- what the console asks of the program ---- */

tern_node* config;
system_header* current_system;
int headless, exit_after = 0, z80_enabled = 1;
char* save_filename;
uint8_t use_native_states = 1;

static char message[256];
static jmp_buf failed;
static int may_fail;
static uint32_t hangs;

uint8_t startswith(const char* text, const char* start) { return !strncmp(text, start, strlen(start)); }
static void note(const char* format, va_list args)
{
    size_t n;
    vsnprintf(message, sizeof(message), format, args);
    for (n = strlen(message); n && message[n - 1] == '\n'; n--)
        message[n - 1] = 0;
}
/* BlastEm ends its program here. This program holds other consoles too, so opening a game, running it
 * and loading a state (each sets `failed` and `may_fail`) stop only the game. */
void fatal_error(char* format, ...)
{
    va_list args;
    va_start(args, format);
    note(format, args);
    va_end(args);
    /* A write to an address in the Z80's half that no chip answers. A real console ignores it, and so
     * does BlastEm's code behind this call: it has nothing left to do. */
    if (startswith(format, "68K write to unhandled Z80 address"))
    {
        hangs++;
        return;
    }
    if (may_fail)
        longjmp(failed, 1);
    fprintf(stderr, "Genesis: %s\n", message);
    abort();
}
void warning(char* format, ...)
{
    va_list args;
    va_start(args, format);
    note(format, args);
    va_end(args);
}
void debug_message(char* format, ...) { (void)format; }
uint8_t is_stdout_enabled(void) { return 0; }
void init_terminal(void) {}
/* A real console stops for good here; the game may have meant well, so it goes on. */
void machine_freeze(tern_node* c, debug_callback callback, void* data, char* format, ...)
{
    va_list args;
    (void)c, (void)callback, (void)data;
    va_start(args, format);
    note(format, args);
    va_end(args);
    hangs++;
}

/* BlastEm asks for cartridges' memory only. Never less than a board can reach: a wrong header, a cut-off file
 * or a sound program's window make it read behind the file's end. */
void* aligned_calloc(size_t count, size_t size, size_t align)
{
    const size_t board = 0x800000, wanted = count * size < board ? board : count * size;
    uint8_t* p = calloc(1, wanted + align);
    p += align - ((uintptr_t)p & (align - 1));
    p[-1] = (uint8_t)align;
    return p;
}
void aligned_free(void* ptr)
{
    if (ptr)
        free((uint8_t*)ptr - ((uint8_t*)ptr)[-1]);
}
uint32_t nearest_pow2(uint32_t v)
{
    uint32_t p = 1;
    while (p < v)
        p <<= 1;
    return p;
}
void byteswap_rom(int size, uint16_t* words)
{
    int i;
    for (i = 0; i < size / 2; i++)
        words[i] = (uint16_t)(words[i] >> 8 | words[i] << 8);
}
long file_size(FILE* f)
{
    long size;
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);
    return size;
}
void bin_to_hex(uint8_t* out, uint8_t* in, uint64_t size)
{
    static const char digits[] = "0123456789abcdef";
    for (; size; size--, in++)
    {
        *out++ = (uint8_t)digits[*in >> 4];
        *out++ = (uint8_t)digits[*in & 15];
    }
    *out = 0;
}
#ifdef _WIN32
FILE* fopen_utf8(const char* path, const char* mode)
{
    (void)path, (void)mode;
    return NULL;
}
#endif
void system_request_exit(system_header* system, uint8_t release)
{
    system->force_release = release;
    system->request_exit(system);
}
/* No files: the console is given everything. */
uint8_t is_absolute_path(char* path)
{
    (void)path;
    return 0;
}
char* path_append(const char* base, const char* suffix)
{
    (void)base, (void)suffix;
    return NULL;
}
char* get_slot_name(system_header* system, uint32_t slot, char* ext)
{
    (void)system, (void)slot, (void)ext;
    return NULL;
}
static system_media no_media;
const system_media* current_media(void) { return &no_media; }

/* BlastEm's lists: cartridges with unusual parts (rom.db), console models (systems.cfg). The build
 * puts them in here (cmake/blastem.cmake). */
extern const char sega_rom_db[], sega_systems_cfg[];
char* read_bundled_file(char* name, uint32_t* size)
{
    const char* text = !strcmp(name, "rom.db") ? sega_rom_db : !strcmp(name, "systems.cfg") ? sega_systems_cfg : NULL;
    char* copy;
    if (!text)
        return NULL;
    *size = (uint32_t)strlen(text);
    copy = malloc(*size + 1);
    memcpy(copy, text, *size + 1);
    /* rom.db gives one game (T-172196) 16318 bytes of save memory, surely meant as 16384. BlastEm allocates what
     * the list says but cuts addresses to the next power of two, so the game could write behind the memory. */
    {
        static const char wrong[] = "size 16318", right[] = "size 16384";
        char* found = strstr(copy, wrong);
        if (found)
            memcpy(found, right, sizeof(right) - 1);
    }
    return copy;
}

static int is_blank(char c) { return c == ' ' || c == '\t' || c == '\r'; }
/* Lines "key value", "key {" and "}"; # begins a comment line. */
static tern_node* parse(char** at)
{
    tern_node* head = NULL;
    while (**at)
    {
        char *line = *at, *end = line + strcspn(line, "\n"), *value;
        *at = *end ? end + 1 : end;
        *end = 0;
        while (is_blank(*line))
            line++;
        while (end > line && is_blank(end[-1]))
            *--end = 0;
        if (!*line || *line == '#')
            continue;
        if (*line == '}')
            break;
        if (end[-1] == '{')
        {
            for (--end; end > line && is_blank(end[-1]); end--)
                ;
            *end = 0;
            head = tern_insert_node(head, line, parse(at));
            continue;
        }
        value = line;
        while (*value && !is_blank(*value))
            value++;
        if (!*value)
            continue;
        *value++ = 0;
        while (is_blank(*value))
            value++;
        head = tern_insert_ptr(head, line, strdup(value));
    }
    return head;
}
tern_node* parse_config(char* text) { return parse(&text); }
/* (tern_free leaves the values, which are copies here, and the lists inside a list) */
static void free_list(tern_node* n)
{
    if (!n)
        return;
    free_list(n->left);
    free_list(n->right);
    if (n->el)
        free_list(n->straight.next);
    else if (n->valtype == TVAL_NODE)
        free_list(n->straight.value.ptrval);
    else if (n->valtype == TVAL_PTR)
        free(n->straight.value.ptrval);
    free(n);
}
tern_node* parse_bundled_config(char* name)
{
    uint32_t size;
    char* text = read_bundled_file(name, &size);
    tern_node* tree = text ? parse_config(text) : NULL;
    free(text);
    return tree;
}
uint32_t get_lowpass_cutoff(tern_node* c)
{
    (void)c;
    return 3390; /* the first model's */
}
tern_node* get_model(tern_node* c, system_type type)
{
    static tern_node* models;
    (void)c, (void)type;
    if (!models)
        models = parse_bundled_config("systems.cfg");
    /* The first model: later ones begin with a program of Sega's, which nobody needs to play. */
    return tern_find_node(models, "md1va3");
}

/* ---- pictures ---- */

enum
{
    LEFT = 13,
    RIGHT = 14
};
static uint32_t frame[LINEBUF_SIZE * 294 * 2];
static uint8_t last_field;
static vid_std standard;
static SegaPicture picture;

static uint32_t top(void) { return standard == VID_NTSC ? 11 : 30; }
static uint32_t bottom(void) { return standard == VID_NTSC ? 8 : 24; }

pixel_t render_map_color(uint8_t r, uint8_t g, uint8_t b) { return (uint32_t)r << 16 | (uint32_t)g << 8 | b; }
pixel_t* render_get_framebuffer(uint8_t field, int* pitch)
{
    /* Two fields that differ are one picture of twice the height. */
    *pitch = LINEBUF_SIZE * (int)sizeof(uint32_t) * (field != last_field ? 2 : 1);
    return field ? frame + LINEBUF_SIZE : frame;
}
static void finished(uint8_t field, int width)
{
    const double pixel_rate = (standard == VID_NTSC ? 53.693175 : 53.203395) / (width == LINEBUF_SIZE ? 8 : 10);
    const double square = standard == VID_NTSC ? 135.0 / 11.0 : 14.75;
    const uint32_t lines = (standard == VID_NTSC ? 243u : 294u) - top() - bottom();
    /* (two fields share the memory line by line, so the border above is twice as many lines too) */
    picture.pixels = frame + LEFT + LINEBUF_SIZE * top() * (field != last_field ? 2 : 1);
    picture.width = (uint32_t)width - LEFT - RIGHT;
    picture.height = field != last_field ? lines * 2 : lines;
    picture.pitch = LINEBUF_SIZE;
    picture.aspect = (float)(picture.width * (square / pixel_rate / 2.0) / lines);
    last_field = field;
}
void render_framebuffer_updated(uint8_t field, int width)
{
    finished(field, width);
    system_request_exit(current_system, 0);
}
uint8_t render_get_active_framebuffer(void) { return 0; }
void render_set_video_standard(vid_std std) { standard = std; }
uint32_t render_overscan_top(void) { return top(); }
uint32_t render_overscan_bot(void) { return bottom(); }
uint8_t render_create_window(char* caption, uint32_t width, uint32_t height, window_close_handler close_handler)
{
    (void)caption, (void)width, (void)height, (void)close_handler;
    return 0;
}
void render_destroy_window(uint8_t which) { (void)which; }
uint8_t render_fullscreen(void) { return 1; }
uint8_t render_should_release_on_exit(void) { return 0; }
void process_events(void) {}
void bindings_set_mouse_mode(uint8_t mode) { (void)mode; }
void bindings_release_capture(void) {}
void bindings_reacquire_capture(void) {}

/* ---- sound ---- */

#define BATCH 512
static int16_t* sound;
static size_t sound_pairs, sound_room;

uint8_t render_is_audio_sync(void) { return 0; } /* pictures set the pace */
void render_buffer_consumed(audio_source* src) { (void)src; }
void* render_new_audio_opaque(void) { return NULL; }
void render_free_audio_opaque(void* opaque) { (void)opaque; }
void render_lock_audio(void) {}
void render_unlock_audio(void) {}
uint32_t render_min_buffered(void) { return 2048; }
uint32_t render_audio_syncs_per_sec(void) { return 1000; }
void render_audio_created(audio_source* src) { (void)src; }
void render_do_audio_ready(audio_source* src) { src->read_end = src->buffer_pos; }
void render_source_paused(audio_source* src, uint8_t remaining) { (void)src, (void)remaining; }
void render_source_resumed(audio_source* src) { (void)src; }

static double master_clock(void) { return standard == VID_NTSC ? 53693175.0 : 53203395.0; }
double sega_sound_rate(void) { return master_clock() / (7 * 6 * 24); }
double sega_pictures_per_second(void) { return master_clock() / (3420.0 * (standard == VID_NTSC ? 262 : 313)); }
const int16_t* sega_sound(size_t* pairs)
{
    *pairs = sound_pairs;
    return sound;
}
static void collect_sound(void)
{
    size_t left = audio_buffered();
    sound_pairs = 0;
    if (left > sound_room)
    {
        sound = realloc(sound, left * 2 * sizeof(int16_t));
        sound_room = left;
    }
    while (left)
    {
        const size_t n = left < BATCH ? left : BATCH;
        mix_and_convert((unsigned char*)(sound + 2 * sound_pairs), (int)(n * 2 * sizeof(int16_t)), NULL);
        sound_pairs += n;
        left -= n;
    }
}

/* ---- the console ---- */

const SegaHost sega_host_table = {
#define X(type, name, params, args) sega_##name,
    SEGA_CALLS(X)
#undef X
};

static uint16_t held[SEGA_PADS];
static int started, stopped;
static uint32_t game_crc; /* of the file and of 50 or 60 Hz: a state only fits a console of its kind */

static genesis_context* console(void) { return (genesis_context*)current_system; }

static void forget_settings(void)
{
    free_list(config);
    config = NULL;
}
static uint8_t region_bit(char region)
{
    return region == 'U' ? REGION_U : region == 'J' ? REGION_J : region == 'E' ? REGION_E : 0;
}

enum
{
    SAVE_HEADER = 0x1B0,     /* "RA", a byte of flags, the first and the last address */
    LARGEST_SAVE = 0x200000, /* the half of the cartridge's addresses that saves can lie in */
    BANK = 0x80000           /* of the boards for more than 4 MB */
};
/* BlastEm believes whatever a game's header says about its save memory: an end before the start, four
 * gigabytes, a kind that doesn't exist (which it maps at twice the size it has). */
static int save_memory_is_sane(const genesis_context* g)
{
    switch (g->save_type)
    {
    case RAM_FLAG_ODD:
    case RAM_FLAG_EVEN:
    case RAM_FLAG_BOTH: return g->save_size && g->save_size <= LARGEST_SAVE && g->save_ram_mask < LARGEST_SAVE;
    case RAM_FLAG_MASK & ~RAM_FLAG_EVEN: return 0; /* the kind that doesn't exist */
    default: return 1;                             /* none, or from BlastEm's own list: EEPROM, flash */
    }
}

/* Boards for more than 4 MB: the bank's number has more bits than the game has banks. BlastEm leaves the
 * surplus out when a bank is chosen, but not when the save memory is switched off and all come back. */
static uint16_t existing_bank(uint32_t address, uint16_t value)
{
    return address & 0xE ? value & (nearest_pow2(console()->header.info.rom_size) / BANK - 1) : value;
}
static void* bank_w(uint32_t address, void* context, uint16_t value)
{
    return write_bank_reg_w(address, context, existing_bank(address, value));
}
static void* bank_b(uint32_t address, void* context, uint8_t value)
{
    return write_bank_reg_b(address, context, (uint8_t)existing_bank(address, value));
}
static void check_banks(genesis_context* g)
{
    memmap_chunk* map = (memmap_chunk*)g->m68k->opts->gen.memmap;
    uint32_t i;
    for (i = 0; g->mapper_type == MAPPER_SEGA && i < g->m68k->opts->gen.memmap_chunks; i++)
        if (map[i].write_16 == (write_16_fun)write_bank_reg_w)
            map[i].write_16 = bank_w, map[i].write_8 = bank_b;
}

static void open_console(const uint8_t* rom, uint32_t size, const SegaOptions* o, int without_save)
{
    /* (the console frees it; its size is a power of two because the address lines wrap there) */
    uint8_t* cart = aligned_calloc(1, nearest_pow2(size), 16);
    memcpy(cart, rom, size);
    if (without_save)
        cart[SAVE_HEADER] = 0;
    render_audio_initialized(RENDER_AUDIO_S16, (uint32_t)sega_sound_rate(), 2, BATCH, sizeof(int16_t));
    current_system = &alloc_config_genesis(cart, size, NULL, 0, 0, region_bit(o->region))->header;
    if (without_save) /* the game sees its own header (words are in the computer's order by now) */
        ((uint16_t*)console()->cart)[SAVE_HEADER / 2] = (uint16_t)(rom[SAVE_HEADER] << 8 | rom[SAVE_HEADER + 1]);
}

int sega_open(const uint8_t* rom, uint32_t size, const SegaOptions* options, char* error, size_t error_size)
{
    static const SegaOptions usual;
    const SegaOptions* o = options ? options : &usual;
    char settings[256];
    uint32_t i;
    int without_save;
    message[0] = 0;
    if (current_system)
        snprintf(message, sizeof(message), "a console is running already");
    else if (size < 0x200 || size > 64u << 20)
        snprintf(message, sizeof(message), "this file's size isn't a cartridge's");
    else if (size > 0x104 && !memcmp(rom + 0x100, "SEGA 32X", 8))
        snprintf(message, sizeof(message), "this is a 32X game, which isn't supported yet");
    if (message[0])
    {
        snprintf(error, error_size, "%s", message);
        return 0;
    }
    snprintf(settings, sizeof(settings), "io {\ndevices {\n1 gamepad%d.1\n2 gamepad%d.2\n}\n}\n", o->three_button ? 3 : 6,
             o->three_button ? 3 : 6);
    config = parse_config(settings);
    memset(frame, 0, sizeof(frame));
    memset(held, 0, sizeof(held));
    memset(&picture, 0, sizeof(picture));
    hangs = 0;
    last_field = 0;
    started = stopped = 0;
    sound_pairs = 0;
    for (i = 0, game_crc = SEGA_CRC_START; i < size; i++)
        game_crc = sega_crc_byte(game_crc, rom[i]);
    if (setjmp(failed))
    {
        may_fail = 0;
        current_system = NULL;
        forget_settings();
        snprintf(error, error_size, "%s", message);
        return 0;
    }
    may_fail = 1;
    standard = VID_NTSC;
    open_console(rom, size, o, 0);
    /* The picture chip asks for the borders before the console says that it is a 50 Hz one: its first picture
     * would have the borders of whatever ran before. Now that it is known, once more. */
    without_save = !save_memory_is_sane(console());
    if (without_save || standard != VID_NTSC)
    {
        current_system->free_context(current_system);
        current_system = NULL;
        open_console(rom, size, o, without_save);
    }
    check_banks(console());
    game_crc = sega_crc_byte(game_crc, standard == VID_NTSC ? 60 : 50);
    /* the console has chosen 50 or 60 Hz by now */
    render_audio_initialized(RENDER_AUDIO_S16, (uint32_t)sega_sound_rate(), 2, BATCH, sizeof(int16_t));
    current_system->set_speed_percent(current_system, 100);
    may_fail = 0;
    return 1;
}

void sega_close(void)
{
    if (!current_system)
        return;
    current_system->free_context(current_system);
    current_system = NULL;
    forget_settings();
    free(sound);
    sound = NULL;
    sound_pairs = sound_room = 0;
}

int sega_run(const uint16_t pads[SEGA_PADS])
{
    static const uint8_t button[12] = {DPAD_UP,  DPAD_DOWN,    DPAD_LEFT, DPAD_RIGHT, BUTTON_A, BUTTON_B,
                                       BUTTON_C, BUTTON_START, BUTTON_X,  BUTTON_Y,   BUTTON_Z, BUTTON_MODE};
    uint32_t p, b;
    if (!stopped && setjmp(failed))
        stopped = 1;
    may_fail = !stopped;
    if (stopped)
    {
        sound_pairs = 0;
        return 0;
    }
    for (p = 0; p < SEGA_PADS; p++)
        for (b = 0; b < 12; b++)
            if ((pads[p] ^ held[p]) >> b & 1)
                (pads[p] >> b & 1 ? current_system->gamepad_down : current_system->gamepad_up)(current_system,
                                                                                              (uint8_t)(p + 1), button[b]);
    memcpy(held, pads, sizeof(held));
    if (started)
        current_system->resume_context(current_system);
    else
        current_system->start_context(current_system, NULL);
    started = 1;
    may_fail = 0;
    collect_sound();
    return 1;
}
/* (BlastEm's own comes at a random moment of the picture, as a finger does. Two consoles that have to
 * stay alike, or a recording, can't have that.) */
void sega_reset(void) { console()->reset_cycle = console()->m68k->cycles; }

SegaPicture sega_picture(void) { return picture; }
uint16_t* sega_work_ram(void) { return console()->work_ram; }
const uint8_t* sega_sound_ram(void) { return console()->zram; }
uint64_t sega_m68k_compiled(void) { return current_system ? console()->m68k->bus.compiled : 0; }
uint64_t sega_z80_compiled(void) { return current_system ? console()->z80->bus.compiled : 0; }
uint32_t sega_hang_count(const char** last)
{
    if (last)
        *last = message;
    return hangs;
}

/* After BlastEm's data: "RAG1", the game's checksum and that of everything before the last four bytes.
 * BlastEm's own format has neither, and takes a damaged state as far as it goes. */
enum
{
    STATE_END = 12
};
static void put32(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16), p[2] = (uint8_t)(v >> 8), p[3] = (uint8_t)v;
}
static uint32_t get32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint32_t checksum(const uint8_t* p, size_t n)
{
    uint32_t crc = SEGA_CRC_START;
    while (n--)
        crc = sega_crc_byte(crc, *p++);
    return crc;
}

uint8_t* sega_save_state(size_t* size)
{
    size_t n;
    uint8_t* state = current_system->serialize(current_system, &n);
    uint8_t* whole = realloc(state, n + STATE_END);
    if (!whole)
    {
        free(state);
        return NULL;
    }
    memcpy(whole + n, "RAG1", 4);
    put32(whole + n + 4, game_crc);
    put32(whole + n + 8, checksum(whole, n + 8));
    *size = n + STATE_END;
    return whole;
}
int sega_load_state(const uint8_t* state, size_t size)
{
    size_t n;
    uint8_t* before;
    if (size <= STATE_END || memcmp(state + size - STATE_END, "RAG1", 4) || get32(state + size - 8) != game_crc ||
        get32(state + size - 4) != checksum(state, size - 4))
        return 0;
    before = current_system->serialize(current_system, &n);
    may_fail = 1;
    if (setjmp(failed))
    {
        /* Whole, of this game, and still not what this version writes: back to where the game was. */
        if (!setjmp(failed))
            current_system->deserialize(current_system, before, n);
        else
            stopped = 1;
        may_fail = 0;
        free(before);
        return 0;
    }
    current_system->deserialize(current_system, (uint8_t*)state, size - STATE_END);
    may_fail = 0;
    free(before);
    console()->reset_cycle = CYCLE_NEVER; /* pressed before: that was another moment of the game */
    started = 1;
    stopped = 0;
    return 1;
}

/* Cartridge RAM on 8 of the 16 data lines lies packed in the console, but with a filling byte
 * (0xFF) between every two in .srm files. RAM on all lines is kept as words, .srm wants bytes. */
static uint8_t* save_byte(genesis_context* g, uint32_t i)
{
    switch (g->save_type)
    {
    case RAM_FLAG_ODD: return i & 1 ? g->save_storage + (i >> 1) : NULL;
    case RAM_FLAG_EVEN: return i & 1 ? NULL : g->save_storage + (i >> 1);
    case RAM_FLAG_BOTH: return g->save_storage + (i ^ 1);
    default: return g->save_storage + i; /* EEPROM, flash */
    }
}
uint32_t sega_save_size(void)
{
    const genesis_context* g = console();
    if (g->save_type == SAVE_NONE || !g->save_storage)
        return 0;
    return g->save_type == RAM_FLAG_ODD || g->save_type == RAM_FLAG_EVEN ? g->save_size * 2 : g->save_size;
}
void sega_save_read(uint8_t* out)
{
    const uint32_t n = sega_save_size();
    uint32_t i;
    for (i = 0; i < n; i++)
    {
        const uint8_t* b = save_byte(console(), i);
        out[i] = b ? *b : 0xFF;
    }
}
void sega_save_write(const uint8_t* in, uint32_t size)
{
    const uint32_t n = sega_save_size();
    uint32_t i;
    for (i = 0; i < n && i < size; i++)
    {
        uint8_t* b = save_byte(console(), i);
        if (b)
            *b = in[i];
    }
}
