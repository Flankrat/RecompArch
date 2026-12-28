// SPDX-License-Identifier: GPL-3.0-or-later
//
// Cooperative fibers for Linux, Android and macOS on x86-64 and AArch64 (the interface is ../fiber.h).
// The guest thread scheduler switches between fibers very often, so the switch is a few lines of
// assembly that store and load only the registers the calling convention tells a callee to keep.
// swapcontext() is not used: it saves and restores the signal mask with a system call on every
// switch, and it saves far more state than a plain function call has to preserve.
//
// A switch works like this: the fiber being left pushes the callee-saved registers and the
// floating point control state onto its stack, always as a block of the same size, and stores
// the resulting stack pointer in its Fiber. The switch then takes the stack pointer saved by the
// fiber being resumed and pops that fiber's block off its stack. So the top of every fiber that
// is not running is always such a block. A fiber that has never run gets one built in advance,
// with recomp_fiber_start as its return address; that trampoline then calls FiberEntry(f).
#include "../fiber.h"
#include "../../log.h"

#include <cstdint>
#include <sys/mman.h>
#include <unistd.h>

namespace
{
// Everything the switch needs to know about one fiber.
struct Fiber
{
    void* sp = nullptr;        // stack pointer saved by recomp_fiber_switch while it is not running
    void* stack = nullptr;     // base of the mmap'd stack (null for a thread's own fiber)
    size_t stackBytes = 0;     // size of that mapping, guard page included
    FiberProc fn = nullptr;    // function the fiber runs
    void* arg = nullptr;       // its argument
};

}  // namespace
// The fiber that is running on this thread (null until Fiber_FromThread is called).
static thread_local Fiber* t_runningFiber = nullptr;
// The thread itself as a fiber: it lives exactly as long as the thread
static thread_local Fiber t_threadFiber;

