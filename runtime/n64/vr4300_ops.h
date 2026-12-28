/* SPDX-License-Identifier: GPL-3.0-or-later
 * The VR4300 in C: its registers and what each instruction does. Used by the code tools/mips/n64_emit.py writes
 * and by the interpreter it makes from the same instruction table (tools/mips/vr4300.py).
 *
 * op_NAME(c, w): instruction word w on processor c. In translated code w is a constant, so the compiler leaves
 * only the calculation. 0: done. 1: an exception; nothing of the instruction has happened, c->x says what, and the
 * caller, who knows the address, calls n64_raise. Section numbers: NEC's VR4300 User's Manual, U10504EJ7V0UM00.
 * What the manual leaves open is as in tools/mips/vr4300_model.py, which was compared with the emulator ares.
 *
 * Not here, as in the model: time (Count and Random stand still unless the console moves them, which it can do from
 * cop0_read and cop0_write: vr4300_run.h), the caches' contents,
 * WatchLo, coprocessor 2 when Status allows it. User and supervisor mode are always interpreted
 * (vr4300_run.h): only the interpreter is compiled with N64_MODES, so translated code doesn't pay for the question. */
#ifndef N64_VR4300_OPS_H
#define N64_VR4300_OPS_H
#include <stdint.h>
#include <string.h>

typedef unsigned __int128 n64_u128;
typedef __int128 n64_s128;

enum { X_MOD = 1, X_TLBL, X_TLBS, X_ADEL, X_ADES, X_SYS = 8, X_BP, X_RI, X_CPU, X_OV, X_TR, X_FPE = 15 };
enum { C0_INDEX, C0_RANDOM, C0_LO0, C0_LO1, C0_CONTEXT, C0_PAGEMASK, C0_WIRED, C0_BADVADDR = 8, C0_COUNT, C0_ENTRYHI,
       C0_COMPARE, C0_STATUS, C0_CAUSE, C0_EPC, C0_PRID, C0_LLADDR = 17, C0_XCONTEXT = 20, C0_ERROREPC = 30 };

typedef struct N64Cpu {
    uint64_t r[32], f[32], hi, lo, pc;
    uint64_t branch;                        /* where to go after the delay slot, when in_branch */
    uint64_t cop0[32];
    uint64_t tlb[32][4];                    /* PageMask, EntryHi, EntryLo0, EntryLo1 */
    int64_t budget, held;                   /* instructions until it has to stop; what n64_stop put aside */
    int64_t ran, asked;                     /* for n64_now: done by n64_run before this call; what this one has to do, else 0 */
    uint64_t x_bad;                         /* the exception on its way: address, code, coprocessor, vector */
    uint32_t x_code, x_cop, x_vector, x_has_bad;
    uint32_t fcr31, ll, in_branch, raised;  /* raised: counts the exceptions */
    uint32_t last;                          /* the last one: code | coprocessor << 8 | in a delay slot << 16 */
    uint32_t stop;                          /* n64_stop was called */
    uint32_t ahead;                         /* instructions counted already that come after the one at work (for n64_now) */
    uint32_t code_changed;                  /* set when other code may be at an address now: compiled code is checked again */
    uint64_t interpreted;                   /* how many instructions n64_run had to interpret so far */
    uint8_t* ram;
    uint64_t ram_size;
    /* everything outside RAM, by physical address: 0 when nothing is there (an address error here). Above 1FFFFFFF only
     * with 64-bit addressing, which reaches all 32 bits, or with Status bit ERL, which makes 0 to 7FFFFFFF physical */
    int (*io_read)(struct N64Cpu*, uint32_t, int, uint64_t*);
    int (*io_write)(struct N64Cpu*, uint32_t, int, uint64_t);
    /* time and what else the console has to do with coprocessor 0; may be empty. cop0_read: Count or Random is about to
     * be read (Random also by TLBWR); put its present value into cop0[n]. cop0_write: the program has written cop0[n] */
    void (*cop0_read)(struct N64Cpu*, unsigned n);
    void (*cop0_write)(struct N64Cpu*, unsigned n);
    void* user;
} N64Cpu;

#define N64_OP static inline __attribute__((unused)) int
#define N64_FN static inline __attribute__((unused))
#define N64_RARE static __attribute__((unused, noinline))
#define N64_UNLIKELY(x) __builtin_expect(!!(x), 0)
#define RS(w) ((w) >> 21 & 31)
#define RT(w) ((w) >> 16 & 31)
#define RD(w) ((w) >> 11 & 31)
#define SA(w) ((w) >> 6 & 31)
#define IMM(w) ((int64_t)(int16_t)(w))
#define SX(v) ((uint64_t)(int64_t)(int32_t)(uint32_t)(v))

/* 5.2: 0 kernel, 1 supervisor, 2 user */
N64_FN unsigned n64_mode(const N64Cpu* c)
{
    uint64_t st = c->cop0[C0_STATUS];
    return st & 6 ? 0 : (st >> 3 & 3) > 1 ? 2 : st >> 3 & 1;
}
/* 6.3.5: whether the mode at work has 64-bit addresses: Status bit KX (7), SX (6) or UX (5) */
N64_FN int n64_long_addresses(const N64Cpu* c) { return c->cop0[C0_STATUS] >> (7 - n64_mode(c)) & 1; }
/* 6.4.8: whether the space an address belongs to is a 64-bit one, which decides on a miss's vector: the user's by UX and the
 * supervisor's by SX, whoever asks; the highest one (bits 63..62 = 3) is the kernel's, or the supervisor's own part of it */
N64_FN int n64_long_space(const N64Cpu* c, uint64_t a)
{
    return a >> 62 == 3 ? n64_long_addresses(c) : c->cop0[C0_STATUS] >> (a >> 62 ? 6 : 5) & 1;
}
N64_FN void n64_put(N64Cpu* c, unsigned n, uint64_t v) { if (n) c->r[n] = v; }
N64_RARE int n64_x(N64Cpu* c, unsigned code) { c->x_code = code; c->x_cop = 0; c->x_vector = 0x180; c->x_has_bad = 0; return 1; }
N64_RARE int n64_bad(N64Cpu* c, unsigned code, uint64_t a) { n64_x(c, code); c->x_bad = a; c->x_has_bad = 1; return 1; }

