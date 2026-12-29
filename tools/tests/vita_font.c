/* SPDX-License-Identifier: GPL-3.0-or-later */
/* test_vita_kernel.py: letters, with the functions a program asks the console for them. The font is vita_font_file.py's. System functions as in vita_threads.c. */
typedef unsigned u32;
typedef unsigned char u8;
#define SYSTEM(n, name, ...) __attribute__((naked, target("arm"), noinline)) int name(__VA_ARGS__) { __asm__("svc #" #n "\n bx lr"); }
SYSTEM(0x100, sceKernelExitProcess, int)
SYSTEM(0x101, sceClibPrintf, const char*, ...)
SYSTEM(0x102, sceFontNewLib, void*, u32*)
SYSTEM(0x103, sceFontDoneLib, int)
SYSTEM(0x104, sceFontFindOptimumFont, int, void*, u32*)
SYSTEM(0x105, sceFontOpen, int, int, int, u32*)
SYSTEM(0x106, sceFontOpenUserFile, int, const char*, int, u32*)
SYSTEM(0x107, sceFontOpenUserMemory, int, const void*, u32, u32*)
SYSTEM(0x108, sceFontClose, int)
SYSTEM(0x109, sceFontGetFontInfo, int, void*)
SYSTEM(0x10A, sceFontGetCharInfo, int, u32, void*)
SYSTEM(0x10B, sceFontGetCharGlyphImage, int, u32, void*)
SYSTEM(0x10C, sceFontGetCharGlyphImage_Clip, int, u32, void*, int, int, int, int)
SYSTEM(0x10D, sceFontPointToPixelH, int, float, u32*)
SYSTEM(0x10E, scePvfNewLib, void*, u32*)
SYSTEM(0x10F, scePvfSetResolution, int, float, float)
SYSTEM(0x110, scePvfOpen, int, int, u32, u32*)
SYSTEM(0x111, scePvfSetCharSize, int, float, float)
SYSTEM(0x112, scePvfGetCharInfo, int, u32, void*)
SYSTEM(0x113, scePvfGetCharImageRect, int, u32, void*)
SYSTEM(0x114, scePvfGetCharGlyphImage, int, u32, void*)
SYSTEM(0x115, scePvfGetKerningInfo, int, u32, u32, void*)
SYSTEM(0x116, scePvfIsElement, int, u32)
SYSTEM(0x117, scePvfGetFontInfo, int, void*)
SYSTEM(0x118, sceFontSetAltCharacterCode, int, u32)
SYSTEM(0x119, sceIoOpen, const char*, int, int)
SYSTEM(0x11A, sceIoRead, int, void*, int)

void* memset(void* to, int v, unsigned long n) { for (volatile u8* p = to; n--;) *p++ = (u8)v; return to; }

struct image { u32 format; int x, y; unsigned short width, height, pitch, zero; u8* to; };
static u8 picture[32 * 16], file[4096];
static u32 error;

static void show(const char* what, int width, int height)
{
    static const char kinds[] = ".123456789abcde#";
    sceClibPrintf("%s\n", what);
    for (int y = 0; y < height; y++)
    {
        char row[33];
        for (int x = 0; x < width; x++) row[x] = kinds[picture[32 * y + x] >> 4];
        row[width] = 0;
        sceClibPrintf("%s|\n", row);
    }
    memset(picture, 0, sizeof picture);
}

