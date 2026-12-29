// SPDX-License-Identifier: GPL-3.0-or-later
// What spus.c runs on the console's helper processors (SPUs). Their compiler is in no Linux, so spus_code.h holds this as numbers:
//   spu-gcc -O2 -ffreestanding -fno-tree-loop-distribute-patterns -nostdlib -Wl,-Ttext=0x80 -o spus_code.elf spus_code.c
//   spu-strip spus_code.elf, and python3 tools/ps3_test/spus_code.py spus_code.elf writes the header.
// (spu_mfcio.h and spu_intrinsics.h are the compiler's own. Nothing else goes in: no library, no start code.)
#include <spu_intrinsics.h>
#include <spu_mfcio.h>
typedef unsigned char u8;
typedef unsigned int u32;
typedef unsigned long long u64;

static u8 big[16384] __attribute__((aligned(128)));
static volatile u32 result[32] __attribute__((aligned(128)));
static struct { u32 size, address; } list[3] __attribute__((aligned(16)));

static u32 finish(u32 tags, u32 how)
{
    spu_writech(MFC_WrTagMask, tags);
    spu_writech(MFC_WrTagUpdate, how);
    return spu_readch(MFC_RdTagStat);
}
static void end(u32 value)
{
    spu_writech(SPU_WrOutMbox, value);
    spu_stop(0x102);
}
static void tell(u32 at) // the results to the main memory
{
    spu_mfcdma32((void*)result, at, sizeof result, 5, 0x20);
    finish(1 << 5, 2);
}