/* 6.1, 6.3: where the program was, why, and on to the handler */
N64_RARE void n64_raise(N64Cpu* c, uint64_t pc, unsigned in_slot)
{
    uint64_t* k = c->cop0;
    uint32_t vector = c->x_vector;
    if (!(k[C0_STATUS] & 2)) {
        k[C0_EPC] = in_slot ? pc - 4 : pc;
        k[C0_CAUSE] = (k[C0_CAUSE] & 0x7FFFFFFF) | (uint64_t)in_slot << 31;
    } else vector = 0x180;
    k[C0_CAUSE] = (k[C0_CAUSE] & ~0x3000007Cull) | c->x_code << 2 | c->x_cop << 28;
    if (c->x_has_bad) k[C0_BADVADDR] = c->x_bad;
    k[C0_STATUS] |= 2;
    c->in_branch = 0;
    c->ahead = 0;
    c->raised++;
    c->last = c->x_code | c->x_cop << 8 | in_slot << 16;
    c->pc = SX(k[C0_STATUS] >> 22 & 1 ? 0xBFC00200u : 0x80000000u) + vector;
}

/* 6.3: an interrupt that is waiting and allowed, taken before the instruction at pc. 1 when it was. */
N64_FN int n64_interrupt(N64Cpu* c)
{
    uint64_t st = c->cop0[C0_STATUS];
    if ((st & 7) != 1 || !(st & c->cop0[C0_CAUSE] & 0xFF00) || c->in_branch) return 0;
    n64_x(c, 0);
    n64_raise(c, c->pc, 0);
    return 1;
}

/* ---- memory (chapter 5) ---- */
N64_RARE int n64_tlb_miss(N64Cpu* c, unsigned code, uint64_t a, unsigned vector)
{
    c->cop0[C0_ENTRYHI] = (a & 0xC00000FFFFFFE000ull) | (c->cop0[C0_ENTRYHI] & 0xFF);
    c->cop0[C0_CONTEXT] = (c->cop0[C0_CONTEXT] & ~0x7FFFFFull) | (a >> 9 & 0x7FFFF0);
    if (n64_long_addresses(c) || n64_long_space(c, a))      /* its fields: address bits 63..62, then 39..13 */
        c->cop0[C0_XCONTEXT] = (c->cop0[C0_XCONTEXT] & ~0x1FFFFFFFFull) | (a >> 62) << 31 | (a >> 9 & 0x7FFFFFF0);
    n64_bad(c, code, a);
    c->x_vector = vector;
    return 1;
}
/* 5.4.9: with 64-bit addresses their two highest bits and bits 39..32 have to be the entry's too. `wide` is a constant where
 * this is used, so that programs without them don't pay for the question at each of the 32 entries. */
static inline __attribute__((always_inline)) int n64_look_up(N64Cpu* c, uint64_t a, int store, uint32_t* phys, const int wide)
{
    uint32_t low = (uint32_t)a;
#ifdef N64_NO_TLB                           /* (the set-up of the instructions measured in ares) */
    return n64_bad(c, store ? X_ADES : X_ADEL, a);
#endif
    for (int n = 0; n < 32; n++) {
        const uint64_t *e = c->tlb[n], pages = e[0] | 0x1FFF, size = (pages + 1) >> 1;
        if (((wide ? (a ^ e[1]) & 0xC00000FFFFFFFFFFull : (low ^ e[1]) & 0xFFFFFFFFull) & ~pages) || !((e[2] & e[3] & 1) || (e[1] & 0xFF) == (c->cop0[C0_ENTRYHI] & 0xFF)))
            continue;
        uint64_t lo = low & size ? e[3] : e[2];
        if (!(lo & 2)) return n64_tlb_miss(c, store ? X_TLBS : X_TLBL, a, 0x180);
        if (store && !(lo & 4)) return n64_tlb_miss(c, X_MOD, a, 0x180);
        *phys = (uint32_t)((lo >> 6 << 12 & (0 - size)) | (low & (size - 1))) & 0x1FFFFFFF;
        return 0;
    }
    return n64_tlb_miss(c, store ? X_TLBS : X_TLBL, a, n64_long_space(c, a) ? 0x80 : 0);
}
N64_RARE int n64_mapped_long(N64Cpu* c, uint64_t a, int store, uint32_t* phys) { return n64_look_up(c, a, store, phys, 1); }
N64_RARE int n64_mapped(N64Cpu* c, uint64_t a, int store, uint32_t* phys)
{
#ifndef N64_NO_TLB
    if (N64_UNLIKELY(c->cop0[C0_STATUS] & 0xE4)) {
        if ((c->cop0[C0_STATUS] & 4) && !(a >> 31)) { *phys = (uint32_t)a; return 0; }      /* 5.2.4: ERL, no TLB there */
        if (n64_long_addresses(c)) return n64_mapped_long(c, a, store, phys);
    }
#endif
    return n64_look_up(c, a, store, phys, 0);
}
/* 5.2.2 to 5.2.4: an address that isn't a sign-extended 32-bit one. Its two highest bits name the segment: 0 the user's, 1 the
 * supervisor's, 3 the kernel's (all mapped), 2 memory itself, for the kernel: bits 61..59 say how it is cached, which makes
 * no difference here, and the low half is the physical address. What lies in no segment is an address error. */
