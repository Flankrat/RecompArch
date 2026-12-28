/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Interrupts through the console's system: none gets lost, whoever handles them; the handlers' chains; functions of events
 * that are interrupted, leave by a jump or call each other; and code that replaces other code. */
#include "console.h"
#include "calls.h"
__asm__(".section .start,\"ax\",@progbits\n.globl _start\n_start:\nj main\nnop\n.text\n");
void on_interrupt(void) {}
CALL(sys_setjmp, 0xA0, 0x13); CALL(sys_longjmp, 0xA0, 0x14); CALL(sys_memmove, 0xA0, 0x2C); CALL(sys_printf, 0xA0, 0x3F); CALL(sys_flush, 0xA0, 0x44);
CALL(sys_deliver, 0xB0, 0x07); CALL(sys_open, 0xB0, 0x08); CALL(sys_close, 0xB0, 0x09); CALL(sys_test, 0xB0, 0x0B); CALL(sys_enable, 0xB0, 0x0C);
CALL(sys_return, 0xB0, 0x17); CALL(sys_unhook, 0xB0, 0x18); CALL(sys_hook, 0xB0, 0x19);
CALL(sys_chain, 0xC0, 0x02); CALL(sys_unchain, 0xC0, 0x03); CALL(sys_defaults, 0xC0, 0x0C); CALL(sys_clears, 0xC0, 0x0D);
static volatile u32 seen, blanks, ticks, asked, answer, depth;
static u32 hook[12], hook_stack[256], jump[12], link[3][4];
__asm__(".text\n.globl stack\nstack:\nmove $2, $29\njr $31\n"); u32 stack(void);
static void pause(u32 n) { while (n--) __asm__ volatile("nop"); }
/* timer 1 on the clock: an interrupt after `clocks`, once */
static void timer(u32 clocks) { R16(0x1F801118) = (u16)clocks; R16(0x1F801114) = 0x0018; }
static void drive_seen(void) { R8(0x1F801800) = 1; while (R8(0x1F801800) & 0x20) (void)R8(0x1F801801); R8(0x1F801803) = 7; R8(0x1F801800) = 0; }
static void drive_ask(void) { R8(0x1F801800) = 0; R8(0x1F801801) = 1; }

static int slow_blank(void) { if (!blanks++) { timer(100); pause(20000); } return 0; }
static int tick(void) { ticks++; return 0; }
/* the drawing list's DMA has ended: its flag goes, the interrupt itself too if the system doesn't take it back */
static volatile u32 cleared, by_system; static u32 list[8];
static int list_done(void) { cleared++; R32(0x1F8010F4) = 0x40C00000; if (!by_system) I_STAT = ~8u; return 0; }
static void list_clear(void) { R32(0x1F8010E0) = (u32)&list[7]; R32(0x1F8010E4) = 8; R32(0x1F8010E8) = 0x11000002; }
static int ask_no(void) { asked++; return 0; }
static int ask_yes(void) { asked++; return 0x55; }
static int answered(u32 v) { answer = v | 0x100; return 0; }
static int long_work(void) { ticks++; pause(300000); return 0; }
static int leaves(void) { seen++; sys_longjmp(jump, 7); return 0; }
static int deeper(void) { const u32 d = ++depth; if (d < 10) sys_deliver(0xF4000010 + d, 4); seen = seen * 3 + d; return 0; }

/* li $2, 100; jr $31; addu $2, $2, $4 and a neighbour that stays */
__asm__(".text\n.p2align 4\n.set push\n.set noreorder\n.globl piece\npiece:\nli $2, 100\njr $31\naddu $2, $2, $4\nnop\n.globl next_to_it\nnext_to_it:\nli $2, 200\njr $31\naddu $2, $2, $4\nnop\n.set pop\n");
extern u32 piece[]; extern u32 next_to_it(u32);
typedef u32 (*Fn)(u32);
/* asks the controllers' port over and over; the clock goes back a little after each answer, for what overlaps it */
extern void ask_port(u32 turns);
__asm__(".text\n.p2align 4\n.set push\n.set noreorder\n.globl ask_port\nask_port:\nlui $5, 0x1F80\n1: lw $2, 0x1044($5)\nnop\naddiu $4, $4, -1\nbnez $4, 1b\nnop\njr $31\nnop\n.set pop\n");

