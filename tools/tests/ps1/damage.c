/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The system's calls (runtime/ps1/ps1_system.c) alone, without the core, on memory a program has damaged: every call must
 * come back, and malloc must hand out nothing that isn't there. The same with folders and programs on a damaged disc. Prints "ok". */
#include <stdio.h>
#include <string.h>

#include "ps1_join_api.h"
#include "ps1_machine.h"
#include "ps1_system.h"
#include "ps1_disc.h"

#define SIZE 0x200000u
#define HEAP 0x80100000u
static uint8_t ram[SIZE];
static MipsState s;
static uint32_t r[34], cop0[32];
static uint32_t load(MipsState* s, uint32_t a, unsigned size, int left) { (void)s; (void)a; (void)size; (void)left; return 0; }
static void store(MipsState* s, uint32_t a, uint32_t v, unsigned size, int left) { (void)s; (void)a; (void)v; (void)size; (void)left; }
static const Ps1Bus bus = { load, store, 0, 0, 0, 0, 0 };

void ps1_join_written(uint32_t a, uint32_t n) { (void)a; (void)n; }
void ps1_join_flush(void) {}
int64_t ps1_machine_time(void) { return s.cycles; }
static uint8_t card[PS1_CARD_SIZE];
int ps1_machine_card_here(unsigned slot) { return slot == 0; }
int ps1_machine_card_new(unsigned slot) { (void)slot; return 0; }
int ps1_machine_card_sector(unsigned slot, uint32_t n, uint8_t* data, bool write)
{
    if (slot || n >= PS1_CARD_SIZE / 128) return 0;
    if (write) memcpy(card + 128 * n, data, 128); else memcpy(data, card + 128 * n, 128);
    return 1;
}
uint16_t ps1_machine_pad_lines(unsigned port) { (void)port; return 0xFFFF; }

static int wrong;
/* a disc of 40 sectors: 16 says where its root folder is, at 18 */
static uint8_t image[40][2048];
int ps1_machine_disc_sector(uint32_t n, uint8_t* data) { if (n >= 40) return 0; memcpy(data, image[n], 2048); return 1; }