N64_RARE int n64_long_address(N64Cpu* c, uint64_t a, int store, uint32_t* phys)
{
    const unsigned mode = n64_mode(c), segment = (unsigned)(a >> 62);
    const uint64_t in = a << 2 >> 2;
    int there = 0;
    if (n64_long_addresses(c)) {
        if (segment == 0) there = in >> 40 == 0;
        else if (segment == 1) there = mode < 2 && in >> 40 == 0;
        else if (segment == 2) there = !mode && (in >> 32 & 0x7FFFFFF) == 0;
        else there = !mode && in < 0xFF80000000ull;
    }
    if (!there) return n64_bad(c, store ? X_ADES : X_ADEL, a);
    if (segment == 2) { *phys = (uint32_t)a; return 0; }
    return n64_mapped(c, a, store, phys);
}
/* the physical address; unmapped segments directly, the others through the TLB */
N64_FN int n64_address(N64Cpu* c, uint64_t a, int store, uint32_t* phys)
{
    if (N64_UNLIKELY(a != SX(a))) return n64_long_address(c, a, store, phys);
#ifdef N64_MODES
    if ((uint32_t)a >> 31 && n64_mode(c) && !(n64_mode(c) == 1 && (uint32_t)a >> 29 == 6)) return n64_bad(c, store ? X_ADES : X_ADEL, a);
#endif
    if (((uint32_t)a >> 30) == 2) { *phys = (uint32_t)a & 0x1FFFFFFF; return 0; }
    return n64_mapped(c, a, store, phys);
}
N64_FN uint64_t n64_get_be(const uint8_t* p, int size)
{
    if (size == 1) return *p;
    if (size == 2) { uint16_t v; memcpy(&v, p, 2); return __builtin_bswap16(v); }
    if (size == 4) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
    uint64_t v; memcpy(&v, p, 8); return __builtin_bswap64(v);
}
N64_FN void n64_set_be(uint8_t* p, int size, uint64_t v)
{
    if (size == 1) *p = (uint8_t)v;
    else if (size == 2) { uint16_t x = __builtin_bswap16((uint16_t)v); memcpy(p, &x, 2); }
    else if (size == 4) { uint32_t x = __builtin_bswap32((uint32_t)v); memcpy(p, &x, 4); }
    else { v = __builtin_bswap64(v); memcpy(p, &v, 8); }
}
N64_FN int n64_phys_read(N64Cpu* c, uint32_t p, int size, uint64_t* v)
{
    if ((uint64_t)p + size <= c->ram_size) { *v = n64_get_be(c->ram + p, size); return 0; }
    return !(c->io_read && c->io_read(c, p, size, v));
}
N64_FN int n64_phys_write(N64Cpu* c, uint32_t p, int size, uint64_t v)
{
    if ((uint64_t)p + size <= c->ram_size) { n64_set_be(c->ram + p, size, v); return 0; }
    return !(c->io_write && c->io_write(c, p, size, size == 8 ? v : v & ((1ull << 8 * size) - 1)));
}
N64_FN int n64_load(N64Cpu* c, uint64_t a, int size, uint64_t* v)
{
    uint32_t p;
    if (N64_UNLIKELY(a & (size - 1))) return n64_bad(c, X_ADEL, a);
    if (N64_UNLIKELY(n64_address(c, a, 0, &p))) return 1;
    return N64_UNLIKELY(n64_phys_read(c, p, size, v)) ? n64_bad(c, X_ADEL, a) : 0;
}
N64_FN int n64_store(N64Cpu* c, uint64_t a, int size, uint64_t v)
{
    uint32_t p;
    if (N64_UNLIKELY(a & (size - 1))) return n64_bad(c, X_ADES, a);
    if (N64_UNLIKELY(n64_address(c, a, 1, &p))) return 1;
    return N64_UNLIKELY(n64_phys_write(c, p, size, v)) ? n64_bad(c, X_ADES, a) : 0;
}
#define EA(w) (c->r[RS(w)] + (uint64_t)IMM(w))
#define LOAD(name, size, how) N64_OP op_##name(N64Cpu* c, uint32_t w) \
    { uint64_t v; if (n64_load(c, EA(w), size, &v)) return 1; n64_put(c, RT(w), how); return 0; }
LOAD(lb, 1, (uint64_t)(int64_t)(int8_t)v) LOAD(lbu, 1, v) LOAD(lh, 2, (uint64_t)(int64_t)(int16_t)v) LOAD(lhu, 2, v)
LOAD(lw, 4, SX(v)) LOAD(lwu, 4, v) LOAD(ld, 8, v)
#define STORE(name, size) N64_OP op_##name(N64Cpu* c, uint32_t w) { return n64_store(c, EA(w), size, c->r[RT(w)]); }
STORE(sb, 1) STORE(sh, 2) STORE(sw, 4) STORE(sd, 8)
/* (LLAddr is for looking at only: the physical address where that is known without the TLB) */
#define LL_ADDRESS(a) (((a) & ((a) >> 62 == 2 ? 0xFFFFFFFFull : 0x1FFFFFFFull)) >> 4)
#define LINKED(l, s, size, how) \
N64_OP op_##l(N64Cpu* c, uint32_t w) { uint64_t v, a = EA(w); if (n64_load(c, a, size, &v)) return 1; \
    n64_put(c, RT(w), how); c->ll = 1; c->cop0[C0_LLADDR] = LL_ADDRESS(a); return 0; } \
N64_OP op_##s(N64Cpu* c, uint32_t w) { if (c->ll && n64_store(c, EA(w), size, c->r[RT(w)])) return 1; \
    n64_put(c, RT(w), c->ll); c->ll = 0; return 0; }
LINKED(ll, sc, 4, SX(v)) LINKED(lld, scd, 8, v)

/* ...L takes the bytes from the address to the end of its word, ...R those from the word's start to the address */
N64_FN int n64_part(N64Cpu* c, uint32_t w, int size, int left, int store)
{
    uint64_t a = EA(w), all = size == 8 ? ~0ull : 0xFFFFFFFFull, t = c->r[RT(w)], m = 0, keep, v;
    unsigned n = a & (size - 1), shift = 8 * (left ? n : size - 1 - n);
    uint32_t p;
    if (N64_UNLIKELY(n64_address(c, a, store, &p) || (n64_phys_read(c, p & ~(uint32_t)(size - 1), size, &m) && n64_bad(c, X_ADEL, a)))) {
        if (store && c->x_code == X_ADEL) c->x_code = X_ADES;
        c->x_bad = !store && !left && size == 8 ? a & ~7ull : a;     /* (LDR: as measured in ares) */
        return 1;
    }
    p &= ~(uint32_t)(size - 1);
    if (store) {
        keep = all ^ (left ? all >> shift : all << shift & all);
        v = (m & keep) | (left ? (t & all) >> shift : t << shift & all);
        return n64_phys_write(c, p, size, v) ? n64_bad(c, X_ADES, a) : 0;
    }
    keep = left ? (1ull << shift) - 1 : all ^ all >> shift;
    v = (t & keep) | (left ? m << shift & all : m >> shift);
    if (size == 4) v = left || !shift ? SX(v) : (t & ~0xFFFFFFFFull) | v;
    n64_put(c, RT(w), v);
    return 0;
}
#define PART(name, size, left, store) N64_OP op_##name(N64Cpu* c, uint32_t w) { return n64_part(c, w, size, left, store); }
PART(lwl, 4, 1, 0) PART(lwr, 4, 0, 0) PART(ldl, 8, 1, 0) PART(ldr, 8, 0, 0)
PART(swl, 4, 1, 1) PART(swr, 4, 0, 1) PART(sdl, 8, 1, 1) PART(sdr, 8, 0, 1)

