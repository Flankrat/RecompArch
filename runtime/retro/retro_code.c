/* SPDX-License-Identifier: GPL-3.0-or-later */
/* retro_code.c: see retro_code.h */
#include "retro_code.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

/* A table from (place, state) to a function's entry: open addressing, at most half full */
typedef struct Slot
{
    uint64_t key;   /* (place << 8 | state) + 1; 0: free */
    uint32_t func, index;
} Slot;

typedef struct RamNote
{
    uint32_t address, first, length;
    uint8_t state;
    uint8_t* bytes;
} RamNote;

struct RetroCode
{
    char name[16];
    const RetroFunc* const* funcs;
    const RetroPiece* const* pieces;
    uint32_t piece_count;
    Slot* slots;
    uint64_t mask;
    /* the places noted this run: a set like the one above, growing */
    uint64_t* missed;
    uint64_t missed_mask;
    uint32_t missed_count;
    RamNote ram[RETRO_MAX_RAM_NOTES];
    uint32_t ram_count;
};

static uint64_t key_of(uint32_t place, uint8_t state) { return ((uint64_t)place << 8 | state) + 1; }
static uint64_t mix(uint64_t k)
{
    k *= 0x9E3779B97F4A7C15ull;
    return k ^ k >> 32;
}

RetroCode* retro_code_new(const char* name, const RetroFunc* const* funcs, uint32_t func_count,
                          const RetroPiece* const* pieces, uint32_t piece_count)
{
    RetroCode* c = (RetroCode*)calloc(1, sizeof *c);
    if (!c) return NULL;
    snprintf(c->name, sizeof c->name, "%s", name);
    c->funcs = funcs;
    c->pieces = pieces;
    c->piece_count = piece_count;
    uint64_t entries = 0, size = 16;
    for (uint32_t f = 0; f < func_count; f++) entries += funcs[f]->count;
    while (size < entries * 2) size *= 2;
    c->mask = size - 1;
    c->slots = (Slot*)calloc((size_t)size, sizeof *c->slots);
    c->missed_mask = 255;
    c->missed = (uint64_t*)calloc(256, sizeof *c->missed);
    if (!c->slots || !c->missed)
    {
        retro_code_free(c);
        return NULL;
    }
    for (uint32_t f = 0; f < func_count; f++)
        for (uint32_t i = 0; i < funcs[f]->count; i++)
        {
            const uint64_t k = key_of(funcs[f]->place[i], funcs[f]->state ? funcs[f]->state[i] : 0);
            uint64_t s = mix(k) & c->mask;
            while (c->slots[s].key && c->slots[s].key != k) s = (s + 1) & c->mask;
            if (!c->slots[s].key) c->slots[s] = (Slot){ k, f, i };   /* (listed twice: the first counts) */
        }
    return c;
}

void retro_code_free(RetroCode* c)
{
    if (!c) return;
    for (uint32_t i = 0; i < c->ram_count; i++) free(c->ram[i].bytes);
    free(c->slots);
    free(c->missed);
    free(c);
}

RetroEntry retro_code_find(const RetroCode* c, uint32_t place, uint8_t state)
{
    RetroEntry e = { NULL, 0, NULL };
    const uint64_t k = key_of(place, state);
    for (uint64_t s = mix(k) & c->mask; c->slots[s].key; s = (s + 1) & c->mask)
        if (c->slots[s].key == k)
        {
            e.func = c->funcs[c->slots[s].func];
            e.index = c->slots[s].index;
            break;
        }
    return e;
}

RetroEntry retro_code_find_ram(const RetroCode* c, uint32_t address, uint8_t state,
                               uint8_t (*at)(void* user, uint32_t address), void* user)
{
    RetroEntry e = { NULL, 0, NULL };
    for (uint32_t p = 0; p < c->piece_count; p++)
    {
        const RetroPiece* piece = c->pieces[p];
        if (address - piece->address >= piece->length) continue;
        uint32_t i = 0;
        while (i < piece->func.count && (piece->func.place[i] != address ||
                                         (piece->func.state ? piece->func.state[i] : 0) != state)) i++;
        if (i == piece->func.count) continue;
        uint32_t b = 0;
        while (b < piece->length && ((piece->used && !piece->used[b]) || at(user, piece->address + b) == piece->bytes[b])) b++;
        if (b < piece->length) continue;
        e.func = &piece->func;
        e.index = i;
        e.piece = piece;
        break;
    }
    return e;
}

static int grow_missed(RetroCode* c)
{
    const uint64_t size = (c->missed_mask + 1) * 2;
    uint64_t* bigger = (uint64_t*)calloc((size_t)size, sizeof *bigger);
    if (!bigger) return 0;
    for (uint64_t i = 0; i <= c->missed_mask; i++)
        if (c->missed[i])
        {
            uint64_t s = mix(c->missed[i]) & (size - 1);
            while (bigger[s]) s = (s + 1) & (size - 1);
            bigger[s] = c->missed[i];
        }
    free(c->missed);
    c->missed = bigger;
    c->missed_mask = size - 1;
    return 1;
}

void retro_code_miss(RetroCode* c, uint32_t place, uint8_t state)
{
    const uint64_t k = key_of(place, state);
    uint64_t s = mix(k) & c->missed_mask;
    while (c->missed[s] && c->missed[s] != k) s = (s + 1) & c->missed_mask;
    if (c->missed[s]) return;
    if (c->missed_count * 2 >= c->missed_mask)
    {
        if (!grow_missed(c)) return;   /* (no memory: this one isn't noted) */
        s = mix(k) & c->missed_mask;
        while (c->missed[s]) s = (s + 1) & c->missed_mask;
    }
    c->missed[s] = k;
    c->missed_count++;
}