static void word(uint32_t a, uint32_t v) { memcpy(ram + (a & (SIZE - 1)), &v, 4); }
static uint32_t call(uint32_t n, uint32_t a, uint32_t b, uint32_t c)
{
    r[4] = a; r[5] = b; r[6] = c; r[9] = n; r[31] = 0x80010000u;
    s.pc = 0xA0;
    ps1_system(&s);
    return r[2];
}
#define SAME(what, want) do { const uint32_t got = (what); if (got != (uint32_t)(want)) { printf("line %d: %x\n", __LINE__, (unsigned)got); wrong = 1; } } while (0)
/* a call of table B or A that may take time: how often it had to be asked; what it answered is in r[2] */
static uint32_t file_call(uint32_t table, uint32_t n, const char* name, uint32_t b, uint32_t c)
{
    uint32_t turns = 0;
    if (name) memcpy(ram + 0x1000, name, strlen(name) + 1);
    r[4] = name ? 0x80001000u : 2; r[5] = b; r[6] = c; r[9] = n; r[31] = 0x80010000u;
    for (s.pc = table; s.pc == table && turns < 10000000; turns++) ps1_system(&s);
    if (s.pc == table) { printf("call %x never ends\n", (unsigned)n); wrong = 1; }
    return r[2];
}
static void root(uint32_t size) { memset(image, 0, sizeof image); memcpy(image[16], "\1CD001\1", 8); image[16][158] = 18; memcpy(image[16] + 166, &size, 4); }
static uint8_t* record(uint32_t sector, uint32_t at, uint32_t len, const char* name, uint32_t first, uint32_t size, uint8_t flags)
{
    uint8_t* e = image[sector] + at;
    e[0] = (uint8_t)len; memcpy(e + 2, &first, 4); memcpy(e + 10, &size, 4); e[25] = flags; e[32] = (uint8_t)strlen(name); memcpy(e + 33, name, strlen(name));
    return e;
}
#define OPEN(name) file_call(0xB0, 0x32, name, 1, 0)
static void damaged_disc(void)
{
    static const uint8_t LENGTHS[] = { 0, 1, 33, 34, 39, 40, 255 };
    uint32_t i, k;
    char path[300];
    memset(image, 0, sizeof image); SAME(OPEN("cdrom:\\A;1"), -1); /* no volume */
    memset(image, 0xFF, sizeof image); SAME(OPEN("cdrom:\\A;1"), -1);
    root(2048); record(18, 0, 38, "A;1", 20, 2048, 0); SAME(OPEN("cdrom:\\A;1"), 2); SAME(file_call(0xB0, 0x36, 0, 0, 0), 2);
    /* records whose lengths can't be right; folders without an end, that hold themselves, or lie beyond the disc */
    for (i = 0; i < sizeof LENGTHS; i++)
        for (k = 0; k < 2; k++)
        {
            root(k ? 0xFFFFFFFFu : 2048);
            record(18, 0, 38, "B;1", 20, 2048, 0); record(18, 38, LENGTHS[i], "C;1", 20, 2048, 0); image[18][38 + 32] = (uint8_t)(i & 1 ? 255 : 3);
            SAME(OPEN("cdrom:\\A;1"), -1); SAME(OPEN("cdrom:\\B;1") , 2); file_call(0xB0, 0x36, 0, 0, 0);
            file_call(0xB0, 0x42, "cdrom:\\*", 0x80002000u, 0); while (r[2]) { r[4] = 0x80002000u; r[9] = 0x43; s.pc = 0xB0; ps1_system(&s); }
        }
    /* the last one says that it goes on over the sector's end */
    root(2048); for (i = 0; i < 7; i++) record(18, 254 * i, 254, "B;1", 20, 2048, 0);
    record(18, 1778, 232, "B;1", 20, 2048, 0); record(18, 2010, 38, "C;1", 20, 2048, 0); SAME(OPEN("cdrom:\\C;1"), 2); file_call(0xB0, 0x36, 0, 0, 0);
    image[18][2010] = 60; SAME(OPEN("cdrom:\\C;1"), -1);
    root(2048); for (i = 0; i + 40 < 2048; i += 40) record(18, i, 40, "B;1", 0xFFFFFFFFu, 0xFFFFFFFFu, 2); SAME(OPEN("cdrom:\\A;1"), -1); SAME(OPEN("cdrom:\\B\\A"), -1);
    root(2048); record(18, 0, 38, "A", 18, 2048, 2);
    strcpy(path, "cdrom:"); for (i = 0; i < 60; i++) strcat(path, "\\A"); SAME(OPEN(path), -1);
    memset(path + 6, 'A', 284);
    path[290] = 0;
    SAME(OPEN(path), -1);
    file_call(0xB0, 0x40, "cdrom:\\A\\A\\A\\A\\A\\A\\A\\A", 0, 0); SAME(OPEN("cdrom:A\\A"), -1); file_call(0xB0, 0x40, "cdrom:\\", 0, 0);
    /* a current folder of 127 letters (64 times A), then a search from it: the path is too long, found is nothing (once read past its end) */
    strcpy(path, "cdrom:"); for (i = 0; i < 64; i++) strcat(path, "\\A");
    file_call(0xB0, 0x40, path, 0, 0); SAME(file_call(0xB0, 0x42, "cdrom:X*", 0x80002000u, 0), 0); SAME(OPEN("cdrom:X"), -1);
    file_call(0xB0, 0x40, "cdrom:\\", 0, 0);
    memset(ram + 0x3000, 'A', 0x100000); memcpy(ram + 0x3000, "cdrom:", 6); r[4] = 0x80003000u; r[9] = 0xA4; s.pc = 0xA0; ps1_system(&s); SAME(r[2], -1); /* a name without an end */
    /* a file whose size or place can't be right: what is read is an error, never something else */
    root(2048); record(18, 0, 38, "A;1", 39, 0xFFFFFFFFu, 0); SAME(OPEN("cdrom:\\A;1"), 2);
    SAME(file_call(0xB0, 0x34, 0, 0x80100000u, 0x800), 0x800); SAME(file_call(0xB0, 0x34, 0, 0x80100000u, 0x800), -1); SAME(file_call(0xB0, 0x54, 0, 0, 0), 0x10);
    SAME(file_call(0xB0, 0x34, 0, 0x801FF800u, 0xFFFFF800u), -1); file_call(0xB0, 0x36, 0, 0, 0);
    /* a program that says it is larger than its file, or than memory, and lies anywhere */
    root(2048); record(18, 0, 38, "P;1", 20, 4096, 0);
    memcpy(image[20], "PS-X EXE", 8); memset(image[20] + 0x10, 0xFF, 0x3C); memset(image[21], 0x77, 2048); image[22][0] = 1;
    image[20][0x18] = 0; image[20][0x19] = 0; image[20][0x1A] = 0x10; image[20][0x1B] = 0x80; ram[0x100800] = 0x55;
    SAME(file_call(0xA0, 0x42, "cdrom:\\P;1", 0x80002000u, 0), 1); SAME(ram[0x1007FF], 0x77); SAME(ram[0x100800], 0x55); /* (its file ends there) */
    r[4] = 0x80002000u; r[9] = 0x43; s.pc = 0xA0; ps1_system(&s); SAME(s.pc, 0xFFFFFFFFu); /* (what it says; nothing is cleared) */
    SAME(file_call(0xA0, 0x42, "cdrom:\\A;1", 0x80002000u, 0), 0);
}
/* review rev-ps1c of #143: faults planted in ps1_disc.c that no test noticed. Each check below fails with one of them */
static void put(uint8_t* b, uint32_t v) { memcpy(b, &v, 4); }
/* a program P;1 on the disc: its header in sector `first`, `bytes` to load at 80100000, started at 80100000 */
static void program(uint32_t first, uint32_t size, uint32_t bytes)
{
    root(2048); record(18, 0, 38, "P;1", first, size, 0);
    memcpy(image[first], "PS-X EXE", 8); put(image[first] + 0x10, 0x80100000u); put(image[first] + 0x18, 0x80100000u); put(image[first] + 0x1C, bytes);
}
/* CdReadSector (A5) of one sector, asked once, from a call that returns to `ra` */
static void ask(uint32_t ra) { r[4] = 1; r[5] = 20; r[6] = 0x80100000u; r[9] = 0xA5; r[29] = 0x801FFF00u; r[31] = ra; s.pc = 0xA0; ps1_system(&s); }
static void planted(void)
{
    int64_t before;
    /* two waiting calls alike but for their return address are two calls; each ends where it was made (faults: a call not
     * told apart by its return address; one waiting call at a time) */
    root(2048);
    ask(0x80010000u); SAME(s.pc, 0xA0);
    s.cycles += 100000000;
    ask(0x80010010u); SAME(s.pc, 0xA0);               /* (a new call, not the first one's end) */
    s.cycles += 100000000;
    ask(0x80010000u); SAME(s.pc, 0x80010000u);         /* (the first one is still there, and done) */
    ask(0x80010010u); SAME(s.pc, 0x80010010u);
    /* a file is no folder: nothing is found inside it */
    root(2048); record(18, 0, 38, "F", 20, 2048, 0); record(20, 0, 38, "B;1", 21, 2048, 0);
    SAME(OPEN("cdrom:\\F\\B;1"), -1);
    image[18][25] = 2; SAME(OPEN("cdrom:\\F\\B;1"), 2); file_call(0xB0, 0x36, 0, 0, 0); /* (the same as a folder is found) */
    /* a program larger than memory: refused, and nothing of it is loaded */
    program(20, 0x400000, 0x300000); memset(image[21], 0x77, 2048); ram[0x100000] = 0x55;
    SAME(file_call(0xA0, 0x42, "cdrom:\\P;1", 0x80002000u, 0), 0); SAME(ram[0x100000], 0x55);
    /* DoExecute clears what the header asks for */
    memset(ram + 0x2000, 0, 60); put(ram + 0x2000, 0x80100000u); put(ram + 0x2000 + 24, 0x80150000u); put(ram + 0x2000 + 28, 0x100);
    memset(ram + 0x150000, 0xAA, 0x101);
    call(0x43, 0x80002000u, 0, 0); SAME(s.pc, 0x80100000u); SAME(ram[0x150000], 0); SAME(ram[0x1500FF], 0); SAME(ram[0x150100], 0xAA);
    /* LoadAndExecute: interrupts on, the stack it is given, and a program that can't be loaded is not started */
    program(20, 4096, 0x800); cop0[12] = 0; r[29] = 0x12345678u;
    file_call(0xA0, 0x51, "cdrom:\\P;1", 0x801FF000u, 0x100);
    SAME(s.pc, 0x80100000u); SAME(cop0[12] & 0x401, 0x401); SAME(r[29], 0x801FF100u);
    program(39, 4096, 0x800); /* (its second sector is past the disc's end) */
    file_call(0xA0, 0x51, "cdrom:\\P;1", 0x801FF000u, 0x100); SAME(s.pc, PS1_DISC_STOP);
    /* a read of two sectors takes the time of two (and the seek) */
    root(2048); before = s.cycles;
    file_call(0xA0, 0xA5, 0, 20, 0x80100000u); /* (no name: two sectors) */
    SAME(s.cycles - before >= 3386880 + 2 * 225792, 1);
}
static void heap(void) { memset(ram + (HEAP & (SIZE - 1)), 0, 0x1000); call(0x39, HEAP, 0x1000, 0); }