/* ---- calculations (3.2.2) ---- */
#define THREE(name, value) N64_OP op_##name(N64Cpu* c, uint32_t w) \
    { uint64_t s = c->r[RS(w)], t = c->r[RT(w)]; (void)s; (void)t; n64_put(c, RD(w), value); return 0; }
#define NUMBER(name, value) N64_OP op_##name(N64Cpu* c, uint32_t w) \
    { uint64_t s = c->r[RS(w)], i = (uint64_t)IMM(w), u = w & 0xFFFF; (void)s; (void)i; (void)u; n64_put(c, RT(w), value); return 0; }
THREE(sll, SX(t << SA(w))) THREE(srl, SX((uint32_t)t >> SA(w))) THREE(sra, SX((int64_t)t >> SA(w)))
THREE(sllv, SX(t << (s & 31))) THREE(srlv, SX((uint32_t)t >> (s & 31))) THREE(srav, SX((int64_t)t >> (s & 31)))
THREE(dsll, t << SA(w)) THREE(dsrl, t >> SA(w)) THREE(dsra, (uint64_t)((int64_t)t >> SA(w)))
THREE(dsll32, t << (SA(w) + 32)) THREE(dsrl32, t >> (SA(w) + 32)) THREE(dsra32, (uint64_t)((int64_t)t >> (SA(w) + 32)))
THREE(dsllv, t << (s & 63)) THREE(dsrlv, t >> (s & 63)) THREE(dsrav, (uint64_t)((int64_t)t >> (s & 63)))
THREE(addu, SX(s + t)) THREE(subu, SX(s - t)) THREE(daddu, s + t) THREE(dsubu, s - t)
THREE(and, s & t) THREE(or, s | t) THREE(xor, s ^ t) THREE(nor, ~(s | t))
THREE(slt, (int64_t)s < (int64_t)t) THREE(sltu, s < t)
NUMBER(addiu, SX(s + i)) NUMBER(daddiu, s + i) NUMBER(slti, (int64_t)s < (int64_t)i) NUMBER(sltiu, s < i)
NUMBER(andi, s & u) NUMBER(ori, s | u) NUMBER(xori, s ^ u) NUMBER(lui, SX(u << 16))
#define CHECKED(name, type, how, other, to) N64_OP op_##name(N64Cpu* c, uint32_t w) { type v; \
    if (N64_UNLIKELY(how((type)c->r[RS(w)], (type)(other), &v))) return n64_x(c, X_OV); \
    n64_put(c, to(w), (uint64_t)(int64_t)v); return 0; }
CHECKED(add, int32_t, __builtin_add_overflow, c->r[RT(w)], RD) CHECKED(sub, int32_t, __builtin_sub_overflow, c->r[RT(w)], RD)
CHECKED(dadd, int64_t, __builtin_add_overflow, c->r[RT(w)], RD) CHECKED(dsub, int64_t, __builtin_sub_overflow, c->r[RT(w)], RD)
CHECKED(addi, int32_t, __builtin_add_overflow, IMM(w), RT) CHECKED(daddi, int64_t, __builtin_add_overflow, IMM(w), RT)

#define HILO(name, ...) N64_OP op_##name(N64Cpu* c, uint32_t w) \
    { uint64_t s = c->r[RS(w)], t = c->r[RT(w)]; (void)s; (void)t; __VA_ARGS__ return 0; }
HILO(mfhi, n64_put(c, RD(w), c->hi);) HILO(mflo, n64_put(c, RD(w), c->lo);) HILO(mthi, c->hi = s;) HILO(mtlo, c->lo = s;)
/* (MULT uses 35 bits of the second register: see vr4300_model.py) */
HILO(mult, { uint64_t p = s * (uint64_t)((int64_t)(t << 29) >> 29); c->lo = SX(p); c->hi = SX(p >> 32); })
HILO(multu, { uint64_t p = (uint64_t)(uint32_t)s * (uint32_t)t; c->lo = SX(p); c->hi = SX(p >> 32); })
HILO(dmult, { n64_u128 p = (n64_u128)((n64_s128)(int64_t)s * (int64_t)t); c->lo = (uint64_t)p; c->hi = (uint64_t)(p >> 64); })
HILO(dmultu, { n64_u128 p = (n64_u128)s * t; c->lo = (uint64_t)p; c->hi = (uint64_t)(p >> 64); })
HILO(div, { int64_t a = (int32_t)s, b = (int32_t)t; c->lo = b ? SX(a / b) : a < 0 ? 1 : ~0ull; c->hi = b ? SX(a % b) : SX(a); })
HILO(divu, { uint32_t a = (uint32_t)s, b = (uint32_t)t; c->lo = b ? SX(a / b) : ~0ull; c->hi = b ? SX(a % b) : SX(a); })
HILO(ddiv, { int64_t a = (int64_t)s, b = (int64_t)t;
    if (!b) { c->lo = a < 0 ? 1 : ~0ull; c->hi = s; }
    else if (b == -1) { c->lo = 0 - s; c->hi = 0; }
    else { c->lo = (uint64_t)(a / b); c->hi = (uint64_t)(a % b); } })
HILO(ddivu, { c->lo = t ? s / t : ~0ull; c->hi = t ? s % t : s; })

