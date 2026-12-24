/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ps1_disc.c: the console's calls for files on the disc ("cdrom:") as native code: open, read, search, the current folder,
 * sectors by number, and loading and starting a program.
 *
 * Written for RecompArch in December 2026 from nocash's public "PlayStation Specifications" (chapters "BIOS File
 * Functions", "BIOS File Execute and Flush Cache", "BIOS CDROM Functions", "CDROM File Formats") and the ISO 9660 format;
 * nothing is taken from another program or from the console's own system.
 *
 * The console sends the drive commands and waits for its interrupts. Here the sectors are read from the player's disc
 * directly and the time passes as if the drive had done it: the program stays in its call meanwhile, its interrupts go on.
 * A program that talks to the drive by itself uses the registers as before. Not described publicly, so our own choice: the
 * time a search takes, that a name fits in small letters and without its ";1", and that a read ends with the file's last sector. */
#include <string.h>

#include "ps1_cards.h"
#include "ps1_disc.h"
#include "ps1_join_api.h"
#include "ps1_machine.h"

enum { V0 = 2, A0 = 4, A1, A2, A3, S0 = 16, GP = 28, SP, FP, RA };
#define REG(n) (s->r[n])
enum { SECTOR = 2048, PATH = 128, FOLDER_SECTORS = 256, FOLDER = 2 /* a directory record's flag */ };
enum { NOT_FOUND = 0x02, GENERAL = 0x10, NO_DEVICE = 0x13, NOT_ALIGNED = 0x16, NO_HANDLE = 0x18 }; /* file errors (call B(54)) */
#define SECTOR_TIME 225792  /* cycles: 150 sectors a second */
#define SEEK_TIME 3386880   /* a tenth of a second */
#define HEADER 0x8000FF40u  /* where LoadAndExecute keeps a program's header: in the system's 64 KB, above our interrupt stack */
/* a header in memory, as the program sees it: the file's bytes 10h to 4Bh */
enum { H_PC = 0, H_GP = 4, H_TO = 8, H_SIZE = 12, H_CLEAR = 24, H_CLEAR_SIZE = 28, H_STACK = 32, H_STACK_ADD = 36, H_KEPT = 40, H_ALL = 60 };

typedef struct { uint32_t first, size, flags; char name[32]; } Entry;
static struct
{
    char folder[PATH]; /* the current one: "A/B", without the first and last stroke */
    struct { char folder[PATH], pattern[32]; uint32_t next, on; } search;
    /* What is under way, each for the call that waits for it: a handler or another thread may ask for something meanwhile.
     * Done when its time is over and the call asks again; one whose call was left for good is the first to make room */
    struct Job { uint32_t busy, n, sp, ra, a[3], value, error, kind, from, to, bytes, header; int64_t due; } job[4];
} disc;
typedef struct Job Job;
enum { NOTHING, READ, LOAD, LOAD_AND_START };

static uint8_t* at(MipsState* s, uint32_t a) { return ps1_memory(s, a); }
static uint32_t word(const uint8_t* b) { return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24; }
static uint32_t get32(MipsState* s, uint32_t a) { uint32_t v; memcpy(&v, at(s, a & ~3u), 4); return v; }
static void put32(MipsState* s, uint32_t a, uint32_t v) { memcpy(at(s, a & ~3u), &v, 4); ps1_join_written(a & ~3u, 4); }
static char upper(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; }

