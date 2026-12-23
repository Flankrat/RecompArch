// SPDX-License-Identifier: GPL-3.0-or-later
// A test program for the Saturn in C, so that a C compiler's code runs and not only the small assembler's: arithmetic with
// known answers, interrupts, the second processor, saves, sound, the pad and a picture. No library and no file of anybody
// else's is in it. Built by anyone with a free SuperH compiler (Debian and Ubuntu: gcc-sh-elf):
//
//   sh-elf-gcc -m2 -mb -O2 -ffreestanding -nostdlib -Wl,-Ttext=0x06004000 -Wl,--section-start=.stack=0x06002000 -Wl,-e,_begin own_program.c -lgcc -o own_program.elf
//
//   recomparch_saturn_machine_test --own own_program.elf [library of its compiled code]
//
// It ends in a green picture if all is right, else in a red one. The results are at 0x060F0000: "SATN", the number of
// checks, the number that failed, the first one that failed, 1 once a pad's A button was seen, frames counted.
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;

#define MEM8(a) (*(volatile u8*)(a))
#define MEM16(a) (*(volatile u16*)(a))
#define MEM32(a) (*(volatile u32*)(a))
#define UNCACHED(p) ((volatile void*)((u32)(p) | 0x20000000))

int main(void);
__attribute__((section(".text.begin"), noreturn)) void begin(void) // (the stack is set already)
{
    main();
    for (;;) ;
}

void* memcpy(void* to, const void* from, unsigned long n) { u8* t = to; const u8* f = from; while (n--) *t++ = *f++; return to; }
void* memset(void* to, int v, unsigned long n) { u8* t = to; while (n--) *t++ = (u8)v; return to; }
int memcmp(const void* a, const void* b, unsigned long n) { const u8 *x = a, *y = b; for (; n--; x++, y++) if (*x != *y) return *x - *y; return 0; }

static volatile u32* const results = (volatile u32*)0x260F0000;
static u32 checks;
static void check(int ok)
{
    checks++;
    results[1] = checks;
    if (ok) return;
    if (!results[2]) results[3] = checks;
    results[2]++;
}

// ---- arithmetic with answers everybody knows

static u32 rotate(u32 v, int n) { return v >> n | v << (32 - n); }
static void sha256(const u8* text, u32 size, u32 out[8]) // (FIPS 180-4; up to 55 bytes)
{
    static const u32 k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74,
        0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d,
        0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e,
        0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5,
        0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2 };
    static const u32 start[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    u8 block[64];
    u32 w[64], s[8];
    memset(block, 0, 64);
    memcpy(block, text, size);
    block[size] = 0x80;
    block[62] = (u8)(size >> 5);
    block[63] = (u8)(size << 3);
    for (int i = 0; i < 16; i++) w[i] = (u32)block[i * 4] << 24 | block[i * 4 + 1] << 16 | block[i * 4 + 2] << 8 | block[i * 4 + 3];
    for (int i = 16; i < 64; i++)
        w[i] = w[i - 16] + w[i - 7] + (rotate(w[i - 15], 7) ^ rotate(w[i - 15], 18) ^ w[i - 15] >> 3) + (rotate(w[i - 2], 17) ^ rotate(w[i - 2], 19) ^ w[i - 2] >> 10);
    memcpy(s, start, 32);
    for (int i = 0; i < 64; i++)
    {
        const u32 a = s[7] + (rotate(s[4], 6) ^ rotate(s[4], 11) ^ rotate(s[4], 25)) + ((s[4] & s[5]) ^ (~s[4] & s[6])) + k[i] + w[i];
        const u32 b = (rotate(s[0], 2) ^ rotate(s[0], 13) ^ rotate(s[0], 22)) + ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));
        for (int j = 7; j > 0; j--) s[j] = s[j - 1];
        s[4] += a;
        s[0] = a + b;
    }
    for (int i = 0; i < 8; i++) out[i] = start[i] + s[i];
}
static const u32 kAbc[8] = { 0xba7816bf, 0x8f01cfea, 0x414140de, 0x5dae2223, 0xb00361a3, 0x96177a9c, 0xb410ff61, 0xf20015ad };