/* ---- traps (3.2.4) ---- */
N64_OP op_sync(N64Cpu* c, uint32_t w) { (void)c; (void)w; return 0; }
N64_OP op_syscall(N64Cpu* c, uint32_t w) { (void)w; return n64_x(c, X_SYS); }
N64_OP op_break(N64Cpu* c, uint32_t w) { (void)w; return n64_x(c, X_BP); }
#define TRAP(name, type, cmp) \
N64_OP op_##name(N64Cpu* c, uint32_t w) { return (type)c->r[RS(w)] cmp (type)c->r[RT(w)] ? n64_x(c, X_TR) : 0; }
#define TRAPI(name, type, cmp) \
N64_OP op_##name(N64Cpu* c, uint32_t w) { return (type)c->r[RS(w)] cmp (type)IMM(w) ? n64_x(c, X_TR) : 0; }
TRAP(tge, int64_t, >=) TRAP(tgeu, uint64_t, >=) TRAP(tlt, int64_t, <) TRAP(tltu, uint64_t, <) TRAP(teq, uint64_t, ==) TRAP(tne, uint64_t, !=)
TRAPI(tgei, int64_t, >=) TRAPI(tgeiu, uint64_t, >=) TRAPI(tlti, int64_t, <) TRAPI(tltiu, uint64_t, <) TRAPI(teqi, uint64_t, ==) TRAPI(tnei, uint64_t, !=)

/* ---- the system coprocessor (3.2.6, 5.4, 6.3, 16.5, 16.6) ---- */
N64_FN int n64_need(N64Cpu* c, unsigned cop)
{
    uint64_t st = c->cop0[C0_STATUS];
    if ((st >> (28 + cop) & 1) || (cop == 0 && ((st & 6) || !(st & 0x18)))) return 0;
    n64_x(c, X_CPU);
    c->x_cop = cop;
    return 1;
}
/* 16.6: the 64-bit instructions outside kernel mode, unless Status bit UX or SX allows them */
N64_FN int n64_narrow(N64Cpu* c)
{
    unsigned mode = n64_mode(c);
    return mode && !(c->cop0[C0_STATUS] >> (7 - mode) & 1) ? n64_x(c, X_RI) : 0;
}
#define NEED(n) if (N64_UNLIKELY(n64_need(c, n))) return 1
/* a register that moves by itself: the console brings it up to date first */
N64_FN uint64_t n64_get_cop0(N64Cpu* c, unsigned n)
{
    if ((n == C0_COUNT || n == C0_RANDOM) && c->cop0_read) c->cop0_read(c, n);
    return c->cop0[n];
}
N64_OP op_mfc0(N64Cpu* c, uint32_t w) { NEED(0); n64_put(c, RT(w), SX(n64_get_cop0(c, RD(w)))); return 0; }
N64_OP op_dmfc0(N64Cpu* c, uint32_t w) { NEED(0); n64_put(c, RT(w), n64_get_cop0(c, RD(w))); return 0; }
N64_RARE void n64_set_cop0(N64Cpu* c, unsigned n, uint64_t v)
{
    if (n == C0_CAUSE) v = (c->cop0[n] & ~0x300ull) | (v & 0x300);
    else if (n == C0_WIRED) { c->cop0[C0_RANDOM] = 31; v &= 0x3F; }
    else if (n == C0_RANDOM || n == C0_BADVADDR || n == C0_PRID) return;
    if (n == C0_ENTRYHI && ((c->cop0[n] ^ v) & 0xFF)) c->code_changed = 1;      /* another address space */
    if (n == C0_STATUS && ((c->cop0[n] ^ v) & 0x84)) c->code_changed = 1;       /* KX, ERL: other memory may be there now */
    if (n == C0_COMPARE) c->cop0[C0_CAUSE] &= ~0x8000ull;                       /* 6.3.4: the timer's interrupt is dealt with */
    c->cop0[n] = v;
    if (c->cop0_write) c->cop0_write(c, n);
}
N64_OP op_mtc0(N64Cpu* c, uint32_t w) { NEED(0); n64_set_cop0(c, RD(w), SX(c->r[RT(w)])); return 0; }
N64_OP op_dmtc0(N64Cpu* c, uint32_t w) { NEED(0); n64_set_cop0(c, RD(w), c->r[RT(w)]); return 0; }
N64_OP op_tlbr(N64Cpu* c, uint32_t w)
{
    (void)w; NEED(0);
    const uint64_t* e = c->tlb[c->cop0[C0_INDEX] & 31];
    c->cop0[C0_PAGEMASK] = e[0]; c->cop0[C0_ENTRYHI] = e[1]; c->cop0[C0_LO0] = e[2]; c->cop0[C0_LO1] = e[3];
    c->code_changed = 1;
    return 0;
}
N64_FN int n64_tlb_write(N64Cpu* c, uint64_t n)
{
    const uint64_t* k = c->cop0;
    uint64_t *e = c->tlb[n & 31], both = k[C0_LO0] & k[C0_LO1] & 1;
    e[0] = k[C0_PAGEMASK]; e[1] = k[C0_ENTRYHI] & ~k[C0_PAGEMASK];
    e[2] = (k[C0_LO0] & ~1ull) | both; e[3] = (k[C0_LO1] & ~1ull) | both;
    c->code_changed = 1;
    return 0;
}
N64_OP op_tlbwi(N64Cpu* c, uint32_t w) { (void)w; NEED(0); return n64_tlb_write(c, c->cop0[C0_INDEX]); }
N64_OP op_tlbwr(N64Cpu* c, uint32_t w) { (void)w; NEED(0); return n64_tlb_write(c, n64_get_cop0(c, C0_RANDOM)); }
N64_OP op_tlbp(N64Cpu* c, uint32_t w)
{
    (void)w; NEED(0);
    uint64_t hi = c->cop0[C0_ENTRYHI];
    c->cop0[C0_INDEX] = 1ull << 31;
    for (int n = 0; n < 32; n++) {
        const uint64_t* e = c->tlb[n];
        if (!((e[1] ^ hi) & 0xC00000FFFFFFE000ull & ~e[0]) && ((e[2] & e[3] & 1) || !((e[1] ^ hi) & 0xFF))) {
            c->cop0[C0_INDEX] = n;
            break;
        }
    }
    return 0;
}
/* 16.7: the codes of this group that name no operation: invalid, but no exception */
N64_OP op_cop0_none(N64Cpu* c, uint32_t w) { (void)w; NEED(0); return 0; }
N64_OP op_eret(N64Cpu* c, uint32_t w)       /* (sets pc itself: it ends a block and has no delay slot) */
{
    (void)w; NEED(0);
    uint64_t* k = c->cop0;
    if (k[C0_STATUS] & 4) { c->pc = k[C0_ERROREPC]; k[C0_STATUS] &= ~4ull; c->code_changed = 1; }
    else { c->pc = k[C0_EPC]; k[C0_STATUS] &= ~2ull; }
    c->ll = 0;
    return 0;
}
/* 11.3: bits 17..16 say which cache; after the instruction cache's operations other code may appear */
N64_OP op_cache(N64Cpu* c, uint32_t w) { NEED(0); if (!(w >> 16 & 3)) c->code_changed = 1; return 0; }

