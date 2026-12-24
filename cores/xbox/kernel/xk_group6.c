/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 RecompArch contributors
 *
 * Memory of the original Xbox: who has which of the 16384 pages, and what stands behind which address.
 * Rn in a comment is a rule of NOTE.md; DESIGN.md explains the layout.
 *
 * Everything below works on one set of notes behind one lock. No function here asks xk_mem or writes a line while it holds
 * the lock: lines are collected in a Talk and written afterwards. */
#include "xk_group6.h"

#include <string.h>

#define PAGE        4096u
#define RAM_BYTES   0x04000000u
#define RAM_PAGES   16384u
#define WINDOW      0x80000000u
#define LOW_PAGES   0x80000u              /* pages below the window */
#define SEEN_PAGES  (LOW_PAGES + RAM_PAGES) /* the end of the window, as a page number */
#define DEVICES     0xF0000000u
#define STEP_PAGES  16u                   /* reservations start at multiples of 65536 */
#define TOP_FIRST   0x3FF0u               /* the system's 64 KB (R51); the chip's piece ends here */
#define TOP_PAGES   16u
#define CHIP_PAGES  5u
#define NONE        0xFFFFFFFFu

#define ST_OK            0x00000000u
#define ST_FAULT         0xC0000005u
#define ST_ARGUMENT      0xC000000Du
#define ST_NO_MEMORY     0xC0000017u
#define ST_NO_FIT        0xC0000018u
#define ST_TOO_MUCH      0xC000001Au
#define ST_RIGHTS        0xC0000045u
#define ST_NOT_START     0xC000009Fu
#define ST_NOTHING_THERE 0xC00000A0u
#define ST_THIRD         0xC00000F1u

#define DO_COMMIT   0x1000u
#define DO_RESERVE  0x2000u
#define DO_DECOMMIT 0x4000u
#define DO_RELEASE  0x8000u
#define DO_RESET    0x80000u
#define FROM_TOP    0x100000u
#define NO_ZEROS    0x800000u
#define BIG_PAGES   0xA0000000u

/* ---- The notes ---- */

enum { OWN_FREE, OWN_CONTIGUOUS, OWN_POOL, OWN_STACK, OWN_CACHE, OWN_SYSTEM, OWN_IMAGE, OWN_VIRTUAL, OWN_CHIP, OWN_TOP, OWNERS };

#define F_SERVES  1u  /* its unit stands behind addresses below the window (R5) */
#define F_MARK    2u  /* outlives a restart (R20) */
#define F_PLACED  4u  /* from the list of R56 */
#define F_PROGRAM 8u  /* from xk_memory_take */
#define F_SHEET   16u /* a pool page that is split into blocks */
#define F_MAKING  32u /* round 2: chosen by a call that is writing its zeros without the lock; answers as if nothing were there (R62) */
#define F_NEWC    64u /* round 2: a RAM page of the commit at work; while n.hiding is 1 it is held by nobody (R62) */

#define ZEROS_IN_LOCK 65536u /* R60: at most this many bytes of zeros in one stretch of the lock */

typedef struct RamPage {
    uint8_t owner;
    uint8_t flags;
    uint16_t rights; /* of its window address */
    uint16_t locks;
    uint16_t head;   /* first page of the piece it belongs to */
    uint16_t count;  /* pages of that piece */
    uint16_t sheet;  /* with F_SHEET */
    uint16_t bytes;  /* a small block that has the page for itself; else 0 */
    uint16_t tag;    /* index into tags */
} RamPage;

/* One number for each address page below the window: RAM page, rights, and whether there is RAM at all. */
#define V_RAM    0x00003FFFu
#define V_SHIFT  14
#define V_RIGHTS 0x7FFu
#define V_HERE   0x02000000u
#define V_NEW    0x04000000u /* only inside commit() and decommit(): part of the call at work */

typedef struct Range { /* a reservation, or a placed piece */
    uint32_t first, count; /* pages */
    uint32_t here;         /* pages with RAM */
    uint16_t rights;       /* when it was reserved */
    uint16_t placed;
} Range;
#define MAX_RANGES 40960u

#define SLOT       8u
#define SLOTS      512u
#define SMALL_MOST 4080u
#define MAX_SHEETS 4096u
#define NO_SHEET   0xFFFFu
#define E_SLOTS    0x03FFu
#define E_ODD      0x4000u /* starts at the second of its two slots */
#define E_PROGRAM  0x8000u

typedef struct Sheet {
    uint64_t used[SLOTS / 64u];
    uint16_t entry[SLOTS / 2u]; /* by first slot / 2; 0: no block starts there */
    uint16_t tag[SLOTS / 2u];
    uint16_t next, prev;        /* in the list of its gap */
    uint16_t gap;               /* slots in the longest gap */
    uint16_t page, blocks;
} Sheet;
#define LISTS (SLOTS + 1u)

typedef struct Tag {
    uint32_t tag, blocks, bytes;
    uint16_t next;
} Tag;
#define MAX_TAGS 4096u /* 0 collects what has no room */

static struct Notes {
    int ready, started;
    uint32_t first, end; /* the range for virtual memory, in pages */
    uint32_t unit;       /* pages */
    uint32_t chip;       /* pages */
    uint32_t hint;       /* no usable page below */
    uint32_t lowest;     /* fewest free pages so far */
    uint32_t freed_locked, freed_locked_at; /* R49, for the call that is running */
    uint32_t hiding;     /* round 2: 1 while a commit is at work; its pages (V_NEW, F_NEWC) answer as if nothing were there */
    uint32_t pending;    /* round 2: RAM pages a commit has chosen but not yet noted down; already counted as given out (R62) */
    uint32_t owned[OWNERS];
    uint32_t range_count, reserved; /* reserved: pages, without placed ones */
    uint32_t spare;      /* the sheet of the empty page that is kept, or NONE */
    uint32_t idle_sheets;
    RamPage ram[RAM_PAGES];
    uint32_t low[LOW_PAGES];
    Range range[MAX_RANGES];
    Sheet sheet[MAX_SHEETS];
    uint16_t idle_sheet[MAX_SHEETS];
    uint16_t list[LISTS];
    uint64_t list_bits[LISTS / 64u + 1u];
    Tag tag[MAX_TAGS];
    uint16_t tag_list[MAX_TAGS];
    uint16_t idle_tag;
} n;

/* Round 2: guarded by the second lock (xk_memory_work_begin), not by the short one. Only one commit runs at a time.
 * commit_plan: the RAM unit for each address unit of the commit at work. A commit needs at most 16384 units that have RAM
 * already plus at most 16384 new ones (more is refused before the plan is made). */
static uint32_t commit_plan[2u * RAM_PAGES];
static int commit_may_wait; /* 1 while 182, 184, 199 or 217 holds the second lock: the call may give the short lock back between stretches */
/* Round 2, third writer (R60): limits of one stretch of the short lock. */
#define CALLS_IN_STRETCH 16u    /* calls of show, hide and rights together */
#define NOTES_IN_STRETCH 16384u /* notes about pages looked at or written */
#define RUN_MOST         4096u  /* pages in one call of show or hide (each costs up to three notes) */
/* What 17's and 199's page_free collect for R49 is moved here before the lock is given back, so that another call's leave()
 * doesn't report it as its own (guarded by the second lock). */
static uint32_t kept_locked, kept_locked_at;

/* Round 3 (R60): what one stretch of the short lock did, counted for the tests with XK_GROUP6_CHECK: page notes that usable(),
 * set_owner() and page_free() touched, and notes that stretch_need() was told. The test reads and clears both at every unlock. */
#ifdef XK_GROUP6_CHECK
static uint32_t check_touched, check_told;
#define TOUCH(k) (check_touched += (k))
#else
#define TOUCH(k) ((void)0)
#endif

/* ---- Round 2 (R60): stretches of the short lock ---- */

/* local: the call doesn't hold the second lock (15, 165, 166, take), so what page_free() collected for R49 is kept in the
 * Stretch itself instead of the shared kept_locked (which the second lock guards). */
typedef struct Stretch { unsigned calls; uint32_t notes; int may; int local; uint32_t kept, kept_at; } Stretch;

/* Counts what the next step of a call does inside the lock. If it wouldn't fit into this stretch any more (R60), the lock is
 * given back and taken again first. `may` is 0 for start and restart: they stay one stretch. What page_free() collected for R49
 * is kept aside meanwhile, so that another call's leave() doesn't report it as its own. */
static void stretch_keep(Stretch *st)
{
    if (n.freed_locked) {
        uint32_t *const kept = st->local ? &st->kept : &kept_locked, *const at = st->local ? &st->kept_at : &kept_locked_at;
        *at = *kept ? *at : n.freed_locked_at;
        *kept += n.freed_locked;
        n.freed_locked = 0;
    }
}

/* Gives the lock back and takes it again: a new stretch. */
static void stretch_gap(Stretch *st)
{
    stretch_keep(st);
    xk_memory_unlock();
    xk_memory_lock();
    st->calls = 0;
    st->notes = 0;
}

static void stretch_need(Stretch *st, unsigned calls, uint32_t notes)
{
    if (st->may && (st->calls + calls > CALLS_IN_STRETCH || st->notes + notes > NOTES_IN_STRETCH)) stretch_gap(st);
    st->calls += calls;
    st->notes += notes;
#ifdef XK_GROUP6_CHECK
    check_told += notes;
#endif
}

/* Round 3: the end of a call with a local Stretch: what it kept aside for R49 is reported by its own leave(). */
static void stretch_kept_back(Stretch *st)
{
    if (!st->kept) return;
    if (!n.freed_locked) n.freed_locked_at = st->kept_at;
    n.freed_locked += st->kept;
    st->kept = 0;
}

/* ---- Lines for the log (R59) ---- */

enum {
    F_15, F_17, F_23, F_165, F_166, F_168, F_171, F_173, F_175, F_176, F_178, F_179, F_180, F_181, F_182, F_184, F_199, F_217,
    F_START, F_RESTART, F_TAKE, F_GIVE, FUNCTIONS
};
static const char *const function_name[FUNCTIONS] = {
    "ExAllocatePoolWithTag", "ExFreePool", "ExQueryPoolBlockSize", "MmAllocateContiguousMemory", "MmAllocateContiguousMemoryEx",
    "MmClaimGpuInstanceMemory", "MmFreeContiguousMemory", "MmGetPhysicalAddress", "MmLockUnlockBufferPages",
    "MmLockUnlockPhysicalPage", "MmPersistContiguousMemory", "MmQueryAddressProtect", "MmQueryAllocationSize",
    "MmQueryStatistics", "MmSetAddressProtect", "NtAllocateVirtualMemory", "NtFreeVirtualMemory", "NtQueryVirtualMemory",
    "xk_group6_start", "xk_group6_restart", "xk_memory_take", "xk_memory_give"
};

enum {
    W_STOPPED, W_VARIABLE, W_RIGHTS, W_NO_RAM, W_NO_ADDRESSES, W_NO_SHOW, W_NO_NOTE, W_BIT31, W_ALIGNMENT, W_NOT_START, W_PROGRAM,
    W_LEFT_OUT, W_LOCK, W_FREED_LOCKED, W_BIG_PAGES, W_NO_PHYSICAL, W_CHIP, W_PLACED, W_SETUP, W_PIECE, W_CHIP_SHORT, REASONS
};
static const char *const reason[REASONS] = {
    "called before the start",
    "a variable isn't in memory (address, bytes)",
    "wrong rights (address, rights)",
    "no RAM left in the form that is needed (bytes asked for, bytes available)",
    "no free addresses for this size (bytes asked for, ZeroBits)",
    "the program couldn't show the memory (address, bytes)",
    "no room for one more note (address, bytes)",
    "the lowest address is a window address; bit 31 taken off (before, after)",
    "the alignment isn't a power of two; rounded up (before, after)",
    "nothing that can be given back or asked about starts here (address)",
    "this memory belongs to the program, not to the game (address)",
    "pages left out that nobody holds or that aren't of the right kind (first address, pages)",
    "lock counts left as they were: at their end, or nobody holds the page (first address, pages)",
    "memory given back while it was locked; a device may still use it (first address, pages)",
    "large pages don't exist (type, bytes)",
    "no RAM behind this address (address)",
    "the chip's piece can't grow to this size (bytes asked for, bytes now)",
    "memory placed at the start can't be given back (address, bytes)",
    "the settings can't be used (first, last)",
    "this piece of the list doesn't fit (address, its place in the list from 0)",
    "a marked piece lies where the chip's piece begins; it stays shorter (bytes wanted, bytes now)"
};
#define LINES_EACH 4u