/* ---- the disc's folders ---- */
/* the next entry of the folder at `first`, from byte *pos on; 0: no more. Every length is checked: the disc may be damaged */
static int next_entry(uint32_t first, uint32_t size, uint32_t* pos, Entry* e)
{
    uint8_t b[SECTOR];
    uint32_t have = 0xFFFFFFFFu;
    if (size > FOLDER_SECTORS * SECTOR) size = FOLDER_SECTORS * SECTOR;
    while (*pos < size)
    {
        const uint32_t n = *pos / SECTOR, k = *pos % SECTOR;
        const uint8_t* r = b + k;
        uint32_t len;
        if (n != have) { if (!ps1_machine_disc_sector(first + n, b)) return 0; have = n; }
        if (!b[k]) { *pos = (n + 1) * SECTOR; continue; } /* (a record never goes over a sector's end) */
        if (k + 34 > SECTOR || r[0] < 34 || k + r[0] > SECTOR || (len = r[32]) == 0 || 33 + len > r[0]) return 0;
        *pos += r[0];
        if (len == 1 && r[33] < 2) continue; /* the folder itself and the one above */
        e->first = word(r + 2);
        e->size = word(r + 10);
        e->flags = r[25];
        if (len > sizeof e->name - 1) len = sizeof e->name - 1;
        memcpy(e->name, r + 33, len);
        e->name[len] = 0;
        return 1;
    }
    return 0;
}
/* '?' stands for one letter, '*' for all that follow; the disc's ";1" may be left out */
static int fits(const char* pattern, const char* name)
{
    for (; *pattern; pattern++, name++)
    {
        if (*pattern == '*') return 1;
        if (*name ? *pattern != '?' && upper(*pattern) != upper(*name) : 1) return 0;
    }
    return !*name || *name == ';';
}
/* a path (length n) from the root on: 1 and what is there */
static int look_up(const char* path, uint32_t n, Entry* e)
{
    uint8_t b[SECTOR];
    if (!ps1_machine_disc_sector(16, b) || b[0] != 1 || memcmp(b + 1, "CD001", 5)) return 0;
    memset(e, 0, sizeof *e);
    e->first = word(b + 158); e->size = word(b + 166); e->flags = FOLDER;
    while (n)
    {
        char part[32];
        uint32_t k = 0, pos = 0, first = e->first, size = e->size;
        while (k < n && path[k] != '/') k++;
        if (!k || k >= sizeof part || !(e->flags & FOLDER)) return 0;
        memcpy(part, path, k);
        part[k] = 0;
        path += k; n -= k;
        if (n) { path++; n--; }
        do if (!next_entry(first, size, &pos, e)) return 0; while (!fits(part, e->name));
    }
    return 1;
}
/* "cdrom:\FOLDER\NAME.EXT;1" as a path from the root, with '/' between; without a first stroke it begins in the current
 * folder. 0, or an error; NO_DEVICE: a name for somebody else */
static uint32_t read_path(MipsState* s, uint32_t a, char* path)
{
    static const char DEVICE[] = "cdrom";
    uint32_t i, n = 0;
    memset(path, 0, PATH);
    for (i = 0; i < 5; i++) if (*at(s, a + i) != DEVICE[i]) return NO_DEVICE;
    for (a += 5, i = 0; i < 3 && *at(s, a) >= '0' && *at(s, a) <= '9'; i++) a++; /* (a drive's number means nothing) */
    if (*at(s, a++) != ':') return NO_DEVICE;
    if (*at(s, a) != '\\' && *at(s, a) != '/' && disc.folder[0]) { n = (uint32_t)strlen(disc.folder); memcpy(path, disc.folder, n); path[n++] = '/'; }
    for (;;)
    {
        char c = (char)*at(s, a++);
        if (c == '\\') c = '/';
        if (!c) break;
        if (c == '/' && (!n || path[n - 1] == '/')) continue;
        if (n >= PATH - 1) { path[PATH - 1] = 0; return NOT_FOUND; } /* (a current folder of 127 letters fills it with no end) */
        path[n++] = c;
    }
    if (n && path[n - 1] == '/') n--;
    path[n] = 0;
    return 0;
}
static uint32_t find_file(MipsState* s, uint32_t a, Entry* e)
{
    char path[PATH];
    const uint32_t error = read_path(s, a, path);
    return error ? error : !look_up(path, (uint32_t)strlen(path), e) || e->flags & FOLDER ? NOT_FOUND : 0;
}
/* (a damaged file may say that it is larger than all of memory: nobody waits hours for that) */
static int too_large(MipsState* s, uint32_t bytes) { return bytes > s->ram_mask + 1; }
static uint32_t whole_sectors(uint32_t bytes) { return bytes / SECTOR + (bytes % SECTOR != 0); }
/* from the disc into the program's memory */
static int load(MipsState* s, uint32_t from, uint32_t to, uint32_t bytes)
{
    uint8_t b[SECTOR];
    uint32_t i, k;
    for (i = 0; i < bytes; i += SECTOR)
    {
        const uint32_t n = bytes - i < SECTOR ? bytes - i : SECTOR;
        if (!ps1_machine_disc_sector(from + i / SECTOR, b)) return 0;
        for (k = 0; k < n; k++) *at(s, to + i + k) = b[k];
        ps1_join_written(to + i, n);
    }
    return 1;
}