// recomp_fiber_switch(void** saveSp, void* newSp) and the trampoline recomp_fiber_start.
//
// The saved frame has the same layout on every fiber, so the unwind info written for the first
// half of the switch (the saves, on the old stack) stays correct for the second half (the loads,
// on the new stack): a debugger stopped after the stack pointer was swapped sees the new fiber's
// frame, described by the same rules.
//
// recomp_fiber_start is entered by the switch's return instruction. Its unwind info marks the
// return address as undefined, which tells an unwinder that the call chain ends there. Its FDE
// begins one instruction (a nop) before the symbol: an unwinder looks up "return address - 1" to
// find the calling instruction, and for a fiber that has not started yet the return address is
// the symbol itself, so that lookup lands on the nop and still finds the trampoline's rules.
#if defined(__x86_64__)
// x86-64 frame, from the saved stack pointer upwards (64 bytes, plus the return address):
//   +0  MXCSR (4 bytes), +4 x87 control word (2 bytes), 2 bytes unused
//   +8  r15   +16 r14   +24 r13   +32 r12   +40 rbx   +48 rbp   +56 return address
// A new fiber's frame carries the record f in rbx and FiberEntry's address in r12.
asm(R"(
    .pushsection .text
    .p2align 4
    .globl recomp_fiber_switch
    .type recomp_fiber_switch, @function
recomp_fiber_switch:
    .cfi_startproc
    # Landing pad for calls through a register (a PLT) when built with indirect branch tracking;
    # a no-op on CPUs without it.
    endbr64
    # Save the six callee-saved general registers on the running fiber's stack.
    pushq %rbp
    .cfi_adjust_cfa_offset 8
    .cfi_offset %rbp, -16
    pushq %rbx
    .cfi_adjust_cfa_offset 8
    .cfi_offset %rbx, -24
    pushq %r12
    .cfi_adjust_cfa_offset 8
    .cfi_offset %r12, -32
    pushq %r13
    .cfi_adjust_cfa_offset 8
    .cfi_offset %r13, -40
    pushq %r14
    .cfi_adjust_cfa_offset 8
    .cfi_offset %r14, -48
    pushq %r15
    .cfi_adjust_cfa_offset 8
    .cfi_offset %r15, -56
    # One more slot for the floating-point control state (SSE MXCSR and the x87 control word).
    subq $8, %rsp
    .cfi_adjust_cfa_offset 8
    stmxcsr (%rsp)
    fnstcw 4(%rsp)
    # Publish where this fiber can be resumed, then move onto the other fiber's stack.
    movq %rsp, (%rdi)
    movq %rsi, %rsp
    # From here on the frame is the other fiber's; it has the same layout, so the rules above hold.
    ldmxcsr (%rsp)
    fldcw 4(%rsp)
    addq $8, %rsp
    .cfi_adjust_cfa_offset -8
    popq %r15
    .cfi_adjust_cfa_offset -8
    .cfi_restore %r15
    popq %r14
    .cfi_adjust_cfa_offset -8
    .cfi_restore %r14
    popq %r13
    .cfi_adjust_cfa_offset -8
    .cfi_restore %r13
    popq %r12
    .cfi_adjust_cfa_offset -8
    .cfi_restore %r12
    popq %rbx
    .cfi_adjust_cfa_offset -8
    .cfi_restore %rbx
    popq %rbp
    .cfi_adjust_cfa_offset -8
    .cfi_restore %rbp
    # Returns into the other fiber's Fiber_Switch, or into recomp_fiber_start for a new fiber.
    ret
    .cfi_endproc
    .size recomp_fiber_switch, .-recomp_fiber_switch

    .p2align 4
    .type recomp_fiber_start, @function
    .cfi_startproc
    # No caller above this frame: the call chain ends here.
    .cfi_undefined %rip
    # Padding that belongs to this FDE (see above); never executed.
    nop
    .globl recomp_fiber_start
recomp_fiber_start:
    # The switch's ret left rsp 16-byte aligned, as a call instruction requires.
    movq %rbx, %rdi
    callq *%r12
    # FiberEntry must never come back.
    ud2
    .cfi_endproc
    .size recomp_fiber_start, .-recomp_fiber_start
    .popsection
)");
#elif defined(__aarch64__)
// AArch64 frame, from the saved stack pointer upwards (176 bytes, sp stays 16-byte aligned):
//   +0 x29  +8 x30 (return address)  +16..+88 x19-x28  +96..+152 d8-d15  +160 FPCR  +168 unused
// A new fiber's frame carries the record f in x19 and FiberEntry's address in x20.
// The code is the same on macOS; only the directives around it differ: C names start with an
// underscore in Apple's object format, and it has no .type / .size.
#ifdef __APPLE__
#define FIBER_SECTION ".section __TEXT,__text,regular,pure_instructions\n"
#define FIBER_NAME(n) "_" #n
#define FIBER_TYPE(n)
#define FIBER_SIZE(n)
#define FIBER_SECTION_END
// (Apple's format wants a function's unwind rules to begin at its name, so the padding described
// above, which only serves an unwinder looking at a fiber that never ran, can't come before it)
#define FIBER_START_BEFORE_RULES ".globl _recomp_fiber_start\n_recomp_fiber_start:\n"
#define FIBER_START_AFTER_PADDING
#else
#define FIBER_SECTION ".pushsection .text\n"
#define FIBER_NAME(n) #n
#define FIBER_TYPE(n) ".type " #n ", %function\n"
#define FIBER_SIZE(n) ".size " #n ", .-" #n "\n"
#define FIBER_SECTION_END ".popsection\n"
#define FIBER_START_BEFORE_RULES
#define FIBER_START_AFTER_PADDING ".globl recomp_fiber_start\nrecomp_fiber_start:\n"
#endif
asm(FIBER_SECTION
    ".p2align 4\n"
    ".globl " FIBER_NAME(recomp_fiber_switch) "\n"
    FIBER_TYPE(recomp_fiber_switch)
    FIBER_NAME(recomp_fiber_switch) ":\n"
    R"(
    .cfi_startproc
    // "bti c": a landing pad for calls through a register (a PLT), needed when the code is built
    // with branch target identification; on cores without it this is a no-op.
    hint #34
    // Allocate the frame and save the frame pointer and the return address at its bottom.
    stp x29, x30, [sp, #-176]!
    .cfi_def_cfa_offset 176
    .cfi_offset x29, -176
    .cfi_offset x30, -168
    // The other callee-saved general registers.
    stp x19, x20, [sp, #16]
    .cfi_offset x19, -160
    .cfi_offset x20, -152
    stp x21, x22, [sp, #32]
    .cfi_offset x21, -144
    .cfi_offset x22, -136
    stp x23, x24, [sp, #48]
    .cfi_offset x23, -128
    .cfi_offset x24, -120
    stp x25, x26, [sp, #64]
    .cfi_offset x25, -112
    .cfi_offset x26, -104
    stp x27, x28, [sp, #80]
    .cfi_offset x27, -96
    .cfi_offset x28, -88
    // The low halves of v8-v15, which are all AAPCS64 asks a callee to keep.
    stp d8, d9, [sp, #96]
    .cfi_offset d8, -80
    .cfi_offset d9, -72
    stp d10, d11, [sp, #112]
    .cfi_offset d10, -64
    .cfi_offset d11, -56
    stp d12, d13, [sp, #128]
    .cfi_offset d12, -48
    .cfi_offset d13, -40
    stp d14, d15, [sp, #144]
    .cfi_offset d14, -32
    .cfi_offset d15, -24
    // Floating-point control register (rounding mode, flush-to-zero, trap enables).
    mrs x9, fpcr
    str x9, [sp, #160]
    // Publish where this fiber can be resumed, then move onto the other fiber's stack.
    mov x10, sp
    str x10, [x0]
    mov sp, x1
    // From here on the frame is the other fiber's; it has the same layout, so the rules above hold.
    // Writing FPCR can be slow on some cores, so it is skipped when both fibers use the same value.
    ldr x11, [sp, #160]
    cmp x9, x11
    b.eq 1f
    msr fpcr, x11
1:
    ldp d14, d15, [sp, #144]
    .cfi_restore d14
    .cfi_restore d15
    ldp d12, d13, [sp, #128]
    .cfi_restore d12
    .cfi_restore d13
    ldp d10, d11, [sp, #112]
    .cfi_restore d10
    .cfi_restore d11
    ldp d8, d9, [sp, #96]
    .cfi_restore d8
    .cfi_restore d9
    ldp x27, x28, [sp, #80]
    .cfi_restore x27
    .cfi_restore x28
    ldp x25, x26, [sp, #64]
    .cfi_restore x25
    .cfi_restore x26
    ldp x23, x24, [sp, #48]
    .cfi_restore x23
    .cfi_restore x24
    ldp x21, x22, [sp, #32]
    .cfi_restore x21
    .cfi_restore x22
    ldp x19, x20, [sp, #16]
    .cfi_restore x19
    .cfi_restore x20
    ldp x29, x30, [sp], #176
    .cfi_def_cfa_offset 0
    .cfi_restore x29
    .cfi_restore x30
    // Returns into the other fiber's Fiber_Switch, or into recomp_fiber_start for a new fiber.
    ret
    .cfi_endproc
)" FIBER_SIZE(recomp_fiber_switch)
    ".p2align 4\n"
    FIBER_TYPE(recomp_fiber_start) FIBER_START_BEFORE_RULES
    R"(
    .cfi_startproc
    // No caller above this frame: the call chain ends here.
    .cfi_undefined x30
    // Padding that belongs to this FDE (see above); never executed.
    nop
)" FIBER_START_AFTER_PADDING
    R"(
    // sp is the 16-byte aligned stack top the frame was built below.
    mov x0, x19
    blr x20
    // FiberEntry must never come back.
    brk #0xf1
    .cfi_endproc
)" FIBER_SIZE(recomp_fiber_start) FIBER_SECTION_END);
#else
#error "fiber.cpp has a fiber switch only for x86-64 and AArch64; this CPU needs its own"
#endif

extern "C" void recomp_fiber_switch(void** saveSp, void* newSp);
extern "C" void recomp_fiber_start();

namespace
{
// Where a new fiber's trampoline lands: runs the fiber's function, which must never return.
void FiberEntry(Fiber* f)
{
    f->fn(f->arg);
    FATAL("A fiber's function returned; fibers have to switch away instead of returning");
}
}  // namespace

void* Fiber_FromThread()
{
    // The thread itself becomes a fiber without a stack of its own; repeat calls reuse it.
    if (!t_runningFiber) t_runningFiber = &t_threadFiber;
    return t_runningFiber;
}

void* Fiber_Create(size_t stackSize, FiberProc fn, void* arg)
{
    // Whole pages, plus one more at the bottom as the guard page.
    const size_t page = (size_t)sysconf(_SC_PAGESIZE);
    const size_t bytes = (stackSize + page - 1) / page * page + page;
    // Reserve only: pages get real memory when they are first touched.
#ifdef MAP_STACK
    constexpr int kStackFlag = MAP_STACK;
#else
    constexpr int kStackFlag = 0;   // (macOS has no such flag, and needs none)
#endif
    void* mem = mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | kStackFlag, -1, 0);
    if (mem == MAP_FAILED) return nullptr;
    // The lowest page traps, so a stack overflow faults instead of writing past the stack.
    mprotect(mem, page, PROT_NONE);

    Fiber* f = new Fiber();
    f->stack = mem;
    f->stackBytes = bytes;
    f->fn = fn;
    f->arg = arg;

    // Highest usable address, rounded down to 16 bytes.
    uintptr_t top = ((uintptr_t)mem + bytes) & ~(uintptr_t)15;
    // Build the frame the first recomp_fiber_switch to this fiber will load, exactly as if the
    // fiber had switched away at the very start of recomp_fiber_start.
#if defined(__x86_64__)
    // 64-byte frame + return address + 8 spare bytes: after the switch's ret, rsp is top - 16,
    // which is 16-byte aligned, so the trampoline's call sees the alignment the psABI requires.
    uint64_t* frame = (uint64_t*)(top - 80);
    for (int i = 0; i < 10; i++) frame[i] = 0;
    // The new fiber inherits the creator's floating-point control state. MXCSR's six sticky
    // exception flags (bits 0-5) are status, not control, so the new fiber starts with them clear.
    uint32_t mxcsr;
    uint16_t x87cw;
    asm volatile("stmxcsr %0" : "=m"(mxcsr));
    asm volatile("fnstcw %0" : "=m"(x87cw));
    frame[0] = (uint64_t)(mxcsr & ~0x3Fu) | ((uint64_t)x87cw << 32);
    frame[4] = (uint64_t)(uintptr_t)&FiberEntry;          // r12: what the trampoline calls
    frame[5] = (uint64_t)(uintptr_t)f;                    // rbx: its argument
    frame[6] = 0;                                         // rbp: ends frame-pointer walks
    frame[7] = (uint64_t)(uintptr_t)&recomp_fiber_start;  // where the switch returns to
#elif defined(__aarch64__)
    // 176-byte frame directly below top: after the switch pops it, sp is top, 16-byte aligned.
    uint64_t* frame = (uint64_t*)(top - 176);
    for (int i = 0; i < 22; i++) frame[i] = 0;
    // The new fiber inherits the creator's floating-point control register.
    uint64_t fpcr;
    asm volatile("mrs %0, fpcr" : "=r"(fpcr));
    frame[0] = 0;                                         // x29: ends frame-pointer walks
    frame[1] = (uint64_t)(uintptr_t)&recomp_fiber_start;  // x30: where the switch returns to
    frame[2] = (uint64_t)(uintptr_t)f;                    // x19: FiberEntry's argument
    frame[3] = (uint64_t)(uintptr_t)&FiberEntry;          // x20: what the trampoline calls
    frame[20] = fpcr;
#endif
    f->sp = frame;
    return f;
}

void Fiber_Switch(void* target)
{
    Fiber* to = (Fiber*)target;
    Fiber* self = t_runningFiber;
    if (to == self) return;   // already running
    t_runningFiber = to;
    // Saves our registers into self->sp and continues `to`; returns once someone switches back.
    // Whoever does has set t_runningFiber to self. It is not set again here: that may be another host
    // thread than the one we left (Wii U threads move between cores), and the compiler keeps the address
    // of this thread's t_runningFiber across the call, so it would change the old thread's.
    recomp_fiber_switch(&self->sp, to->sp);
}

void Fiber_Delete(void* fiber)
{
    Fiber* f = (Fiber*)fiber;
    // A thread's own fiber has no mapping and goes with its thread; a created one gives its stack back.
    if (!f || !f->stack) return;
    munmap(f->stack, f->stackBytes);
    delete f;
}
