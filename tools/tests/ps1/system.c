/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The system's calls: text, heap, jumps, critical sections, events (asked for, waited for, calling back), threads, pads, the
 * interrupt chain. The first numbers don't depend on time; nothing here comes from a library of the console maker. */
#include "console.h"
#undef on_interrupt
__asm__(".section .start,\"ax\",@progbits\n.globl _start\n_start:\nj main\nnop\n.text\n");
void on_interrupt(void) {}
#define CALL(name, table, n) int name(); __asm__(".text\n.globl " #name "\n" #name ":\n.set push\n.set noreorder\naddiu $10, $0, " #table "\njr $10\naddiu $9, $0, " #n "\n.set pop\n")
CALL(sys_setjmp, 0xA0, 0x13); CALL(sys_longjmp, 0xA0, 0x14); CALL(sys_strcmp, 0xA0, 0x17); CALL(sys_strlen, 0xA0, 0x1B); CALL(sys_strcat, 0xA0, 0x15);
CALL(sys_atoi, 0xA0, 0x10); CALL(sys_memset, 0xA0, 0x2B); CALL(sys_malloc, 0xA0, 0x33); CALL(sys_free, 0xA0, 0x34); CALL(sys_heap, 0xA0, 0x39); CALL(sys_printf, 0xA0, 0x3F);
CALL(sys_settimer, 0xB0, 0x02); CALL(sys_starttimer, 0xB0, 0x04); CALL(sys_deliver, 0xB0, 0x07); CALL(sys_open, 0xB0, 0x08); CALL(sys_wait, 0xB0, 0x0A); CALL(sys_test, 0xB0, 0x0B);
CALL(sys_enable, 0xB0, 0x0C); CALL(sys_openth, 0xB0, 0x0E); CALL(sys_changeth, 0xB0, 0x10); CALL(sys_initpad, 0xB0, 0x12); CALL(sys_startpad, 0xB0, 0x13);
CALL(sys_return, 0xB0, 0x17); CALL(sys_hook, 0xB0, 0x19); CALL(sys_chain, 0xC0, 0x02);
__asm__(".text\n.globl lock\nlock:\nli $4, 1\nsyscall\njr $31\n.globl unlock\nunlock:\nli $4, 2\nsyscall\njr $31\n");
int lock(void); void unlock(void);
static volatile u32 called, chained, hooked, steps;
static int main_thread, other_thread;
static u32 other_stack[256], buffer[12], jump[12], hook[12], hook_stack[256];
static u8 pads[2][34], text[32];
static int back(void) { called++; return 0; }
static int in_chain(void) { chained++; return 0; }
static u32 link[4];
static int other(void) { u32 n = 0; for (;;) { steps = steps * 10 + ++n; sys_changeth(main_thread); } }
int main(void)
{
    int e, f, g, i, n;
    u32 *a, *b, *c;
    RESULTS[0] = 0;
    called = chained = hooked = steps = 0;
    text[0] = 0; sys_strcat(text, "abc"); sys_strcat(text, "def");
    put(sys_strlen(text)); put(sys_strcmp(text, "abcdef")); put(sys_strcmp(text, "abd") < 0); put(sys_atoi("  -1234x"));
    sys_printf("text %d %05u %x %s %c%%\n", -5, 42, 0xBEEF, "ok", 'z');
    /* heap: what is given back can be had again, also as one piece */
    sys_heap(0x80100000, 0x1000);
    a = (u32*)sys_malloc(100); b = (u32*)sys_malloc(200); c = (u32*)sys_malloc(300);
    put(a && b && c && (u32)b >= (u32)a + 100 && (u32)c >= (u32)b + 200);
    sys_free(a); sys_free(b); put(sys_malloc(300) == (int)a); put(sys_malloc(0x2000)); put(sys_malloc(8) > (int)c);
    /* setjmp and longjmp */
    n = sys_setjmp(jump); if (n < 3) { hooked = hooked * 10 + n; sys_longjmp(jump, n + 1); } put(hooked); hooked = 0;
    /* critical section */
    unlock(); put(lock()); put(lock()); unlock();
    /* an event the program makes itself: asked for, then calling back */
    e = sys_open(0xF4000001, 4, 0x2000, 0); put(sys_test(e)); sys_enable(e); put(sys_test(e));
    sys_deliver(0xF4000001, 4); put(sys_test(e)); put(sys_test(e));
    f = sys_open(0xF4000002, 4, 0x1000, back); sys_enable(f); sys_deliver(0xF4000002, 4); sys_deliver(0xF4000002, 4); put(called); called = 0;
    /* threads: 1, 2, 3 written by the other one */
    main_thread = (int)0xFF000000; other_thread = sys_openth(other, other_stack + 250, 0);
    for (i = 0; i < 3; i++) sys_changeth(other_thread);
    put(steps);
    /* pads and vertical blanks: an event to wait for, and a chain entry */
    link[0] = 0; link[1] = (u32)in_chain; link[2] = 0;
    sys_chain(1, link);
    sys_initpad(pads[0], 34, pads[1], 34); sys_startpad();
    g = sys_open(0xF2000003, 2, 0x2000, 0); sys_enable(g);
    for (i = 0; i < 3; i++) put(sys_wait(g));
    put(chained); put(pads[0][0] << 8 | pads[0][1]); put((pads[0][2] | pads[0][3] << 8) & 0xF);
    /* a timer that calls back while the program works */
    f = sys_open(0xF2000002, 2, 0x1000, back); sys_enable(f);
    sys_settimer(0xF2000002, 10000, 0x1100); sys_starttimer(0xF2000002);
    sys_wait(g); sys_wait(g); put(called > 80); put(called < 130);
    /* interrupts that come back at a place of the program's own */
    hook[1] = (u32)(hook_stack + 250);
    if (sys_setjmp(hook)) { hooked++; sys_return(); }
    hook[1] = (u32)(hook_stack + 250);
    sys_hook(hook);
    { u32 x = 0; while (hooked < 5) x++; put(x > 100); }
    end();
}
