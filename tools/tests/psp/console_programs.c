/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Three small PSP programs for the console itself (families/psp), ours, without any SDK. test_psp_console.py builds and plays them.
 *
 * SAVES    writes three files again and again, each in 16 pieces with a pause after each, as games do that don't use the system's save
 *          dialog. Every byte of a file is the number of its round (1 to 250): a file that was cut, or is a mix, shows.
 *          With a letter in ms0:/mode it writes one file, often_a.dat, in another way: first round 251 (as if saved long ago), then
 *            d  deletes it, waits, writes it anew; again and again
 *            r  writes often_a.tmp, deletes the file, waits, gives the new one its name; again and again
 *            i  opens it without emptying it and writes over all of it; again and again
 *            k  keeps it open and writes a record of 64 bytes every 50 ms over what was there, without an end
 *            e  the same, but begins it empty (as a game that hangs in the middle of a save)
 *            o  once: writes ms0:/began, then the file over about a second, and is quiet from then on
 * CHANGES  writes new instructions over a function of its own, as a game that loads code does it: first a loop that waits for another
 *          thread, then something that only counts. The screen's colour says how far it got; 0000FF00 (green): all the way.
 * FILES    reads data/word.txt beside itself (on a disc: PSP_GAME/USRDIR/word.txt), writes over data/change.txt, tries to rename data, deletes data/gone.txt, looks
 *          whether data holds the first two and nothing else, and counts its starts in score.txt. Green and the number of starts when all of it
 *          went well; else what failed, in red. Before that it copies ms0:/PSP/GAME/OwnGame/save.dat, if there is one, to found.dat beside it. */
#include <stdint.h>