/* ---- floating point: registers (7.2) ---- */
#define FR(c) ((c)->cop0[C0_STATUS] >> 26 & 1)
N64_FN unsigned n64_fi(const N64Cpu* c, unsigned n) { return FR(c) ? n : n & 30; }
N64_FN uint32_t n64_get32(const N64Cpu* c, unsigned n)
{
    return FR(c) ? (uint32_t)c->f[n] : (uint32_t)(c->f[n & 30] >> 32 * (n & 1));
}
N64_FN void n64_set32(N64Cpu* c, unsigned n, uint32_t v)
{
    if (!FR(c) && (n & 1)) c->f[n & 30] = (c->f[n & 30] & 0xFFFFFFFFull) | (uint64_t)v << 32;
    else c->f[n] = (c->f[n] & ~0xFFFFFFFFull) | v;
}
N64_OP op_mfc1(N64Cpu* c, uint32_t w) { NEED(1); n64_put(c, RT(w), SX(n64_get32(c, RD(w)))); return 0; }
N64_OP op_mtc1(N64Cpu* c, uint32_t w) { NEED(1); n64_set32(c, RD(w), (uint32_t)c->r[RT(w)]); return 0; }
N64_OP op_dmfc1(N64Cpu* c, uint32_t w) { NEED(1); n64_put(c, RT(w), c->f[n64_fi(c, RD(w))]); return 0; }
N64_OP op_dmtc1(N64Cpu* c, uint32_t w) { NEED(1); c->f[n64_fi(c, RD(w))] = c->r[RT(w)]; return 0; }
N64_OP op_cfc1(N64Cpu* c, uint32_t w)
{
    NEED(1); n64_put(c, RT(w), RD(w) == 31 ? SX(c->fcr31) : RD(w) == 0 ? 0xA00 : 0); return 0;
}
N64_OP op_ctc1(N64Cpu* c, uint32_t w)
{
    NEED(1);
    if (RD(w) != 31) return 0;
    c->fcr31 = (uint32_t)c->r[RT(w)] & 0x0183FFFF;
    return c->fcr31 >> 12 & ((c->fcr31 >> 7 & 31) | 32) ? n64_x(c, X_FPE) : 0;
}
N64_OP op_lwc1(N64Cpu* c, uint32_t w) { uint64_t v; NEED(1); if (n64_load(c, EA(w), 4, &v)) return 1; n64_set32(c, RT(w), (uint32_t)v); return 0; }
N64_OP op_ldc1(N64Cpu* c, uint32_t w) { uint64_t v; NEED(1); if (n64_load(c, EA(w), 8, &v)) return 1; c->f[n64_fi(c, RT(w))] = v; return 0; }
N64_OP op_swc1(N64Cpu* c, uint32_t w) { NEED(1); return n64_store(c, EA(w), 4, n64_get32(c, RT(w))); }
N64_OP op_sdc1(N64Cpu* c, uint32_t w) { NEED(1); return n64_store(c, EA(w), 8, c->f[n64_fi(c, RT(w))]); }

/* ---- floating point: calculations (chapters 7, 8, 17), with whole numbers, so that every computer gives the same
 * bits. A number is (-1)^sign * m * 2^e. fmt: 0 single, 1 double, 2 32-bit whole, 3 64-bit whole number. ---- */
enum { F_S, F_D, F_W, F_L };
enum { FX_INEXACT = 1, FX_UNDER = 2, FX_OVER = 4, FX_DIV0 = 8, FX_INVALID = 16, FX_UNIMPL = 32 };
enum { K_ZERO, K_DENORMAL, K_NORMAL, K_INF, K_QNAN, K_SNAN };
#define F_FRAC(d) ((d) ? 52 : 23)
#define F_TOP(d) ((d) ? 0x7FF : 0xFF)
#define F_SIGN(d) (1ull << ((d) ? 63 : 31))
#define F_INF(d) ((uint64_t)F_TOP(d) << F_FRAC(d))
#define F_NAN(d) (F_INF(d) | ((1ull << (F_FRAC(d) - 1)) - 1))       /* quiet: the fraction's top bit is clear (7.3) */