int main(void)
{
    uint32_t a, b;
    static uint8_t scratchpad[1024];
    s.r = r; s.cop0 = cop0; s.ram = ram; s.scratchpad = scratchpad; s.ram_mask = SIZE - 1; s.bus = &bus;
    ps1_system_start(&s, 0);
    /* a sound heap: all of it, not a word more */
    heap(); SAME(call(0x33, 0xFFC, 0, 0), HEAP + 4); SAME(call(0x33, 4, 0, 0), 0);
    heap(); SAME(call(0x33, 0x1000, 0, 0), 0); SAME(call(0x33, 0xFFFFFFFFu, 0, 0), 0); SAME(call(0x33, 0x200000, 0, 0), 0);
    /* size words that lead back to where they are, or out of the heap: in use, free, and behind a free one */
    heap(); word(HEAP, 0xFFFFFFFCu); SAME(call(0x33, 16, 0, 0), 0);
    heap(); word(HEAP, 0xFFFFFFFDu); SAME(call(0x33, 16, 0, 0), 0);
    heap(); word(HEAP, 0x00001001u); SAME(call(0x33, 16, 0, 0), 0);
    heap(); a = call(0x33, 16, 0, 0); b = call(0x33, 16, 0, 0); call(0x34, a, 0, 0);
    word(b - 4, 0xFFFFFFFDu); SAME(call(0x33, 64, 0, 0), 0);
    word(b - 4, 0xFFFFFFE9u); SAME(call(0x33, 64, 0, 0), 0);
    word(b - 4, 0xFFFFFFFCu); SAME(call(0x33, 64, 0, 0), 0); SAME(call(0x33, 16, 0, 0), a);
    /* lengths beyond all memory, and no zero to stop at */
    memset(ram, 'x', SIZE);
    SAME(call(0x29, HEAP, HEAP, 0xF1000000u), 0); SAME(call(0x2D, HEAP, HEAP + 1, 0xFFFFFFFFu), 0);
    SAME(call(0x2E, HEAP, 'y', 0xF1000000u), 0); SAME(call(0x17, HEAP, HEAP + 1, 0), 0); SAME(call(0x18, HEAP, HEAP, 0xFFFFFFFFu), 0);
    SAME(call(0x1E, HEAP, 'y', 0), 0); SAME(call(0x1F, HEAP, 'y', 0), 0);
    call(0x3E, HEAP, 0, 0); call(0x3F, HEAP, 0, 0); /* (texts too) */
    memset(ram, '7', SIZE); call(0x10, HEAP, 0, 0); memset(ram, ' ', SIZE); call(0x10, HEAP, 0, 0); memset(ram, 'x', SIZE);
    ram[5] = 'y'; /* (still found where memory starts again) */
    SAME(call(0x2E, HEAP, 'y', 0xF1000000u), HEAP + 0x100005u); SAME(call(0x29, HEAP, HEAP + 1, 0xFFFFFFFFu), (uint32_t)('x' - 'y'));
    damaged_disc();
    planted();
    if (!wrong) printf("ok\n");
    return wrong;
}