static u32 crc32(const u8* p, u32 n)
{
    u32 c = ~0u;
    while (n--) { c ^= *p++; for (int i = 0; i < 8; i++) c = c >> 1 ^ (0xEDB88320 & -(c & 1)); }
    return ~c;
}

static u8 sieve[10000];
static u32 primes(void)
{
    u32 n = 0;
    memset(sieve, 0, sizeof sieve);
    for (u32 i = 2; i < sizeof sieve; i++)
    {
        if (sieve[i]) continue;
        n++;
        for (u32 j = i * i; j < sizeof sieve; j += i) sieve[j] = 1;
    }
    return n;
}

static int ascending(int a, int b) { return a - b; }
static int descending(int a, int b) { return b - a; }
static void sort(int* v, int n, int (*order)(int, int)) // (quicksort: recursion and calls through a pointer)
{
    if (n < 2) return;
    const int middle = v[n / 2];
    int i = 0, j = n - 1;
    while (i <= j)
    {
        while (order(v[i], middle) < 0) i++;
        while (order(v[j], middle) > 0) j--;
        if (i <= j) { const int t = v[i]; v[i++] = v[j]; v[j--] = t; }
    }
    sort(v, j + 1, order);
    sort(v + i, n - i, order);
}

static int calculate(const char* p) // (a switch: the compiler makes a jump table)
{
    int stack[8], n = 0;
    for (; *p; p++)
        switch (*p)
        {
        case '+': n--; stack[n - 1] += stack[n]; break;
        case '-': n--; stack[n - 1] -= stack[n]; break;
        case '*': n--; stack[n - 1] *= stack[n]; break;
        case '/': n--; stack[n - 1] /= stack[n]; break;
        case '%': n--; stack[n - 1] %= stack[n]; break;
        case '&': n--; stack[n - 1] &= stack[n]; break;
        case '|': n--; stack[n - 1] |= stack[n]; break;
        case '^': n--; stack[n - 1] ^= stack[n]; break;
        case '~': stack[n - 1] = ~stack[n - 1]; break;
        default: stack[n++] = *p - '0'; break;
        }
    return stack[0];
}

static int numbers[500];
static void arithmetic(void)
{
    u32 hash[8];
    sha256((const u8*)"abc", 3, hash);
    check(!memcmp(hash, kAbc, 32));
    check(crc32((const u8*)"123456789", 9) == 0xCBF43926);
    check(primes() == 1229);
    u64 f = 1;
    for (u32 i = 2; i <= 20; i++) f *= i;
    check(f == 2432902008176640000ull);
    for (u32 i = 20; i >= 2; i--) f /= i;
    check(f == 1);
    volatile int minus = -1000003;
    check(minus / 1000 == -1000 && minus % 1000 == -3 && minus >> 4 == -62501);
    volatile u32 big = 4000000007u;
    check(big / 10 == 400000000 && big % 10 == 7);
    u32 seed = 1;
    for (int i = 0; i < 500; i++) { seed = seed * 1103515245 + 12345; numbers[i] = (int)(seed >> 16) - 32768; }
    sort(numbers, 500, ascending);
    int ok = 1;
    for (int i = 1; i < 500; i++) ok &= numbers[i - 1] <= numbers[i];
    check(ok);
    sort(numbers, 500, descending);
    ok = 1;
    for (int i = 1; i < 500; i++) ok &= numbers[i - 1] >= numbers[i];
    check(ok);
    check(calculate("67*2+4/5-") == 6);
    check(calculate("93%7|2^~") == -6);
    volatile float quarter = 0.25f; // (the processor has none: the compiler's own functions)
    check((int)(quarter * 1000.0f + 0.5f) == 250);
}

// ---- interrupts, the second processor

static volatile u32 frames;
static void vblank(void) { frames++; }

typedef void (*Service2)(u32, u32);
static void service(u32 pointer, u32 a, u32 b) { ((Service2)MEM32(pointer))(a, b); }

static void smpc(u8 command)
{
    while (MEM8(0x20100063) & 1) ;
    MEM8(0x20100063) = 1;
    MEM8(0x2010001F) = command;
    while (MEM8(0x20100063) & 1) ;
}

