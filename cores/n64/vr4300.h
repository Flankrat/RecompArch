/* SPDX-License-Identifier: MIT */
/* vr4300.h: the state of the Nintendo 64's main processor (a VR4300, MIPS III, big-endian), its
 * exceptions and its way to memory.
 *
 * WHO USES IT
 * Three readers share this file, so they can take over from each other after any instruction:
 *   - a game's recompiled code (made by tools/n64/n64_recompile.py on the player's machine),
 *   - the interpreter for code that wasn't compiled (vr4300_interp.h),
 *   - later the console around the processor (timers, interrupts, TLB, cartridge).
 *
 * It includes no system headers: a game's library is built with nothing but the kit's clang.
 *
 * HOW COMPILED CODE RUNS
 * A compiled function is entered at `pc` and returns when the time slice (`budget`) is used up, when the
 * program goes somewhere else, or when an exception happened; `pc` then says where to go on. An interrupt or
 * the game's own thread switch is therefore only a change of `pc`: no host thread or fiber is needed for it.
 *
 * MEMORY
 * `ram` holds the console's memory in its own byte order (big-endian). KSEG0 and KSEG1, the two direct windows,
 * are handled here; everything else (hardware registers, cartridge, addresses that need the TLB) goes to `bus`. */
#ifndef RECOMPARCH_N64_VR4300_H
#define RECOMPARCH_N64_VR4300_H
#include <stdint.h>
#include <stddef.h>

#define N64_INLINE static inline __attribute__((always_inline, unused))
#define N64_NOINLINE static __attribute__((noinline, unused))
#define N64_LIKELY(x) __builtin_expect(!!(x), 1)
#define N64_UNLIKELY(x) __builtin_expect(!!(x), 0)

typedef struct N64Cpu N64Cpu;

/* The console around the processor. load / store return 0, or 1 after n64_fault(): the instruction then has no
 * effect and the exception is taken. `size` is 1, 2, 4 or 8; values are plain numbers (byte order is the
 * bus's business). The other calls are system control instructions the processor core doesn't keep itself. */
typedef struct N64Bus
{
    int (*load)(N64Cpu* s, uint64_t va, int size, uint64_t* out);
    int (*store)(N64Cpu* s, uint64_t va, int size, uint64_t value);
    uint64_t (*cop0_read)(N64Cpu* s, int reg);
    void (*cop0_write)(N64Cpu* s, int reg, uint64_t value);
    void (*tlb)(N64Cpu* s, uint32_t word);              /* TLBR, TLBWI, TLBWR, TLBP */
    int (*cache)(N64Cpu* s, int op, uint64_t va);       /* CACHE: returns 1 after a fault */
} N64Bus;

struct N64Cpu
{
    uint64_t r[32];      /* general registers; r[0] is always 0                                     */
    uint64_t hi, lo;
    uint64_t pc;         /* the next instruction (a 32-bit address, sign-extended)                  */
    int64_t budget;      /* processor cycles left in this time slice; compiled code leaves at 0     */
    uint32_t stop;       /* leave at the next block (an interrupt mask or some code changed)         */
    uint32_t need_interp;/* the interpreter must run from `pc` until the next block                 */
    uint64_t f[32];      /* floating-point registers, as bits                                       */
    uint32_t fcr31;      /* its control and status register                                         */
    uint32_t llbit;
    /* system control registers the processor itself acts on */
    uint32_t status, cause;
    uint64_t epc, error_epc, bad_vaddr;
    /* the exception an instruction just asked for (n64_fault), until n64_take_exception */
    uint32_t exc_code, exc_cop, exc_refill;
    uint64_t sink;       /* where a result for r[0] goes                                            */
    uint8_t* ram;
    uint32_t ram_size;   /* a multiple of 4096                                                      */
    uint8_t* code_lines; /* one byte per 32 bytes of ram (a cache line), or NULL: 1 = live compiled
                            code was made from it (code_table.h)                                    */
    uint32_t code_written;/* such a line was written to: look again before running compiled code    */
    const N64Bus* bus;
    void* host;
};

#define N64_ST_IE 0x00000001u
#define N64_ST_EXL 0x00000002u
#define N64_ST_ERL 0x00000004u
#define N64_ST_KSU 0x00000018u
#define N64_ST_BEV 0x00400000u
#define N64_ST_FR 0x04000000u
#define N64_ST_CU1 0x20000000u
#define N64_CAUSE_BD 0x80000000u