/* ---- starting a program (DoExecute) ----
 * What the program that calls has in the registers it wants back lies in the header, whose address the new program must keep
 * in S0, as every function keeps it. */
static const uint8_t KEPT[5] = { S0, GP, FP, SP, RA };
static int start(MipsState* s, uint32_t header, uint32_t first, uint32_t second)
{
    uint32_t i, a = get32(s, header + H_CLEAR), n = get32(s, header + H_CLEAR_SIZE);
    const uint32_t stack = get32(s, header + H_STACK);
    for (i = 0; i < 5; i++) put32(s, header + H_KEPT + 4 * i, REG(KEPT[i]));
    if (n > s->ram_mask) n = 0; /* (a header that says so is damaged) */
    for (i = 0; i < n; i++) *at(s, a + i) = 0;
    if (n) ps1_join_written(a, n);
    s->cycles += n; /* (the console clears a word in about four cycles) */
    if (stack) REG(SP) = REG(FP) = stack + get32(s, header + H_STACK_ADD);
    REG(GP) = get32(s, header + H_GP);
    REG(A0) = first;
    REG(A1) = second;
    REG(S0) = header;
    REG(RA) = PS1_DISC_BACK;
    s->pc = get32(s, header + H_PC);
    return 2;
}
void ps1_disc_program_ended(MipsState* s)
{
    const uint32_t header = REG(S0);
    uint32_t i;
    for (i = 0; i < 5; i++) REG(KEPT[i]) = get32(s, header + H_KEPT + 4 * i);
    REG(V0) = 1;
    s->pc = REG(RA);
}

/* ---- a call that takes time ---- */
/* the first time: what will be the answer. The program stays in its call; asked again after the time, the work is done */
static Job* begin(MipsState* s, uint32_t n, uint32_t sectors, uint32_t value, uint32_t error)
{
    Job* j = disc.job;
    uint32_t i;
    for (i = 1; i < 4 && j->busy; i++) if (!disc.job[i].busy || disc.job[i].due < j->due) j = &disc.job[i];
    memset(j, 0, sizeof *j);
    j->busy = 1;
    j->n = n; j->sp = REG(SP); j->ra = REG(RA);
    for (i = 0; i < 3; i++) j->a[i] = REG(A0 + i);
    j->value = value; j->error = error;
    j->due = ps1_machine_time() + SEEK_TIME + (int64_t)sectors * SECTOR_TIME;
    return j;
}
static int finish(MipsState* s, Job* j)
{
    uint32_t error = j->error;
    j->busy = 0;
    REG(V0) = j->value;
    if (j->kind != NOTHING && !load(s, j->from, j->to, j->bytes)) { error = GENERAL; REG(V0) = j->kind == READ ? 0xFFFFFFFFu : 0; }
    else if (j->kind >= LOAD) ps1_join_flush();
    if (error) ps1_file_error(error);
    if (j->kind != LOAD_AND_START) return 1;
    if (error) { s->pc = PS1_DISC_STOP; return 2; }
    s->cop0[12] |= 0x401;
    return start(s, j->header, 1, 0);
}

