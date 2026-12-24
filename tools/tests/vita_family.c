/* SPDX-License-Identifier: GPL-3.0-or-later */
/* test_vita_family.py: a small program for the Vita that shows a picture, plays a tone, takes buttons and touches, reads a file of its own
 * and saves all the time. vita_program.py makes a .vpk of it. */
typedef unsigned u32;
typedef unsigned char u8;
typedef unsigned long size_t;
#define SYSTEM(name, ...) __attribute__((naked, target("arm"), noinline)) int name(__VA_ARGS__) { __asm__(".balign 16\n .word 0xE7F5A5F0\n .word " STRING(__COUNTER__) "\n .word 0\n .word 0"); }
#define STRING(x) STRING2(x)
#define STRING2(x) #x
SYSTEM(sceKernelExitProcess, int)
SYSTEM(sceClibPrintf, const char*, ...)
SYSTEM(sceKernelAllocMemBlock, const char*, u32, u32, void*)
SYSTEM(sceKernelGetMemBlockBase, int, void*)
SYSTEM(sceDisplaySetFrameBuf, const void*, int)
SYSTEM(sceDisplayWaitVblankStart, void)
SYSTEM(sceCtrlPeekBufferPositive, int, void*, int)
SYSTEM(sceCtrlSetSamplingMode, int)
SYSTEM(sceTouchSetSamplingState, int, int)
SYSTEM(sceTouchPeek, int, void*, int)
SYSTEM(sceAudioOutOpenPort, int, int, int, int)
SYSTEM(sceAudioOutOutput, int, const void*)
SYSTEM(sceKernelCreateThread, const char*, void*, int, int, int, int, void*)
SYSTEM(sceKernelStartThread, int, int, void*)
SYSTEM(sceIoOpen, const char*, int, int)
SYSTEM(sceIoClose, int)
SYSTEM(sceIoWrite, int, const void*, int)
SYSTEM(sceIoRead, int, void*, int)
SYSTEM(sceIoLseek32, int, int, int)
SYSTEM(sceIoRemove, const char*)
SYSTEM(sceIoRename, const char*, const char*)
SYSTEM(sceKernelWaitSema, int, int, void*)
SYSTEM(sceKernelCreateSema, const char*, int, int, int, void*)

__attribute__((used, aligned(16))) const char module_space[0x800] = "MODULESPACE";

void* memset(void* to, int v, size_t n) { for (volatile u8* p = to; n--;) *p++ = (u8)v; return to; }
void* memcpy(void* to, const void* from, size_t n) { volatile u8* p = to; for (const u8* q = from; n--;) *p++ = *q++; return to; }

/* Goes into the middle of a function: 12 bytes on from the number, which is written with its bits turned round. The finder doesn't follow that, and nothing else goes there */
__attribute__((naked, target("arm"), noinline)) int far_away(void)
{
    __asm__("adr r0, 1f\n ldr r1, 1f\n rbit r1, r1\n add r0, r0, r1\n bx r0\n 1: .word 0x30000000\n .word 0xE7F000F0\n mov r0, #7\n mov r0, #42\n bx lr");
}

static u32 save[16384], mark[2048];
static short sound[2][512 * 2];

static int tone(int n, void* a)
{
    const int port = sceAudioOutOpenPort(0, 512, 48000, 1);
    for (int k = 0, at = 0;; k ^= 1)
    {
        for (int i = 0; i < 512; i++, at++) sound[k][2 * i] = sound[k][2 * i + 1] = at / 54 & 1 ? 8000 : -8000;
        sceAudioOutOutput(port, sound[k]);
    }
}

/* Begun anew each time and written in 64 pieces: all of it holds one number */
static void save_whole(u32 number)
{
    for (int i = 0; i < 16384; i++) save[i] = number;
    const int f = sceIoOpen("ux0:data/whole.bin", 0x602, 0777);
    for (int i = 0; i < 64; i++) sceIoWrite(f, save + 256 * i, 1024);
    sceIoClose(f);
}
/* Kept, and changed in place: its first half and its second one after the other. Both hold the same number when it is closed */
static void save_in_place(u32 number)
{
    for (int i = 0; i < 2048; i++) mark[i] = number;
    const int f = sceIoOpen("ux0:data/place.bin", 0x203, 0777);
    sceIoWrite(f, mark, 4096);
    sceIoLseek32(f, 4096, 0);
    sceIoWrite(f, mark, 4096);
    sceIoClose(f);
}

