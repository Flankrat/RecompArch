/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Memory cards: by their wires (public documents), as programs do that bring their own code for it, and by the console's calls:
 * sectors, files, and the events that say how it went. The test looks at the finished card, too. */
#include "console.h"
#include "calls.h"
__asm__(".section .start,\"ax\",@progbits\n.globl _start\n_start:\nj main\nnop\n.text\n");
void on_interrupt(void) {}
CALL(bu_init, 0xA0, 0x55); CALL(card_info, 0xA0, 0xAB); CALL(card_load, 0xA0, 0xAC); CALL(card_clear, 0xA0, 0xAF);
CALL(sys_open, 0xB0, 0x08); CALL(sys_test, 0xB0, 0x0B); CALL(sys_enable, 0xB0, 0x0C);
CALL(file_open, 0xB0, 0x32); CALL(file_seek, 0xB0, 0x33); CALL(file_read, 0xB0, 0x34); CALL(file_write, 0xB0, 0x35); CALL(file_close, 0xB0, 0x36);
CALL(format, 0xB0, 0x41); CALL(first_file, 0xB0, 0x42); CALL(next_file, 0xB0, 0x43); CALL(file_rename, 0xB0, 0x44); CALL(file_delete, 0xB0, 0x45); CALL(file_undelete, 0xB0, 0x46);
CALL(init_card, 0xB0, 0x4A); CALL(start_card, 0xB0, 0x4B); CALL(card_write, 0xB0, 0x4E); CALL(card_read, 0xB0, 0x4F); CALL(allow_new, 0xB0, 0x50);
CALL(last_error, 0xB0, 0x54); CALL(card_wait, 0xB0, 0x5D);

/* ---- by the wires ---- */
static u32 swap(u32 v)
{
    u32 n;
    while (!(R16(0x1F801044) & 1)) {}
    R8(0x1F801040) = (u8)v;
    for (n = 0; n < 2000 && !(R16(0x1F801044) & 2); n++) {}
    v = R8(0x1F801040);
    for (n = 0; n < 400; n++) __asm__ volatile("nop"); /* the card's answer line */
    return v;
}
static u32 flag; /* what the card said about itself: 8 when it is new */
static void begin(u32 slot, u32 what)
{
    u32 n;
    R16(0x1F80104A) = 0x40; R16(0x1F801048) = 0x0D; R16(0x1F80104E) = 0x88; R16(0x1F80104A) = (u16)(0x1003 | slot << 13);
    for (n = 0; n < 400; n++) __asm__ volatile("nop");
    swap(0x81); flag = swap(what); swap(0); swap(0);
}
static void finish(void) { u32 n; R16(0x1F80104A) = 0; for (n = 0; n < 400; n++) __asm__ volatile("nop"); }
/* the card's last word: 'G' good; 0 when the check byte was wrong */
static u32 wire_read(u32 slot, u32 sector, u8* to)
{
    u32 n, x = (sector >> 8) ^ (sector & 0xFF), end;
    begin(slot, 'R');
    swap(sector >> 8); swap(sector & 0xFF); swap(0); swap(0); swap(0); swap(0);
    for (n = 0; n < 128; n++) x ^= to[n] = (u8)swap(0);
    x ^= swap(0); end = swap(0);
    finish();
    return x ? 0 : end;
}
static u32 wire_write(u32 slot, u32 sector, const u8* from, u32 spoil)
{
    u32 n, x = (sector >> 8) ^ (sector & 0xFF), end;
    begin(slot, 'W');
    swap(sector >> 8); swap(sector & 0xFF);
    for (n = 0; n < 128; n++) { swap(from[n]); x ^= from[n]; }
    swap(x ^ spoil); swap(0); swap(0); end = swap(0);
    finish();
    return end;
}