void start(void)
{
    static u32 params[11], info[80];
    static float* const number = (float*)info;
    static unsigned short rect[2];
    int library = sceFontNewLib(params, &error);
    sceClibPrintf("library %d, %x\n", library != 0, error);
    sceClibPrintf("best %d", sceFontFindOptimumFont(library, info, &error));
    int font = sceFontOpen(library, 0, 0, &error);
    sceClibPrintf(" %d, %x", font != 0, error);
    sceFontOpen(library, 1, 0, &error);
    sceClibPrintf(", no other %x\n", error);
    sceFontGetFontInfo(font, info);
    sceClibPrintf("font: %d %d %d, %.2f, %d letters, %.3f at %.0f, %s\n", (int)info[0], (int)info[2], (int)info[3], number[12], (int)info[21], number[24], number[26], (char*)&info[31]);
    for (const char* c = "A x?"; *c; c++)
    {
        sceFontGetCharInfo(font, (u8)*c, info);
        sceClibPrintf("%c: %d x %d at %d %d, on %d %d\n", *c, (int)info[0], (int)info[1], (int)info[2], (int)info[3], (int)info[12], (int)info[13]);
    }
    /* the upper left corner is told */
    struct image to = { 2, 2 << 6, 1 << 6, 32, 16, 32, 0, picture };
    int all = sceFontGetCharGlyphImage(font, 'A', &to);
    to.x = 9 << 6;
    all |= sceFontGetCharGlyphImage(font, 'o', &to);
    to.x = 19 << 6;
    all |= sceFontGetCharGlyphImage(font, 'B', &to);
    to.x = 26 << 6;
    all |= sceFontGetCharGlyphImage(font, 'x', &to);
    show(all ? "wrong" : "A o B x", 30, 12);
    /* over the picture's edges, and only a part */
    to.x = -(2 << 6), to.y = 11 << 6;
    all = sceFontGetCharGlyphImage(font, 'A', &to);
    to.x = 10 << 6, to.y = 0;
    all |= sceFontGetCharGlyphImage_Clip(font, 'A', &to, 11, 1, 3, 4);
    show(all ? "wrong" : "edges", 16, 16);
    /* two pixels in a byte, in both orders */
    to.format = 0, to.x = 1 << 6, to.pitch = 16, sceFontGetCharGlyphImage(font, 'A', &to);
    sceClibPrintf("half bytes %02x %02x %02x %02x", picture[0], picture[1], picture[2], picture[3]);
    memset(picture, 0, sizeof picture);
    to.format = 1, sceFontGetCharGlyphImage(font, 'A', &to);
    sceClibPrintf(", turned %02x %02x %02x %02x", picture[0], picture[1], picture[2], picture[3]);
    to.format = 4, to.width = 8, to.height = 2, to.pitch = 32, sceFontGetCharGlyphImage(font, 'A', &to);
    sceClibPrintf(", colours %08x %08x\n", *(u32*)(picture + 0), *(u32*)(picture + 4));
    memset(picture, 0, sizeof picture);
    to.to = (u8*)0x100, sceClibPrintf("nowhere %x", sceFontGetCharGlyphImage(font, 'A', &to));
    to.to = picture, to.format = 2, to.width = 64, sceClibPrintf(", lines too short %x", sceFontGetCharGlyphImage(font, 'A', &to));
    to.format = 7, sceClibPrintf(", no such format %x\n", sceFontGetCharGlyphImage(font, 'A', &to));
    sceFontSetAltCharacterCode(library, 'x');
    sceFontGetCharInfo(font, '?', info);
    sceClibPrintf("another for ?: %d x %d\n", (int)info[0], (int)info[1]);
    sceClibPrintf("points %.1f\n", ((float (*)(int, float, u32*))sceFontPointToPixelH)(library, 9.0f, &error));

    /* fonts of the program's own: a TrueType file, the same from memory, one of the console's, one that isn't there, one nobody can read */
    for (int i = 0; i < 4; i++)
    {
        static const char* const names[] = { "ux0:data/own.ttf", "sa0:data/font/pgf/ltn0.pgf", "ux0:data/none.ttf", "app0:g.txt" };
        const int f = sceFontOpenUserFile(library, names[i], 1, &error);
        sceClibPrintf("%d %x, ", f != 0, error);
    }
    const int f = sceIoOpen("ux0:data/own.ttf", 1, 0), size = sceIoRead(f, file, sizeof file);
    font = sceFontOpenUserMemory(library, file, size, &error);
    sceFontGetCharInfo(font, 'A', info);
    sceClibPrintf("memory %x %d\n", error, (int)info[0]);
    /* cut off, or with other bytes in it: an answer, whatever it is */
    int answers = 0;
    for (int n = 0; n < size; n++)
    {
        const u8 before = file[n];
        file[n] ^= n & 1 ? 0xFF : 0x55;
        const int hurt = sceFontOpenUserMemory(library, file, n & 2 ? n : size, &error);
        for (const char* c = "ABox"; *c; c++) answers += sceFontGetCharInfo(hurt, *c, info) == 0 || !hurt;
        sceFontClose(hurt);
        file[n] = before;
    }
    sceClibPrintf("hurt: %d\n", answers == 4 * size);
    sceClibPrintf("closed %x, again %x, done %x, font %x\n", sceFontClose(font), sceFontClose(font), sceFontDoneLib(library), sceFontGetFontInfo(font, info));

    /* the other library: told where the pen stands */
    library = scePvfNewLib(params, &error);
    font = scePvfOpen(library, 0, 0, &error);
    scePvfSetResolution(library, 144, 72);
    scePvfSetCharSize(font, 9, 9);
    scePvfGetCharInfo(font, 'A', info), scePvfGetCharImageRect(font, 'A', rect);
    sceClibPrintf("wide: %d x %d, %d %d, bearing %d %d, on %d; %d x %d\n", (int)info[0], (int)info[1], (int)info[3], (int)info[4], (int)info[9], (int)info[10], (int)info[13], rect[0], rect[1]);
    scePvfGetFontInfo(font, info);
    sceClibPrintf("font: %d, %d letters, %s %s\n", (int)info[0], (int)info[20], (char*)&info[25], (char*)&info[41]);
    scePvfGetKerningInfo(font, 'A', 'A', info);
    sceClibPrintf("pair %d %.2f", (int)info[0], number[2]);
    scePvfGetKerningInfo(font, 'A', 'o', info);
    sceClibPrintf(", none %d; there %d, not %d\n", (int)info[0], scePvfIsElement(font, 'A') != 0, scePvfIsElement(font, '?'));
    struct image pen = { 2, 1 << 6, 6 << 6, 32, 16, 32, 0, picture };
    all = scePvfGetCharGlyphImage(font, 'A', &pen);
    show(all ? "wrong" : "A", 8, 7);
    sceKernelExitProcess(0);
}
