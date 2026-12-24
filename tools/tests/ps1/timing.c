/* SPDX-License-Identifier: GPL-3.0-or-later */
/* How long things take, in clock cycles, by timer 1 (which counts the clock): multiplying and dividing, code in and out of the
 * instruction cache, loads. The test compares compiled code with the core's interpreter. */
#include "console.h"
__asm__(".section .start,\"ax\",@progbits\n.globl _start\n_start:\nj main\nnop\n.text\n");
void on_interrupt(void) {}
#define KERNEL(name, body) extern u32 name(u32 turns, u32 a, u32 b); __asm__(".text\n.p2align 4\n.set push\n.set noreorder\n.globl " #name "\n" #name ":\n" body "\n.set pop\n");
#define LOOP(body) "1:\n" body "addiu $4, $4, -1\nbnez $4, 1b\nnop\njr $31\nnop"
#define TIMES4(x) x x x x
#define TIMES16(x) TIMES4(x) TIMES4(x) TIMES4(x) TIMES4(x)
#define TIMES256(x) TIMES16(x) TIMES16(x) TIMES16(x) TIMES16(x) TIMES16(x) TIMES16(x) TIMES16(x) TIMES16(x) TIMES16(x) TIMES16(x) TIMES16(x) TIMES16(x) TIMES16(x) TIMES16(x) TIMES16(x) TIMES16(x)
KERNEL(empty, LOOP(""))
KERNEL(mult_wait, LOOP("mult $5, $6\nmflo $2\n"))
KERNEL(mult_busy, LOOP("multu $5, $6\nnop\nnop\nnop\nnop\nmfhi $2\n"))
KERNEL(div_wait, LOOP("div $0, $5, $6\nmflo $2\n"))
KERNEL(load_use, LOOP("lw $2, 0($5)\nnop\naddu $3, $2, $2\n"))
KERNEL(load_later, LOOP("lw $2, 0($5)\nnop\nnop\nnop\nnop\nnop\nnop\naddu $3, $2, $2\n"))
KERNEL(load_run, LOOP("lw $2, 0($5)\nlw $3, 4($5)\nlw $8, 8($5)\nlw $9, 12($5)\nnop\n"))
KERNEL(store_run, LOOP("sw $2, 0($5)\nsw $3, 4($5)\nsw $8, 8($5)\nsw $9, 12($5)\n"))
/* what overlaps a device's answer lies in the next turn */
KERNEL(device_word, LOOP("lw $2, 0($5)\n"))
KERNEL(device_half, LOOP("nop\nlhu $2, 0($5)\n"))
KERNEL(device_byte, LOOP("nop\nnop\nlbu $2, 0($5)\n"))
KERNEL(scratch, LOOP("lw $2, 0($5)\nnop\naddu $3, $2, $2\nsw $3, 4($5)\n"))
/* 8 KB in a row: each turn all of it comes from memory again */
KERNEL(too_long, LOOP(TIMES256(TIMES4("addiu $2, $2, 1\n")) TIMES256(TIMES4("addiu $2, $2, 1\n"))))
/* two pieces 4 KB apart push each other out, a third doesn't */
KERNEL(pushed, "move $9, $31\n1: jal push_a\nnop\njal push_b\naddiu $4, $4, -1\nbnez $4, 1b\nnop\njr $9\nnop\n.p2align 12\n.space 2048\npush_a: jr $31\nnop\nnop\nnop\n.p2align 12\n.space 2048\npush_b: jr $31\nnop\nnop\nnop\n")
/* clearing a drawing list of 200 words holds the processor */
KERNEL(list_clear, "lui $8, 0x1F80\nli $9, 200\nlui $10, 0x1100\nori $10, $10, 2\n" LOOP("sw $5, 0x10E0($8)\nsw $9, 0x10E4($8)\nsw $10, 0x10E8($8)\nlw $2, 0($5)\nnop\naddu $3, $2, $2\n"))
/* calls of the console's system (B(0B): has an event happened?), also with a load, a multiplication or a division still under way */
#define CALLED(before) CALLED_THEN(before, "")
#define CALLED_THEN(before, after) "addiu $29, $29, -32\nsw $31, 28($29)\nsw $16, 24($29)\nsw $17, 20($29)\nmove $16, $4\nmove $17, $5\n1: move $4, $0\nli $9, 0x0B\n" before \
    "li $10, 0xB0\njalr $10\nnop\n" after "addiu $16, $16, -1\nbnez $16, 1b\nnop\nlw $31, 28($29)\nlw $16, 24($29)\nlw $17, 20($29)\njr $31\naddiu $29, $29, 32"