__attribute__((used)) void start(void)
{
    u32 *picture, block = sceKernelAllocMemBlock("picture", 0x09408060, 0x200000, 0);
    static u8 pad[32], touch[144], text[32];
    u32 before = 0, presses = 0;
    sceKernelGetMemBlockBase(block, &picture);
    sceCtrlSetSamplingMode(1);
    sceTouchSetSamplingState(0, 1), sceTouchSetSamplingState(1, 1);
    int f = sceIoOpen("app0:Data/Hello.txt", 1, 0);
    sceIoRead(f, text, 31);
    sceIoClose(f);
    sceClibPrintf("text: %s\n", text);
    f = sceIoOpen("ux0:data/presses.txt", 1, 0);
    if (f > 0) sceIoRead(f, &presses, 4), sceIoClose(f);
    sceClibPrintf("presses so far: %u\n", presses);
    sceKernelStartThread(sceKernelCreateThread("tone", tone, 0x10000100, 0x4000, 0, 0, 0), 0, 0);
    for (u32 n = 1;; n++)
    {
        sceCtrlPeekBufferPositive(0, pad, 1);
        const u32 buttons = *(u32*)(pad + 8), fresh = buttons & ~before;
        before = buttons;
        if (fresh & 0x4000)             /* cross */
        {
            presses++;
            f = sceIoOpen("ux0:data/presses.new", 0x602, 0777);
            sceIoWrite(f, &presses, 4);
            sceIoClose(f);
            sceIoRemove("ux0:data/presses.txt");
            sceIoRename("ux0:data/presses.new", "ux0:data/presses.txt");
            sceClibPrintf("press %u\n", presses);
        }
        if (fresh & 0x2000) sceClibPrintf("sticks %d %d %d %d\n", pad[12], pad[13], pad[14], pad[15]);        /* circle */
        if (fresh & 0x1000) *(volatile u32*)0x12345678 = 1;                                                   /* triangle */
        if (fresh & 0x8000) sceClibPrintf("far away: %d\n", far_away());                                      /* square */
        if (fresh & 0x10) sceKernelWaitSema(sceKernelCreateSema("nobody", 0, 0, 1, 0), 1, 0);                 /* up: waits for ever */
        if (fresh & 8) sceKernelExitProcess(7);                                                               /* start */
        if (buttons & 1)                                                                                      /* select: saves without a pause */
        {
            save_whole(n);
            save_in_place(n);
        }
        sceTouchPeek(0, touch, 1);
        const int touched = *(int*)(touch + 12), x = *(short*)(touch + 18) / 2, y = *(short*)(touch + 20) / 2;
        sceTouchPeek(1, touch, 1);
        const int back = *(int*)(touch + 12), side = *(short*)(touch + 18);
        if (touched && back) sceClibPrintf("touch %d %d, back %d at %d\n", x, y, back, side);
        /* red on the left, green on the right, blue below; white where the finger is; a bar that wanders */
        for (int i = 0; i < 544; i++)
            for (int k = 0; k < 960; k += 8)
            {
                u32 c = i >= 400 ? 0xFFFF0000 : k < 480 ? 0xFF0000FF : 0xFF00FF00;
                if (touched && k / 32 == x / 32 && i / 32 == y / 32) c = 0xFFFFFFFF;
                if (i < 16 && k / 8 == n % 120) c = 0xFF000000;
                for (int j = 0; j < 8; j++) picture[960 * i + k + j] = c;
            }
        const u32 shown[6] = {24, (u32)picture, 960, 0, 960, 544};
        sceDisplaySetFrameBuf(shown, 1);
        sceDisplayWaitVblankStart();
    }
}