static u32 second_hash[8];
static void second(void)
{
    u32 hash[8];
    u32 round = 0;
    for (;;)
    {
        volatile u32* const out = UNCACHED(second_hash);
        sha256((const u8*)"abc", 3, hash);
        for (int i = 0; i < 8; i++) out[i] = hash[i];
        MEM32(0x260F0040) = ++round;
    }
}

// ---- saves

typedef u32 (*Bup)(u32, const void*, const void*, u32);
static u32 bup(int function, u32 device, const void* a, const void* b, u32 c) { return ((Bup)MEM32(MEM32(0x06000354) + function * 4))(device, a, b, c); }

static u8 library[16384], pattern[3000], back[3000];
static struct { char name[12]; char comment[11]; u8 language; u32 date; u32 size; u16 blocks; } info, listed[4];
static void saves(void)
{
    u32 config[3];
    ((void (*)(void*, void*, void*))MEM32(0x06000358))((void*)0x06090000, library, config);
    check(bup(1, 0, 0, 0, 0) == 0);
    for (u32 i = 0; i < sizeof pattern; i++) pattern[i] = (u8)(i * i >> 3);
    memcpy(info.name, "OWNPROGRAM", 11);
    memcpy(info.comment, "from C", 7);
    info.size = sizeof pattern;
    check(bup(4, 0, &info, pattern, 0) == 0);
    check(bup(5, 0, &info, back, 0) == 0 && !memcmp(back, pattern, sizeof back));
    check(bup(8, 0, &info, pattern, 0) == 0);
    pattern[2999] ^= 1;
    check(bup(8, 0, &info, pattern, 0) == 7);
    check(bup(7, 0, "OWN", (void*)4, (u32)listed) == 1 && listed[0].size == 3000 && !memcmp(listed[0].name, "OWNPROGRAM", 11));
}

int main(void)
{
    results[1] = results[2] = results[3] = results[4] = results[5] = 0;
    MEM8(0xFFFFFE92) = 0x10; // cache: empty it, then on
    MEM8(0xFFFFFE92) = 0x01;
    arithmetic();

    // a picture: one plain colour, blue while it works
    MEM16(0x25E08000) = 0xFC00;
    MEM16(0x25F80020) = 0;
    MEM16(0x25F800AC) = 0;
    MEM16(0x25F800AE) = 0x4000;
    MEM16(0x25F80000) = 0x8000;

    service(0x06000300, 0x40, (u32)vblank);
    service(0x06000344, 0xFFFFFFFE, 0);
    const u32 then = frames;
    while (frames < then + 3) ;
    check(frames >= then + 3);

    MEM32(0x26000250) = (u32)second;
    MEM32(0x260002AC) = 0x060A0000;
    MEM32(0x260F0040) = 0;
    smpc(0x02);
    const u32 waiting = frames;
    while (MEM32(0x260F0040) < 20 && frames < waiting + 100) ;
    check(MEM32(0x260F0040) >= 20);
    int ok = 1;
    for (int i = 0; i < 8; i++) ok &= ((volatile u32*)UNCACHED(second_hash))[i] == kAbc[i];
    check(ok);

    saves();

    // sound: a square wave of 441 Hz in the sound memory, played over and over by slot 0 (the 68000 stays off)
    smpc(0x07);
    MEM16(0x25B00400) = 0x020F;
    for (int i = 0; i < 100; i++) MEM16(0x25A10000 + i * 2) = i < 50 ? 0x4000 : 0xC000;
    static const u16 slot[12] = { 0x1821, 0x0000, 0, 100, 0x001F, 0x001F, 0, 0, 0, 0, 0, 0xE000 };
    for (int i = 11; i >= 0; i--) MEM16(0x25B00000 + i * 2) = slot[i];

    MEM16(0x25E08000) = results[2] ? 0x801F : 0x83E0;
    results[0] = 0x5341544E;
    for (;;)
    {
        const u32 now = frames;
        while (frames == now) ;
        results[5] = frames;
        MEM8(0x20100001) = 0; MEM8(0x20100003) = 8; MEM8(0x20100005) = 0xF0;
        smpc(0x10);
        if (MEM8(0x20100021) == 0xF1 && !(MEM8(0x20100025) & 0x04)) results[4] = 1;
    }
}
