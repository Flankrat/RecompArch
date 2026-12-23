/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A small PSP module with the shapes games' code has, built twice by test_psp_programs.py: for the PC,
 * and as a PSP program that is recompiled and then loaded somewhere else than where it was built for.
 * Both must hand out the same numbers. */
#include <stdint.h>

#ifdef __mips__
/* the module's own tables, as every PSP program has them: its name, and the system functions it uses */
#define SYSTEM_FUNCTION(name) \
    __asm__(".section .stubs,\"ax\"\n.globl " #name "\n.type " #name ",@function\n.set push\n.set noreorder\n" #name ": jr $31\n nop\n.set pop\n.previous")
SYSTEM_FUNCTION(put);
SYSTEM_FUNCTION(leave);
SYSTEM_FUNCTION(half_of);
void put(uint32_t v);
void leave(void);
float half_of(float v);
extern const char stubs_start[];
void _start(void);
struct ImportTable { const char* library; uint16_t version, flags; uint8_t words, variables; uint16_t functions; const uint32_t* numbers; const void* stubs; };
struct ExportTable { const char* library; uint16_t version, flags; uint8_t words, variables; uint16_t functions; const void* table; };
static const uint32_t numbers[3] = { 0x11110001, 0x11110002, 0x11110003 };
static const struct ImportTable imports[1] = { { "TestSystem", 0, 0x4000, 5, 0, 3, numbers, stubs_start } };
static const struct { uint32_t number; void (*start)(void); } own = { 0xD632ACDB, _start };
static const struct ExportTable exports[1] = { { 0, 0, 0x8000, 4, 0, 1, &own } };
extern char _gp[];
const struct { uint16_t attributes, version; char name[28]; void* gp; const void *exports, *exports_end, *imports, *imports_end; }
    module_info __attribute__((section(".info"))) = { 0, 0x101, "tester", _gp, exports, exports + 1, imports, imports + 1 };
#else
#include <stdio.h>
static void put(uint32_t v) { printf("%08x\n", v); }
static float half_of(float v) { return v * 0.5f; }
#endif

static uint32_t bits(float f) { union { float f; uint32_t u; } x = { f }; return x.u; }

/* a jump table with holes */
__attribute__((noinline)) static uint32_t step(uint32_t op, uint32_t a, uint32_t b)
{
    switch (op)
    {
    case 0: return a + b;
    case 1: return a - b;
    case 2: a ^= 0x5A5A; /* fall through */
    case 3: return a * b;
    case 4: return b ? a / b : 7;
    case 5: return (uint32_t)((int32_t)a >> (b & 31));
    case 7: return a > b ? a : b;
    case 8: return (uint32_t)(((uint64_t)a * b) >> 32);
    case 10: return (uint32_t)((int32_t)a % 7);
    default: return a ^ op;
    }
}

/* reached only through pointers in data, which the loader changes too */
static uint32_t twice(uint32_t x) { return x * 2; }
static uint32_t mirror(uint32_t x) { return x >> 24 | (x >> 8 & 0xFF00) | (x << 8 & 0xFF0000) | x << 24; }
static uint32_t third(uint32_t x) { return x / 3 + 1; }
static uint32_t (*const volatile table[])(uint32_t) = { twice, mirror, third };

/* floats: what every PSP game does all the time */
struct Ball { float x, y, vx, vy; };
__attribute__((noinline)) static int move(struct Ball* b, float dt)
{
    int bounced = 0;
    b->vy -= 9.8125f * dt;
    b->x += b->vx * dt;
    b->y += b->vy * dt;
    if (b->y < 0.0f) { b->y = -b->y; b->vy = -b->vy * 0.875f; bounced |= 1; }
    if (b->x > 10.0f || b->x < -10.0f) { b->vx = -b->vx; bounced |= 2; }
    return bounced;
}
__attribute__((noinline)) static float length(float x, float y, float z) { return __builtin_sqrtf(x * x + y * y + z * z); }

/* the vector unit: a matrix times a vector, then the largest lane. Whole numbers, so the PC's plain sum
 * and the unit's own way of adding agree. */
typedef struct { float v[4]; } __attribute__((aligned(16))) Vec;
__attribute__((noinline)) static void transform(Vec* out, const Vec m[4], const Vec* in)
{
#ifdef __mips__
    register Vec* a0 __asm__("$4") = out;
    register const Vec* a1 __asm__("$5") = m;
    register const Vec* a2 __asm__("$6") = in;
    __asm__ volatile(
        ".word 0xD8A40000\n"    /* lv.q C100, 0(a1) */
        ".word 0xD8A50010\n"    /* lv.q C110, 16(a1) */
        ".word 0xD8A60020\n"    /* lv.q C120, 32(a1) */
        ".word 0xD8A70030\n"    /* lv.q C130, 48(a1) */
        ".word 0xD8C80000\n"    /* lv.q C200, 0(a2) */
        ".word 0xF188848C\n"    /* vtfm4.q C300, E100, C200: every lane one matrix column (as the unit sees it) times C200 */
        ".word 0xF88C0000\n"    /* sv.q C300, 0(a0) */
        : : "r"(a0), "r"(a1), "r"(a2) : "memory");
#else
    int r, c;
    for (r = 0; r < 4; r++) { out->v[r] = 0; for (c = 0; c < 4; c++) out->v[r] += m[r].v[c] * in->v[c]; }
#endif
}

static uint32_t state[64];
static struct Ball balls[5];

static void run(void)
{
    uint32_t i, k, x = 0x12345678;
    static Vec m[4], v;
    for (i = 0; i < 300; i++)
    {
        x = step(i % 13, x, i * 2654435761u + 3);
        state[i & 63] += x;
    }
    for (i = 0; i < 64; i += 9) put(state[i]);
    for (i = 0; i < 40; i++) x = table[(x ^ i) % 3](x);
    put(x);
    for (i = 0; i < 5; i++) { balls[i].x = (float)i; balls[i].y = 5.0f; balls[i].vx = 1.5f * (float)i - 2.0f; }
    for (k = 0, i = 0; i < 2000; i++) k = k * 5 + (uint32_t)move(&balls[i % 5], 0.015625f);
    put(k);
    for (i = 0; i < 5; i++) { put(bits(balls[i].x)); put(bits(balls[i].vy)); put((uint32_t)(int32_t)(balls[i].y * 1000.0f)); }
    put(bits(length(balls[0].x, balls[1].y, 3.0f)));
    put(bits(half_of(length(1.0f, 2.0f, 2.0f)) + 1.0f));
    for (i = 0; i < 4; i++) { v.v[i] = (float)(i + 1); for (k = 0; k < 4; k++) m[i].v[k] = (float)((int)((i * 7 + k * 3) % 11) - 5); }
    for (i = 0; i < 6; i++)
    {
        Vec w;
        transform(&w, m, &v);
        for (k = 0; k < 4; k++) { put(bits(w.v[k])); v.v[k] = (float)((int)w.v[k] % 100); }
    }
}

#ifdef __mips__
void _start(void)
{
    run();
    leave();
}
void* memcpy(void* d, const void* s, __SIZE_TYPE__ n)
{
    volatile uint8_t* a = d; const uint8_t* b = s;
    while (n--) *a++ = *b++;
    return d;
}
void* memset(void* d, int v, __SIZE_TYPE__ n)
{
    volatile uint8_t* a = d;
    while (n--) *a++ = (uint8_t)v;
    return d;
}
#else
int main(void) { run(); return 0; }
#endif