/* LoadExeHeader, LoadExeFile: the header now (nobody sees it before the call is over), the program when the time is over */
static int load_program(MipsState* s, uint32_t n, uint32_t name, uint32_t header, uint32_t kind)
{
    uint8_t b[SECTOR];
    Entry e;
    uint32_t error = find_file(s, name, &e), i;
    Job* j;
    if (!error && (!ps1_machine_disc_sector(e.first, b) || memcmp(b, "PS-X EXE", 8))) error = GENERAL;
    j = begin(s, n, 1, !error, error);
    j->header = header;
    j->kind = kind;
    if (error) return 2;
    for (i = 0; i < H_ALL; i++) *at(s, header + i) = b[0x10 + i];
    ps1_join_written(header, H_ALL);
    if (kind == LOAD_AND_START) { put32(s, header + H_STACK, REG(A1)); put32(s, header + H_STACK_ADD, REG(A2)); }
    if (kind == NOTHING) return 2;
    j->from = e.first + 1;
    j->to = word(b + 0x18);
    j->bytes = word(b + 0x1C);
    if (e.size < SECTOR) j->bytes = 0;
    else if (j->bytes > e.size - SECTOR) j->bytes = e.size - SECTOR; /* (what the file doesn't have isn't read from its neighbour) */
    if (too_large(s, j->bytes)) { j->bytes = 0; j->value = 0; j->error = GENERAL; return 2; }
    j->due += (int64_t)whole_sectors(j->bytes) * SECTOR_TIME;
    return 2;
}

/* ---- searching ---- */
static int describe(MipsState* s, uint32_t to)
{
    Entry folder, e;
    uint32_t i;
    REG(V0) = 0;
    if (!look_up(disc.search.folder, (uint32_t)strlen(disc.search.folder), &folder) || !(folder.flags & FOLDER)) return 1;
    while (next_entry(folder.first, folder.size, &disc.search.next, &e))
    {
        uint8_t d[40];
        if (e.flags & FOLDER || !fits(disc.search.pattern, e.name)) continue;
        memset(d, 0, sizeof d);
        for (i = 0; i < 19 && e.name[i]; i++) d[i] = (uint8_t)e.name[i];
        for (i = 0; i < 4; i++) { d[24 + i] = (uint8_t)(e.size >> 8 * i); d[32 + i] = (uint8_t)(e.first >> 8 * i); }
        for (i = 0; i < sizeof d; i++) *at(s, to + i) = d[i];
        ps1_join_written(to, sizeof d);
        REG(V0) = to;
        break;
    }
    return 1;
}
static int search(MipsState* s, uint32_t a, uint32_t to)
{
    char path[PATH];
    const uint32_t error = read_path(s, a, path);
    char* last;
    disc.search.on = 0;
    if (error == NO_DEVICE) return 0;
    disc.search.on = 1;
    disc.search.next = 0;
    disc.search.pattern[0] = 0;
    REG(V0) = 0;
    if (error) { disc.search.next = 0xFFFFFFFFu; return 1; } /* (the path is looked into only when it is whole) */
    last = strrchr(path, '/');
    if (strlen(last ? last + 1 : path) >= sizeof disc.search.pattern) { disc.search.next = 0xFFFFFFFFu; return 1; }
    if (last) { memcpy(disc.search.pattern, last + 1, strlen(last + 1) + 1); *last = 0; }
    else { memcpy(disc.search.pattern, path, strlen(path) + 1); path[0] = 0; }
    if (!disc.search.pattern[0]) memcpy(disc.search.pattern, "*", 2);
    memcpy(disc.search.folder, path, sizeof path);
    return describe(s, to);
}