static void transfers(u32 shared, u32 data)
{
    u32 not_zero = 0, sum = 0;
    for (u32 k = 0; k < sizeof big; k++) not_zero += big[k];
    spu_mfcdma32(big, data, sizeof big, 1, 0x40);
    finish(1 << 1, 2);
    for (u32 k = 0; k < sizeof big / 4; k++) sum += ((u32*)big)[k];
    result[0] = not_zero;
    result[1] = sum;
    for (u32 n = 1; n <= 8; n *= 2) spu_mfcdma32(big + n, data + 0x4000 + 16 * n + n, n, 1, 0x20);
    // a list of three, which waits behind the first; the program changes the last one then
    for (u32 k = 0; k < 1024; k++) big[k] = 0;
    list[0].size = 0x80000000 | 256, list[0].address = data;
    list[1].size = 8, list[1].address = data + 0x1008;
    list[2].size = 64, list[2].address = data;
    spu_mfcdma32(big, (u32)list, sizeof list, 2, 0x44);
    result[2] = spu_readch(MFC_RdListStallStat);
    result[3] = finish(1 << 2 | 1 << 1, 0);
    result[4] = ((u32*)big)[0x100 / 4 + 2];
    list[2].address = data + 0x2000;
    spu_writech(MFC_WrListStallAck, 2);
    result[5] = finish(1 << 2, 1);
    result[6] = ((u32*)big)[0x100 / 4 + 2];
    result[7] = ((u32*)big)[0x110 / 4];
    tell(shared);
}
static void count(u32 line, u32 times) // one more, so many times, against five others
{
    static u32 copy[32] __attribute__((aligned(128)));
    u32 again = 0;
    while (times--)
        for (;; again++)
        {
            spu_mfcdma32(copy, line, 128, 0, 0xD0);
            spu_readch(MFC_RdAtomicStat);
            copy[0]++;
            copy[31]--;
            if (times % 16 == 0) // so long that the others come in between
                for (volatile u32 k = 0; k < 3000; k++);
            spu_mfcdma32(copy, line, 128, 0, 0xB4);
            if (!(spu_readch(MFC_RdAtomicStat) & 1)) break;
        }
    end(again > 0);
}
static void talk(u32 shared)
{
    result[0] = spu_readchcnt(SPU_RdInMbox);
    tell(shared);
    result[1] = spu_readch(SPU_RdInMbox);
    result[2] = spu_readch(SPU_RdSigNotify1); // two were sent, and count together
    result[3] = spu_readch(SPU_RdSigNotify2); // here the later one stands
    spu_writech(SPU_WrOutMbox, 0x1234);       // an event for the main processor
    spu_writech(SPU_WrOutIntrMbox, 7 << 24 | 0xABCDEF);
    result[4] = spu_readch(SPU_RdInMbox);
    spu_writech(SPU_WrOutMbox, 1);
    spu_writech(SPU_WrOutIntrMbox, 8 << 24); // nobody listens there
    result[5] = spu_readch(SPU_RdInMbox);
    spu_writech(SPU_WrOutMbox, 99); // and one from it
    spu_stop(0x110);
    for (u32 k = 6; k < 10; k++) result[k] = spu_readch(SPU_RdInMbox);
    spu_writech(SPU_WrOutMbox, 99);
    spu_stop(0x111); // only looks
    result[10] = spu_readch(SPU_RdInMbox);
    tell(shared);
}
static void events(u32 shared, u32 line)
{
    spu_writech(SPU_WrDec, 100000);
    spu_writech(SPU_WrEventMask, 0x20);
    result[0] = spu_readch(SPU_RdDec) <= 100000;
    result[1] = spu_readch(SPU_RdEventStat);
    result[2] = (int)spu_readch(SPU_RdDec) < 0;
    spu_writech(SPU_WrEventAck, 0x20);
    result[3] = spu_readchcnt(SPU_RdEventStat);
    // somebody else writes into a line it keeps an eye on
    spu_mfcdma32(big, line, 128, 0, 0xD0);
    spu_readch(MFC_RdAtomicStat);
    spu_writech(SPU_WrEventMask, 0x400);
    result[31] = 1;
    tell(shared);
    result[4] = spu_readch(SPU_RdEventStat);
    spu_writech(SPU_WrEventAck, 0x400);
    spu_mfcdma32(big, line, 128, 0, 0xB4);
    result[5] = spu_readch(MFC_RdAtomicStat);
    spu_mfcdma32(big, line, 128, 0, 0xB0);
    result[6] = spu_readch(MFC_RdAtomicStat);
    result[31] = 2;
    tell(shared);
}
static void forever(u32 shared)
{
    for (;;)
    {
        result[0]++;
        tell(shared);
    }
}
static void estimates(u32 shared)
{
    static const float from[8] = { 1, 2, 3, 0.1f, 1000, 7.5f, 1e-20f, 123456 };
    vector unsigned int least = spu_splats(0xFFFFFFFFu), most = spu_splats(0u);
    for (u32 k = 0; k < 8; k++)
    {
        const vector float x = spu_splats(from[k]), one = spu_splats(1.0f);
        // an estimate, one step of Newton's: good to 23 bits or so
        const vector float r = spu_re(x), better = spu_madd(spu_nmsub(r, x, one), r, r);
        const vector float s = spu_rsqrte(x), half = spu_mul(spu_mul(s, x), spu_splats(0.5f)), root = spu_madd(spu_nmsub(s, half, spu_splats(0.5f)), s, s);
        const vector unsigned int a = (vector unsigned int)spu_mul(better, x), b = (vector unsigned int)spu_mul(spu_mul(root, root), x);
        least = spu_sel(least, a, spu_cmpgt(least, a)), least = spu_sel(least, b, spu_cmpgt(least, b));
        most = spu_sel(most, a, spu_cmpgt(a, most)), most = spu_sel(most, b, spu_cmpgt(b, most));
    }
    result[0] = spu_extract(least, 0);
    result[1] = spu_extract(most, 0);
    tell(shared);
}
// Doubles whose right half is waste, as a compiled division leaves it, a zero's estimate, and special registers there are none of: the
// thread goes on, and the status register says what was unusual
static void waste(u32 shared)
{
    static volatile vector unsigned int a = { 0x43F77B79, 0x2C185C8E, 0x43F00000, 0 }, b = { 0x3D500000, 0, 0xFFFFFFFF, 0xFFFFFFFF }, none = { 0, 0, 1, 0 };
    vector unsigned int v = { 1, 2, 3, 4 };
    spu_mtfpscr(spu_splats(0u));
    const vector unsigned int product = (vector unsigned int)spu_mul((vector double)a, (vector double)b);
    const vector unsigned int after = spu_mffpscr();
    const vector unsigned int sum = (vector unsigned int)spu_add((vector double)none, (vector double)none); // 0, and a denormal twice
    const vector unsigned int then = spu_mffpscr();
    // (7FFFFFFF is the estimate; read as 13 bits and a step it is 7FFFFC00. The last flag is "different": its exponent is the largest)
    const vector unsigned int most = (vector unsigned int)spu_re((vector float)none);
    __asm__ volatile("mtspr $sp5,%0\n mfspr %0,$sp5" : "+r"(v));
    result[0] = spu_extract(product, 0), result[1] = spu_extract(product, 1), result[2] = spu_extract(product, 2);
    result[3] = spu_extract(after, 1), result[4] = spu_extract(after, 2);
    result[5] = spu_extract(sum, 3), result[6] = spu_extract(then, 2);
    result[7] = spu_extract(most, 0), result[8] = spu_extract(spu_mffpscr(), 3);
    result[9] = spu_extract(v, 0) | spu_extract(v, 3);
    tell(shared);
}
static void neighbours(u32 number)
{
    static u32 word[4] __attribute__((aligned(16)));
    if (number == 0)
    {
        for (u32 k = 0; k < 1024; k++) big[k] = (u8)(k * 7);
        spu_mfcdma32(big, 0xF0100000 + (u32)big + 4096, 1024, 3, 0x20);
        word[3] = 0x55; // (the register's place ends with C)
        spu_mfcdma32(&word[3], 0xF015400C, 4, 3, 0xA0);
        finish(1 << 3, 2);
        end(1);
    }
    const u32 said = spu_readch(SPU_RdSigNotify1);
    u32 right = 0;
    for (u32 k = 0; k < 1024; k++) right += big[4096 + k] == (u8)(k * 7);
    end(said == 0x55 ? right : 0);
}

void _start(u64 what, u64 shared, u64 more, u64 number)
{
    switch ((u32)what)
    {
    case 1: transfers((u32)shared, (u32)more); break;
    case 2: count((u32)shared, (u32)more); break;
    case 3: talk((u32)shared); break;
    case 4: events((u32)shared, (u32)more); break;
    case 5: forever((u32)shared); break;
    case 6:
        spu_writech(SPU_WrOutMbox, 77);
        spu_stop(0x101); // the whole group ends
        break;
    case 7: estimates((u32)shared); break;
    case 8: neighbours((u32)number); break;
    case 10: waste((u32)shared); break;
    }
    end((u32)what);
}
