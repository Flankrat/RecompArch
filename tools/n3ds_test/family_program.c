// SPDX-License-Identifier: GPL-3.0-or-later
// The program that recomparch_n3ds_family_test plays (family_test.cpp): our own, without any library, for the test only.
// It says what it sees with the console's debug output, which the family writes into its log.
//
// family_program.inc is this file, built (GCC 13.2, any ARM GCC does):
//   python tools/n3ds_test/family_program.py            (needs arm-none-eabi-gcc and objcopy)
// The word after the first instruction says what to do; the test puts it in.
//   0  asks for the New 3DS's video decoder and says what came back, then ends
//   1  saves again and again: /save.bin, four pieces of 4 KiB, 60 ms apart, each full of the save's number
//   3  asks for the circle pad's service with 0 ms between two looks at it: Azahar's never comes back from that
//   2  says where the finger is, and which buttons are held, whenever that changes
typedef unsigned int u32;
typedef unsigned short u16;

__asm__(".section .start,\"ax\"\n.arm\n.global _start\n_start: b Main\n.global g_what\ng_what: .word 0\n.text\n");
extern const volatile u32 g_what;

static u32* Commands(void)
{
    u32 local;
    __asm__("mrc p15, 0, %0, c13, c0, 3" : "=r"(local));
    return (u32*)(local + 0x80);
}
static __attribute__((noreturn)) void End(void)
{
    __asm__ volatile("svc 0x03");
    __builtin_unreachable();
}
static void Sleep(u32 ms)
{
    const unsigned long long ns = ms * 1000000ull;
    register u32 low __asm__("r0") = (u32)ns, high __asm__("r1") = (u32)(ns >> 32);
    __asm__ volatile("svc 0x0A" : "+r"(low), "+r"(high) : : "r2", "r3", "r12", "memory", "cc");
}
static int Send(u32 session)
{
    register u32 r0 __asm__("r0") = session;
    __asm__ volatile("svc 0x32" : "+r"(r0) : : "r1", "r2", "r3", "r12", "memory", "cc");
    return (int)r0;
}
static void Close(u32 handle)
{
    register u32 r0 __asm__("r0") = handle;
    __asm__ volatile("svc 0x23" : "+r"(r0) : : "r1", "r2", "r3", "r12", "memory", "cc");
}
static int Connect(u32* session, const char* port)
{
    register u32 r0 __asm__("r0") = 0, r1 __asm__("r1") = (u32)port;
    __asm__ volatile("svc 0x2D" : "+r"(r0), "+r"(r1) : : "r2", "r3", "r12", "memory", "cc");
    *session = r1;
    return (int)r0;
}
static int Map(u32 block, u32 address)
{
    register u32 r0 __asm__("r0") = block, r1 __asm__("r1") = address, r2 __asm__("r2") = 1, r3 __asm__("r3") = 0x10000000;
    __asm__ volatile("svc 0x1F" : "+r"(r0), "+r"(r1), "+r"(r2), "+r"(r3) : : "r12", "memory", "cc");
    return (int)r0;
}

// "text a b" with the numbers in hex
static void Say(const char* text, u32 a, u32 b)
{
    char line[64];
    u32 n = 0;
    while (text[n]) line[n] = text[n], n++;
    for (int k = 0; k < 2; k++)
    {
        const u32 v = k ? b : a;
        line[n++] = ' ';
        for (int i = 28; i >= 0; i -= 4) line[n++] = "0123456789abcdef"[v >> i & 15];
    }
    register u32 r0 __asm__("r0") = (u32)line, r1 __asm__("r1") = n;
    __asm__ volatile("svc 0x3D" : "+r"(r0), "+r"(r1) : : "r2", "r3", "r12", "memory", "cc");
}

static u32 s_services(void)
{
    u32 session = 0;
    if (Connect(&session, "srv:") < 0) Say("no srv", 0, 0), End();
    u32* c = Commands();
    c[0] = 0x00010002, c[1] = 0x20;
    Send(session);
    return session;
}
static u32 Service(u32 services, const char* name, u32 length)
{
    u32* c = Commands();
    c[0] = 0x00050100, c[1] = c[2] = 0, c[3] = length, c[4] = 0;
    for (u32 i = 0; i < length; i++) c[1 + i / 4] |= (u32)name[i] << 8 * (i % 4);
    const int sent = Send(services);
    if (sent < 0 || (int)c[1] < 0) Say("no service", c[1], 0), End();
    return c[3];
}