int main(void)
{
    u32 n, e, f;
    RESULTS[0] = 0;
    seen = blanks = ticks = asked = answer = depth = 0;
    /* the program's own way out finds the drive's interrupt, then a timer's, and takes them back itself */
    R8(0x1F801800) = 1; R8(0x1F801802) = 0x1F; R8(0x1F801803) = 0x1F; R8(0x1F801800) = 0;
    if (sys_setjmp(hook))
    {
        const u32 due = I_STAT & I_MASK & 0x7FF;
        seen |= due;
        I_STAT = ~due;
        if (due & 4) drive_seen();
        sys_return();
    }
    hook[1] = (u32)(hook_stack + 250);
    sys_hook(hook);
    I_STAT = 0; I_MASK = 4; unlock();
    drive_ask(); for (n = 0; n < 1000000 && !seen; n++) {}
    put(seen); seen = 0;
    I_MASK = 0x20; timer(500); for (n = 0; n < 100000 && !seen; n++) {}
    put(seen); seen = 0;
    /* an event's function that the program sets off is interrupted, and the interrupt goes that way out */
    e = sys_open(0xF4000001, 4, 0x1000, long_work); sys_enable(e);
    I_MASK = 1; sys_deliver(0xF4000001, 4); lock();
    put(seen); put(ticks); ticks = 0;
    sys_unhook(); sys_close(e);
    /* a timer runs out while the blank's function works: it is told afterwards, once */
    e = sys_open(0xF2000003, 2, 0x1000, slow_blank); f = sys_open(0xF2000001, 2, 0x1000, tick); sys_enable(e); sys_enable(f);
    I_STAT = 0; I_MASK = 0x21; unlock(); while (blanks < 3) {} lock();
    put(ticks); sys_close(e); sys_close(f);
    /* chains: the second function runs when the first says something, and is told what */
    link[0][1] = (u32)answered; link[0][2] = (u32)ask_no; sys_chain(2, link[0]);
    I_MASK = 1; unlock(); while (!asked) {} lock();
    put(answer); put(sys_unchain(2, link[0]) == (int)link[0]); put(sys_unchain(2, link[0]));
    /* two in one chain, the later one first; both run */
    link[1][1] = (u32)answered; link[1][2] = (u32)ask_yes; link[2][1] = (u32)tick; link[2][2] = 0; ticks = 0;
    sys_chain(2, link[1]); sys_chain(2, link[2]); put(link[2][0] == (u32)link[1]);
    unlock(); while (!answer) {} lock(); put(answer); put(ticks > 0);
    sys_unchain(2, link[1]); asked = ticks = 0; unlock(); while (ticks < 2) {} lock(); put(asked); sys_unchain(2, link[2]);
    /* functions of events that never come back, more often than any list could hold; then an ordinary one */
    seen = 0; e = sys_open(0xF4000002, 4, 0x1000, leaves); sys_enable(e);
    for (n = 0; n < 20; n++) if (!sys_setjmp(jump)) sys_deliver(0xF4000002, 4);
    put(seen); ticks = 0; f = sys_open(0xF4000003, 4, 0x1000, tick); sys_enable(f); for (n = 0; n < 20; n++) sys_deliver(0xF4000003, 4); put(ticks);
    /* ten inside each other; two events of the same kind */
    seen = 0; for (n = 0; n < 10; n++) sys_enable(sys_open(0xF4000010 + n, 4, 0x1000, deeper));
    sys_deliver(0xF4000010, 4); put(depth); put(seen);
    e = sys_open(0xF4000003, 4, 0x2000, 0); sys_enable(e); sys_deliver(0xF4000003, 4); put(sys_test(e)); put(ticks);
    /* two that only remember: both do. Whoever sets something off gets the stack back as it was, also when nobody listens */
    e = sys_open(0xF4000004, 4, 0x2000, 0); f = sys_open(0xF4000004, 4, 0x2000, 0); sys_enable(e); sys_enable(f);
    n = stack(); sys_deliver(0xF4000004, 4); sys_deliver(0xF4000005, 4); put(n - stack()); put(sys_test(e)); put(sys_test(f)); put(sys_test(f));
    sys_printf("[%5s|%-5s|%.2s|%5.1s|%*s|%3-d]\n", "ab", "cd", "efgh", "ij", 4, "kl", 7);
    { static u8 b[40]; for (n = 0; n < 40; n++) b[n] = (u8)n; sys_memmove(b + 4, b, 32); put(b[4] << 16 | b[35] << 8 | b[36]); sys_memmove(b, b + 4, 32); put(b[0] << 16 | b[31] << 8 | b[32]); }
    /* new instructions over old ones: after FlushCache the new ones run, whoever ran the old ones, and again when the old ones are back */
    for (n = 0; n < 6; n++) { piece[0] = 0x24020000 | (n == 5 ? 100 : n); sys_flush(); depth = ((Fn)piece)(5) * 1000 + next_to_it(5); if (depth != (n == 5 ? 105 : n + 5) * 1000 + 205) put(0xBAD00000 | depth); }
    /* the same through the address that isn't cached */
    R32((u32)piece | 0x20000000) = 0x24020007; sys_flush(); put(((Fn)piece)(1));
    /* an interrupt that is nobody's own: the system's default handler sets an event off, and takes it back only when told to */
    lock(); sys_defaults(3); e = sys_open(0xF0000004, 0x1000, 0x1000, list_done); f = sys_open(0xF0000004, 0x1000, 0x2000, 0); sys_enable(e); sys_enable(f);
    R32(0x1F8010F0) |= 0x8000000; R32(0x1F8010F4) = 0x7FC00000; I_STAT = 0; I_MASK = 8; unlock();
    list_clear(); pause(1000); put(cleared); put(sys_test(f)); put(I_STAT & 8);
    by_system = 1; sys_clears(3, 1); list_clear(); pause(1000); put(cleared); put(sys_test(f)); put(I_STAT & 8);
    /* blanks come through while the program does nothing but ask a device (some three and a half pictures long) */
    lock(); sys_close(e); sys_close(f); e = sys_open(0xF2000003, 2, 0x1000, tick); sys_enable(e); ticks = 0; I_STAT = 0; I_MASK = 1; unlock();
    while (!ticks) {}
    ticks = 0; ask_port(250000); put(ticks);
    end();
}
