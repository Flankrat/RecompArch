/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ps1_play.c: see ps1_play.h. */
#include <string.h>

#include "ps1_join_api.h"
#include "ps1_machine.h"
#include "ps1_play.h"
#include "ps1_system.h"

enum { HEADER = 0x800, RAM = 0x200000, FIRST = 0x10000 /* below it is the system's */ };
#define WAIT 0x80001040u /* where the console stays until the drive is ready: in the system's memory, behind ps1_disc.h's */
static uint32_t stopped, stopped_at, begins, own_bios;

static uint32_t word(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static int on_system(MipsState* s)
{
    if (s->pc == WAIT && begins)
    {
        if (ps1_machine_disc_ready()) { s->pc = begins; begins = 0; }
        else s->cycles += 2000;
        return 1;
    }
    if (ps1_system(s)) return 1;
    if (s->pc != 0x80000080u || !ps1_system_has_handler(s)) return 0;
    /* a fault nobody handles: the program stays here, the console's pictures and sound go on */
    if (!stopped) { stopped = 1; stopped_at = s->cop0[14]; }
    s->cycles += 2000;
    return 1;
}
int ps1_play_is_program(const uint8_t* file, uint32_t size) { return size > HEADER && !memcmp(file, "PS-X EXE", 8); }
int ps1_play_is_european(const uint8_t* file, uint32_t size)
{
    uint32_t i;
    if (!ps1_play_is_program(file, size)) return 0;
    for (i = 0x4C; i < 0x4C + 64; i++) if (!memcmp(file + i, "Europe", 6)) return 1;
    return 0;
}
const char* ps1_play_open(const uint8_t* file, uint32_t size, const Ps1Library* library, int pal, void (*text)(char))
{
    MipsState* s;
    uint32_t i, to, bytes, clear, clear_bytes;
    if (!ps1_play_is_program(file, size)) return "it is not a PlayStation program";
    to = word(file + 0x18) & 0x1FFFFFFF;
    bytes = word(file + 0x1C);
    if (bytes > size - HEADER) return "its file is cut off";
    if (to < FIRST || to >= RAM || bytes > RAM - to || (word(file + 0x10) & 0x1FFFFFFF) - to >= bytes) return "its file is damaged";
    clear = word(file + 0x28) & 0x1FFFFFFF;
    clear_bytes = word(file + 0x2C);
    if (clear_bytes && (clear < FIRST || clear >= RAM || clear_bytes > RAM - clear)) return "its file is damaged";
    if (!ps1_machine_open(pal != 0)) { ps1_machine_close(); return "there is not enough memory"; }
    if (!ps1_join_init(on_system)) { ps1_play_close(); return "there is not enough memory"; }
    for (i = 0; library && i < library->count; i++)
        if (!ps1_join_add(library->pieces[i])) { ps1_play_close(); return "there is not enough memory"; }
    s = ps1_join_state();
    stopped = 0;
    begins = 0;
    own_bios = 0;
    ps1_system_start(s, text);
    memset(s->ram + clear, 0, clear_bytes);
    memcpy(s->ram + to, file + HEADER, bytes);
    ps1_join_written(0x80000000u | to, bytes);
    s->r[28] = word(file + 0x14);
    s->r[29] = s->r[30] = word(file + 0x30) ? word(file + 0x30) + word(file + 0x34) : 0x801FFF00u;
    s->r[4] = 1; /* (as LoadAndExecute hands over) */
    s->compiled = s->interpreted = 0;
    ps1_join_start(word(file + 0x10));
    return NULL;
}
const char* ps1_play_open_disc(const Ps1DiscReader* disc, const char* region, uint32_t stack, const uint8_t* file, uint32_t size,
                               const Ps1Library* library, int pal, void (*text)(char))
{
    const char* why = ps1_play_open(file, size, library, pal, text);
    MipsState* s = ps1_join_state();
    if (why) return why;
    if (!ps1_machine_disc_put(disc, region)) { ps1_play_close(); return "its disc can't be read"; }
    ps1_machine_disc_was_in(false);
    if (stack) s->r[29] = s->r[30] = stack;
    begins = word(file + 0x10);
    ps1_join_start(WAIT);
    return NULL;
}
const char* ps1_play_open_bios(const Ps1DiscReader* disc, const char* region, const uint8_t* bios, const Ps1Library* library, int pal)
{
    uint32_t i;
    if (!ps1_machine_open(pal != 0)) { ps1_machine_close(); return "there is not enough memory"; }
    ps1_machine_bios(bios);
    own_bios = 1;
    if (!ps1_join_init(NULL)) { ps1_play_close(); return "there is not enough memory"; }
    for (i = 0; library && i < library->count; i++)
        if (!ps1_join_add(library->pieces[i])) { ps1_play_close(); return "there is not enough memory"; }
    stopped = 0;
    begins = 0;
    if (!ps1_machine_disc_put(disc, region)) { ps1_play_close(); return "its disc can't be read"; }
    ps1_machine_disc_was_in(true);
    ps1_join_state()->compiled = ps1_join_state()->interpreted = 0;
    ps1_join_start(0xBFC00000u); /* (where a console's processor starts) */
    return NULL;
}
void ps1_play_where(uint32_t* pc, uint32_t* status, uint32_t* interrupts)
{
    *pc = ps1_join_pc();
    *status = ps1_join_state()->cop0[12];
    *interrupts = ps1_machine_interrupts();
}
const Ps1UnknownCall* ps1_play_unknown_call(unsigned i) { return own_bios ? NULL : ps1_system_unknown_call(i); }
int ps1_play_stopped(uint32_t* pc) { *pc = stopped_at; return (int)stopped; }
void ps1_play_counts(uint64_t* compiled_cycles, uint64_t* interpreted)
{
    *compiled_cycles = ps1_join_state()->compiled;
    *interpreted = ps1_join_state()->interpreted;
}
void ps1_play_close(void) { ps1_join_free(); ps1_machine_close(); }
