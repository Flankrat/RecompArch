// SPDX-License-Identifier: GPL-3.0-or-later
// What the PlayStation 3 test programs stand on: system calls, wishes for system functions, printing. Numbers and
// structures as PSL1GHT's headers (MIT) give them.
#pragma once
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long u64;
typedef int s32;
typedef long s64;
#define UNUSED __attribute__((unused))

typedef struct { u64 r3, r4, r5, r6, r7; } Answer;
UNUSED static Answer call_all(u64 number, u64 a, u64 b, u64 c, u64 d, u64 e, u64 f)
{
    register u64 r3 __asm__("3") = a;
    register u64 r4 __asm__("4") = b;
    register u64 r5 __asm__("5") = c;
    register u64 r6 __asm__("6") = d;
    register u64 r7 __asm__("7") = e;
    register u64 r8 __asm__("8") = f;
    register u64 r11 __asm__("11") = number;
    __asm__ volatile("sc" : "+r"(r3), "+r"(r4), "+r"(r5), "+r"(r6), "+r"(r7), "+r"(r8), "+r"(r11) : : "0", "9", "10", "12", "lr", "ctr", "cr0", "cr1", "cr5", "cr6", "cr7", "xer", "memory");
    return (Answer){ r3, r4, r5, r6, r7 };
}
#define PICK(_1, _2, _3, _4, _5, _6, _7, name, ...) name
#define CALL1(n) call_all(n, 0, 0, 0, 0, 0, 0)
#define CALL2(n, a) call_all(n, (u64)(a), 0, 0, 0, 0, 0)
#define CALL3(n, a, b) call_all(n, (u64)(a), (u64)(b), 0, 0, 0, 0)
#define CALL4(n, a, b, c) call_all(n, (u64)(a), (u64)(b), (u64)(c), 0, 0, 0)
#define CALL5(n, a, b, c, d) call_all(n, (u64)(a), (u64)(b), (u64)(c), (u64)(d), 0, 0)
#define CALL6(n, a, b, c, d, e) call_all(n, (u64)(a), (u64)(b), (u64)(c), (u64)(d), (u64)(e), 0)
#define CALL7(n, a, b, c, d, e, f) call_all(n, (u64)(a), (u64)(b), (u64)(c), (u64)(d), (u64)(e), (u64)(f))
UNUSED static u32 result_of(Answer a) { return (u32)a.r3; }
#define call(...) result_of(PICK(__VA_ARGS__, CALL7, CALL6, CALL5, CALL4, CALL3, CALL2, CALL1, )(__VA_ARGS__))

// A function of a system library: a place the system fills in, and a few instructions that go where it points
#define WISH(library, name, id) \
    __asm__(".section .ps3.ids." #library ",\"a\"\n .long " #id "\n" \
            ".section .ps3.slots." #library ",\"aw\"\n slot_" #name ": .long 0\n" \
            ".section .opd,\"aw\"\n .align 3\n" #name ": .quad ." #name ",.TOC.@tocbase,0\n" \
            ".text\n." #name ": mflr 0\n std 0,16(1)\n stdu 1,-128(1)\n std 2,112(1)\n lis 12,slot_" #name "@ha\n lwz 12,slot_" #name "@l(12)\n" \
            " lwz 11,0(12)\n lwz 2,4(12)\n mtctr 11\n bctrl\n ld 2,112(1)\n addi 1,1,128\n ld 0,16(1)\n mtlr 0\n blr\n")
