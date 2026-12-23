/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Memory cards by the system's calls where things are out of order: a damaged directory, worn out sectors, a file whose blocks
 * don't lie together, a read over its end; and calls that work in the scratchpad or put new code into memory. */
#define CACHE_EMPTY
#include "console.h"
#include "calls.h"
__asm__(".section .start,\"ax\",@progbits\n.globl _start\n_start:\nj main\nnop\n.text\n");
void on_interrupt(void) {}
CALL(copy, 0xA0, 0x2A); CALL(sys_open, 0xB0, 0x08); CALL(sys_test, 0xB0, 0x0B); CALL(sys_enable, 0xB0, 0x0C); CALL(sys_deliver, 0xB0, 0x07);
CALL(file_open, 0xB0, 0x32); CALL(file_seek, 0xB0, 0x33); CALL(file_read, 0xB0, 0x34); CALL(file_write, 0xB0, 0x35); CALL(file_close, 0xB0, 0x36);
CALL(format, 0xB0, 0x41); CALL(file_delete, 0xB0, 0x45);
CALL(init_card, 0xB0, 0x4A); CALL(start_card, 0xB0, 0x4B); CALL(card_write, 0xB0, 0x4E); CALL(card_read, 0xB0, 0x4F); CALL(allow_new, 0xB0, 0x50); CALL(last_error, 0xB0, 0x54);
static int done;
static u32 sector(u32 port, u32 n, void* data, u32 write) /* 1: done, and the event said so */
{
    u32 turns;
    allow_new();
    if (write) card_write(port, n, data); else card_read(port, n, data);
    for (turns = 0; turns < 200000; turns++) if (sys_test(done)) return 1;
    return 0;
}
static void sign(u8* b) { u32 n; for (b[127] = 0, n = 0; n < 127; n++) b[127] ^= b[n]; }
static u32 same(const u8* a, const u8* b, u32 n) { u32 k; for (k = 0; k < n; k++) if (a[k] != b[k]) return 0; return 1; }
/* a sector's worth of code: gives 1; the card holds one that gives 2 */
extern u32 answer[];
__asm__(".text\n.p2align 7\n.set push\n.set noreorder\n.globl answer\nanswer:\nli $2, 1\njr $31\nnop\n.space 116\n.set pop\n");
/* calls f(a, b) with the stack at the scratchpad's end */
extern int on_scratchpad(int (*f)(), u32 a, u32 b);
__asm__(".text\n.set push\n.set noreorder\n.globl on_scratchpad\non_scratchpad:\nmove $25, $4\nmove $4, $5\nmove $5, $6\nlui $8, 0x1F80\nsw $29, 0x3FC($8)\nsw $31, 0x3F8($8)\n"
        "jalr $25\naddiu $29, $8, 0x3E0\nlui $8, 0x1F80\nlw $29, 0x3FC($8)\nlw $31, 0x3F8($8)\nnop\njr $31\nnop\n.set pop\n");