void retro_code_miss_ram(RetroCode* c, uint32_t address, uint8_t state, uint32_t first_byte,
                         const uint8_t* bytes, uint32_t length)
{
    if (length > RETRO_MAX_SNAPSHOT) length = RETRO_MAX_SNAPSHOT;
    const uint32_t at = address - first_byte;
    if (at >= length) return;
    for (uint32_t i = 0; i < c->ram_count; i++)
    {
        /* the same code: the same bytes from the address on (what lies around it changes) */
        const RamNote* n = &c->ram[i];
        const uint32_t there = n->length - (n->address - n->first), here = length - at;
        const uint32_t both = there < here ? there : here;
        if (n->address == address && n->state == state &&
            !memcmp(n->bytes + (n->address - n->first), bytes + at, both < 16 ? both : 16)) return;
    }
    if (c->ram_count == RETRO_MAX_RAM_NOTES) return;
    uint8_t* copy = (uint8_t*)malloc(length);
    if (!copy) return;
    memcpy(copy, bytes, length);
    c->ram[c->ram_count++] = (RamNote){ address, first_byte, length, state, copy };
}

uint32_t retro_code_missed_count(const RetroCode* c) { return c->missed_count + c->ram_count; }

/* ---- the list file ---- */

/* The C library's functions with UTF-8 paths: Windows' own take another encoding */
#ifdef _WIN32
#define PATH_ROOM 1200
static int wide(const char* path, wchar_t* out) { return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, out, PATH_ROOM) > 0; }
static FILE* open_file(const char* path, int write)
{
    wchar_t w[PATH_ROOM];
    return wide(path, w) ? _wfopen(w, write ? L"wb" : L"rb") : NULL;
}
static int replace_file(const char* from, const char* to)
{
    wchar_t f[PATH_ROOM], t[PATH_ROOM];
    return wide(from, f) && wide(to, t) && MoveFileExW(f, t, MOVEFILE_REPLACE_EXISTING);
}
#else
static FILE* open_file(const char* path, int write) { return fopen(path, write ? "wb" : "rb"); }
static int replace_file(const char* from, const char* to) { return rename(from, to) == 0; }
#endif

typedef struct Lines
{
    char** line;
    size_t count, room;
} Lines;

static int add_line(Lines* l, const char* text, size_t n)
{
    for (size_t i = 0; i < l->count; i++)
        if (strlen(l->line[i]) == n && !memcmp(l->line[i], text, n)) return 0;
    if (l->count == l->room)
    {
        const size_t room = l->room ? l->room * 2 : 64;
        char** bigger = (char**)realloc(l->line, room * sizeof *bigger);
        if (!bigger) return 0;
        l->line = bigger;
        l->room = room;
    }
    char* copy = (char*)malloc(n + 1);
    if (!copy) return 0;
    memcpy(copy, text, n);
    copy[n] = 0;
    l->line[l->count++] = copy;
    return 1;
}

int retro_code_write_missed(const RetroCode* c, const char* path)
{
    Lines all = { 0 };
    static const char head[] = "# code this game ran that wasn't compiled yet; the next build compiles it";
    add_line(&all, head, sizeof head - 1);
    char text[64 + RETRO_MAX_SNAPSHOT * 2 + 64];
    FILE* f = open_file(path, 0);
    size_t size = 0;
    if (f)
    {
        while (fgets(text, sizeof text, f))
        {
            size_t n = strcspn(text, "\r\n");
            size += n + 1;
            if (n) add_line(&all, text, n);
        }
        fclose(f);
    }
    int added = 0;
    for (uint64_t i = 0; i <= c->missed_mask; i++)
        if (c->missed[i])
        {
            const uint64_t k = c->missed[i] - 1;
            const int n = snprintf(text, sizeof text, "%s rom %x %x", c->name, (unsigned)(k >> 8), (unsigned)(k & 0xFF));
            added += add_line(&all, text, (size_t)n);
        }
    for (uint32_t i = 0; i < c->ram_count; i++)
    {
        const RamNote* r = &c->ram[i];
        if (size >= RETRO_MAX_LIST) break;
        int n = snprintf(text, sizeof text, "%s ram %x %x %x ", c->name, (unsigned)r->address, r->state, (unsigned)r->first);
        for (uint32_t b = 0; b < r->length; b++) n += snprintf(text + n, sizeof text - (size_t)n, "%02x", r->bytes[b]);
        if (add_line(&all, text, (size_t)n)) added++, size += (size_t)n + 1;
    }
    int ok = 1;
    if (added)
    {
        char tmp[1100];
        ok = snprintf(tmp, sizeof tmp, "%s.tmp", path) < (int)sizeof tmp && (f = open_file(tmp, 1)) != NULL;
        if (ok)
        {
            for (size_t i = 0; i < all.count; i++) ok &= fprintf(f, "%s\n", all.line[i]) > 0;
            ok &= fclose(f) == 0;
            ok = ok && replace_file(tmp, path);
        }
    }
    for (size_t i = 0; i < all.count; i++) free(all.line[i]);
    free(all.line);
    return ok ? added : -1;
}