N64_FN int n64_fx(N64Cpu* c, uint32_t bits)
{
    c->fcr31 |= bits << 12;
    if (bits & ((c->fcr31 >> 7 & 31) | FX_UNIMPL)) return n64_x(c, X_FPE);
    c->fcr31 |= bits << 2;
    return 0;
}
#define FX(bits) do { if (n64_fx(c, bits)) return 1; } while (0)
N64_FN int n64_kind(uint64_t v, int d)
{
    uint64_t e = v >> F_FRAC(d) & F_TOP(d), m = v & ((1ull << F_FRAC(d)) - 1);
    if (e == (uint64_t)F_TOP(d)) return !m ? K_INF : m >> (F_FRAC(d) - 1) ? K_SNAN : K_QNAN;
    return e ? K_NORMAL : m ? K_DENORMAL : K_ZERO;
}
typedef struct { int sign, e; uint64_t m; } N64Parts;
N64_FN N64Parts n64_parts(uint64_t v, int d)
{
    int e = (int)(v >> F_FRAC(d) & F_TOP(d));
    N64Parts p = { !!(v & F_SIGN(d)), (e ? e : 1) - (F_TOP(d) >> 1) - F_FRAC(d), v & ((1ull << F_FRAC(d)) - 1) };
    if (e) p.m |= 1ull << F_FRAC(d);
    return p;
}
N64_FN int n64_up(int sign, int odd, int half, int more, unsigned mode)
{
    return mode == 0 ? half && (more || odd) : (half || more) && mode == (sign ? 3u : 2u);
}
N64_FN int n64_bits(n64_u128 m)
{
    uint64_t hi = (uint64_t)(m >> 64);
    return hi ? 128 - __builtin_clzll(hi) : (uint64_t)m ? 64 - __builtin_clzll((uint64_t)m) : 0;
}
/* the number, rounded to format d (m's last bit stands for everything cut off below it) */
N64_RARE int n64_round(N64Cpu* c, int sign, n64_u128 m, int e, int d, uint64_t* out)
{
    const uint64_t s = sign ? F_SIGN(d) : 0;
    const unsigned mode = c->fcr31 & 3;
    if (!m) { *out = s; return 0; }
    int cut = n64_bits(m) - F_FRAC(d) - 1, exp = e + cut + F_FRAC(d) + (F_TOP(d) >> 1), half = 0, more = 0;
    if (exp < 1) {                          /* denormals: flushed when FS allows it (7.3, table 7-2) */
        if (!(c->fcr31 >> 24 & 1) || (c->fcr31 >> 7 & 3)) FX(FX_UNIMPL);
        FX(FX_UNDER | FX_INEXACT);
        *out = (mode == (sign ? 3u : 2u) ? 1ull << F_FRAC(d) : 0) | s;
        return 0;
    }
    if (cut > 0) {
        half = (int)(m >> (cut - 1) & 1);
        more = (m & (((n64_u128)1 << (cut - 1)) - 1)) != 0;
        m >>= cut;
    } else m <<= -cut;
    uint64_t v = (uint64_t)m;
    if (n64_up(sign, v & 1, half, more, mode) && ++v >> (F_FRAC(d) + 1)) { v >>= 1; exp++; }
    if (exp >= F_TOP(d)) {
        FX(FX_OVER | FX_INEXACT);
        *out = (mode == 0 || mode == (sign ? 3u : 2u) ? F_INF(d) : F_INF(d) - 1) | s;     /* table 8-1 */
        return 0;
    }
    if (half || more) FX(FX_INEXACT);
    *out = s | (uint64_t)exp << F_FRAC(d) | (v & ((1ull << F_FRAC(d)) - 1));
    return 0;
}
/* with FR = 0 an odd first operand means the even register before it, a second one itself (as measured in ares) */
N64_FN uint64_t n64_source(const N64Cpu* c, unsigned n, int fmt, int second)
{
    uint64_t v = c->f[second ? n : n64_fi(c, n)];
    return fmt == F_S || fmt == F_W ? v & 0xFFFFFFFFull : v;
}
/* 8.4: operands no arithmetic takes. *nan: the answer is the default NaN */
N64_FN int n64_operands(N64Cpu* c, int ka, int kb, int* nan)
{
    *nan = ka == K_SNAN || kb == K_SNAN;
    if (*nan) FX(FX_INVALID);
    else if (ka == K_QNAN || kb == K_QNAN || ka == K_DENORMAL || kb == K_DENORMAL) FX(FX_UNIMPL);
    return 0;
}
N64_FN int n64_add(N64Cpu* c, uint64_t a, uint64_t b, int ka, int kb, int d, uint64_t* out)
{
    if (ka == K_INF || kb == K_INF) {
        if (ka == kb && a != b) { FX(FX_INVALID); *out = F_NAN(d); }
        else *out = ka == K_INF ? a : b;
        return 0;
    }
    N64Parts x = n64_parts(a, d), y = n64_parts(b, d);
    if (!x.m && !y.m) { *out = (x.sign && y.sign) || (x.sign != y.sign && (c->fcr31 & 3) == 3) ? F_SIGN(d) : 0; return 0; }
    if (!x.m) x.e = y.e;                    /* (a zero has no exponent to line up with) */
    if (!y.m) y.e = x.e;
    if (x.e < y.e) { N64Parts z = x; x = y; y = z; }
    int apart = x.e - y.e, e = y.e;
    n64_u128 m = x.m, n = y.m;
    if (apart <= 70) m <<= apart;
    else { m <<= 70; n = 1; e = x.e - 70; } /* (so far below that only whether there is something counts) */
    n64_s128 v = (x.sign ? -(n64_s128)m : (n64_s128)m) + (y.sign ? -(n64_s128)n : (n64_s128)n);
    if (!v) { *out = (c->fcr31 & 3) == 3 ? F_SIGN(d) : 0; return 0; }
    return n64_round(c, v < 0, v < 0 ? (n64_u128)-v : (n64_u128)v, e, d, out);
}
N64_FN int n64_mul(N64Cpu* c, uint64_t a, uint64_t b, int ka, int kb, int d, uint64_t* out)
{
    uint64_t sign = (a ^ b) & F_SIGN(d);
    if (ka == K_INF || kb == K_INF) {
        if (ka == K_ZERO || kb == K_ZERO) { FX(FX_INVALID); *out = F_NAN(d); }
        else *out = F_INF(d) | sign;
        return 0;
    }
    N64Parts x = n64_parts(a, d), y = n64_parts(b, d);
    if (!x.m || !y.m) { *out = sign; return 0; }
    return n64_round(c, !!sign, (n64_u128)x.m * y.m, x.e + y.e, d, out);
}
N64_FN int n64_div(N64Cpu* c, uint64_t a, uint64_t b, int ka, int kb, int d, uint64_t* out)
{
    uint64_t sign = (a ^ b) & F_SIGN(d);
    if (ka == kb && (ka == K_INF || ka == K_ZERO)) { FX(FX_INVALID); *out = F_NAN(d); return 0; }
    if (ka == K_INF) { *out = F_INF(d) | sign; return 0; }
    if (kb == K_INF || ka == K_ZERO) { *out = sign; return 0; }
    if (kb == K_ZERO) { FX(FX_DIV0); *out = F_INF(d) | sign; return 0; }
    N64Parts x = n64_parts(a, d), y = n64_parts(b, d);
    /* x.m * 2^more / y.m, eight bits at a time: a 128-bit division would be a call into the compiler's own library, which
     * Windows programs don't have. Both numbers are normal here, below 2^53, so nothing gets longer than 64 bits. */
    const int more = d ? 56 : 32;
    uint64_t q = x.m / y.m, r = x.m % y.m;
    for (int n = 0; n < more; n += 8) { r <<= 8; q = q << 8 | r / y.m; r %= y.m; }
    return n64_round(c, !!sign, (n64_u128)q << 1 | (r != 0), x.e - y.e - more - 1, d, out);
}
N64_FN void n64_result(N64Cpu* c, unsigned n, int fmt, uint64_t v) { c->f[n] = fmt == F_S || fmt == F_W ? v & 0xFFFFFFFFull : v; }
N64_RARE int n64_float2(N64Cpu* c, uint32_t w, int how, int d)
{
    NEED(1);
    c->fcr31 &= ~0x3F000u;
    uint64_t a = n64_source(c, RD(w), d, 0), b = n64_source(c, RT(w), d, 1), v = F_NAN(d);
    int ka = n64_kind(a, d), kb = n64_kind(b, d), nan;
    if (n64_operands(c, ka, kb, &nan)) return 1;
    if (!nan && (how < 2 ? n64_add(c, a, how ? b ^ F_SIGN(d) : b, ka, kb, d, &v)
                 : how == 2 ? n64_mul(c, a, b, ka, kb, d, &v) : n64_div(c, a, b, ka, kb, d, &v))) return 1;
    n64_result(c, SA(w), d, v);
    return 0;
}
N64_RARE int n64_float1(N64Cpu* c, uint32_t w, int how, int d)      /* sqrt, abs, neg */
{
    NEED(1);
    c->fcr31 &= ~0x3F000u;
    uint64_t v = n64_source(c, RD(w), d, 0);
    int k = n64_kind(v, d), nan;
    if (n64_operands(c, k, k, &nan)) return 1;
    if (nan) v = F_NAN(d);
    else if (how == 2) v ^= F_SIGN(d);
    else if (how == 1) v &= ~F_SIGN(d);
    else if ((v & F_SIGN(d)) && k != K_ZERO) { FX(FX_INVALID); v = F_NAN(d); }
    else if (k == K_NORMAL) {
        N64Parts p = n64_parts(v, d);
        int up = F_FRAC(d) + 6 + ((p.e + F_FRAC(d)) & 1), e = p.e - up;
        n64_u128 m = (n64_u128)p.m << up, root = 0, bit = (n64_u128)1 << 126;
        while (bit > m) bit >>= 2;
        for (; bit; bit >>= 2) {
            if (m >= root + bit) { m -= root + bit; root = (root >> 1) + bit; }
            else root >>= 1;
        }
        if (n64_round(c, 0, root << 1 | (m != 0), (e - (e & 1)) / 2 - 1, d, &v)) return 1;
    }
    n64_result(c, SA(w), d, v);
    return 0;
}
N64_RARE int n64_compare(N64Cpu* c, uint32_t w, int d)
{
    NEED(1);
    c->fcr31 &= ~0x3F000u;
    uint64_t a = n64_source(c, RD(w), d, 0), b = n64_source(c, RT(w), d, 1);
    int ka = n64_kind(a, d), kb = n64_kind(b, d), yes;
    if (ka >= K_QNAN || kb >= K_QNAN) {
        if ((w & 8) || ka == K_SNAN || kb == K_SNAN) FX(FX_INVALID);
        yes = w & 1;
    } else {
        int64_t x = a & F_SIGN(d) ? -(int64_t)(a & ~F_SIGN(d)) : (int64_t)a, y = b & F_SIGN(d) ? -(int64_t)(b & ~F_SIGN(d)) : (int64_t)b;
        yes = ((w & 4) && x < y) || ((w & 2) && x == y);
    }
    c->fcr31 = (c->fcr31 & ~(1u << 23)) | (uint32_t)yes << 23;
    return 0;
}
/* mode: 0 to 3, or 4 for the one in FCR31 */
N64_RARE int n64_convert(N64Cpu* c, uint32_t w, int from, int to, unsigned mode)
{
    NEED(1);
    c->fcr31 &= ~0x3F000u;
    uint64_t v = n64_source(c, RD(w), from, 0), out;
    if (from >= F_W) {
        int64_t n = from == F_W ? (int32_t)v : (int64_t)v;
        if (from == F_L && n >> 55 != 0 && n >> 55 != -1) FX(FX_UNIMPL);
        if (n64_round(c, n < 0, n < 0 ? 0 - (uint64_t)n : (uint64_t)n, 0, to, &out)) return 1;
        n64_result(c, SA(w), to, out);
        return 0;
    }
    int k = n64_kind(v, from), nan;
    N64Parts p = n64_parts(v, from);
    if (to <= F_D) {
        if (n64_operands(c, k, k, &nan)) return 1;
        if (nan) out = F_NAN(to);
        else if (k == K_INF) out = F_INF(to) | (p.sign ? F_SIGN(to) : 0);
        else if (n64_round(c, p.sign, p.m, p.e, to, &out)) return 1;
        n64_result(c, SA(w), to, out);
        return 0;
    }
    if (k != K_NORMAL && k != K_ZERO) FX(FX_UNIMPL);
    int half = 0, more = 0;
    n64_u128 m = p.m;
    if (p.e >= 0) m <<= p.e < 64 ? p.e : 64;
    else if (-p.e > 100) { more = m != 0; m = 0; }
    else { half = (int)(m >> (-p.e - 1) & 1); more = (m & (((n64_u128)1 << (-p.e - 1)) - 1)) != 0; m >>= -p.e; }
    if (n64_up(p.sign, (int)(m & 1), half, more, mode == 4 ? c->fcr31 & 3 : mode)) m++;
    if (to == F_W ? m > (p.sign ? 0x80000000ull : 0x7FFFFFFFull) : m >= 1ull << 53) FX(FX_UNIMPL);
    if (half || more) FX(FX_INEXACT);
    n64_result(c, SA(w), to, p.sign ? 0 - (uint64_t)m : (uint64_t)m);
    return 0;
}
N64_OP op_mov_fmt(N64Cpu* c, uint32_t w) { NEED(1); c->f[SA(w)] = c->f[n64_fi(c, RD(w))]; return 0; }
N64_OP op_fp_unimplemented(N64Cpu* c, uint32_t w) { (void)w; NEED(1); c->fcr31 &= ~0x3F000u; FX(FX_UNIMPL); return 0; }
#endif