/* ---- the calls ---- */
static int open_file(MipsState* s, uint32_t n)
{
    Entry e;
    uint32_t error = find_file(s, REG(A0), &e), fd = 0;
    if (error == NO_DEVICE) return 0;
    if (!error && !(fd = ps1_file_new(PS1_ON_DISC, e.first, e.size, REG(A1)))) error = NO_HANDLE;
    begin(s, n, 1, error ? 0xFFFFFFFFu : fd, error);
    return 2;
}
static int read_file(MipsState* s, uint32_t n, Ps1File* f, uint32_t to, uint32_t bytes)
{
    uint32_t left;
    Job* j;
    if (bytes % SECTOR || f->pos % SECTOR || f->pos >= f->size) { f->error = NOT_ALIGNED; ps1_file_error(NOT_ALIGNED); REG(V0) = 0xFFFFFFFFu; return 1; }
    left = whole_sectors(f->size - f->pos);
    if (bytes / SECTOR > left) bytes = left * SECTOR;
    if (too_large(s, bytes)) { f->error = GENERAL; ps1_file_error(GENERAL); REG(V0) = 0xFFFFFFFFu; return 1; }
    j = begin(s, n, bytes / SECTOR, bytes, 0);
    j->kind = READ;
    j->from = f->first + f->pos / SECTOR; j->to = to; j->bytes = bytes;
    f->pos += bytes;
    return 2;
}
int ps1_disc_call(MipsState* s, uint32_t table, uint32_t n)
{
    const uint32_t a = REG(A0), b = REG(A1), c = REG(A2);
    Ps1File* f;
    Job* j;
    if (table == 0 && n <= 4) { table = 1; n += 0x32; } /* (the file calls are in both tables) */
    if (table > 1) return 0;
    n |= table << 8;
    for (j = disc.job; j < disc.job + 4; j++)
        if (j->busy && j->n == n && j->sp == REG(SP) && j->ra == REG(RA) && j->a[0] == a && j->a[1] == b && j->a[2] == c)
        {
            if (ps1_machine_time() >= j->due) return finish(s, j);
            s->cycles += 200;
            return 2;
        }
    switch (n)
    {
    case 0x41: return load_program(s, n, a, b, NOTHING);
    case 0x42: return load_program(s, n, a, b, LOAD);
    case 0x43: return start(s, a, b, c);
    case 0x51: return load_program(s, n, a, HEADER, LOAD_AND_START);
    case 0x54: case 0x56: REG(V0) = 1; return 1; /* CdInit, CdRemove: the drive is ready */
    case 0xA4: { Entry e; const uint32_t error = find_file(s, a, &e); REG(V0) = error ? 0xFFFFFFFFu : e.first; return 1; }
    case 0xA5:
        if (too_large(s, a > 0xFFFFF ? 0xFFFFFFFFu : a * SECTOR)) { REG(V0) = 0xFFFFFFFFu; return 1; }
        j = begin(s, n, a, a, 0);
        j->kind = READ; j->from = b; j->to = c; j->bytes = a * SECTOR;
        return 2;
    case 0x132: return open_file(s, n);
    case 0x134: return (f = ps1_file(a)) != 0 && f->slot == PS1_ON_DISC ? read_file(s, n, f, b, c) : 0;
    case 0x135: if (!(f = ps1_file(a)) || f->slot != PS1_ON_DISC) return 0; REG(V0) = 0; return 1; /* (nothing is written) */
    case 0x140:
    {
        char path[PATH];
        const uint32_t error = read_path(s, a, path);
        if (error == NO_DEVICE) return 0;
        if (!error) memcpy(disc.folder, path, sizeof path); /* (whether it exists isn't looked at, as on the console) */
        REG(V0) = !error;
        return 1;
    }
    case 0x142: return search(s, a, b);
    case 0x143: return disc.search.on ? describe(s, a) : 0;
    default: return 0;
    }
}
void ps1_disc_start(void) { memset(&disc, 0, sizeof disc); }