static uint32_t said[FUNCTIONS][REASONS];

typedef struct Talk {
    unsigned function, lines;
    struct { unsigned why, last; uint32_t a, b; } line[6];
} Talk;

/* Inside the lock. */
static void say(Talk *talk, unsigned why, uint32_t a, uint32_t b)
{
    uint32_t *times = &said[talk->function][why];
    if (*times != UINT32_MAX) ++*times;
    if (*times > LINES_EACH || talk->lines == sizeof talk->line / sizeof talk->line[0]) return;
    talk->line[talk->lines].why = why;
    talk->line[talk->lines].last = *times == LINES_EACH;
    talk->line[talk->lines].a = a;
    talk->line[talk->lines].b = b;
    talk->lines++;
}

static void take_lock(Talk *talk, unsigned function)
{
    talk->function = function;
    talk->lines = 0;
    xk_memory_lock();
}

static void leave(Talk *talk)
{
    if (n.freed_locked) say(talk, W_FREED_LOCKED, n.freed_locked_at, n.freed_locked); /* R49 */
    n.freed_locked = 0;
    if (n.started && n.owned[OWN_FREE] - n.pending < n.lowest) n.lowest = n.owned[OWN_FREE] - n.pending;
    xk_memory_unlock();
    for (unsigned i = 0; i < talk->lines; i++)
        xk_note("%s: %s 0x%08X, 0x%08X%s", function_name[talk->function], reason[talk->line[i].why], (unsigned)talk->line[i].a,
                (unsigned)talk->line[i].b, talk->line[i].last ? "; from now on only counted" : "");
}

/* Takes the lock. 0, and no lock, if the group isn't started. */
static int enter(Talk *talk, unsigned function)
{
    take_lock(talk, function);
    if (n.started) return 1;
    say(talk, W_STOPPED, 0, 0);
    leave(talk);
    return 0;
}

/* Is the group started? For functions that ask for variables first. */
static int running(unsigned function)
{
    Talk talk;
    if (!enter(&talk, function)) return 0;
    leave(&talk);
    return 1;
}

static void missing(unsigned function, uint32_t address, uint32_t bytes)
{
    Talk talk;
    take_lock(&talk, function);
    say(&talk, W_VARIABLE, address, bytes);
    leave(&talk);
}

/* ---- The game's variables: little-endian, at any address ---- */

