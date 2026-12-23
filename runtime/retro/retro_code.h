/* SPDX-License-Identifier: GPL-3.0-or-later */
/* retro_code.h: finding a small console's compiled code while it runs, and noting what wasn't
 * compiled. Shared by every console in runtime/retro's care; nothing here names one.
 *
 * One RetroCode per processor, reached by pointer: a console may have several processors, and two
 * consoles may run in one program (the link cable). Not thread-safe: each belongs to the thread
 * that runs its processor.
 *
 * How a console uses it:
 *   the processor is at an address -> the console says what is there now: cartridge (which offset
 *   in the file), RAM, or neither -> retro_code_find / retro_code_find_ram. Found: call the
 *   function. Not found: run one instruction with the interpreter, note the place with
 *   retro_code_miss / _miss_ram when the interpreter just ENTERED such code, and ask again.
 *   When a run ends, retro_code_write_missed adds the notes to the game's list; the next build
 *   compiles them (tools/build_rom_code.py). */
#ifndef RECOMP_RETRO_CODE_H
#define RECOMP_RETRO_CODE_H

#include "retro_abi.h"
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct RetroCode RetroCode;

typedef struct RetroEntry
{
    const RetroFunc* func;   /* NULL: not compiled */
    uint32_t index;          /* which of its entries */
    const RetroPiece* piece; /* RAM code: the piece it is in (its bytes were just compared) */
} RetroEntry;

/* name: the processor, for the list of missed code ("sm83", "z80"): letters and digits.
 * The tables stay the library's: it must stay loaded. NULL: out of memory. */
RetroCode* retro_code_new(const char* name, const RetroFunc* const* funcs, uint32_t func_count,
                          const RetroPiece* const* pieces, uint32_t piece_count);
void retro_code_free(RetroCode* c);

/* The compiled code at a place in the cartridge */
RetroEntry retro_code_find(const RetroCode* c, uint32_t place, uint8_t state);

/* The compiled code at a RAM address, if RAM holds that code's bytes right now. at(user, address)
 * reads a byte without side effects. The bytes are compared on every call: ask only when entering
 * code, and leave it when the program writes into the piece it is in (retro_piece_holds). */
RetroEntry retro_code_find_ram(const RetroCode* c, uint32_t address, uint8_t state,
                               uint8_t (*at)(void* user, uint32_t address), void* user);
/* Whether an address is part of that piece's code */
static inline int retro_piece_holds(const RetroPiece* p, uint32_t address)
{
    if (!p) return 0;
    const uint32_t i = address - p->address;
    return i < p->length && (!p->used || p->used[i]);
}

/* Notes code that ran without being compiled; each place once. */
void retro_code_miss(RetroCode* c, uint32_t place, uint8_t state);
/* The same for RAM: keeps a copy of the memory around it (from first_byte on), which is what the
 * next build compiles. At most RETRO_MAX_RAM_NOTES per run; the same bytes at the same address
 * are noted once. */
#define RETRO_MAX_RAM_NOTES 64
#define RETRO_MAX_SNAPSHOT 8192   /* (the whole sound memory of a Genesis) */
void retro_code_miss_ram(RetroCode* c, uint32_t address, uint8_t state, uint32_t first_byte,
                         const uint8_t* bytes, uint32_t length);
uint32_t retro_code_missed_count(const RetroCode* c);

/* Adds this run's notes to a text file (path in UTF-8, on every system), keeping the lines already there and writing none twice:
 *   <processor> rom <place> <state>                                    (hex)
 *   <processor> ram <address> <state> <first byte's address> <bytes>   (hex)
 * RAM lines are long: a list of RETRO_MAX_LIST bytes gets no more of them, or a program that never
 * looks the same twice would make it grow with every session. Nothing takes old lines out (the next build compiles
 * from them), so once the list is full a new sound program is run by the interpreter for good; deleting the file
 * starts it again. "rom" lines are short and always added.
 * Returns how many lines are new, -1 when the file can't be written (the old one is then kept). */
#define RETRO_MAX_LIST (4u << 20)
int retro_code_write_missed(const RetroCode* c, const char* path);

/* Instructions by who ran them, counted by the console; `events` are those the interpreter must
 * run whatever is compiled (taking an interrupt, sleeping...). */
typedef struct RetroCounts
{
    uint64_t compiled, missed_rom, missed_ram, events;
} RetroCounts;

#ifdef __cplusplus
}
#endif
#endif
