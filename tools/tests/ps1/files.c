/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Files on the disc by the system's calls: open, read, seek, what goes wrong, searching, the current folder, sectors by
 * number; then a second program (files_child.c) twice, once so that it comes back and once for good. */
#include "console.h"
#include "calls.h"
__asm__(".section .start,\"ax\",@progbits\n.globl _start\n_start:\nj main\nnop\n.text\n");
void on_interrupt(void) {}
/* 2048 bytes with a function in the last 16; with zeros over them, it goes on to what stands behind. The other one, 4 KB on, takes
 * its place in the instruction cache */
extern u32 area[], victim[], pusher[]; __asm__(".text\n.p2align 4\n.set push\n.set noreorder\n.globl area\narea:\n.space 2032\n.globl victim\nvictim:\nli $2, 1\njr $31\nnop\nnop\nli $2, 7\njr $31\nnop\n.space 4068\n.globl pusher\npusher:\nli $2, 2\njr $31\nnop\n.set pop\n");
CALL(sys_flush, 0xA0, 0x44);
#define RUN(p) (((u32 (*)(void))(p))())
CALL(sys_open, 0xB0, 0x32); CALL(sys_seek, 0xB0, 0x33); CALL(sys_read, 0xB0, 0x34); CALL(sys_write, 0xA0, 0x03); CALL(sys_close, 0xA0, 0x04); CALL(sys_putc, 0xB0, 0x3B);
CALL(sys_chdir, 0xB0, 0x40); CALL(sys_first, 0xB0, 0x42); CALL(sys_next, 0xB0, 0x43); CALL(sys_error, 0xB0, 0x54); CALL(sys_file_error, 0xB0, 0x55);
CALL(sys_header, 0xA0, 0x41); CALL(sys_load, 0xA0, 0x42); CALL(sys_exec, 0xA0, 0x43); CALL(sys_load_exec, 0xA0, 0x51); CALL(sys_lbn, 0xA0, 0xA4); CALL(sys_sectors, 0xA0, 0xA5);
CALL(sys_event, 0xB0, 0x08); CALL(sys_enable, 0xB0, 0x0C);
static u32 data[4 * 512], entry[10], header[15];
static volatile u32 blanks;
static int blank(void) { blanks++; return 0; }
int main(void)
{
    u32 n, sum = 0;
    int fd;
    RESULTS[0] = 0;
    blanks = 0;
    sys_enable(sys_event(0xF2000003, 2, 0x1000, blank));
    I_MASK = 1;
    unlock();
    /* the file has 5120 bytes: three sectors come, although four are asked for; pictures go by meanwhile */
    fd = sys_open("cdrom:\\GAME\\BIG.DAT;1", 1); put(fd);
    blanks = 0;
    put(sys_read(fd, data, 0x2000)); put(blanks >= 5 && blanks < 30);
    for (n = 0; n < 3 * 512; n++) sum = sum * 31 + data[n];
    put(sum);
    put(sys_read(fd, data, 0x800)); put(sys_file_error(fd));            /* at the end */
    put(sys_seek(fd, 0x1000, 0)); put(sys_seek(fd, -0x800, 1)); data[0] = 0; put(sys_read(fd, data, 0x800)); put(data[0]);
    put(sys_seek(fd, 0, 0)); put(sys_read(fd, data, 100)); put(sys_error()); /* not whole sectors */
    put(sys_write(fd, data, 0x800)); put(sys_close(fd));
    put(sys_read(fd, data, 0x800)); put(sys_error());
    put(sys_open("cdrom:\\GAME\\NOTHERE.DAT;1", 1)); put(sys_error()); put(sys_open("cdrom:\\GAME", 1)); put(sys_open("other:X", 1)); put(sys_error());
    /* small letters, no ";1", the current folder */
    fd = sys_open("cdrom:game\\big.dat", 1); put(fd); put(sys_close(fd));
    put(sys_open("cdrom:BIG.DAT;1", 1)); put(sys_chdir("cdrom:\\GAME")); fd = sys_open("cdrom:BIG.DAT;1", 1); put(fd); sys_close(fd);
    fd = sys_open("cdrom:\\SYSTEM.CNF;1", 1); put(fd); sys_close(fd); put(sys_chdir("cdrom:\\"));
    /* 14 at once */
    for (n = 0; n < 20 && (fd = sys_open("cdrom:\\SYSTEM.CNF;1", 1)) > 0; n++) {}
    put(n); put(sys_error());
    while (n--) sys_close(n + 2);
    /* searching: name, size, sector; how many files each folder has */
    put(sys_first("cdrom:\\GAME\\B?G*", entry) == (int)entry); put(entry[0]); put(entry[6]); put(entry[8]); put(sys_next(entry));
    n = 0; if (sys_first("cdrom:\\*", entry)) do n++; while (sys_next(entry)); put(n);
    put(sys_first("cdrom:\\NONE\\*", entry));
    put(sys_lbn("cdrom:\\GAME\\BIG.DAT;1")); put(sys_lbn("cdrom:\\NONE;1"));
    put(sys_sectors(1, 16, data)); put(data[0]); put(sys_sectors(1, 0x7FFFFFFF, data));
    /* the scratchpad takes what fits; the start of main memory stays as it was */
    { const u32 entry_was = R32(0x80000080); put(sys_sectors(1, 16, 0x1F800000)); put(R32(0x1F800000)); put(R32(0x80000080) == entry_was); }
    sys_write(1, "text by its handle", 18); sys_putc('\n', 1);
    /* a sector over compiled code */
    put(RUN(victim)); put(sys_sectors(1, XA_AT + 250, area)); put(RUN(pusher)); put(RUN(victim));
    /* a program that isn't one; its header; the other program, whose number comes from its two arguments, and back */
    put(sys_header("cdrom:\\GAME\\BIG.DAT;1", header)); put(sys_load("cdrom:\\NONE.EXE;1", header));
    put(sys_header(CHILD, header)); put(header[2]);
    /* (something else ran where it will start: the call that loads also empties the instruction cache) */
    R32(header[0]) = 0x03E00008; R32(header[0] + 4) = 0x24020005; sys_flush(); put(RUN(header[0]));
    put(sys_load(CHILD, header)); put(R32(header[0]) != 0x03E00008);
    put(sys_exec(header, 3, 4)); put(0x600D);
    sys_load_exec(CHILD, 0x80178000, 0);
    put(0xBAD); /* (never) */
    end();
}