enum
{
    N64_EXC_INT = 0, N64_EXC_TLB_MOD = 1, N64_EXC_TLB_LOAD = 2, N64_EXC_TLB_STORE = 3, N64_EXC_ADDR_LOAD = 4,
    N64_EXC_ADDR_STORE = 5, N64_EXC_SYSCALL = 8, N64_EXC_BREAK = 9, N64_EXC_RESERVED = 10, N64_EXC_COP = 11,
    N64_EXC_OVERFLOW = 12, N64_EXC_TRAP = 13, N64_EXC_FP = 15
};

/* ---- exceptions ---- */
/* Asks for an exception; always returns 1, so an instruction can say `return n64_fault(...)`. */
N64_INLINE int n64_fault(N64Cpu* s, uint32_t code)
{
    s->exc_code = code;
    s->exc_cop = 0;
    s->exc_refill = 0;
    return 1;
}
N64_INLINE int n64_fault_cop(N64Cpu* s, uint32_t cop)
{
    n64_fault(s, N64_EXC_COP);
    s->exc_cop = cop;
    return 1;
}
N64_INLINE int n64_fault_addr(N64Cpu* s, uint32_t code, uint64_t va)
{
    s->bad_vaddr = va;
    return n64_fault(s, code);
}

/* Goes to the game's exception handler. `pc` is the instruction that caused it; `delay` says it stood in a
 * branch's delay slot (the handler then comes back to the branch). */
N64_NOINLINE void n64_take_exception(N64Cpu* s, uint64_t pc, int delay)
{
    uint32_t offset = 0x180;
    if (!(s->status & N64_ST_EXL))
    {
        if (s->exc_refill) offset = 0;
        s->epc = delay ? pc - 4 : pc;
        s->cause = delay ? s->cause | N64_CAUSE_BD : s->cause & ~N64_CAUSE_BD;
        s->status |= N64_ST_EXL;
    }
    s->cause = (s->cause & ~0x3000007Cu) | s->exc_code << 2 | s->exc_cop << 28;
    s->pc = (s->status & N64_ST_BEV ? 0xFFFFFFFFBFC00200ull : 0xFFFFFFFF80000000ull) + offset;
}
/* The same for compiled code, which hands over one number to keep its cold paths small: the instruction's address,
 * whether it is in a delay slot (bit 32), and the cycles of the block that weren't used (from bit 33). */
#define N64_FAULT_AT(pc, delay, left) ((uint64_t)(pc) | (uint64_t)(delay) << 32 | (uint64_t)(left) << 33)
N64_NOINLINE void n64_leave_fault(N64Cpu* s, uint64_t at)
{
    s->budget += (int64_t)(at >> 33);
    n64_take_exception(s, (uint64_t)(int64_t)(int32_t)(uint32_t)at, (int)(at >> 32 & 1));
}
N64_INLINE void n64_eret(N64Cpu* s)
{
    if (s->status & N64_ST_ERL) { s->pc = s->error_epc; s->status &= ~N64_ST_ERL; }
    else { s->pc = s->epc; s->status &= ~N64_ST_EXL; }
    s->llbit = 0;
}

/* In user or supervisor mode the 64-bit instructions don't exist; games run in kernel mode. Compiled code
 * checks once per block and hands the block to the interpreter when they don't. */
N64_INLINE int n64_kernel(const N64Cpu* s)
{
    return !(s->status & N64_ST_KSU) || (s->status & (N64_ST_EXL | N64_ST_ERL));
}

/* ---- memory ---- */
#define N64_BSWAP2(v) __builtin_bswap16(v)
#define N64_BSWAP4(v) __builtin_bswap32(v)
#define N64_BSWAP8(v) __builtin_bswap64(v)

/* Where a KSEG0 address (80000000 up, the cached window nearly all code uses) lies in ram: one comparison, since
 * everything below or above wraps to a big number. */
N64_INLINE uint64_t n64_kseg0(uint64_t va) { return va + 0x80000000ull; }