static volatile u32 happened;
static int happens(void) { happened++; return 0; }
int main(void)
{
    static u8 out[1024], in[1024], entry[128], sound[128];
    u32 n;
    int fd;
    RESULTS[0] = 0;
    happened = 0;
    for (n = 0; n < sizeof out; n++) out[n] = (u8)(n * 7 + (n >> 8) + 3);
    init_card(1); start_card(); unlock();
    done = sys_open(0xF0000011, 4, 0x2000, 0); sys_enable(done);
    fd = file_open("bu00:ONE", 2 << 16 | 0x200); put(fd); put(file_write(fd, out, 1024));
    put(sector(0, 1, sound, 0));
    /* read back: eight sectors take their time (some 930 lines of the picture) */
    file_seek(fd, 0, 0); R16(0x1F801114) = 0x0100; file_read(fd, in, 1024); n = R16(0x1F801110); put(n > 900 && n < 1300); put(same(in, out, 1024));
    /* over the end: what is there; then nothing */
    file_seek(fd, 0x3F80, 0); put(file_read(fd, in, 1024)); put(file_read(fd, in, 128)); put(last_error());
    /* the file's blocks end after the first, its size says two */
    copy(entry, sound, 128); entry[8] = entry[9] = 0xFF; sign(entry); sector(0, 1, entry, 1);
    in[0] = 0; file_seek(fd, 0x2000, 0); put(file_read(fd, in, 128)); put(last_error()); put(in[0]); put(file_write(fd, out, 128)); put(last_error());
    file_seek(fd, 0x1F80, 0); put(file_read(fd, in, 256)); put(file_read(fd, in, 128));
    /* its size says that it is larger than any card */
    copy(entry, sound, 128); entry[4] = 0x80; entry[5] = entry[6] = entry[7] = 0xFF; sign(entry); sector(0, 1, entry, 1); file_close(fd);
    fd = file_open("bu00:ONE", 1); put(file_read(fd, in, 0xFFFFFF80)); put(last_error()); file_seek(fd, 0x1E000, 0); put(file_read(fd, in, 128)); put(last_error());
    file_seek(fd, 0, 0); put(file_read(fd, in, 256)); put(same(in, out, 256)); sector(0, 1, sound, 1);
    /* the file's second sector is worn out: its data lies in the first of those kept for that */
    for (n = 0; n < 128; n++) entry[n] = 0;
    entry[0] = 65; sign(entry); sector(0, 16, entry, 1); sector(0, 36, out + 512, 1);
    file_seek(fd, 0, 0); file_read(fd, in, 384); put(same(in, out, 128)); put(same(in + 128, out + 512, 128)); put(same(in + 256, out + 256, 128));
    file_seek(fd, 128, 0); file_write(fd, out + 256, 128); sector(0, 36, in, 0); put(same(in, out + 256, 128)); sector(0, 65, in, 0); put(same(in, out + 128, 128));
    /* blocks 1 and 3 are one file, 2 is another's */
    format("bu10:"); file_close(file_open("bu10:A", 1 << 16 | 0x200)); file_close(file_open("bu10:B", 1 << 16 | 0x200)); file_delete("bu10:A");
    fd = file_open("bu10:C", 2 << 16 | 0x200); file_seek(fd, 0x1F80, 0); put(file_write(fd, out, 256));
    for (n = 0; n < 256; n++) in[n] = 0;
    file_seek(fd, 0x1F80, 0); file_read(fd, in, 256); put(same(in, out, 256)); sector(0x10, 127, in, 0); put(same(in, out, 128)); sector(0x10, 192, in, 0); put(same(in, out + 128, 128));
    /* a sector of code, over code that has run */
    put(((u32 (*)(void))answer)()); copy(entry, answer, 128); entry[0] = 2; sector(0x10, 200, entry, 1); sector(0x10, 200, answer, 0); cache_empty(); put(((u32 (*)(void))answer)());
    /* the scratchpad as a buffer, for a name and as a stack: what lies at the start of main memory stays */
    put(sector(0, 0, (void*)0x1F800040, 0)); put(R16(0x1F800040)); put(R32(0x80000080)); put(R32(0x800000A0));
    copy(0x1F8000C0, out, 32); put(same((const u8*)0x1F8000C0, out, 32)); put(R32(0x800000C0));
    copy(0x1F800100, "bu00:ONE", 9); put(file_open((const char*)0x1F800100, 1) >= 2);
    sys_enable(sys_open(0xF0000099, 1, 0x1000, happens));
    n = R32(0x800003D0); on_scratchpad(sys_deliver, 0xF0000099, 1); put(happened); put(R32(0x800003D0) == n);
    /* and nothing at all is where there is no memory */
    copy(0x1F900080, out, 32); put(R32(0x80000080)); copy(in, 0x1F900080, 4); put(in[0]);
    end();
}