KERNEL(calls, CALLED(""))
KERNEL(calls_load, CALLED("lw $3, 0($17)\n"))
KERNEL(calls_mult, CALLED("li $3, 0x12345678\nmult $3, $3\n"))
KERNEL(calls_div, CALLED("div $0, $17, $9\n"))
KERNEL(calls_quotient, CALLED_THEN("div $0, $17, $9\n", "mflo $3\n"))
/* A device's answer is still on its way when the function that asked for it returns: what follows the call overlaps it. Once the read is
 * the last word of a cache line and the return begins the next (as LLVM 23 laid timers.c's read16() out), once it begins a line. */
#define READ_CALLED(leaf, body, after) "move $9, $31\n1: jal " leaf "\nnop\n" after "addiu $4, $4, -1\nbnez $4, 1b\nnop\njr $9\nnop\n.p2align 4\n" body
KERNEL(edge_read, READ_CALLED("edge_leaf", ".space 12\nedge_leaf: lhu $2, 0($5)\njr $31\nnop\n", ""))
KERNEL(mid_read, READ_CALLED("mid_leaf", "mid_leaf: lhu $2, 0($5)\njr $31\nnop\n", ""))
/* what follows names the register: at once, and as the second instruction */
KERNEL(used_read, READ_CALLED("used_leaf", "used_leaf: lhu $2, 0($5)\njr $31\nnop\n", "addu $3, $2, $2\n"))
KERNEL(second_read, READ_CALLED("second_leaf", "second_leaf: lhu $2, 0($5)\njr $31\nnop\n", "nop\naddu $3, $2, $2\n"))
/* The same from main memory, and a function that loads in the slot of its return: once with room after the call, once so that the
 * overlap goes on beyond the loop's jump */