/* Everything else: KSEG1 (the same memory, uncached), the bus, and what isn't an address at all. */
N64_INLINE uint8_t* n64_direct(N64Cpu* s, uint64_t va, uint32_t size)
{
    uint32_t pa = (uint32_t)va & 0x1FFFFFFFu;
    return (va >> 30) == 0x3FFFFFFFEull && s->ram_size >= size && pa <= s->ram_size - size ? s->ram + pa : NULL;
}
N64_INLINE uint64_t n64_get(const uint8_t* p, int size)
{
    uint64_t v = 0;
    for (int i = 0; i < size; i++) v = v << 8 | p[i];
    return v;
}
N64_INLINE void n64_written(N64Cpu* s, uint64_t pa)
{
    if (s->code_lines && N64_UNLIKELY(s->code_lines[pa >> 5])) s->code_written = s->stop = 1;
}
N64_NOINLINE int n64_load_slow(N64Cpu* s, uint64_t va, int size, uint64_t* out)
{
    const uint8_t* p;
    if ((va & (uint64_t)(size - 1)) || (uint64_t)(int64_t)(int32_t)va != va) return n64_fault_addr(s, N64_EXC_ADDR_LOAD, va);
    if ((p = n64_direct(s, va, (uint32_t)size)) == NULL) return s->bus->load(s, va, size, out);
    *out = n64_get(p, size);
    return 0;
}
N64_NOINLINE int n64_store_slow(N64Cpu* s, uint64_t va, int size, uint64_t v)
{
    uint8_t* p;
    if ((va & (uint64_t)(size - 1)) || (uint64_t)(int64_t)(int32_t)va != va) return n64_fault_addr(s, N64_EXC_ADDR_STORE, va);
    if ((p = n64_direct(s, va, (uint32_t)size)) == NULL) return s->bus->store(s, va, size, v);
    for (int i = size; i--; v >>= 8) p[i] = (uint8_t)v;
    n64_written(s, (uint64_t)(p - s->ram));
    return 0;
}
#define N64_DEFINE_LOAD(name, bytes, utype, swap, ctype)                                                \
    N64_INLINE int name(N64Cpu* s, uint64_t va, uint64_t* out)                                          \
    {                                                                                                   \
        uint64_t at = n64_kseg0(va), v;                                                                 \
        if (N64_LIKELY(at < s->ram_size && !(at & (bytes - 1))))                                        \
        {                                                                                               \
            utype u;                                                                                    \
            __builtin_memcpy(&u, s->ram + at, bytes);                                                   \
            *out = (uint64_t)(int64_t)(ctype)swap(u);                                                   \
            return 0;                                                                                   \
        }                                                                                               \
        if (n64_load_slow(s, va, bytes, &v)) return 1;                                                  \
        *out = (uint64_t)(int64_t)(ctype)v;                                                             \
        return 0;                                                                                       \
    }
#define N64_SAME(v) (v)
N64_DEFINE_LOAD(n64_lb, 1, uint8_t, N64_SAME, int8_t)
N64_DEFINE_LOAD(n64_lbu, 1, uint8_t, N64_SAME, uint8_t)
N64_DEFINE_LOAD(n64_lh, 2, uint16_t, N64_BSWAP2, int16_t)
N64_DEFINE_LOAD(n64_lhu, 2, uint16_t, N64_BSWAP2, uint16_t)
N64_DEFINE_LOAD(n64_lw, 4, uint32_t, N64_BSWAP4, int32_t)
N64_DEFINE_LOAD(n64_lwu, 4, uint32_t, N64_BSWAP4, uint32_t)
N64_DEFINE_LOAD(n64_ld, 8, uint64_t, N64_BSWAP8, int64_t)

#define N64_DEFINE_STORE(name, bytes, utype, swap)                                                      \
    N64_INLINE int name(N64Cpu* s, uint64_t va, uint64_t value)                                         \
    {                                                                                                   \
        uint64_t at = n64_kseg0(va);                                                                    \
        if (N64_LIKELY(at < s->ram_size && !(at & (bytes - 1))))                                        \
        {                                                                                               \
            utype u = swap((utype)value);                                                               \
            __builtin_memcpy(s->ram + at, &u, bytes);                                                   \
            n64_written(s, at);                                                                         \
            return 0;                                                                                   \
        }                                                                                               \
        return n64_store_slow(s, va, bytes, (uint64_t)(utype)value);                                    \
    }
N64_DEFINE_STORE(n64_sb, 1, uint8_t, N64_SAME)
N64_DEFINE_STORE(n64_sh, 2, uint16_t, N64_BSWAP2)
N64_DEFINE_STORE(n64_sw, 4, uint32_t, N64_BSWAP4)
N64_DEFINE_STORE(n64_sd, 8, uint64_t, N64_BSWAP8)

#endif