/* ---- by the calls ---- */
static int event[2][4];
static const u32 SAYS[4] = { 0x4, 0x100, 0x2000, 0x8000 };
/* waits for the sector calls' event (0) or that of the calls above them (1), and says which it was */
static u32 said(u32 which)
{
    u32 n, turns;
    for (turns = 0; turns < 200000; turns++) for (n = 0; n < 4; n++) if (sys_test(event[which][n])) return SAYS[n];
    return 0;
}
static u32 same(const u8* a, const u8* b, u32 n) { u32 k; for (k = 0; k < n; k++) if (a[k] != b[k]) return 0; return 1; }
int main(void)
{
    static u8 out[1024], in[1024], entry[2][40];
    u32 n, k;
    int fd, done;
    RESULTS[0] = 0;
    for (n = 0; n < sizeof out; n++) out[n] = (u8)(n * 7 + (n >> 8) + 3);
    /* the second card, which the test has prepared: its sector 100 is full of 5Ah */
    put(wire_read(1, 100, in)); put(flag); for (n = 0, k = 0; n < 128; n++) k += in[n] == 0x5A; put(k);
    put(wire_write(1, 101, out, 0)); put(wire_read(1, 101, in)); put(flag); put(same(in, out, 128));
    put(wire_write(1, 102, out, 1)); wire_read(1, 102, in); put(same(in, out, 128)); /* a wrong check byte: not written */

    init_card(1); start_card(); bu_init(); unlock();
    for (k = 0; k < 2; k++) for (n = 0; n < 4; n++) { event[k][n] = sys_open(k ? 0xF4000001 : 0xF0000011, SAYS[n], 0x2000, 0); sys_enable(event[k][n]); }
    /* the first card has just been put in: it says so until somebody writes to it. Nobody is behind port 1 */
    put(card_info(0)); put(said(1)); put(said(0)); put(card_info(1)); put(said(1)); said(0);
    put(card_read(0, 0, in)); put(said(0)); allow_new(); put(card_read(0, 0, in)); put(said(0)); put(in[0] << 8 | in[1]);
    card_clear(0); put(said(0)); card_info(0); put(said(1)); said(0); card_load(0); put(said(1));
    put(card_write(0x10, 103, out)); put(card_wait(1)); said(0); put(wire_read(1, 103, in)); put(same(in, out, 128));
    /* a file of two blocks, written over the border between them, read back in one piece and by an event */
    put(file_open("bu00:BATEST-00000ONE", 1)); put(last_error());
    fd = file_open("bu00:BATEST-00000ONE", 2 << 16 | 0x200); put(fd >= 2); file_close(fd);
    put(file_open("bu00:BATEST-00000ONE", 2 << 16 | 0x200)); put(last_error());
    fd = file_open("bu00:BATEST-00000ONE", 2);
    put(file_write(fd, out, 256)); put(file_seek(fd, 0x1E00, 0)); put(file_write(fd, out, 1024)); put(file_seek(fd, -512, 1)); put(file_write(fd, out, 100)); put(last_error());
    put(file_close(fd) == fd);
    fd = file_open("bu00:BATEST-0*", 1); file_seek(fd, 0x1E00, 0); put(file_read(fd, in, 1024)); put(same(in, out, 1024)); file_close(fd);
    for (n = 0; n < 1024; n++) in[n] = 0;
    fd = file_open("bu00:BATEST-00000ONE", 0x8001); done = sys_open(fd, 4, 0x2000, 0); sys_enable(done);
    put(file_read(fd, in, 256)); put(in[1]); put(said(1)); put(sys_test(done)); put(same(in, out, 256)); file_close(fd);
    /* others beside it; the list of files; names changed, files taken away and brought back */
    file_close(file_open("bu00:BATEST-00000TWO", 1 << 16 | 0x200)); put(file_open("bu00:BATEST-00000BIG", 13 << 16 | 0x200)); put(last_error());
    put(first_file("bu00:BATEST*", entry[0]) == (int)entry[0]); put(entry[0][12]); put(*(u32*)(entry[0] + 24)); put(*(u32*)(entry[0] + 32));
    put(next_file(entry[1]) == (int)entry[1]); put(entry[1][12]); put(next_file(entry[1]));
    put(file_rename("bu00:BATEST-00000TWO", "bu00:BATEST-00000NEW")); put(file_delete("bu00:BATEST-00000ONE")); put(first_file("bu00:*", entry[0]) != 0); put(entry[0][12]);
    put(file_undelete("bu00:BATEST-00000ONE")); fd = file_open("bu00:BATEST-00000ONE", 1); file_read(fd, in, 256); put(same(in, out, 256)); file_close(fd);
    put(format("bu10:")); put(first_file("bu10:*", entry[0])); put(file_open("other:X", 1)); put(last_error());
    end();
}
