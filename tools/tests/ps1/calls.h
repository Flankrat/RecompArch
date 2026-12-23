/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The console's system calls as C functions: name, table (A0, B0, C0) and number, from public documents. */
#ifndef CALLS_H
#define CALLS_H
#define CALL(name, table, n) int name(); __asm__(".text\n.globl " #name "\n" #name ":\n.set push\n.set noreorder\naddiu $10, $0, " #table "\njr $10\naddiu $9, $0, " #n "\n.set pop\n")
/* switches interrupts off (1: they were on) and on */
__asm__(".text\n.globl lock\nlock:\nli $4, 1\nsyscall\njr $31\n.globl unlock\nunlock:\nli $4, 2\nsyscall\njr $31\n");
int lock(void); void unlock(void);
#endif
