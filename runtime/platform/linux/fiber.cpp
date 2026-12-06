// SPDX-License-Identifier: GPL-2.0-only
// Guest thread fibers: a small context switch for x86-64 (System V ABI) and ARM64 (AAPCS64,
// Linux and Android). Only the callee-saved registers and the floating point control state
// need saving, because a switch is an ordinary function call for the code around it:
//   x86-64: rbp, rbx, r12-r15, MXCSR and the x87 control word
//   ARM64:  x19-x28, x29 (frame pointer), x30 (return address), d8-d15, FPCR
// ucontext would also work, but swapcontext makes a system call (signal mask) on every switch.
#include "../fiber.h"
#include "../../log.h"

#include <cstdint>
#include <sys/mman.h>
#include <unistd.h>

namespace
{
struct Fiber
{
    void* sp = nullptr;          // saved stack pointer while not running
    void* stack = nullptr;       // mapping (guard page first), null for a thread's fiber
    size_t mapped = 0;
    FiberProc fn = nullptr;
    void* arg = nullptr;
};

thread_local Fiber* t_current = nullptr;
}   // namespace

#if defined(__x86_64__)
// recomp_fiber_switch(void** saveSp, void* newSp): saves the current context on its stack,
// stores the stack pointer to *saveSp and resumes the context saved at newSp.
// recomp_fiber_start: first "return address" of a new fiber; r12 = entry, r13 = fiber.
asm(R"(
    .text
    .globl recomp_fiber_switch
    .type recomp_fiber_switch, @function
recomp_fiber_switch:
    .cfi_startproc
    pushq %rbp
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    subq $8, %rsp
    stmxcsr (%rsp)
    fnstcw 4(%rsp)
    movq %rsp, (%rdi)
    movq %rsi, %rsp
    ldmxcsr (%rsp)
    fldcw 4(%rsp)
    addq $8, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    popq %rbp
    ret
    .cfi_endproc
    .size recomp_fiber_switch, .-recomp_fiber_switch

    .globl recomp_fiber_start
    .type recomp_fiber_start, @function
recomp_fiber_start:
    .cfi_startproc
    .cfi_undefined rip
    movq %r13, %rdi
    callq *%r12
    ud2
    .cfi_endproc
    .size recomp_fiber_start, .-recomp_fiber_start
)");