static void Decoder(u32 services)
{
    const u32 decoder = Service(services, "mvd:STD", 7);
    Say("there", 0, 0);
    u32* c = Commands();
    c[0] = 0x00010082, c[1] = 0x14000000, c[2] = 0x100000, c[3] = 0, c[4] = 0xFFFF8001;      // Initialize
    const int sent = Send(decoder);
    Say("decoder", (u32)sent, c[1]);
    c[0] = 0x00080040, c[1] = 0;                                                            // ProcessNALUnit
    Send(decoder);
    Say("again", c[0], c[1]);
}

static void Saves(u32 services)
{
    static const char name[] = "/save.bin";
    const u32 files = Service(services, "fs:USER", 7);
    u32* c = Commands();
    c[0] = 0x08010002, c[1] = 0x20;
    Send(files);
    u32 piece[1024];
    for (u32 number = 1;; number++)
    {
        c = Commands();
        c[0] = 0x08030204, c[1] = 0, c[2] = 9 /* the memory card */, c[3] = 1 /* no path */, c[4] = 1, c[5] = 3 /* ASCII */, c[6] = sizeof name;
        c[7] = 6 /* write, make it */, c[8] = 0, c[9] = 1 << 14 | 2 << 10 | 2, c[10] = (u32) "", c[11] = sizeof name << 14 | 2, c[12] = (u32)name;
        Send(files);
        if ((int)c[1] < 0) Say("no file", c[1], 0), End();
        const u32 file = c[3];
        for (u32 i = 0; i < 1024; i++) piece[i] = number;
        for (u32 k = 0; k < 4; k++)
        {
            c = Commands();
            c[0] = 0x08030102, c[1] = k * sizeof piece, c[2] = 0, c[3] = sizeof piece, c[4] = 0, c[5] = sizeof piece << 4 | 0xA, c[6] = (u32)piece;
            Send(file);
            if ((int)c[1] < 0 || c[2] != sizeof piece) Say("not written", c[1], c[2]), End();
            if (!k) Say("begun", number, 0);
            Sleep(60);
        }
        c = Commands();
        c[0] = 0x08080000;
        Send(file);
        Close(file);
        Say("saved", number, 0);
        Sleep(700);
    }
}

static void Busy(u32 services)
{
    const u32 stick = Service(services, "ir:rst", 6);
    u32* c = Commands();
    c[0] = 0x00020080, c[1] = 0, c[2] = 0;
    Say("busy", 0, 0);
    Send(stick);
    for (;;) Sleep(100);
}

static void Hand(u32 services)
{
    const u32 hid = Service(services, "hid:USER", 8);
    u32* c = Commands();
    c[0] = 0x000A0000;
    Send(hid);
    const u32 at = 0x10002000;
    if (Map(c[3], at) < 0) Say("not mapped", 0, 0), End();
    u32 last = ~0u, held = ~0u;
    for (;;)
    {
        const u32 now = *(const volatile u32*)(at + 0x1C);                                   // the buttons now
        const u32 finger = 0xC8 + 8 * (*(const volatile u32*)(at + 0xB8) & 7);              // the newest of the last eight places
        const u32 place = *(const volatile u32*)(at + finger), down = *(const volatile u32*)(at + finger + 4);
        const u32 where = down & 1 ? place : 0xFFFFFFFE;
        if (where != last) Say("finger", last = where, 0);
        if (now != held) Say("buttons", held = now, 0);
        Sleep(16);
    }
}

__attribute__((used, noreturn)) void Main(void)
{
    const u32 services = s_services();
    if (g_what == 0) Decoder(services);
    if (g_what == 1) Saves(services);
    if (g_what == 2) Hand(services);
    if (g_what == 3) Busy(services);
    Say("end", 0, 0);
    End();
}