static uint32_t get32(const void *from)
{
    const unsigned char *p = from;
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put32(void *to, uint32_t value)
{
    unsigned char *p = to;
    p[0] = (unsigned char)(value & 255u);
    p[1] = (unsigned char)(value >> 8 & 255u);
    p[2] = (unsigned char)(value >> 16 & 255u);
    p[3] = (unsigned char)(value >> 24);
}

static int read_variable(unsigned function, uint32_t address, uint32_t *value)
{
    const void *p = xk_mem(address, 4);
    if (!p) {
        missing(function, address, 4);
        return 0;
    }
    *value = get32(p);
    return 1;
}

/* The memory may be gone by now: this very call can have given it back (INTERFACE.md). Then there is nothing to write. */
static void write_variable(uint32_t address, uint32_t value)
{
    void *p = xk_mem(address, 4);
    if (p) put32(p, value);
}

/* ---- Small helpers ---- */

static uint32_t smaller(uint32_t a, uint32_t b) { return a < b ? a : b; }
static uint32_t larger(uint32_t a, uint32_t b) { return a > b ? a : b; }
static int yes(uint32_t argument) { return (argument & 0xFFu) != 0; }

static uint32_t pages_of(uint64_t bytes) { return (uint32_t)((bytes + PAGE - 1u) / PAGE); }

static int rights_fine(uint32_t rights) /* R10 */
{
    const uint32_t base = rights & 0xFFu;
    if (rights & ~0x777u) return 0;
    if (base == 0x01u) return rights == 0x01u;
    if (base != 0x02u && base != 0x04u && base != 0x10u && base != 0x20u && base != 0x40u) return 0;
    return (rights & 0x600u) != 0x600u;
}

static unsigned lowest_bit(uint64_t v) /* v isn't 0 */
{
    unsigned bit = 0;
    if (!(v & 0xFFFFFFFFu)) { bit += 32; v >>= 32; }
    if (!(v & 0xFFFFu)) { bit += 16; v >>= 16; }
    if (!(v & 0xFFu)) { bit += 8; v >>= 8; }
    if (!(v & 0xFu)) { bit += 4; v >>= 4; }
    if (!(v & 3u)) { bit += 2; v >>= 2; }
    return bit + (v & 1u ? 0u : 1u);
}

/* The first bit from `from` on that is `value`, or `end`. */
static unsigned next_bit(const uint64_t *bits, unsigned from, unsigned end, int value)
{
    while (from < end) {
        const uint64_t word = (value ? bits[from / 64u] : ~bits[from / 64u]) >> (from % 64u);
        if (word) {
            from += lowest_bit(word);
            return from < end ? from : end;
        }
        from = (from | 63u) + 1u;
    }
    return end;
}

/* ---- RAM pages ---- */

static int usable(uint32_t page) { TOUCH(1u); return n.ram[page].owner == OWN_FREE && !(n.ram[page].flags & F_SERVES); }

/* Round 3 (R62): a page is being made if it or the head page of its piece carries F_MAKING. The head loses the mark last, in the
 * same stretch as the window rights, so the whole piece appears at once. */
static int making(uint32_t page)
{
    const RamPage *const r = &n.ram[page];
    return r->owner != OWN_FREE && ((r->flags & F_MAKING) || (r->count && (n.ram[r->head].flags & F_MAKING)));
}

static void set_owner(uint32_t page, unsigned owner)
{
    TOUCH(1u);
    n.owned[n.ram[page].owner]--;
    n.owned[owner]++;
    n.ram[page].owner = (uint8_t)owner;
}

/* The notes of one page go back to "free". The program has been told before. */
static void page_free(uint32_t page)
{
    const uint8_t serves = n.ram[page].flags & F_SERVES;
    if (n.ram[page].locks) {
        if (!n.freed_locked++) n.freed_locked_at = page * PAGE;
    }
    set_owner(page, OWN_FREE);
    memset(&n.ram[page], 0, sizeof n.ram[page]);
    n.ram[page].flags = serves;
    if (!serves && page < n.hint) n.hint = page;
}

static void settle_hint_st(Stretch *st)
{
    while (n.hint < RAM_PAGES) {
        if (st) stretch_need(st, 0, 1); /* round 3 (R60): one note for each page looked at */
        if (usable(n.hint)) break;
        n.hint++;
    }
}

/* From the bottom up (R7). `also`: a page that is looked at as if it were free, or NONE. */
/* Round 3 (R60): with a Stretch the lock may be given back between two pages; the place found can then be stale, and
 * window_claim() checks it again. */
static uint32_t find_low(Stretch *st, uint32_t count, uint32_t also)
{
    uint32_t run = 0;
    settle_hint_st(st);
    for (uint32_t page = smaller(n.hint, also); page < RAM_PAGES; page++) {
        if (st) stretch_need(st, 0, 1);
        if (!usable(page) && page != also) run = 0;
        else if (++run == count) return page + 1u - count;
    }
    return NONE;
}

/* From the top down (R12): the highest multiple of `align` from `lowest` on whose pages end before `end`. */
static uint32_t find_high(Stretch *st, uint32_t count, uint32_t align, uint32_t lowest, uint32_t end, uint32_t also)
{
    while (end >= count) {
        const uint32_t start = (end - count) / align * align;
        uint32_t page = start + count;
        if (start < lowest) return NONE;
        while (page > start) {
            if (st) stretch_need(st, 0, 1);
            if (!usable(page - 1u) && page - 1u != also) break;
            page--;
        }
        if (page == start) return start;
        end = page - 1u; /* that page is taken: end before it */
    }
    return NONE;
}

/* A piece that is seen through the window: notes, zeros (R8), rights.
 * Round 2 (R60, R62): more than ZEROS_IN_LOCK bytes of zeros are written with the lock given back. The pages are already
 * chosen (their owner is set, so nobody else can take them) and carry F_MAKING, so every question about them answers as if
 * nothing were there until the last stretch gives them their rights. The caller holds the lock before and after.
 * Round 3 (R60): window_claim() sets the notes, in pieces of at most CLAIM_MOST pages when it has a Stretch, and checks each
 * page again (it may have been taken while the lock was given back during the search); 0: one was taken, what this call
 * claimed is free again. Without a Stretch the caller knows the pages are usable, and nothing is given back. */
#define CLAIM_MOST (NOTES_IN_STRETCH / 2u) /* look and write: two notes a page */
static int window_claim(Stretch *st, uint32_t first, uint32_t count, unsigned owner, unsigned flags, uint32_t rights)
{
    for (uint32_t done = 0; done < count;) {
        const uint32_t piece = st ? smaller(count - done, CLAIM_MOST) : count - done;
        if (st) stretch_need(st, 0, piece * 2u);
        for (uint32_t page = first + done; page < first + done + piece; page++) {
            RamPage *const r = &n.ram[page];
            if (st && !usable(page)) { /* taken meanwhile: give back what this call claimed, in stretches */
                for (uint32_t back = first; back < page;) {
                    const uint32_t k = smaller(page - back, CLAIM_MOST);
                    stretch_need(st, 0, k * 2u);
                    for (uint32_t b = back; b < back + k; b++) page_free(b);
                    back += k;
                }
                return 0;
            }
            set_owner(page, owner);
            r->flags = (uint8_t)(flags | F_MAKING);
            r->rights = (uint16_t)rights;
            r->head = (uint16_t)first;
            r->count = (uint16_t)count;
        }
        done += piece;
    }
    return 1;
}

/* Zeros (without the lock above ZEROS_IN_LOCK bytes), then the marks off all pages but the head, in stretches; the last stretch
 * tells the program the rights and takes the head's mark off, so the piece appears at once (making(), R62). */
static void window_finish(Stretch *st, uint32_t first, uint32_t count, uint32_t rights)
{
    unsigned char *ram = xk_ram(first * PAGE, count * PAGE);
    if (count * PAGE > ZEROS_IN_LOCK) {
        if (st) stretch_keep(st);
        xk_memory_unlock(); /* the pages are ours: zeros without the lock */
        if (ram) memset(ram, 0, (size_t)count * PAGE);
        xk_memory_lock();
        if (st) st->calls = 0, st->notes = 0;
    } else if (ram) {
        memset(ram, 0, (size_t)count * PAGE);
    }
    for (uint32_t done = 1; done < count;) {
        const uint32_t piece = st ? smaller(count - done, NOTES_IN_STRETCH) : count - done;
        if (st) stretch_need(st, 0, piece);
        for (uint32_t page = first + done; page < first + done + piece; page++) n.ram[page].flags &= (uint8_t)~F_MAKING;
        done += piece;
    }
    if (st) stretch_need(st, 1, 1);
    xk_pages_rights(WINDOW + first * PAGE, count * PAGE, rights);
    n.ram[first].flags &= (uint8_t)~F_MAKING;
}

/* The old way, for start, restart and single pool pages: one stretch apart from the zeros. */
static void window_take(uint32_t first, uint32_t count, unsigned owner, unsigned flags, uint32_t rights)
{
    (void)window_claim(NULL, first, count, owner, flags, rights);
    window_finish(NULL, first, count, rights);
}

static void window_give(uint32_t first, uint32_t count)
{
    xk_pages_rights(WINDOW + first * PAGE, count * PAGE, 0);
    for (uint32_t page = first; page < first + count; page++) page_free(page);
}

/* Held, and seen through the window by the game: not the chip's piece, not the system's 64 KB. */
static int in_window(uint32_t page)
{
    const RamPage *const r = &n.ram[page];
    return r->owner != OWN_FREE && r->owner != OWN_CHIP && r->owner != OWN_TOP && !(r->flags & F_SERVES) && !making(page);
}

/* ---- Pool (R19 to R28) ---- */

static uint16_t tag_more(uint32_t tag, uint32_t bytes)
{
    const uint32_t list = (tag * 2654435761u) >> 20;
    uint16_t i = n.tag_list[list];
    while (i && n.tag[i].tag != tag) i = n.tag[i].next;
    if (!i && n.idle_tag) {
        i = n.idle_tag;
        n.idle_tag = n.tag[i].next;
        n.tag[i].tag = tag;
        n.tag[i].next = n.tag_list[list];
        n.tag_list[list] = i;
    }
    n.tag[i].blocks++;
    n.tag[i].bytes += bytes;
    return i;
}

static void tag_less(uint16_t i, uint32_t bytes)
{
    n.tag[i].blocks--;
    n.tag[i].bytes -= bytes;
    if (i && !n.tag[i].blocks) {
        uint16_t *link = &n.tag_list[(n.tag[i].tag * 2654435761u) >> 20];
        while (*link != i) link = &n.tag[*link].next;
        *link = n.tag[i].next;
        n.tag[i].next = n.idle_tag;
        n.idle_tag = i;
    }
}

static unsigned longest_gap(const uint64_t *used)
{
    unsigned longest = 0, at = 0;
    while (at < SLOTS) {
        const unsigned from = next_bit(used, at, SLOTS, 0);
        at = next_bit(used, from, SLOTS, 1);
        if (at - from > longest) longest = at - from;
    }
    return longest;
}

static unsigned first_gap(const uint64_t *used, unsigned slots) /* there is one */
{
    unsigned at = 0;
    for (;;) {
        const unsigned from = next_bit(used, at, SLOTS, 0);
        at = next_bit(used, from, SLOTS, 1);
        if (at - from >= slots) return from;
    }
}

static void turn_slots(uint64_t *used, unsigned from, unsigned count)
{
    while (count) {
        const unsigned bit = from % 64u, here = count < 64u - bit ? count : 64u - bit;
        used[from / 64u] ^= (here == 64u ? ~(uint64_t)0 : ((uint64_t)1 << here) - 1u) << bit;
        from += here;
        count -= here;
    }
}

static void sheet_file(uint32_t i)
{
    Sheet *const s = &n.sheet[i];
    const unsigned gap = longest_gap(s->used);
    s->gap = (uint16_t)gap;
    s->prev = NO_SHEET;
    s->next = n.list[gap];
    if (s->next != NO_SHEET) n.sheet[s->next].prev = (uint16_t)i;
    n.list[gap] = (uint16_t)i;
    n.list_bits[gap / 64u] |= (uint64_t)1 << (gap % 64u);
}

static void sheet_unfile(uint32_t i)
{
    const Sheet *const s = &n.sheet[i];
    if (s->next != NO_SHEET) n.sheet[s->next].prev = s->prev;
    if (s->prev != NO_SHEET) n.sheet[s->prev].next = s->next;
    else n.list[s->gap] = s->next;
    if (n.list[s->gap] == NO_SHEET) n.list_bits[s->gap / 64u] &= ~((uint64_t)1 << (s->gap % 64u));
}

static void sheet_drop(uint32_t i) /* the page is empty */
{
    sheet_unfile(i);
    n.idle_sheet[n.idle_sheets++] = (uint16_t)i;
    window_give(n.sheet[i].page, 1);
}

static uint32_t spare_page(void) { return n.spare == NONE ? NONE : n.sheet[n.spare].page; }

static void spare_drop(void)
{
    const uint32_t i = n.spare;
    n.spare = NONE;
    sheet_drop(i);
}

/* Like find_low, and gives up the kept pool page if that is what it takes. */
static uint32_t place_low(Stretch *st, uint32_t count)
{
    uint32_t page = find_low(st, count, NONE);
    if (page == NONE && n.spare != NONE) {
        const uint32_t spare = spare_page();
        page = find_low(st, count, spare);
        if (page != NONE && n.spare != NONE && spare_page() == spare) spare_drop(); /* else window_claim() sees what changed */
    }
    return page;
}

/* Round 3 (R60): find from the bottom up and claim, again if the place was taken during a gap of the search. */
static uint32_t claim_low(Stretch *st, uint32_t count, unsigned owner, unsigned flags, uint32_t rights)
{
    for (;;) {
        const uint32_t page = place_low(st, count);
        if (page == NONE || window_claim(st, page, count, owner, flags, rights)) return page;
    }
}

/* A page with a gap of so many slots, on top of its list, or NONE. */
static uint32_t sheet_with_room(Stretch *st, unsigned slots)
{
    const unsigned gap = next_bit(n.list_bits, slots, LISTS, 1);
    uint32_t i, page;
    if (gap < LISTS) return n.list[gap];
    if (!n.idle_sheets) return NONE;
    page = claim_low(st, 1, OWN_POOL, F_SHEET, 0x04u);
    if (page == NONE) return NONE;
    window_finish(st, page, 1, 0x04u);
    i = n.idle_sheet[--n.idle_sheets];
    memset(&n.sheet[i], 0, sizeof n.sheet[i]);
    n.sheet[i].page = (uint16_t)page;
    n.ram[page].sheet = (uint16_t)i;
    sheet_file(i);
    return i;
}

static uint32_t pool_take(Stretch *st, Talk *talk, uint32_t bytes, uint32_t tag, int program)
{
    const uint32_t slots = bytes ? (uint32_t)(((uint64_t)bytes + SLOT - 1u) / SLOT) : 1u;
    uint32_t page = NONE;
    if (bytes > RAM_BYTES) return 0; /* R22 */
    if (bytes <= SMALL_MOST) {
        const uint32_t i = sheet_with_room(st, slots + 1u); /* one slot more: R27 */
        if (i != NONE) {
            Sheet *const s = &n.sheet[i];
            const unsigned at = first_gap(s->used, slots + 1u);
            const uint32_t physical = s->page * PAGE + at * SLOT;
            void *ram = xk_ram(physical, slots * SLOT);
            if (n.spare == i) n.spare = NONE;
            if (!s->blocks && n.ram[s->page].rights != 0x04u) { /* 182 was here while it was empty or before */
                n.ram[s->page].rights = 0x04u;
                xk_pages_rights(WINDOW + s->page * PAGE, PAGE, 0x04u);
            }
            sheet_unfile(i);
            turn_slots(s->used, at, slots + 1u);
            s->entry[at / 2u] = (uint16_t)(slots | (at & 1u ? E_ODD : 0u) | (program ? E_PROGRAM : 0u));
            s->tag[at / 2u] = tag_more(tag, slots * SLOT);
            s->blocks++;
            sheet_file(i);
            if (ram) memset(ram, 0, slots * SLOT);
            return WINDOW + physical;
        }
    }
    if (bytes > SMALL_MOST || !n.idle_sheets) page = claim_low(st, larger(pages_of(bytes), 1u), OWN_POOL, program ? F_PROGRAM : 0u, 0x04u);
    if (page == NONE) {
        say(talk, W_NO_RAM, bytes, n.owned[OWN_FREE] * PAGE);
        return 0;
    }
    window_finish(st, page, larger(pages_of(bytes), 1u), 0x04u);
    if (bytes <= SMALL_MOST) n.ram[page].bytes = (uint16_t)(slots * SLOT);
    n.ram[page].tag = tag_more(tag, bytes <= SMALL_MOST ? slots * SLOT : n.ram[page].count * PAGE);
    return WINDOW + page * PAGE;
}

typedef struct Block {
    uint32_t page, bytes;
    uint16_t *entry; /* NULL: it has whole pages */
    unsigned slot;
    int program;
} Block;

/* The living block that starts at this address. */
static int pool_find(uint32_t address, Block *block)
{
    const uint32_t physical = address - WINDOW;
    RamPage *r;
    if (address < WINDOW || physical >= RAM_BYTES || address % SLOT) return 0;
    block->page = physical / PAGE;
    block->slot = physical % PAGE / SLOT;
    r = &n.ram[block->page];
    if (r->owner != OWN_POOL || r->flags & F_PLACED || making(block->page)) return 0;
    if (r->flags & F_SHEET) {
        block->entry = &n.sheet[r->sheet].entry[block->slot / 2u];
        if (!*block->entry || !(*block->entry & E_ODD) != !(block->slot & 1u)) return 0;
        block->bytes = (*block->entry & E_SLOTS) * SLOT;
        block->program = (*block->entry & E_PROGRAM) != 0;
        return 1;
    }
    if (block->slot || r->head != block->page) return 0;
    block->entry = NULL;
    block->bytes = r->bytes ? r->bytes : r->count * PAGE;
    block->program = (r->flags & F_PROGRAM) != 0;
    return 1;
}

static void pool_give(const Block *block)
{
    RamPage *const r = &n.ram[block->page];
    const uint32_t i = r->sheet;
    Sheet *const s = &n.sheet[i];
    if (!block->entry) {
        tag_less(r->tag, block->bytes);
        window_give(block->page, r->count);
        return;
    }
    tag_less(s->tag[block->slot / 2u], block->bytes);
    sheet_unfile(i);
    turn_slots(s->used, block->slot, block->bytes / SLOT + 1u);
    *block->entry = 0;
    s->blocks--;
    sheet_file(i);
    if (s->blocks) return;
    if (r->locks) { /* nobody has a block here any more (R49) */
        if (!n.freed_locked++) n.freed_locked_at = block->page * PAGE;
        r->locks = 0;
    }
    if (n.spare == NONE) {
        n.spare = i;
    } else { /* keep the lower one of the two */
        const uint32_t drop = n.sheet[n.spare].page > s->page ? n.spare : i;
        if (drop == n.spare) n.spare = i;
        sheet_drop(drop);
    }
}

/* ---- Addresses below the window ---- */

/* The entry that holds the page, or NONE. *after: where an entry that begins behind the page stands or would stand. */
static uint32_t range_at(uint32_t page, uint32_t *after)
{
    uint32_t from = 0, to = n.range_count;
    while (from < to) {
        const uint32_t middle = (from + to) / 2u;
        if (n.range[middle].first <= page) from = middle + 1u;
        else to = middle;
    }
    if (after) *after = from;
    return from && page - n.range[from - 1u].first < n.range[from - 1u].count ? from - 1u : NONE;
}

static void range_insert(uint32_t at, uint32_t first, uint32_t count, uint32_t rights, unsigned placed)
{
    Range *const r = &n.range[at];
    memmove(r + 1, r, (n.range_count - at) * sizeof *r);
    n.range_count++;
    r->first = first;
    r->count = count;
    r->here = 0;
    r->rights = (uint16_t)rights;
    r->placed = (uint16_t)placed;
    if (!placed) n.reserved += count;
}

static void range_remove(uint32_t at)
{
    if (!n.range[at].placed) n.reserved -= n.range[at].count;
    n.range_count--;
    memmove(&n.range[at], &n.range[at + 1u], (n.range_count - at) * sizeof n.range[0]);
}

static int addresses_free(uint32_t first, uint32_t end)
{
    uint32_t after;
    if (range_at(first, &after) != NONE) return 0;
    return after == n.range_count || n.range[after].first >= end;
}

/* A free place for a reservation before page `end` (R32), or NONE. */
static uint32_t find_addresses(uint32_t count, uint32_t end, int from_top)
{
    if (!from_top) {
        uint32_t place = n.first;
        for (uint32_t i = 0; i < n.range_count && n.range[i].first < place + count; i++)
            place = larger(place, (n.range[i].first + n.range[i].count + STEP_PAGES - 1u) / STEP_PAGES * STEP_PAGES);
        return place + count <= end ? place : NONE;
    }
    for (uint32_t i = n.range_count;; i--) {
        const uint32_t from = i ? larger(n.first, n.range[i - 1u].first + n.range[i - 1u].count) : n.first;
        if (end >= count) {
            const uint32_t place = (end - count) / STEP_PAGES * STEP_PAGES;
            if (place >= from) return place;
        }
        if (!i) return NONE;
        end = smaller(end, n.range[i - 1u].first);
    }
}

/* The RAM unit behind an address unit, or NONE: any page with RAM tells it. Pages with one of the bits `but` don't count. */
static uint32_t unit_behind(uint32_t unit, uint32_t but)
{
    const uint32_t *const page = &n.low[unit * n.unit];
    for (uint32_t i = 0; i < n.unit; i++)
        if ((page[i] & V_HERE) && !(page[i] & but)) return (page[i] & V_RAM) / n.unit;
    return NONE;
}

static int unit_usable(uint32_t unit, uint32_t also)
{
    for (uint32_t page = unit * n.unit; page < (unit + 1u) * n.unit; page++)
        if (!usable(page) && page != also) return 0;
    return 1;
}

/* Round 3 (R60): with a Stretch the count may give the lock back; it changes nothing, so a gap does no harm (the choosing
 * that follows checks every unit again). */
static int units_enough(Stretch *st, uint32_t wanted, uint32_t also)
{
    uint32_t found = 0;
    if (n.unit == 1u) return n.owned[OWN_FREE] - n.pending + (also != NONE) >= wanted;
    for (uint32_t unit = smaller(n.hint, also) / n.unit; unit < RAM_PAGES / n.unit && found < wanted; unit++) {
        if (st) stretch_need(st, 0, n.unit);
        found += (uint32_t)unit_usable(unit, also);
    }
    return found >= wanted;
}

static void unit_serves(uint32_t unit, int serves)
{
    for (uint32_t page = unit * n.unit; page < (unit + 1u) * n.unit; page++) {
        if (serves) n.ram[page].flags |= F_SERVES;
        else n.ram[page].flags &= (uint8_t)~F_SERVES;
    }
    if (!serves) n.hint = smaller(n.hint, unit * n.unit);
}

static void hide_run(uint32_t unit, uint32_t units)
{
    if (units) xk_pages_hide(unit * n.unit * PAGE, units * n.unit * PAGE);
}

/* ---- Round 2 (R60): stretches of the short lock ---- */

/* At the end of a call that may have given the lock back: what was kept aside for R49 is the call's own again. */
static void kept_back(void)
{
    if (!kept_locked) return;
    n.freed_locked_at = kept_locked_at;
    n.freed_locked += kept_locked;
    kept_locked = 0;
}

/* R62: a page of the commit at work answers as if nothing were there, until the commit's last stretch. */
static int low_here(uint32_t page)
{
    const uint32_t v = n.low[page];
    return (v & V_HERE) && !((v & V_NEW) && n.hiding);
}

#define PLAN_NEW 0x80000000u /* in commit_plan: the unit had no RAM before this call */
static uint32_t commit_run[RAM_PAGES], commit_runs; /* first unit of each run that was shown (index into the plan) and its length */
static uint32_t commit_run_units[RAM_PAGES];

/* Takes back what commit() has done (R9), in stretches: the runs that were shown, the new pages of units that had RAM before,
 * and the units that were only chosen. Afterwards everything is as before the call. */
static void commit_undo(Stretch *st, uint32_t first, uint32_t end)
{
    const uint32_t unit_first = first / n.unit, unit_last = (end - 1u) / n.unit;
    for (uint32_t i = 0; i < commit_runs; i++) {
        const uint32_t unit = unit_first + commit_run[i], units = commit_run_units[i];
        const uint32_t behind = commit_plan[commit_run[i]] & ~PLAN_NEW;
        const uint32_t from = larger(first, unit * n.unit), to = smaller(end, (unit + units) * n.unit);
        stretch_need(st, 2, (to - from) * 3u);
        xk_pages_rights(from * PAGE, (to - from) * PAGE, 0);
        xk_pages_hide(unit * n.unit * PAGE, units * n.unit * PAGE);
        for (uint32_t page = from; page < to; page++) {
            page_free(n.low[page] & V_RAM);
            n.low[page] = 0;
        }
        for (uint32_t k = 0; k < units; k++) {
            unit_serves(behind + k, 0);
            commit_plan[commit_run[i] + k] &= ~PLAN_NEW; /* done: the loop below leaves it alone */
        }
    }
    commit_runs = 0;
    for (uint32_t unit = unit_first; unit <= unit_last; unit++) {
        const uint32_t plan = commit_plan[unit - unit_first];
        const uint32_t from = larger(first, unit * n.unit), to = smaller(end, (unit + 1u) * n.unit);
        stretch_need(st, 0, n.unit * 2u);
        if (plan & PLAN_NEW) {
            n.pending -= to - from;             /* only chosen */
            unit_serves(plan & ~PLAN_NEW, 0);
            continue;
        }
        for (uint32_t page = from; page < to; page++) { /* new pages on a unit that had RAM before */
            if (!(n.low[page] & V_NEW)) continue;
            page_free(n.low[page] & V_RAM);
            n.low[page] = 0;
        }
    }
    n.hiding = 0;
}

/* One new page gets its notes: RAM behind, owner, rights; marked as part of the commit at work. */
static void commit_page(uint32_t page, uint32_t ram_page, uint32_t bits, unsigned owner)
{
    n.low[page] = bits | V_NEW | ram_page;
    set_owner(ram_page, owner);
    n.ram[ram_page].flags |= F_NEWC;
    n.pending--;
}

/* Puts RAM behind every page from `first` to `end` that has none, and gives all of them the rights (R35, R36). The pages lie in one
 * entry of the list. `fixed`: the RAM page for the first one, or NONE. 0: done; W_NO_RAM or W_NO_SHOW: nothing has changed.
 * Round 2 (R60 to R62): while the caller holds the second lock, this works in stretches of the short lock:
 *  1. one stretch: choose the RAM units (marked "serves", nobody else can take them) and count them as given out (n.pending);
 *  2. zeros, without the lock if they are more than 65536 bytes;
 *  3. new pages on units that had RAM before: notes only;
 *  4. runs of new units, neighbours in address and in RAM, at most 4096 pages: notes, show, rights; at most 16 calls a stretch;
 *  5. the pages that had RAM before (and those of step 3) get the rights, run by run, neighbours in RAM (R61);
 *  6. one stretch: n.hiding = 0, so all new pages are there for everybody at once (R62);
 *  7. the marks of the call are taken off, in stretches. */
static unsigned commit(uint32_t first, uint32_t end, uint32_t rights, unsigned owner, uint32_t fixed)
{
    const uint32_t unit_first = first / n.unit, unit_last = (end - 1u) / n.unit;
    const uint32_t bits = V_HERE | rights << V_SHIFT;
    uint32_t wanted = 0, fresh = 0, next, new_pages = 0, new_unit_pages = 0;
    Stretch st = { 0, 0, commit_may_wait, 0, 0, 0 };

    /* 0. count, in stretches: only a caller with the second lock writes low[], so what is found here stays true */
    for (uint32_t unit = unit_first; unit <= unit_last; unit++) {
        const uint32_t behind = unit_behind(unit, 0);
        stretch_need(&st, 0, n.unit);
        if (behind == NONE && ++wanted > RAM_PAGES / n.unit) return W_NO_RAM; /* more than the RAM has; keeps the plan in bounds */
        if (behind == NONE) new_unit_pages += smaller(end, (unit + 1u) * n.unit) - larger(first, unit * n.unit);
        if (fixed != NONE) {
            const uint32_t there = (fixed + (larger(first, unit * n.unit) - first)) / n.unit;
            if (behind == NONE ? !unit_usable(there, NONE) : behind != there) return W_NO_RAM;
        }
        commit_plan[unit - unit_first] = behind;
    }
    for (uint32_t page = first; page < end; page++) {
        stretch_need(&st, 0, 1);
        new_pages += !(n.low[page] & V_HERE);
    }

    /* 1. Round 3 (R60): enough? (1a), choose (1b), in stretches. Each chosen unit is marked "serves" and counted in n.pending
     *    in the same stretch, so at every gap the chosen RAM already counts as given out (R62) and nobody else can take it.
     *    If others took RAM meanwhile and too little is left, everything chosen goes back (1c) and nothing has changed. */
    if (fixed == NONE && !units_enough(&st, wanted, NONE)) {
        if (n.spare == NONE || !units_enough(&st, wanted, spare_page())) return W_NO_RAM;
        spare_drop();
    }
    {
        uint32_t chosen_new = 0; /* new pages of the units chosen so far */
        const uint32_t units_all = RAM_PAGES / n.unit;
        stretch_need(&st, 0, 1);
        n.pending += new_pages - new_unit_pages; /* new pages on units that have RAM: given out from here; new units below, one by one */
        n.hiding = 1;
        commit_runs = 0;
        settle_hint_st(&st);
        next = n.hint / n.unit;
        for (uint32_t unit = unit_first; unit <= unit_last; unit++) {
            uint32_t behind = commit_plan[unit - unit_first], plan = 0;
            if (behind == NONE) {
                const uint32_t pages = smaller(end, (unit + 1u) * n.unit) - larger(first, unit * n.unit);
                if (fixed != NONE) {
                    behind = (fixed + (larger(first, unit * n.unit) - first)) / n.unit;
                } else {
                    for (;;) { /* the lowest usable unit (R7); look and mark in the same stretch */
                        if (next >= units_all) break;
                        stretch_need(&st, 0, n.unit * 2u);
                        if (unit_usable(next, NONE)) break;
                        next++;
                    }
                    if (next >= units_all) { /* 1c: others took RAM during a gap */
                        for (uint32_t back = unit_first; back < unit; back++) {
                            const uint32_t was = commit_plan[back - unit_first];
                            if (!(was & PLAN_NEW)) continue;
                            stretch_need(&st, 0, n.unit * 2u);
                            unit_serves(was & ~PLAN_NEW, 0);
                            commit_plan[back - unit_first] = NONE;
                        }
                        stretch_need(&st, 0, 1);
                        n.pending -= new_pages - new_unit_pages + chosen_new;
                        n.hiding = 0;
                        return W_NO_RAM;
                    }
                    behind = next++;
                }
                unit_serves(behind, 1);
                n.pending += pages; /* in the same stretch as the mark (R62) */
                chosen_new += pages;
                plan = PLAN_NEW;
            }
            commit_plan[unit - unit_first] = behind | plan;
        }
    }

    /* 2. zeros for the new pages (R8). Only this call writes low[] now (second lock): reading it without the lock is safe. */
    {
        unsigned char *const all = xk_ram(0, RAM_BYTES);
        const int outside = st.may && (uint64_t)new_pages * PAGE > ZEROS_IN_LOCK;
        if (outside) xk_memory_unlock();
        for (uint32_t page = first; all && page < end; page++) {
            if (n.low[page] & V_HERE) continue;
            memset(all + (size_t)((commit_plan[page / n.unit - unit_first] & ~PLAN_NEW) * n.unit + page % n.unit) * PAGE, 0, PAGE);
        }
        if (outside) xk_memory_lock();
    }

    /* 3. new pages on units that had RAM before: shown already, notes only */
    for (uint32_t unit = unit_first; unit <= unit_last; unit++) {
        const uint32_t plan = commit_plan[unit - unit_first];
        if (plan & PLAN_NEW) continue;
        stretch_need(&st, 0, n.unit * 2u);
        for (uint32_t page = larger(first, unit * n.unit); page < smaller(end, (unit + 1u) * n.unit); page++) {
            if (n.low[page] & V_HERE) continue;
            commit_page(page, plan * n.unit + page % n.unit, bits, owner);
            fresh++;
        }
    }

    /* 4. runs of new units */
    for (uint32_t unit = unit_first; unit <= unit_last;) {
        const uint32_t plan = commit_plan[unit - unit_first], behind = plan & ~PLAN_NEW;
        uint32_t run = 1, from, to;
        if (!(plan & PLAN_NEW)) {
            unit++;
            continue;
        }
        while (unit + run <= unit_last && (run + 1u) * n.unit <= RUN_MOST && commit_plan[unit + run - unit_first] == (plan + run)) run++;
        from = larger(first, unit * n.unit);
        to = smaller(end, (unit + run) * n.unit);
        stretch_need(&st, 2, (to - from) * 3u);
        for (uint32_t page = from; page < to; page++) commit_page(page, (behind + page / n.unit - unit) * n.unit + page % n.unit, bits, owner);
        if (!xk_pages_show(unit * n.unit * PAGE, behind * n.unit * PAGE, run * n.unit * PAGE)) {
            for (uint32_t page = from; page < to; page++) { /* back to "only chosen" */
                page_free(n.low[page] & V_RAM);
                n.ram[n.low[page] & V_RAM].flags |= F_SERVES;
                n.low[page] = 0;
                n.pending++;
            }
            commit_undo(&st, first, end);
            return W_NO_SHOW;
        }
        xk_pages_rights(from * PAGE, (to - from) * PAGE, rights);
        commit_run[commit_runs] = unit - unit_first;
        commit_run_units[commit_runs++] = run;
        fresh += to - from;
        unit += run;
    }

    /* 5. rights for the pages of units that had RAM before, run by run (R61): neighbours in address and in RAM */
    for (uint32_t page = first; page < end;) {
        uint32_t len = 1;
        if (commit_plan[page / n.unit - unit_first] & PLAN_NEW) {
            page++;
            continue;
        }
        while (page + len < end && len < RUN_MOST && !(commit_plan[(page + len) / n.unit - unit_first] & PLAN_NEW) &&
               (n.low[page + len] & V_RAM) == (n.low[page] & V_RAM) + len)
            len++;
        stretch_need(&st, 1, len * 2u);
        xk_pages_rights(page * PAGE, len * PAGE, rights);
        for (uint32_t k = page; k < page + len; k++) n.low[k] = (n.low[k] & (V_RAM | V_NEW)) | bits;
        page += len;
    }

    /* 6. there for everybody at once */
    stretch_need(&st, 0, 2);
    n.hiding = 0;
    n.range[range_at(first, NULL)].here += fresh;
    commit_runs = 0;

    /* 7. marks off */
    for (uint32_t page = first; page < end; page++) {
        stretch_need(&st, 0, 2);
        if (!(n.low[page] & V_NEW)) continue;
        n.low[page] &= ~V_NEW;
        n.ram[n.low[page] & V_RAM].flags &= (uint8_t)~F_NEWC;
    }
    return 0;
}

/* Do all pages with RAM of this address unit lie between first and end? Then its RAM unit can be hidden. */
static int unit_inside(uint32_t unit, uint32_t first, uint32_t end)
{
    for (uint32_t page = unit * n.unit; page < (unit + 1u) * n.unit; page++)
        if ((page < first || page >= end) && (n.low[page] & V_HERE)) return 0;
    return 1;
}

/* Pieces of neighbouring pages with RAM from `from` to `to`: one call of rights each. */
static unsigned pieces_in(uint32_t from, uint32_t to)
{
    unsigned pieces = 0;
    for (uint32_t page = from; page < to; page++)
        pieces += (n.low[page] & V_HERE) && (page == from || !(n.low[page - 1u] & V_HERE));
    return pieces;
}

/* RAM goes back, the addresses stay in their entry of the list (R43).
 * Round 2 (R60, R61): run after run, each in one stretch: rights 0, hide, notes free. A run is a row of units that are
 * neighbours in address and in RAM, at most 4096 pages, and at most 16 calls; a unit with pages outside first..end stays shown. */
static void decommit(uint32_t at, uint32_t first, uint32_t end)
{
    const uint32_t unit_last = (end - 1u) / n.unit;
    Stretch st = { 0, 0, commit_may_wait, 0, 0, 0 };
    if (!n.range[at].here) return;
    for (uint32_t unit = first / n.unit; unit <= unit_last;) {
        const uint32_t behind = unit_behind(unit, 0);
        uint32_t run = 1, from, to;
        unsigned pieces;
        int whole;
        if (behind == NONE) {
            stretch_need(&st, 0, n.unit);
            unit++;
            continue;
        }
        whole = unit_inside(unit, first, end);
        from = larger(first, unit * n.unit);
        to = smaller(end, (unit + 1u) * n.unit);
        pieces = pieces_in(from, to);
        while (whole && unit + run <= unit_last && (run + 1u) * n.unit <= RUN_MOST && unit_behind(unit + run, 0) == behind + run &&
               unit_inside(unit + run, first, end)) {
            const uint32_t next_from = (unit + run) * n.unit, next_to = smaller(end, next_from + n.unit);
            unsigned more = pieces_in(next_from, next_to);
            if ((n.low[next_from - 1u] & V_HERE) && (n.low[next_from] & V_HERE)) more--;
            if (pieces + more + 1u > CALLS_IN_STRETCH) break;
            pieces += more;
            to = next_to;
            run++;
        }
        stretch_need(&st, pieces + (whole ? 1u : 0u), (to - from) * 3u);
        for (uint32_t page = from; page < to;) {
            uint32_t len = 0;
            if (!(n.low[page] & V_HERE)) {
                page++;
                continue;
            }
            while (page + len < to && (n.low[page + len] & V_HERE)) len++;
            xk_pages_rights(page * PAGE, len * PAGE, 0);
            page += len;
        }
        if (whole) hide_run(unit, run);
        for (uint32_t page = from; page < to; page++) {
            if (!(n.low[page] & V_HERE)) continue;
            page_free(n.low[page] & V_RAM);
            n.low[page] = 0;
            n.range[at].here--;
        }
        if (whole)
            for (uint32_t k = 0; k < run; k++) unit_serves(behind + k, 0);
        unit += run;
    }
    kept_back();
}

/* ---- Contiguous memory (R11 to R16) ---- */

static uint32_t contiguous_take(Stretch *st, Talk *talk, uint32_t bytes, uint32_t lowest, uint32_t highest, uint32_t align, uint32_t rights)
{
    const uint32_t count = bytes <= RAM_BYTES ? pages_of(bytes) : 0;
    const uint32_t end = (uint32_t)(((uint64_t)highest + 1u) / PAGE);
    uint32_t from, page;
    if (!rights_fine(rights)) {
        say(talk, W_RIGHTS, 0, rights);
        return 0;
    }
    if (lowest & WINDOW) {
        say(talk, W_BIT31, lowest, lowest & ~WINDOW);
        lowest &= ~WINDOW;
    }
    if (align > RAM_BYTES) return 0;
    if (align <= PAGE) {
        align = PAGE;
    } else if (align & (align - 1u)) {
        uint32_t power = PAGE;
        while (power < align) power *= 2u;
        say(talk, W_ALIGNMENT, align, power);
        align = power;
    }
    if (!count || lowest > highest) return 0;
    from = pages_of(lowest);
    for (;;) { /* round 3 (R60): the search may give the lock back; a place taken meanwhile is looked for again */
        page = find_high(st, count, align / PAGE, from, smaller(end, RAM_PAGES), NONE);
        if (page == NONE && n.spare != NONE) {
            const uint32_t spare = spare_page();
            page = find_high(st, count, align / PAGE, from, smaller(end, RAM_PAGES), spare);
            if (page != NONE && n.spare != NONE && spare_page() == spare) spare_drop();
        }
        if (page == NONE || window_claim(st, page, count, OWN_CONTIGUOUS, 0, rights)) break;
    }
    if (page == NONE) {
        say(talk, W_NO_RAM, count * PAGE, n.owned[OWN_FREE] * PAGE);
        return 0;
    }
    window_finish(st, page, count, rights);
    return WINDOW + page * PAGE;
}

/* ---- Ranges of any addresses (175, 178, 182) ---- */

/* Calls `visit` for every page that the range touches and that can be RAM at all. Pages where it gives 0 are counted for one line.
 * With `tell` the program hears of the new rights `what`, one call for neighbours. */
static void for_pages(Talk *talk, unsigned why, uint32_t address, uint32_t bytes, int (*visit)(uint32_t page, uint32_t what),
                      uint32_t what, int tell)
{
    const uint32_t first = address / PAGE;
    const uint32_t end = bytes ? (uint32_t)(((uint64_t)address + bytes - 1u) / PAGE) + 1u : first;
    const uint32_t stop = smaller(end, SEEN_PAGES);
    uint32_t left = 0, left_at = 0, run = 0, page;
    /* Round 2 (R60): 175 and 178 never hold the second lock and may always give the short lock back; 182 does it under the
     * second lock. A run of rights is told before the lock is given back, so each page is counted once, inside a stretch. */
    Stretch st = { 0, 0, tell ? commit_may_wait : 1, !tell, 0, 0 };
    for (page = first; page < stop; page++) {
        int fine, cut;
        if (st.may && (st.notes + 2u > NOTES_IN_STRETCH || st.calls + 2u > CALLS_IN_STRETCH)) {
            if (run && tell) xk_pages_rights((page - run) * PAGE, run * PAGE, what); /* the run that is open, still in this stretch */
            run = 0;
            stretch_gap(&st);
        }
        stretch_need(&st, 0, 2);
        fine = visit(page, what);
        /* R61: below the window a call of rights covers only pages whose RAM are neighbours */
        cut = page == LOW_PAGES || (page < LOW_PAGES && run && (n.low[page] & V_RAM) != (n.low[page - 1u] & V_RAM) + 1u);
        if (run && (!fine || cut)) {
            if (tell) {
                xk_pages_rights((page - run) * PAGE, run * PAGE, what);
                st.calls++;
            }
            run = 0;
        }
        if (fine) run++;
        else if (!left++) left_at = page * PAGE;
    }
    if (run && tell) xk_pages_rights((page - run) * PAGE, run * PAGE, what);
    if (page < end) {
        if (!left) left_at = page * PAGE;
        left += end - page;
    }
    if (left) say(talk, why, left_at, left);
    stretch_kept_back(&st);
}

static int count_lock(uint32_t page, int unlock) /* R48 */
{
    RamPage *const r = &n.ram[page];
    if (r->owner == OWN_FREE || making(page) || (r->flags & F_NEWC && n.hiding) || r->locks == (unlock ? 0u : 65535u)) return 0;
    r->locks = (uint16_t)(unlock ? r->locks - 1u : r->locks + 1u);
    return 1;
}

static int visit_lock(uint32_t page, uint32_t unlock)
{
    if (page >= LOW_PAGES) return count_lock(page - LOW_PAGES, unlock != 0);
    return low_here(page) && count_lock(n.low[page] & V_RAM, unlock != 0);
}

static int visit_mark(uint32_t page, uint32_t mark) /* R20 */
{
    RamPage *r;
    if (page < LOW_PAGES) return 0;
    r = &n.ram[page - LOW_PAGES];
    if (r->owner != OWN_CONTIGUOUS || making(page - LOW_PAGES)) return 0;
    r->flags = (uint8_t)(mark ? r->flags | F_MARK : r->flags & ~F_MARK);
    return 1;
}

static int visit_rights(uint32_t page, uint32_t rights) /* R47 */
{
    if (page < LOW_PAGES) {
        if (!(n.low[page] & V_HERE)) return 0;
        n.low[page] = (n.low[page] & (V_HERE | V_RAM)) | rights << V_SHIFT;
        return 1;
    }
    if (!in_window(page - LOW_PAGES)) return 0;
    n.ram[page - LOW_PAGES].rights = (uint16_t)rights;
    return 1;
}

/* ---- The functions of the game, by number ---- */

static void call_15(XkCall *call)
{
    Talk talk;
    call->ret = 0;
    Stretch st = { 0, 0, 1, 1, 0, 0 }; /* R60, R64: without the second lock */
    if (!enter(&talk, F_15)) return;
    call->ret = pool_take(&st, &talk, call->arg[0], call->arg[1], 0);
    stretch_kept_back(&st);
    leave(&talk);
}

static void call_17(XkCall *call)
{
    Talk talk;
    Block block;
    if (!enter(&talk, F_17)) return;
    if (!pool_find(call->arg[0], &block)) say(&talk, W_NOT_START, call->arg[0], 0);
    else if (block.program) say(&talk, W_PROGRAM, call->arg[0], 0);
    else pool_give(&block);
    leave(&talk);
}

static void call_23(XkCall *call)
{
    Talk talk;
    Block block;
    call->ret = 0;
    if (!enter(&talk, F_23)) return;
    if (pool_find(call->arg[0], &block)) call->ret = block.bytes;
    else say(&talk, W_NOT_START, call->arg[0], 0);
    leave(&talk);
}

static void call_165(XkCall *call) /* R16 */
{
    Talk talk;
    call->ret = 0;
    Stretch st = { 0, 0, 1, 1, 0, 0 };
    if (!enter(&talk, F_165)) return;
    call->ret = contiguous_take(&st, &talk, call->arg[0], 0, 0xFFFFFFFFu, 0, 0x04u);
    stretch_kept_back(&st);
    leave(&talk);
}

static void call_166(XkCall *call)
{
    Talk talk;
    call->ret = 0;
    Stretch st = { 0, 0, 1, 1, 0, 0 };
    if (!enter(&talk, F_166)) return;
    call->ret = contiguous_take(&st, &talk, call->arg[0], call->arg[1], call->arg[2], call->arg[3], call->arg[4]);
    stretch_kept_back(&st);
    leave(&talk);
}

/* The chip's piece gets so many pages. 0: it can't. */
static int chip_resize(uint32_t pages)
{
    const uint32_t now = TOP_FIRST - n.chip, first = TOP_FIRST - pages; /* pages <= TOP_FIRST */
    int spare_in_the_way = 0;
    Stretch st = { 0, 0, 1, 1, 0, 0 }; /* round 3 (R60): in stretches; window_claim() checks each page again */
    for (uint32_t page = first; page < now; page++) {
        stretch_need(&st, 0, 1);
        if (usable(page)) continue;
        if (page != spare_page()) return 0;
        spare_in_the_way = 1;
    }
    if (spare_in_the_way && n.spare != NONE && spare_page() >= first && spare_page() < now) spare_drop();
    if (first < now) {
        if (!window_claim(&st, first, now - first, OWN_CHIP, 0, 0x04u)) {
            stretch_kept_back(&st);
            return 0;
        }
        window_finish(&st, first, now - first, 0x04u);
    }
    if (first > now) window_give(now, first - now);
    n.chip = pages;
    stretch_kept_back(&st);
    return 1;
}

static void work_168(XkCall *call) /* R51 */
{
    const uint32_t bytes = call->arg[0];
    int done = 1;
    Talk talk;
    call->ret = 0;
    if (!running(F_168)) return;
    if (!xk_mem(call->arg[1], 4)) {
        missing(F_168, call->arg[1], 4);
        return;
    }
    if (!enter(&talk, F_168)) return;
    if (bytes != 0xFFFFFFFFu) {
        done = pages_of(bytes) <= TOP_FIRST && chip_resize(pages_of(bytes));
        if (!done) say(&talk, W_CHIP, bytes, n.chip * PAGE);
    }
    leave(&talk);
    if (!done) return;
    write_variable(call->arg[1], TOP_PAGES * PAGE);
    call->ret = WINDOW + TOP_FIRST * PAGE;
}

/* The page whose window address this is, or NONE. */
static uint32_t window_page(uint32_t address)
{
    return address >= WINDOW && address - WINDOW < RAM_BYTES ? (address - WINDOW) / PAGE : NONE;
}

static void call_171(XkCall *call) /* R17 */
{
    const uint32_t address = call->arg[0], page = window_page(address);
    Talk talk;
    if (!enter(&talk, F_171)) return;
    if (page != NONE && in_window(page) && n.ram[page].flags & F_PROGRAM) say(&talk, W_PROGRAM, address, 0);
    else if (page == NONE || address % PAGE || n.ram[page].owner != OWN_CONTIGUOUS || making(page) || n.ram[page].head != page)
        say(&talk, W_NOT_START, address, 0);
    else window_give(page, n.ram[page].count);
    leave(&talk);
}

static void call_173(XkCall *call) /* R50 */
{
    const uint32_t address = call->arg[0];
    Talk talk;
    call->ret = 0;
    if (!enter(&talk, F_173)) return;
    if (address >= DEVICES) call->ret = address;
    else if (window_page(address) != NONE) call->ret = address - WINDOW;
    else if (address < WINDOW && low_here(address / PAGE))
        call->ret = (n.low[address / PAGE] & V_RAM) * PAGE + address % PAGE;
    else say(&talk, W_NO_PHYSICAL, address, 0);
    leave(&talk);
}

static void call_175(XkCall *call)
{
    Talk talk;
    if (!enter(&talk, F_175)) return;
    for_pages(&talk, W_LOCK, call->arg[0], call->arg[1], visit_lock, (uint32_t)yes(call->arg[2]), 0);
    leave(&talk);
}

static void call_176(XkCall *call)
{
    Talk talk;
    if (!enter(&talk, F_176)) return;
    if (call->arg[0] < RAM_BYTES && !count_lock(call->arg[0] / PAGE, yes(call->arg[1]))) say(&talk, W_LOCK, call->arg[0], 1);
    leave(&talk);
}

static void call_178(XkCall *call)
{
    Talk talk;
    if (!enter(&talk, F_178)) return;
    for_pages(&talk, W_LEFT_OUT, call->arg[0], call->arg[1], visit_mark, (uint32_t)yes(call->arg[2]), 0);
    leave(&talk);
}

static void call_179(XkCall *call) /* R47 */
{
    const uint32_t address = call->arg[0], page = window_page(address);
    Talk talk;
    call->ret = 0;
    if (!enter(&talk, F_179)) return;
    if (page != NONE) {
        if (in_window(page)) call->ret = n.ram[page].rights;
    } else if (address < WINDOW && low_here(address / PAGE)) {
        call->ret = n.low[address / PAGE] >> V_SHIFT & V_RIGHTS;
    }
    leave(&talk);
}

static void call_180(XkCall *call) /* R18 */
{
    const uint32_t address = call->arg[0], page = window_page(address);
    Talk talk;
    call->ret = 0;
    if (!enter(&talk, F_180)) return;
    if (page != NONE && in_window(page)) {
        const RamPage *const r = &n.ram[page];
        if (r->flags & F_SHEET) {
            const uint32_t slot = address % PAGE / SLOT;
            if (n.sheet[r->sheet].used[slot / 64u] >> (slot % 64u) & 1u) call->ret = PAGE;
        } else {
            call->ret = ((uint32_t)r->head + r->count - page) * PAGE;
        }
    }
    leave(&talk);
}

static void call_181(XkCall *call) /* R52, R53 */
{
    uint32_t size, number[8];
    unsigned char *out;
    Talk talk;
    call->ret = ST_NO_MEMORY;
    if (!running(F_181)) return;
    call->ret = ST_FAULT;
    if (!read_variable(F_181, call->arg[0], &size)) return;
    call->ret = ST_ARGUMENT;
    if (size != 36u) return;
    call->ret = ST_FAULT;
    if (!xk_mem(call->arg[0], 36)) {
        missing(F_181, call->arg[0], 36);
        return;
    }
    call->ret = ST_NO_MEMORY;
    if (!enter(&talk, F_181)) return;
    number[0] = RAM_PAGES;
    number[1] = n.owned[OWN_FREE] - n.pending;               /* R62: chosen RAM counts as given out at once */
    number[2] = (n.owned[OWN_VIRTUAL] + n.pending) * PAGE;
    number[3] = n.reserved * PAGE;
    number[4] = n.owned[OWN_CACHE];
    number[5] = n.owned[OWN_POOL];
    number[6] = n.owned[OWN_STACK];
    number[7] = n.owned[OWN_IMAGE];
    leave(&talk);
    out = xk_mem(call->arg[0], 36);
    if (out)
        for (unsigned i = 0; i < 8; i++) put32(out + 4u + 4u * i, number[i]);
    call->ret = ST_OK;
}

static void work_182(XkCall *call)
{
    Talk talk;
    if (!enter(&talk, F_182)) return;
    if (!rights_fine(call->arg[2])) say(&talk, W_RIGHTS, call->arg[0], call->arg[2]);
    else for_pages(&talk, W_LEFT_OUT, call->arg[0], call->arg[1], visit_rights, call->arg[2], 1);
    leave(&talk);
}

/* Reserve, and commit too if the type says so (R31 to R34, R37). */
static uint32_t reserve(Talk *talk, uint32_t *base, uint32_t *size, uint32_t zero_bits, uint32_t type, uint32_t rights)
{
    uint32_t first, count, at;
    if (*base) {
        first = *base / PAGE / STEP_PAGES * STEP_PAGES;
        count = pages_of((uint64_t)*base + *size) - first;
        if (first < n.first || !addresses_free(first, first + count)) return ST_NO_FIT;
    } else {
        uint32_t end = n.end;
        if (zero_bits) end = smaller(end, (uint32_t)(((uint64_t)1 << (32u - zero_bits)) / PAGE)); /* R33 */
        count = pages_of(*size);
        first = find_addresses(count, end, (type & FROM_TOP) != 0);
        if (first == NONE) {
            say(talk, W_NO_ADDRESSES, *size, zero_bits);
            return ST_NO_MEMORY;
        }
    }
    if (n.range_count == MAX_RANGES) {
        say(talk, W_NO_NOTE, first * PAGE, count * PAGE);
        return ST_NO_MEMORY;
    }
    range_at(first, &at);
    range_insert(at, first, count, rights, 0);
    if (type & DO_COMMIT) {
        const unsigned failed = commit(first, first + count, rights, OWN_VIRTUAL, NONE);
        if (failed) {
            range_remove(at);
            say(talk, failed, failed == W_NO_RAM ? count * PAGE : first * PAGE, failed == W_NO_RAM ? n.owned[OWN_FREE] * PAGE : count * PAGE);
            return ST_NO_MEMORY;
        }
    }
    *base = first * PAGE;
    *size = count * PAGE;
    return ST_OK;
}

static uint32_t virtual_take(Talk *talk, uint32_t *base, uint32_t *size, uint32_t zero_bits, uint32_t type, uint32_t rights)
{
    const uint32_t known = DO_COMMIT | DO_RESERVE | FROM_TOP | NO_ZEROS;
    uint32_t first, end, at;
    if (type & BIG_PAGES) say(talk, W_BIG_PAGES, type, *size);
    if (type != DO_RESET && (type & ~known || !(type & (DO_COMMIT | DO_RESERVE)))) return ST_ARGUMENT; /* R30 */
    if (!rights_fine(rights)) return ST_RIGHTS;
    if (!*size || (uint64_t)*base + *size > (uint64_t)n.end * PAGE) return ST_ARGUMENT; /* an address above user_last too */
    if (zero_bits > 21u) return ST_ARGUMENT;
    if (type & DO_RESERVE || (!*base && type & DO_COMMIT)) return reserve(talk, base, size, zero_bits, type, rights);
    if (!*base) return ST_NO_FIT; /* R39 */
    first = *base / PAGE;
    end = pages_of((uint64_t)*base + *size);
    if (type == DO_RESET) {
        for (uint32_t page = first; page < end; page++)
            if (!(n.low[page] & V_HERE)) return ST_NO_FIT;
    } else {
        unsigned failed;
        at = range_at(first, NULL);
        if (at == NONE || end > n.range[at].first + n.range[at].count) return ST_NO_FIT; /* R35 */
        failed = commit(first, end, rights, OWN_VIRTUAL, NONE);
        if (failed) {
            say(talk, failed, failed == W_NO_RAM ? (end - first) * PAGE : first * PAGE,
                failed == W_NO_RAM ? n.owned[OWN_FREE] * PAGE : (end - first) * PAGE);
            return ST_NO_MEMORY;
        }
    }
    *base = first * PAGE;
    *size = (end - first) * PAGE;
    return ST_OK;
}

static uint32_t virtual_give(Talk *talk, uint32_t *base, uint32_t *size, uint32_t type)
{
    uint32_t first = *base / PAGE, end, at, left, right;
    if (type != DO_DECOMMIT && type != DO_RELEASE) return ST_THIRD; /* R41 */
    at = range_at(first, NULL);
    if (at == NONE) return ST_NOTHING_THERE;
    if (n.range[at].placed) { /* R46 */
        say(talk, W_PLACED, *base, *size);
        return ST_NOTHING_THERE;
    }
    end = n.range[at].first + n.range[at].count;
    if (!*size) {
        if (first != n.range[at].first) return ST_NOT_START;
    } else {
        const uint64_t past = (uint64_t)*base + *size;
        if (past > (uint64_t)end * PAGE) return ST_TOO_MUCH;
        end = pages_of(past);
    }
    left = first - n.range[at].first;
    right = n.range[at].first + n.range[at].count - end;
    if (type == DO_RELEASE && left && right && n.range_count == MAX_RANGES) {
        say(talk, W_NO_NOTE, *base, *size);
        return ST_NO_MEMORY;
    }
    decommit(at, first, end);
    if (type == DO_RELEASE) { /* what is left at each side stands on its own (R43) */
        const Range old = n.range[at];
        range_remove(at);
        if (right) {
            range_insert(at, end, right, old.rights, 0);
            if (old.here)
                for (uint32_t page = end; page < end + right; page++) n.range[at].here += (n.low[page] & V_HERE) != 0;
        }
        if (left) {
            const uint32_t here = old.here - (right ? n.range[at].here : 0u);
            range_insert(at, old.first, left, old.rights, 0);
            n.range[at].here = here;
        }
    }
    *base = first * PAGE;
    *size = (end - first) * PAGE;
    return ST_OK;
}

static void work_184(XkCall *call)
{
    uint32_t base, size;
    Talk talk;
    call->ret = ST_NO_MEMORY;
    if (!running(F_184)) return;
    call->ret = ST_FAULT;
    if (!read_variable(F_184, call->arg[0], &base) || !read_variable(F_184, call->arg[2], &size)) return;
    call->ret = ST_NO_MEMORY;
    if (!enter(&talk, F_184)) return;
    call->ret = virtual_take(&talk, &base, &size, call->arg[1], call->arg[3], call->arg[4]);
    leave(&talk);
    if (call->ret != ST_OK) return;
    write_variable(call->arg[0], base);
    write_variable(call->arg[2], size);
}

static void work_199(XkCall *call)
{
    uint32_t base, size;
    Talk talk;
    call->ret = ST_NO_MEMORY;
    if (!running(F_199)) return;
    call->ret = ST_FAULT;
    if (!read_variable(F_199, call->arg[0], &base) || !read_variable(F_199, call->arg[1], &size)) return;
    call->ret = ST_NO_MEMORY;
    if (!enter(&talk, F_199)) return;
    call->ret = virtual_give(&talk, &base, &size, call->arg[2]);
    leave(&talk);
    if (call->ret != ST_OK) return;
    write_variable(call->arg[0], base);
    write_variable(call->arg[1], size);
}

static void work_217(XkCall *call) /* R44, R45 */
{
    const uint32_t page = call->arg[0] / PAGE;
    uint32_t number[7] = { 0 }, at, after, end;
    unsigned char *out;
    Talk talk;
    call->ret = ST_NO_MEMORY;
    if (!running(F_217)) return;
    call->ret = ST_FAULT;
    if (!xk_mem(call->arg[1], 28)) {
        missing(F_217, call->arg[1], 28);
        return;
    }
    call->ret = ST_NO_MEMORY;
    if (!enter(&talk, F_217)) return;
    if (page >= n.end) {
        leave(&talk);
        call->ret = ST_ARGUMENT;
        return;
    }
    at = range_at(page, &after);
    number[0] = page * PAGE;
    if (at == NONE) {
        end = after < n.range_count ? n.range[after].first : n.end;
        number[4] = 0x10000u;
        number[5] = 0x01u;
    } else {
        const Range *const r = &n.range[at];
        const uint32_t like = n.low[page] & ~V_RAM;
        end = r->first + r->count;
        if (r->here) { /* under the second lock nobody changes low[] or the list: the lock may be given back (R60, R65) */
            Stretch st = { 0, 0, commit_may_wait, 0, 0, 0 };
            uint32_t next = page + 1u;
            while (next < end && (n.low[next] & ~V_RAM) == like) {
                stretch_need(&st, 0, 1);
                next++;
            }
            end = next;
        }
        number[1] = r->first * PAGE;
        number[2] = r->rights;
        number[4] = like & V_HERE ? 0x1000u : 0x2000u;
        number[5] = like >> V_SHIFT & V_RIGHTS;
        number[6] = 0x20000u;
    }
    number[3] = (end - page) * PAGE;
    leave(&talk);
    out = xk_mem(call->arg[1], 28);
    if (out)
        for (unsigned i = 0; i < 7; i++) put32(out + 4u * i, number[i]);
    call->ret = ST_OK;
}

/* Round 2 (R63): the slow calls hold the program's second lock for the whole call, always before the short one. 15, 17, 23,
 * 173, 175 and 176 never take it. Only 184 lets commit() give the short lock back for its zeros. */
static void call_168(XkCall *call) { xk_memory_work_begin(); work_168(call); xk_memory_work_end(); }
/* 182, 184, 199 and 217 may give the short lock back between stretches (R60): only while they hold the second lock. */
static void slow(XkCall *call, void (*work)(XkCall *))
{
    xk_memory_work_begin();
    commit_may_wait = 1;
    work(call);
    commit_may_wait = 0;
    xk_memory_work_end();
}
static void call_182(XkCall *call) { slow(call, work_182); }
static void call_184(XkCall *call) { slow(call, work_184); }
static void call_199(XkCall *call) { slow(call, work_199); }
static void call_217(XkCall *call) { slow(call, work_217); }

const XkEntry xk_group6[] = {
    { 15, 8, "ExAllocatePoolWithTag", call_15 },
    { 17, 4, "ExFreePool", call_17 },
    { 23, 4, "ExQueryPoolBlockSize", call_23 },
    { 165, 4, "MmAllocateContiguousMemory", call_165 },
    { 166, 20, "MmAllocateContiguousMemoryEx", call_166 },
    { 168, 8, "MmClaimGpuInstanceMemory", call_168 },
    { 171, 4, "MmFreeContiguousMemory", call_171 },
    { 173, 4, "MmGetPhysicalAddress", call_173 },
    { 175, 12, "MmLockUnlockBufferPages", call_175 },
    { 176, 8, "MmLockUnlockPhysicalPage", call_176 },
    { 178, 12, "MmPersistContiguousMemory", call_178 },
    { 179, 4, "MmQueryAddressProtect", call_179 },
    { 180, 4, "MmQueryAllocationSize", call_180 },
    { 181, 4, "MmQueryStatistics", call_181 },
    { 182, 12, "MmSetAddressProtect", call_182 },
    { 184, 20, "NtAllocateVirtualMemory", call_184 },
    { 199, 12, "NtFreeVirtualMemory", call_199 },
    { 217, 8, "NtQueryVirtualMemory", call_217 },
};
const unsigned xk_group6_count = sizeof xk_group6 / sizeof xk_group6[0];

/* ---- Start and restart (R56, R57) ---- */

static int has_mark(uint32_t head)
{
    for (uint32_t page = head; page < (uint32_t)head + n.ram[head].count; page++)
        if (n.ram[page].flags & F_MARK) return 1;
    return 0;
}

/* Everything goes back, but for contiguous pieces with a mark if `keep`. */
static void clear_all(int keep)
{
    uint32_t run = 0;
    int stays = 0;
    n.started = 0;
    if (!n.ready) {
        n.lowest = RAM_PAGES;
        n.ready = 1;
        n.unit = 1;
        n.owned[OWN_FREE] = RAM_PAGES;
    }
    if (!keep) n.lowest = RAM_PAGES;
    while (n.range_count) {
        const Range r = n.range[n.range_count - 1u];
        decommit(n.range_count - 1u, r.first, r.first + r.count);
        range_remove(n.range_count - 1u);
    }
    for (uint32_t page = 0; page <= RAM_PAGES; page++) {
        const RamPage *const r = &n.ram[page < RAM_PAGES ? page : 0u];
        if (r->owner != OWN_CONTIGUOUS) stays = 0;
        else if (r->head == page) stays = keep && has_mark(page);
        if (page < RAM_PAGES && r->owner != OWN_FREE && !stays) {
            run++;
        } else if (run) {
            window_give(page - run, run);
            run = 0;
        }
        if (page < RAM_PAGES && r->owner != OWN_FREE && r->locks) { /* a piece that stays */
            if (!n.freed_locked++) n.freed_locked_at = page * PAGE;
            n.ram[page].locks = 0;
        }
    }
    n.chip = 0;
    n.spare = NONE;
    n.idle_sheets = MAX_SHEETS;
    for (uint32_t i = 0; i < MAX_SHEETS; i++) n.idle_sheet[i] = (uint16_t)(MAX_SHEETS - 1u - i);
    memset(n.list, 0xFF, sizeof n.list);
    memset(n.list_bits, 0, sizeof n.list_bits);
    memset(n.tag, 0, sizeof n.tag);
    memset(n.tag_list, 0, sizeof n.tag_list);
    for (uint32_t i = 1; i + 1u < MAX_TAGS; i++) n.tag[i].next = (uint16_t)(i + 1u);
    n.idle_tag = 1;
}

/* The chip's piece and the system's 64 KB (R51). A marked piece may lie where the chip's piece begins. */
static void take_top(Talk *talk)
{
    uint32_t chip = 0;
    while (chip < CHIP_PAGES && usable(TOP_FIRST - 1u - chip)) chip++;
    window_take(TOP_FIRST - chip, chip + TOP_PAGES, OWN_TOP, 0, 0x04u);
    for (uint32_t page = TOP_FIRST - chip; page < TOP_FIRST; page++) set_owner(page, OWN_CHIP);
    n.chip = chip;
    if (chip < CHIP_PAGES) say(talk, W_CHIP_SHORT, CHIP_PAGES * PAGE, chip * PAGE);
}

static int place(const XkMemoryPiece *piece)
{
    static const uint8_t owner_of[] = { 0, OWN_IMAGE, OWN_STACK, OWN_POOL, OWN_CACHE, OWN_SYSTEM };
    const uint32_t first = piece->address / PAGE, count = piece->bytes / PAGE, fixed = piece->physical / PAGE;
    uint32_t at;
    if (piece->address % PAGE || piece->bytes % PAGE || !count) return 0;
    if (!rights_fine(piece->rights) || piece->use < XK_USE_IMAGE || piece->use > XK_USE_SYSTEM) return 0;
    if (piece->address >= WINDOW) {
        if (first >= SEEN_PAGES || count > SEEN_PAGES - first) return 0;
        for (uint32_t page = first - LOW_PAGES; page < first - LOW_PAGES + count; page++)
            if (!usable(page)) return 0;
        window_take(first - LOW_PAGES, count, owner_of[piece->use], F_PLACED, piece->rights);
        return 1;
    }
    if (first < n.first || first >= n.end || count > n.end - first || !addresses_free(first, first + count)) return 0;
    if (piece->physical != XK_CHOOSE) {
        if (piece->physical % PAGE || fixed >= RAM_PAGES || count > RAM_PAGES - fixed) return 0;
        if (fixed % n.unit != first % n.unit) return 0;
    }
    if (n.range_count == MAX_RANGES) return 0;
    range_at(first, &at);
    range_insert(at, first, count, piece->rights, 1);
    if (commit(first, first + count, piece->rights, owner_of[piece->use], piece->physical == XK_CHOOSE ? NONE : fixed)) {
        range_remove(at);
        return 0;
    }
    return 1;
}

static int begin_work(const XkMemorySetup *setup, int keep, unsigned function)
{
    int fine;
    Talk talk;
    take_lock(&talk, function);
    if (!keep) memset(said, 0, sizeof said);
    clear_all(keep);
    fine = setup != NULL && setup->user_first % 65536u == 0 && setup->user_last % 65536u == 65535u && setup->user_last < WINDOW &&
           setup->user_first < setup->user_last && (setup->unit == 4096u || setup->unit == 16384u || setup->unit == 65536u) &&
           (setup->pieces || !setup->piece_count);
    if (!fine) {
        say(&talk, W_SETUP, setup ? setup->user_first : 0, setup ? setup->user_last : 0);
    } else {
        /* Address 0 means "choose" to 184, so a reservation can't start there. */
        n.first = larger(setup->user_first / PAGE, STEP_PAGES);
        n.end = setup->user_last / PAGE + 1u;
        n.unit = setup->unit / PAGE;
        take_top(&talk);
        for (int choose = 0; choose < 2; choose++) { /* pieces with a place of their own first */
            for (uint32_t i = 0; fine && i < setup->piece_count; i++) {
                const XkMemoryPiece *const piece = &setup->pieces[i];
                if ((piece->address < WINDOW && piece->physical == XK_CHOOSE) != choose) continue;
                fine = place(piece);
                if (!fine) say(&talk, W_PIECE, piece->address, i);
            }
        }
        if (fine) n.started = 1;
        else clear_all(keep);
    }
    leave(&talk);
    return fine;
}

static int begin(const XkMemorySetup *setup, int keep, unsigned function)
{
    int done;
    xk_memory_work_begin();
    done = begin_work(setup, keep, function);
    xk_memory_work_end();
    return done;
}

int xk_group6_start(const XkMemorySetup *setup) { return begin(setup, 0, F_START); }
int xk_group6_restart(const XkMemorySetup *setup) { return begin(setup, 1, F_RESTART); }

/* ---- For other parts of the program (R58) ---- */

uint32_t xk_memory_take(uint32_t bytes, uint32_t use)
{
    Stretch st = { 0, 0, 1, 1, 0, 0 };
    uint32_t result = 0;
    Talk talk;
    if (!enter(&talk, F_TAKE)) return 0;
    if (use == XK_USE_POOL) {
        result = pool_take(&st, &talk, bytes, 0, 1);
    } else if ((use == XK_USE_STACK || use == XK_USE_CACHE || use == XK_USE_SYSTEM) && bytes && bytes <= RAM_BYTES) {
        const uint32_t page = claim_low(&st, pages_of(bytes), use == XK_USE_STACK ? OWN_STACK : use == XK_USE_CACHE ? OWN_CACHE : OWN_SYSTEM, F_PROGRAM, 0x04u);
        if (page == NONE) {
            say(&talk, W_NO_RAM, bytes, n.owned[OWN_FREE] * PAGE);
        } else {
            window_finish(&st, page, pages_of(bytes), 0x04u);
            result = WINDOW + page * PAGE;
        }
    }
    stretch_kept_back(&st);
    leave(&talk);
    return result;
}

int xk_memory_give(uint32_t address)
{
    const uint32_t page = window_page(address);
    int done = 0;
    Block block;
    Talk talk;
    if (!enter(&talk, F_GIVE)) return 0;
    if (pool_find(address, &block)) {
        done = block.program;
        if (done) pool_give(&block);
    } else if (page != NONE && address % PAGE == 0 && n.ram[page].owner != OWN_POOL && n.ram[page].flags & F_PROGRAM &&
               !making(page) && n.ram[page].head == page) {
        done = 1;
        window_give(page, n.ram[page].count);
    }
    leave(&talk);
    return done;
}

/* ---- Totals (R59) ---- */

void xk_group6_note_counts(void)
{
    Tag most[32];
    int other[32];
    unsigned held = 0;
    uint32_t lowest;
    for (unsigned f = 0; f < FUNCTIONS; f++) {
        for (unsigned w = 0; w < REASONS; w++) {
            uint32_t times;
            xk_memory_lock();
            times = said[f][w];
            xk_memory_unlock();
            if (times) xk_note("%s: %s: %u times", function_name[f], reason[w], (unsigned)times);
        }
    }
    xk_memory_lock();
    lowest = n.lowest;
    for (unsigned i = 0; i < MAX_TAGS; i++) {
        unsigned at = held;
        if (!n.tag[i].blocks) continue;
        while (at && (most[at - 1u].bytes < n.tag[i].bytes || (most[at - 1u].bytes == n.tag[i].bytes && most[at - 1u].tag > n.tag[i].tag))) at--;
        if (at == 32u) continue;
        if (held < 32u) held++;
        for (unsigned k = held - 1u; k > at; k--) {
            most[k] = most[k - 1u];
            other[k] = other[k - 1u];
        }
        most[at] = n.tag[i];
        other[at] = i == 0;
    }
    xk_memory_unlock();
    xk_note("memory: fewest available pages so far: %u", (unsigned)lowest);
    for (unsigned i = 0; i < held; i++) {
        char letters[5] = { 0 };
        for (unsigned k = 0; k < 4; k++) {
            const unsigned c = most[i].tag >> (8u * k) & 255u;
            letters[k] = (char)(c >= 32u && c < 127u ? c : '.');
        }
        xk_note("memory: pool tag %s (0x%08X) holds %u bytes in %u blocks", other[i] ? "(all others)" : letters, (unsigned)most[i].tag,
                (unsigned)most[i].bytes, (unsigned)most[i].blocks);
    }
}

_Static_assert(sizeof n + sizeof said <= 8u * 1024u * 1024u, "the notes take more than 8 MB");
_Static_assert(sizeof(RamPage) == 16, "RamPage has holes");

/* ---- For the test program: do all notes agree with each other? ---- */
#ifdef XK_GROUP6_CHECK
#define MUST(condition) do { if (!(condition)) return "line " MUST_TEXT(__LINE__) ": " #condition; } while (0)
#define MUST_TEXT(line) MUST_TEXT2(line)
#define MUST_TEXT2(line) #line

uint32_t xk_group6_notes(void)
{
    const uint32_t most = check_touched > check_told ? check_touched : check_told;
    check_touched = 0;
    check_told = 0;
    return most;
}

uint32_t xk_group6_locks(uint32_t physical)
{
    return n.ram[physical / PAGE].locks;
}

const char *xk_group6_sound(void)
{
    static uint64_t behind[RAM_PAGES / 64u];
    static uint8_t filed[MAX_SHEETS];
    uint32_t owned[OWNERS] = { 0 }, sum = 0, serving = 0, here_all = 0, reserved = 0, sheets = 0, empty = 0, blocks = 0, bytes = 0;
    if (!n.started) return NULL;
    memset(behind, 0, sizeof behind);
    /* reservations and what stands behind them */
    for (uint32_t i = 0; i < n.range_count; i++) {
        const Range *const r = &n.range[i];
        uint32_t here = 0, made = 0;
        MUST(r->count > 0 && r->first >= n.first && r->first + r->count <= n.end);
        MUST(i == 0 || n.range[i - 1u].first + n.range[i - 1u].count <= r->first);
        MUST(rights_fine(r->rights));
        for (uint32_t page = r->first; (r->here || n.hiding) && page < r->first + r->count; page++) {
            const uint32_t v = n.low[page], ram = v & V_RAM;
            if (!v) continue;
            MUST((v & V_HERE) && rights_fine(v >> V_SHIFT & V_RIGHTS));
            MUST(!(v & V_NEW) == !(n.ram[ram].flags & F_NEWC)); /* round 2: marks of the commit at work, on both sides */
            made += (v & V_NEW) != 0;
            MUST(ram % n.unit == page % n.unit && unit_behind(page / n.unit, 0) == ram / n.unit);
            MUST(!(behind[ram / 64u] >> (ram % 64u) & 1u));
            behind[ram / 64u] |= (uint64_t)1 << (ram % 64u);
            MUST(n.ram[ram].flags & F_SERVES);
            MUST(r->placed ? n.ram[ram].owner != OWN_VIRTUAL && n.ram[ram].owner != OWN_FREE : n.ram[ram].owner == OWN_VIRTUAL);
            here++;
        }
        MUST(here - (n.hiding ? made : 0u) == r->here); /* round 2: the commit at work adds its pages in its last stretch */
        here_all += here;
        if (!r->placed) reserved += r->count;
    }
    MUST(reserved == n.reserved);
    /* RAM */
    for (uint32_t page = 0; page < RAM_PAGES; page++) {
        const RamPage *const r = &n.ram[page];
        MUST(r->owner < OWNERS);
        owned[r->owner]++;
        MUST(!usable(page) || page >= n.hint);
        if (r->flags & F_SERVES) {
            serving += r->owner != OWN_FREE;
            MUST(!(r->flags & ~(F_SERVES | F_NEWC)));
        } else {
            MUST(r->owner != OWN_VIRTUAL);
        }
        if (page % n.unit == 0) { /* a unit serves as a whole, and only while one of its pages has an address */
            uint32_t used = 0, marks = 0;
            for (uint32_t k = page; k < page + n.unit; k++) {
                marks += n.ram[k].flags & F_SERVES;
                used += (n.ram[k].flags & F_SERVES) && n.ram[k].owner != OWN_FREE;
            }
            MUST(marks == 0 || (marks == n.unit && (used || n.pending))); /* round 2: or only chosen by the commit at work */
        }
        if (r->owner == OWN_FREE) MUST(!r->locks && !r->rights && !r->count);
        if (r->owner == OWN_CHIP) MUST(page >= TOP_FIRST - n.chip && page < TOP_FIRST);
        if (r->owner == OWN_TOP) MUST(page >= TOP_FIRST);
        if (!in_window(page)) continue;
        MUST(rights_fine(r->rights) && page >= r->head && page < (uint32_t)r->head + r->count);
        MUST(n.ram[r->head].count == r->count && n.ram[r->head].head == r->head && n.ram[r->head].owner == r->owner);
        MUST(((r->flags ^ n.ram[r->head].flags) & ~F_MARK) == 0 && (!(r->flags & F_MARK) || r->owner == OWN_CONTIGUOUS));
        if (r->flags & F_SHEET) {
            const Sheet *const s = &n.sheet[r->sheet];
            uint64_t used[SLOTS / 64u] = { 0 };
            uint32_t count = 0, at = 0;
            MUST(r->owner == OWN_POOL && r->count == 1 && s->page == page && r->sheet < MAX_SHEETS);
            sheets++;
            for (uint32_t k = 0; k < SLOTS / 2u; k++) {
                const uint32_t slots = s->entry[k] & E_SLOTS, start = 2u * k + (s->entry[k] & E_ODD ? 1u : 0u);
                if (!s->entry[k]) continue;
                MUST(slots && start >= at && start + slots + 1u <= SLOTS && slots * SLOT <= SMALL_MOST);
                turn_slots(used, start, slots + 1u);
                at = start + slots + 1u;
                bytes += slots * SLOT;
                count++;
            }
            blocks += count;
            MUST(!memcmp(used, s->used, sizeof used) && count == s->blocks && s->gap == longest_gap(used));
            if (!count) {
                empty++;
                MUST(n.spare == r->sheet && !r->tag);
            }
        } else if (r->owner == OWN_POOL && !(r->flags & F_PLACED) && r->head == page) {
            blocks++;
            bytes += r->bytes ? r->bytes : r->count * PAGE;
        }
    }
    for (unsigned i = 0; i < OWNERS; i++) {
        MUST(owned[i] == n.owned[i]);
        sum += owned[i];
    }
    MUST(sum == RAM_PAGES && owned[OWN_TOP] == TOP_PAGES && owned[OWN_CHIP] == n.chip); /* R54 */
    MUST(serving == here_all);
    MUST(n.pending <= n.owned[OWN_FREE] && (n.hiding || !n.pending)); /* round 2, R62 */
    MUST(empty == (n.spare != NONE) && empty <= 1u);
    MUST(sheets + n.idle_sheets == MAX_SHEETS && !n.freed_locked);
    /* the lists of pool pages */
    if (sheets) memset(filed, 0, sizeof filed);
    for (uint32_t gap = 0; gap < LISTS; gap++) {
        uint32_t prev = NO_SHEET;
        MUST((n.list[gap] != NO_SHEET) == (n.list_bits[gap / 64u] >> (gap % 64u) & 1u));
        for (uint32_t i = n.list[gap]; i != NO_SHEET; prev = i, i = n.sheet[i].next) {
            MUST(i < MAX_SHEETS && !filed[i] && n.sheet[i].gap == gap && n.sheet[i].prev == prev);
            MUST(n.ram[n.sheet[i].page].flags & F_SHEET && n.ram[n.sheet[i].page].sheet == i);
            filed[i] = 1;
            sheets--;
        }
    }
    MUST(sheets == 0);
    /* tags */
    for (uint32_t i = 0; i < MAX_TAGS; i++) {
        blocks -= n.tag[i].blocks;
        bytes -= n.tag[i].bytes;
    }
    MUST(blocks == 0 && bytes == 0);
    return NULL;
}
#endif