#elif defined(__aarch64__)
// recomp_fiber_switch(void** saveSp, void* newSp): saves the current context on its stack,
// stores the stack pointer to *saveSp and resumes the context saved at newSp.
// recomp_fiber_start: first "return address" of a new fiber; x19 = entry, x20 = fiber.
// Frame (176 bytes, keeps sp 16-byte aligned): x19-x30 at 0-95, d8-d15 at 96-159, FPCR at 160.
asm(R"(
    .text
    .globl recomp_fiber_switch
    .type recomp_fiber_switch, %function
recomp_fiber_switch:
    .cfi_startproc
    sub sp, sp, #176
    stp x19, x20, [sp, #0]
    stp x21, x22, [sp, #16]
    stp x23, x24, [sp, #32]
    stp x25, x26, [sp, #48]
    stp x27, x28, [sp, #64]
    stp x29, x30, [sp, #80]
    stp d8, d9, [sp, #96]
    stp d10, d11, [sp, #112]
    stp d12, d13, [sp, #128]
    stp d14, d15, [sp, #144]
    mrs x9, fpcr
    str x9, [sp, #160]
    mov x9, sp
    str x9, [x0]
    mov sp, x1
    ldr x9, [sp, #160]
    msr fpcr, x9
    ldp x19, x20, [sp, #0]
    ldp x21, x22, [sp, #16]
    ldp x23, x24, [sp, #32]
    ldp x25, x26, [sp, #48]
    ldp x27, x28, [sp, #64]
    ldp x29, x30, [sp, #80]
    ldp d8, d9, [sp, #96]
    ldp d10, d11, [sp, #112]
    ldp d12, d13, [sp, #128]
    ldp d14, d15, [sp, #144]
    add sp, sp, #176
    ret
    .cfi_endproc
    .size recomp_fiber_switch, .-recomp_fiber_switch

    .globl recomp_fiber_start
    .type recomp_fiber_start, %function
recomp_fiber_start:
    .cfi_startproc
    .cfi_undefined x30
    mov x0, x20
    blr x19
    brk #0
    .cfi_endproc
    .size recomp_fiber_start, .-recomp_fiber_start
)");

#else
#error "guest thread fibers: no context switch for this CPU (x86-64 and ARM64 only)"
#endif

extern "C" void recomp_fiber_switch(void** saveSp, void* newSp);
extern "C" void recomp_fiber_start();

static void FiberEntry(Fiber* f)
{
    f->fn(f->arg);
    FATAL("a guest thread fiber returned");
}

void* Fiber_FromThread()
{
    if (!t_current) t_current = new Fiber();
    return t_current;
}

void* Fiber_Create(size_t stackSize, FiberProc fn, void* arg)
{
    size_t page = (size_t)sysconf(_SC_PAGESIZE);
    size_t size = (stackSize + page - 1) / page * page + page;
    // reserved, committed as it is touched (like the Windows fiber stacks)
    void* m = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_STACK, -1, 0);
    if (m == MAP_FAILED) return nullptr;
    mprotect(m, page, PROT_NONE);   // guard page: overflowing the stack faults
    Fiber* f = new Fiber();
    f->stack = m;
    f->mapped = size;
    f->fn = fn;
    f->arg = arg;
#if defined(__x86_64__)
    // initial frame as recomp_fiber_switch leaves it: control word slot, r15..rbp, return
    uintptr_t top = ((uintptr_t)m + size) & ~(uintptr_t)15;
    uint64_t* sp = (uint64_t*)top;
    *--sp = (uint64_t)&recomp_fiber_start;   // popped by ret: recomp_fiber_start runs with rsp = top (aligned)
    *--sp = 0;                          // rbp
    *--sp = 0;                          // rbx
    *--sp = (uint64_t)&FiberEntry;      // r12
    *--sp = (uint64_t)f;                // r13
    *--sp = 0;                          // r14
    *--sp = 0;                          // r15
    uint32_t mxcsr;
    uint16_t fcw;
    asm volatile("stmxcsr %0" : "=m"(mxcsr));
    asm volatile("fnstcw %0" : "=m"(fcw));
    *--sp = (uint64_t)mxcsr | ((uint64_t)fcw << 32);
#else
    // initial frame as recomp_fiber_switch leaves it (see the frame layout above): ret goes to
    // x30 = recomp_fiber_start with x19 = FiberEntry, x20 = the fiber; the current FPCR
    uintptr_t top = ((uintptr_t)m + size) & ~(uintptr_t)15;
    uint64_t* sp = (uint64_t*)(top - 176);
    for (int i = 0; i < 22; i++) sp[i] = 0;
    sp[0] = (uint64_t)&FiberEntry;        // x19
    sp[1] = (uint64_t)f;                  // x20
    sp[11] = (uint64_t)&recomp_fiber_start;  // x30: where ret goes
    uint64_t fpcr;
    asm volatile("mrs %0, fpcr" : "=r"(fpcr));
    sp[20] = fpcr;
#endif
    f->sp = sp;
    return f;
}

void Fiber_Switch(void* to)
{
    Fiber* self = t_current;
    Fiber* target = (Fiber*)to;
    if (target == self) return;
    t_current = target;
    recomp_fiber_switch(&self->sp, target->sp);
    t_current = self;
}

void Fiber_Delete(void* fiber)
{
    Fiber* f = (Fiber*)fiber;
    if (f->stack) munmap(f->stack, f->mapped);
    delete f;
}