KERNEL(memory_read, READ_CALLED("memory_leaf", "memory_leaf: lw $2, 0($5)\njr $31\nnop\n", TIMES4("nop\n")))
KERNEL(memory_beyond, READ_CALLED("beyond_leaf", "beyond_leaf: lw $2, 0($5)\njr $31\nnop\n", ""))
KERNEL(late, READ_CALLED("late_leaf", "late_leaf: jr $31\nlw $2, 0($5)\n", TIMES4("nop\n")))
KERNEL(late_beyond, READ_CALLED("late_leaf_2", "late_leaf_2: jr $31\nlw $2, 0($5)\n", ""))
/* a load just before short blocks with branches, taken and not; the register is named beyond them */
KERNEL(branches, LOOP("lw $2, 0($5)\nbeqz $0, 2f\nnop\nnop\n2: bnez $0, 3f\nnop\naddu $3, $2, $2\n3:\n"))
/* a function called through a pointer while an answer is on its way */
KERNEL(pointer_read, "move $9, $31\nla $8, pointer_leaf\n1: lhu $2, 0($5)\njalr $8\nnop\naddiu $4, $4, -1\nbnez $4, 1b\nnop\njr $9\nnop\n.p2align 4\npointer_leaf: addiu $3, $3, 1\naddiu $3, $3, 1\njr $31\nnop\n")
/* two words for the geometry chip (lwc2 $0, $1) while it is still busy with a command (RTPS) */
KERNEL(vertices, LOOP(".word 0xC8A00000\n.word 0xC8A10004\nnop\nnop\n.word 0x4A180001\n"))
/* the C compiler's own mixture */
static u32 mixture(u32 turns, u32 a, u32 b)
{
    static u32 v[64];
    u32 n, k, h = a;
    for (n = 0; n < turns; n++)
        for (k = 0; k < 64; k++) { v[k] += h * b + k; h = (h ^ v[(k * 7) & 63]) % 65521u; if (h & 1) h += v[k] >> 3; }
    return h;
}
static u32 memory[8], list[200];
static u32 time(u32 (*f)(u32, u32, u32), u32 turns, u32 a, u32 b)
{
    u32 t;
    f(turns > 2 ? 2 : turns, a, b); /* (into the cache) */
    R16(0x1F801114) = 0; R16(0x1F801110) = 0;
    f(turns, a, b);
    t = R16(0x1F801110);
    return t;
}
int main(void)
{
    RESULTS[0] = 0;
    too_long(1, 0, 0); /* (called by name: a function known only by a pointer isn't believed to be code when it goes on for
                          more than 1024 instructions without a jump, tools/mips/flow.py) */
    put(time(empty, 1000, 0, 0));
    put(time(mult_wait, 1000, 100, 7)); put(time(mult_wait, 1000, 100000, 7)); put(time(mult_wait, 1000, 0x12345678, 7)); put(time(mult_wait, 1000, (u32)-100, 7));
    put(time(mult_busy, 1000, 0x80000000u, 7)); put(time(div_wait, 1000, 100, 7));
    put(time(load_use, 1000, (u32)memory, 0)); put(time(load_later, 1000, (u32)memory, 0)); put(time(load_run, 1000, (u32)memory, 0)); put(time(store_run, 1000, (u32)memory, 0));
    put(time(scratch, 1000, 0x1F800000, 0));
    put(time(device_word, 1000, 0x1F801814, 0)); put(time(device_word, 1000, 0x1F801070, 0)); put(time(device_half, 1000, 0x1F801DAA, 0)); put(time(device_half, 1000, 0x1F801044, 0)); put(time(device_byte, 1000, 0x1F801800, 0));
    put(time(too_long, 4, 0, 0)); put(time(pushed, 500, 0, 0));
    put(time(mixture, 5, 12345, 6789));
    late(100, (u32)memory, 0);
    put(time(calls, 100, 0, 0)); put(time(calls, 200, 0, 0)); put(time(calls_load, 200, (u32)memory, 0)); put(time(calls_load, 200, 0x1F801814, 0)); put(time(calls_mult, 200, 0, 0)); put(time(calls_div, 200, 0, 0));
    R32(0x1F8010F0) |= 0x8000000;
    put(time(list_clear, 100, (u32)&list[199], 0));
    put(time(edge_read, 100, 0x1F801100, 0)); put(time(mid_read, 100, 0x1F801100, 0)); put(time(used_read, 100, 0x1F801100, 0)); put(time(second_read, 100, 0x1F801100, 0));
    put(time(pointer_read, 100, 0x1F801100, 0)); put(time(late, 100, 0x1F801100, 0)); put(time(late, 100, (u32)memory, 0)); put(time(memory_read, 100, (u32)memory, 0));
    put(time(memory_beyond, 100, (u32)memory, 0)); put(time(late_beyond, 100, 0x1F801100, 0));
    put(time(branches, 100, (u32)memory, 0)); put(time(branches, 100, 0x1F801100, 0)); put(time(vertices, 1000, (u32)memory, 0));
    /* the divider goes on during a call: its answer is there afterwards (37 cycles, were it to stand still) */
    put(time(calls_quotient, 200, 0, 0) - time(calls_div, 200, 0, 0) < 200 * 12);
    end();
}
