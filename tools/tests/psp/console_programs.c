/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Two small PSP programs for the console itself (families/psp), ours, without any SDK. test_psp_console.py builds and plays them.
 *
 * SAVES    writes three files again and again, each in 16 pieces with a pause after each, as games do that don't use the system's save
 *          dialog. Every byte of a file is the number of its round (1 to 250): a file that was cut, or is a mix, shows.
 * CHANGES  writes new instructions over a function of its own, as a game that loads code does it: first a loop that waits for another
 *          thread, then something that only counts. The screen's colour says how far it got; 0000FF00 (green): all the way. */
#include <stdint.h>

#define SYSTEM(name) \
    __asm__(".section .stubs,\"ax\"\n.globl " #name "\n.type " #name ",@function\n.set push\n.set noreorder\n" #name ": jr $31\n nop\n.set pop\n.previous")
/* (in the order of the tables below) */
SYSTEM(sceKernelCreateThread); SYSTEM(sceKernelStartThread); SYSTEM(sceKernelDelayThread);
SYSTEM(sceDisplaySetMode); SYSTEM(sceDisplaySetFrameBuf);
SYSTEM(sceIoOpen); SYSTEM(sceIoWrite); SYSTEM(sceIoClose);
SYSTEM(sceKernelDcacheWritebackAll); SYSTEM(sceKernelIcacheInvalidateRange);
int sceKernelCreateThread(const char* name, int (*run)(uint32_t, void*), int priority, int stack);   /* and two more: thread() */
int sceKernelStartThread(int id, uint32_t size, void* data);
int sceKernelDelayThread(uint32_t microseconds);
int sceDisplaySetMode(int mode, int width, int height);
int sceDisplaySetFrameBuf(void* pixels, int stride, int format, int when);
int sceIoOpen(const char* name, int flags, int mode);
int sceIoWrite(int file, const void* data, uint32_t size);
int sceIoClose(int file);
void sceKernelDcacheWritebackAll(void);
int sceKernelIcacheInvalidateRange(const void* at, uint32_t size);

extern const char stubs_start[];
int start(uint32_t size, void* data);
struct ImportTable { const char* library; uint16_t version, flags; uint8_t words, variables; uint16_t functions; const uint32_t* numbers; const void* stubs; };
struct ExportTable { const char* library; uint16_t version, flags; uint8_t words, variables; uint16_t functions; const void* table; };
static const uint32_t threads[3] = { 0x446D8DE6, 0xF475845D, 0xCEADEB47 }, display[2] = { 0x0E20F177, 0x289D82FE },
                      files[3] = { 0x109F50BC, 0x42EC03AC, 0x810C4BC3 }, caches[2] = { 0x79D1C3FA, 0xC2DF770E };
static const struct ImportTable imports[4] = {
    { "ThreadManForUser", 0, 0x4001, 5, 0, 3, threads, stubs_start }, { "sceDisplay", 0, 0x4001, 5, 0, 2, display, stubs_start + 24 },
    { "IoFileMgrForUser", 0, 0x4001, 5, 0, 3, files, stubs_start + 40 }, { "UtilsForUser", 0, 0x4001, 5, 0, 2, caches, stubs_start + 64 } };
extern char _gp[];
/* (the system reads the start function and the module's own block from this list) */
struct Info { uint16_t attributes, version; char name[28]; void* gp; const void *exports, *exports_end, *imports, *imports_end; };
extern const struct Info module_info;
static const struct { uint32_t numbers[2]; const void* what[2]; } own = { { 0xD632ACDB, 0xF01D73A7 }, { (const void*)start, &module_info } };
static const struct ExportTable exports[1] = { { 0, 0, 0x8000, 4, 1, 1, &own } };
const struct Info module_info __attribute__((section(".info"))) = { 0, 0x101,
#ifdef SAVES
    "saves",
#else
    "changes",
#endif
    _gp, exports, exports + 1, imports, imports + 4 };

static void screen(uint32_t colour)
{
    volatile uint32_t* const pixels = (volatile uint32_t*)0x44000000;
    int i;
    for (i = 0; i < 512 * 272; i++) pixels[i] = 0xFF000000u | colour;
}
static int thread(const char* name, int (*run)(uint32_t, void*), int priority)
{
    /* (a PSP's fifth and sixth argument are in t0 and t1; this compiler puts them on the stack) */
    int id;
    register const char* a __asm__("$4") = name;
    register int (*b)(uint32_t, void*) __asm__("$5") = run;
    register int c __asm__("$6") = priority, d __asm__("$7") = 0x4000;
    register uint32_t e __asm__("$8") = 0x80000000u, f __asm__("$9") = 0, v __asm__("$2");
    __asm__ volatile("jal sceKernelCreateThread" : "=r"(v), "+r"(a), "+r"(b), "+r"(c), "+r"(d), "+r"(e), "+r"(f) : : "$1", "$3", "$10", "$11", "$12", "$13", "$14", "$15", "$24", "$25", "$31", "memory");
    id = (int)v;
    return sceKernelStartThread(id, 0, 0);
}

#ifdef SAVES
static uint8_t piece[4096];
static int run(uint32_t size, void* data)
{
    static const char* const names[3] = { "ms0:/often_a.dat", "ms0:/often_b.dat", "ms0:/often_c.dat" };
    int round, f, n;
    for (round = 1;; round = round % 250 + 1)
    {
        screen((uint32_t)round * 0x010305);
        for (n = 0; n < (int)sizeof piece; n++) ((volatile uint8_t*)piece)[n] = (uint8_t)round;
        for (f = 0; f < 3; f++)
        {
            const int file = sceIoOpen(names[f], 0x0602, 0777);     /* to write, made if it isn't there, emptied */
            for (n = 0; n < 16; n++)
            {
                sceIoWrite(file, piece, sizeof piece);
                sceKernelDelayThread(5000);
            }
            sceIoClose(file);
        }
        sceKernelDelayThread(100000);
    }
    return 0;
}
#else
static volatile uint32_t flag;
/* one block without a jump, long enough for what is written over it */
__attribute__((noinline, aligned(64))) static uint32_t changed(volatile uint32_t* wait)
{
    uint32_t x;
    __asm__ volatile(".set push\n.set noreorder\nli %0, 1\n addu %0, %0, $0\n addu %0, %0, $0\n addu %0, %0, $0\n addu %0, %0, $0\n addu %0, %0, $0\n"
                     " addu %0, %0, $0\n addu %0, %0, $0\n addu %0, %0, $0\n addu %0, %0, $0\n.set pop" : "=r"(x) : "r"(wait));
    return x;
}
static void put(const uint32_t* code, int words)
{
    volatile uint32_t* const to = (volatile uint32_t*)changed;
    int i;
    for (i = 0; i < words; i++) to[i] = code[i];
    sceKernelDcacheWritebackAll();
    sceKernelIcacheInvalidateRange((const void*)changed, 64);
}
static int later(uint32_t size, void* data)
{
    sceKernelDelayThread(200000);
    flag = 1;
    return 0;
}
static int run(uint32_t size, void* data)
{
    /* nop; wait: lw t0, 0(a0); beqz t0, wait; nop; jr ra; li v0, 2 */
    static const uint32_t waits[6] = { 0, 0x8C880000, 0x1100FFFE, 0, 0x03E00008, 0x24020002 };
    /* nop; li v0, 0; lui t0, 16; more: addiu v0, v0, 1; bne v0, t0, more; nop; jr ra; nop */
    static const uint32_t counts[8] = { 0, 0x24020000, 0x3C080010, 0x24420001, 0x1448FFFE, 0, 0x03E00008, 0 };
    uint32_t (*const volatile call)(volatile uint32_t*) = changed;
    screen(0x000040);
    if (call(&flag) != 1) return 0;
    screen(0x0000FF);
    put(waits, 6);
    thread("later", later, 0x10);      /* (it comes before this one when its time is up) */
    if (call(&flag) != 2) return 0;
    screen(0xFF0000);
    put(counts, 8);
    if (call(&flag) != 0x100000) return 0;
    screen(0x00FF00);
    for (;;) sceKernelDelayThread(1000000);
}
#endif

int start(uint32_t size, void* data)
{
    sceDisplaySetMode(0, 480, 272);
    sceDisplaySetFrameBuf((void*)0x44000000, 512, 3, 1);
    thread("run", run, 0x20);
    return 0;
}