s32 thread_create(u64* id, const u32* function, u64 argument, s32 priority, u64 stack, u64 flags, const char* name);
void thread_exit(u64 value) __attribute__((noreturn));
s32 thread_get_id(u64* id);
s32 once(u32* word, const u32* function);
s64 system_time(void);
void process_exit(s32 code) __attribute__((noreturn));
s32 lw_create(void* m, const void* attributes);
s32 lw_destroy(void* m);
s32 lw_lock(void* m, u64 timeout);
s32 lw_trylock(void* m);
s32 lw_unlock(void* m);
s32 lwcond_create(void* c, void* m, const void* attributes);
s32 lwcond_wait(void* c, u64 timeout);
s32 lwcond_signal(void* c);
s32 not_there(void);
s32 fs_open(const char* path, s32 flags, s32* number, const void* argument, u64 size);
s32 fs_read(s32 number, void* to, u64 size, u64* got);
s32 fs_close(s32 number);
WISH(sysPrxForUser, thread_create, 0x24a1ea07);
WISH(sysPrxForUser, thread_exit, 0xaff080a4);
WISH(sysPrxForUser, thread_get_id, 0x350d454e);
WISH(sysPrxForUser, once, 0xa3e3be68);
WISH(sysPrxForUser, system_time, 0x8461e528);
WISH(sysPrxForUser, process_exit, 0xe6f2c1e7);
WISH(sysPrxForUser, lw_create, 0x2f85c0ef);
WISH(sysPrxForUser, lw_destroy, 0xc3476d0c);
WISH(sysPrxForUser, lw_lock, 0x1573dc3f);
WISH(sysPrxForUser, lw_trylock, 0xaeb78725);
WISH(sysPrxForUser, lw_unlock, 0x1bc200f4);
WISH(sysPrxForUser, lwcond_create, 0xda0eb71a);
WISH(sysPrxForUser, lwcond_wait, 0x2a6d9d51);
WISH(sysPrxForUser, lwcond_signal, 0xef87a695);
WISH(sysPrxForUser, not_there, 0x12345678);
WISH(sys_fs, fs_open, 0x718bf5f8);
WISH(sys_fs, fs_read, 0x4d5ff8e2);
WISH(sys_fs, fs_close, 0x2cb51f0d);
s32 audio_init(void);
s32 audio_quit(void);
s32 audio_open(const void* wish, u32* port);
s32 audio_start(u32 port);
s32 audio_stop(u32 port);
s32 audio_close(u32 port);
s32 audio_config(u32 port, void* config);
s32 audio_queue(u32* queue, u64* key);
s32 audio_set_queue(u64 key);
s32 audio_remove_queue(u64 key);
s32 pad_init(u32 most);
s32 pad_end(void);
s32 pad_info2(void* info);
s32 pad_data(u32 port, void* data);
s32 pad_set(u32 port, u32 setting);
s32 pad_rumble(u32 port, const void* motors);
s32 util_register(s32 slot, const u32* function, u64 argument);
s32 util_check(void);
s32 util_parameter(s32 which, s32* value);
s32 gcm_init(u32* context, u32 command_size, u32 io_size, u32 io_address);
s32 gcm_configuration(void* c);
volatile u32* gcm_control(void);
volatile u32* gcm_label(u32 n);
s32 gcm_offset(u32 address, u32* offset);
s32 gcm_address(u32 offset, u32* address);
s32 gcm_buffer(u32 id, u32 offset, u32 pitch, u32 width, u32 height);
s32 gcm_flip(u32 context, u32 id);
s32 gcm_wait_flip(u32 context);
u32 gcm_status(void);
s32 gcm_reset_status(void);
s32 gcm_map(u32 address, u32 size, u32* offset);
s32 gcm_beat_handler(const u32* function);
s32 gcm_flip_handler(const u32* function);
s32 video_available(u32 out, u32 mode, u32 aspect, u32 option);
s32 video_resolution(u32 mode, u16* size);
s32 video_configure(u32 out, const void* c, void* option, s32 blocking);
s32 module_load(u32 id);
s32 module_unload(u32 id);
s32 module_loaded(u32 id);
WISH(cellAudio, audio_init, 0x0b168f92);
WISH(cellAudio, audio_quit, 0xca5ac370);
WISH(cellAudio, audio_open, 0xcd7bc431);
WISH(cellAudio, audio_start, 0x89be28f2);
WISH(cellAudio, audio_stop, 0x5b1e2c73);
WISH(cellAudio, audio_close, 0x4129fe2d);
WISH(cellAudio, audio_config, 0x74a66af0);
WISH(cellAudio, audio_queue, 0x04af134e);
WISH(cellAudio, audio_set_queue, 0x377e0cd9);
WISH(cellAudio, audio_remove_queue, 0xff3626fd);
WISH(sys_io, pad_init, 0x1cf98800);
WISH(sys_io, pad_end, 0x4d9b75d5);
WISH(sys_io, pad_info2, 0xa703a51d);
WISH(sys_io, pad_data, 0x8b72cda1);
WISH(sys_io, pad_set, 0x578e3c98);
WISH(sys_io, pad_rumble, 0xf65544ee);
WISH(cellSysutil, util_register, 0x9d98afa0);
WISH(cellSysutil, util_check, 0x189a74da);
WISH(cellSysutil, util_parameter, 0x40e895d3);
WISH(cellGcmSys, gcm_init, 0x15bae46b);
WISH(cellGcmSys, gcm_configuration, 0xe315a0b2);
WISH(cellGcmSys, gcm_control, 0xa547adde);
WISH(cellGcmSys, gcm_label, 0xf80196c1);
WISH(cellGcmSys, gcm_offset, 0x21ac3697);
WISH(cellGcmSys, gcm_address, 0x2a6fba9c);
WISH(cellGcmSys, gcm_buffer, 0xa53d12ae);
WISH(cellGcmSys, gcm_flip, 0xdc09357e);
WISH(cellGcmSys, gcm_wait_flip, 0x983fb9aa);
WISH(cellGcmSys, gcm_status, 0x72a577ce);
WISH(cellGcmSys, gcm_reset_status, 0xb2e761d4);
WISH(cellGcmSys, gcm_map, 0xa114ec67);
WISH(cellGcmSys, gcm_beat_handler, 0xa91b0402);
WISH(cellGcmSys, gcm_flip_handler, 0xa41ef7e8);
WISH(cellSysutil, video_available, 0xa322db75);
WISH(cellSysutil, video_resolution, 0xe558748d);
WISH(cellSysutil, video_configure, 0x0bae8772);
WISH(cellSysmodule, module_load, 0x32267a31);
WISH(cellSysmodule, module_unload, 0x112a5ee9);
WISH(cellSysmodule, module_loaded, 0x5a59e258);
// the list of wishes: one entry per library (the linker script counts them)
#define LIBRARY(name) \
    __asm__(".section .ps3.names,\"a\"\nname_" #name ": .asciz \"" #name "\"\n" \
            ".section .ps3.wishes,\"a\"\n .long 0x2c000001\n .short 9,count_" #name "\n" \
            " .long 0,0,name_" #name ",ids_" #name ",slots_" #name ",0,0,0,0\n")
LIBRARY(sysPrxForUser);
LIBRARY(sys_fs);
LIBRARY(cellAudio);
LIBRARY(sys_io);
LIBRARY(cellSysutil);
LIBRARY(cellSysmodule);
LIBRARY(cellGcmSys);
__asm__(".section .ps3.parameters,\"a\"\n .long 0x28,0x1b434cec,0x330000,0,0,0,ps3_wishes,ps3_wishes_end,0,0\n"
        ".section .ps3.process,\"a\"\n .long 0x20,0x13bcc5f6,0x9000,0x192001,1000,0x10000,0x100000,0\n");

// ---- printing
UNUSED static void say(const char* text)
{
    u32 n = 0, written;
    while (text[n]) n++;
    call(403, 0, text, n, &written);
}
UNUSED static void say_number(const char* what, u64 v)
{
    char line[24];
    int k = 23;
    line[k] = 0;
    line[--k] = '\n';
    do line[--k] = (char)('0' + v % 10); while (v /= 10);
    say(what);
    say(" ");
    say(line + k);
}
UNUSED static void say_hex(const char* what, u32 v)
{
    char line[10];
    for (int k = 7; k >= 0; k--, v >>= 4) line[k] = "0123456789ABCDEF"[v & 15];
    line[8] = '\n';
    line[9] = 0;
    say(what);
    say(" ");
    say(line);
}
void* memcpy(void* to, const void* from, unsigned long n)
{
    for (unsigned long k = 0; k < n; k++) ((u8*)to)[k] = ((const u8*)from)[k];
    return to;
}
void* memset(void* to, int v, unsigned long n)
{
    for (unsigned long k = 0; k < n; k++) ((u8*)to)[k] = (u8)v;
    return to;
}

// ---- threads
// the system wants a function as two 32-bit words, the compiler's own have two of 64 bits
typedef struct { u32 w[2]; } Function;
UNUSED static Function function_of(void* f)
{
    u64* volatile words = f; // (volatile: the compiler thinks nobody can look at a function, and would drop it)
    return (Function){ { (u32)words[0], (u32)words[1] } };
}
UNUSED static u64 start_thread(void (*f)(u64), u64 argument, s32 priority)
{
    u64 id = 0;
    const Function d = function_of((void*)f);
    const s32 e = thread_create(&id, d.w, argument, priority, 0x8000, 1, "test");
    if (e) say_hex("thread_create", (u32)e);
    return id;
}
UNUSED static u64 join(u64 id)
{
    u64 value = 0;
    const u32 e = call(44, id, &value);
    if (e) say_hex("join", e);
    return value;
}
static int test(int argc, char** argv);
void begin(int argc, char** argv) { process_exit(test(argc, argv)); }
__asm__(".section .rodata\n .align 3\n .globl _start\n_start: .quad ._start,.TOC.@tocbase\n"
        ".text\n._start: stdu 1,-128(1)\n bl begin\n nop\n trap\n");