#define SYSTEM(name) \
    __asm__(".section .stubs,\"ax\"\n.globl " #name "\n.type " #name ",@function\n.set push\n.set noreorder\n" #name ": jr $31\n nop\n.set pop\n.previous")
/* (in the order of the tables below) */
SYSTEM(sceKernelCreateThread); SYSTEM(sceKernelStartThread); SYSTEM(sceKernelDelayThread);
SYSTEM(sceDisplaySetMode); SYSTEM(sceDisplaySetFrameBuf);
SYSTEM(sceIoOpen); SYSTEM(sceIoWrite); SYSTEM(sceIoClose); SYSTEM(sceIoRead); SYSTEM(sceIoRemove); SYSTEM(sceIoRename);
SYSTEM(sceIoDopen); SYSTEM(sceIoDread); SYSTEM(sceIoDclose);
SYSTEM(sceKernelDcacheWritebackAll); SYSTEM(sceKernelIcacheInvalidateRange);
int sceKernelCreateThread(const char* name, int (*run)(uint32_t, void*), int priority, int stack);   /* and two more: thread() */
int sceKernelStartThread(int id, uint32_t size, void* data);
int sceKernelDelayThread(uint32_t microseconds);
int sceDisplaySetMode(int mode, int width, int height);
int sceDisplaySetFrameBuf(void* pixels, int stride, int format, int when);
int sceIoOpen(const char* name, int flags, int mode);
int sceIoWrite(int file, const void* data, uint32_t size);
int sceIoClose(int file);
int sceIoRead(int file, void* data, uint32_t size);
int sceIoRemove(const char* name);
int sceIoRename(const char* from, const char* to);
int sceIoDopen(const char* name);
int sceIoDread(int folder, void* entry);
int sceIoDclose(int folder);
void sceKernelDcacheWritebackAll(void);
int sceKernelIcacheInvalidateRange(const void* at, uint32_t size);

extern const char stubs_start[];
int start(uint32_t size, void* data);
struct ImportTable { const char* library; uint16_t version, flags; uint8_t words, variables; uint16_t functions; const uint32_t* numbers; const void* stubs; };
struct ExportTable { const char* library; uint16_t version, flags; uint8_t words, variables; uint16_t functions; const void* table; };
static const uint32_t threads[3] = { 0x446D8DE6, 0xF475845D, 0xCEADEB47 }, display[2] = { 0x0E20F177, 0x289D82FE },
                      files[9] = { 0x109F50BC, 0x42EC03AC, 0x810C4BC3, 0x6A638D83, 0xF27A9C51, 0x779103A0, 0xB29DDF9C, 0xE3EB004C, 0xEB092469 },
                      caches[2] = { 0x79D1C3FA, 0xC2DF770E };
static const struct ImportTable imports[4] = {
    { "ThreadManForUser", 0, 0x4001, 5, 0, 3, threads, stubs_start }, { "sceDisplay", 0, 0x4001, 5, 0, 2, display, stubs_start + 24 },
    { "IoFileMgrForUser", 0, 0x4001, 5, 0, 9, files, stubs_start + 40 }, { "UtilsForUser", 0, 0x4001, 5, 0, 2, caches, stubs_start + 112 } };
extern char _gp[];
/* (the system reads the start function and the module's own block from this list) */
struct Info { uint16_t attributes, version; char name[28]; void* gp; const void *exports, *exports_end, *imports, *imports_end; };
extern const struct Info module_info;
static const struct { uint32_t numbers[2]; const void* what[2]; } own = { { 0xD632ACDB, 0xF01D73A7 }, { (const void*)start, &module_info } };
static const struct ExportTable exports[1] = { { 0, 0, 0x8000, 4, 1, 1, &own } };
const struct Info module_info __attribute__((section(".info"))) = { 0, 0x101,
#ifdef SAVES
    "saves",
#elif defined(FILES)
    "files",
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
static const char SAVE[] = "ms0:/often_a.dat";
static void write_it(const char* name, int flags, int round, int pause)
{
    int n;
    const int file = sceIoOpen(name, flags, 0777);
    for (n = 0; n < (int)sizeof piece; n++) ((volatile uint8_t*)piece)[n] = (uint8_t)round;
    for (n = 0; n < 16; n++)
    {
        sceIoWrite(file, piece, sizeof piece);
        sceKernelDelayThread(pause);
    }
    sceIoClose(file);
}
static void other_ways(char mode)
{
    int round, n;
    write_it(SAVE, 0x0602, 251, 1000);
    if (mode == 'o')
    {
        sceKernelDelayThread(1000000);
        write_it("ms0:/began", 0x0602, 1, 0);
        write_it(SAVE, 0x0602, 1, 60000);
        for (;;) sceKernelDelayThread(1000000);
    }
    if (mode == 'k' || mode == 'e')
    {
        const int file = sceIoOpen(SAVE, mode == 'k' ? 0x0002 : 0x0602, 0777);
        for (round = 1;; round = round % 250 + 1)
        {
            for (n = 0; n < 64; n++) ((volatile uint8_t*)piece)[n] = (uint8_t)round;
            sceIoWrite(file, piece, 64);
            sceKernelDelayThread(50000);
        }
    }
    for (round = 1;; round = round % 250 + 1)
    {
        sceKernelDelayThread(40000);
        if (mode == 'd') { sceIoRemove(SAVE); sceKernelDelayThread(30000); write_it(SAVE, 0x0602, round, 4000); }
        if (mode == 'i') write_it(SAVE, 0x0002, round, 4000);
        if (mode == 'r')
        {
            write_it("ms0:/often_a.tmp", 0x0602, round, 4000);
            sceIoRemove(SAVE);
            sceKernelDelayThread(20000);
            sceIoRename("ms0:/often_a.tmp", SAVE);
        }
    }
}
static int run(uint32_t size, void* data)
{
    static const char* const names[3] = { "ms0:/often_a.dat", "ms0:/often_b.dat", "ms0:/often_c.dat" };
    char mode = 0;
    int round, f, n;
    const int how = sceIoOpen("ms0:/mode", 1, 0);
    if (how >= 0)
    {
        sceIoRead(how, &mode, 1);
        sceIoClose(how);
        other_ways(mode);
    }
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
#elif defined(FILES)
static char home[256];       /* where the program was started from, with the last slash */
static int home_size;
static const char* beside(const char* name)
{
    static char path[320];
    int i, n = home_size;
    for (i = 0; i < n; i++) path[i] = home[i];
    for (i = 0; (path[n + i] = name[i]) != 0; i++) {}
    return path;
}
static int get(const char* path, char* text)        /* up to 8 letters; how many, below 0: it isn't there */
{
    const int file = sceIoOpen(path, 0x0001, 0777);
    int n;
    if (file < 0) return file;
    n = sceIoRead(file, text, 8);
    sceIoClose(file);
    return n;
}
static int put(const char* path, const char* text, int size)
{
    const int file = sceIoOpen(path, 0x0602, 0777);
    int n;
    if (file < 0) return file;
    n = sceIoWrite(file, text, (uint32_t)size);
    sceIoClose(file);
    return n;
}
/* what a folder holds: how many names, and a bit for each that begins with w, c, g */
static int listed(const char* folder, int* which)
{
    static struct { char about[88]; char name[256]; int more[2]; } entry __attribute__((aligned(64)));
    const int id = sceIoDopen(folder);
    int n = 0, i;
    if (id < 0) return id;
    *which = 0;
    for (;;)
    {
        for (i = 0; i < (int)sizeof entry; i++) ((volatile char*)&entry)[i] = 0;
        if (sceIoDread(id, &entry) <= 0) break;
        if (entry.name[0] == '.') continue;
        n++;
        entry.name[0] |= 32;     /* (a PSP shows short names in capitals) */
        *which |= entry.name[0] == 'w' ? 1 : entry.name[0] == 'c' ? 2 : entry.name[0] == 'g' ? 4 : 8;
    }
    sceIoDclose(id);
    return n;
}
static int run(uint32_t size, void* data)
{
    char text[8];
    int which;
    if (home[0] == 'd')      /* disc0: */
    {
        if (get("disc0:/PSP_GAME/USRDIR/word.txt", text) != 3 || text[0] != 'o' || text[2] != 'n') return screen(1), 0;
        if (put("disc0:/PSP_GAME/USRDIR/word.txt", "x", 1) >= 0) return screen(2), 0;
        return screen(0x00FF00), 0;
    }
    /* (as a program that names its own folder finds its save there: it shows that it has read it) */
    if ((which = get("ms0:/PSP/GAME/OwnGame/save.dat", text)) > 0) put("ms0:/PSP/GAME/OwnGame/found.dat", text, which);
    if (get(beside("data/word.txt"), text) != 3 || text[0] != 'o' || text[2] != 'n') return screen(3), 0;
    if (put(beside("data/change.txt"), "new", 3) != 3) return screen(4), 0;
    if (get(beside("data/change.txt"), text) != 3 || text[0] != 'n') return screen(5), 0;
    /* (a folder that is partly the install's isn't renamed: all of it stays where it was) */
    if (sceIoRename(beside("data"), "other") >= 0 || get(beside("data/word.txt"), text) != 3 || get(beside("data/change.txt"), text) != 3 || text[0] != 'n') return screen(10), 0;
    if (get(beside("data/gone.txt"), text) != 3 || sceIoRemove(beside("data/gone.txt")) < 0) return screen(7), 0;
    if (get(beside("data/gone.txt"), text) >= 0) return screen(8), 0;
    if (listed(beside("data"), &which) != 2 || which != 3) return screen(9), 0;
    if (get(beside("score.txt"), text) != 1) text[0] = '0';
    text[0]++;
    if (put(beside("score.txt"), text, 1) != 1) return screen(6), 0;
    screen(0x00FF00 | (uint32_t)(text[0] - '0') << 16);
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
#ifdef FILES
    int i;
    for (i = 0; i < (int)size && i < 255 && ((char*)data)[i]; i++)
        if ((home[i] = ((char*)data)[i]) == '/') home_size = i + 1;
#endif
    sceDisplaySetMode(0, 480, 272);
    sceDisplaySetFrameBuf((void*)0x44000000, 512, 3, 1);
    thread("run", run, 0x20);
    return 0;
}
