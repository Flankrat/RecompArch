// SPDX-License-Identifier: GPL-3.0-or-later
// The system's small C library, files in the background, and what a game asks for that isn't connected here: a network, a mouse. What
// it should print: basics.txt.
#include "ps3.h"
LIBRARY(cellNetCtl);
#define FUNCTION(library, name, id, ...) s64 name(__VA_ARGS__); WISH(library, name, id)
typedef const char* T;
FUNCTION(sysPrxForUser, str_len, 0x2d36462b, T);
FUNCTION(sysPrxForUser, str_cmp, 0x459b4393, T, T);
FUNCTION(sysPrxForUser, str_ncmp, 0x04e83d2c, T, T, u64);
FUNCTION(sysPrxForUser, str_ncasecmp, 0x1ca525a2, T, T, u64);
FUNCTION(sysPrxForUser, str_cpy, 0x99c88692, char*, T);
FUNCTION(sysPrxForUser, str_ncpy, 0xd3039d4d, char*, T, u64);
FUNCTION(sysPrxForUser, str_cat, 0x052d29a6, char*, T);
FUNCTION(sysPrxForUser, str_ncat, 0x996f7cf8, char*, T, u64);
FUNCTION(sysPrxForUser, str_chr, 0x7498887b, T, s32);
FUNCTION(sysPrxForUser, str_rchr, 0x191f0c4a, T, s32);
FUNCTION(sysPrxForUser, mem_cmp, 0xfb5db080, const void*, const void*, u64);
FUNCTION(sysPrxForUser, mem_chr, 0x3bd53c7b, const void*, s32, u64);
FUNCTION(sysPrxForUser, mem_cpy, 0x6bf66ea7, void*, const void*, u64);
FUNCTION(sysPrxForUser, mem_move, 0x27427742, void*, const void*, u64);
FUNCTION(sysPrxForUser, mem_set, 0x68b9b011, void*, s32, u64);
FUNCTION(sysPrxForUser, to_lower, 0x4b2f301a, s32);
FUNCTION(sysPrxForUser, to_upper, 0xeef75113, s32);
FUNCTION(sysPrxForUser, put_char, 0xe66bac36, s32);
FUNCTION(sysPrxForUser, console_write, 0xf57e1d6f, T, u32);
FUNCTION(sysPrxForUser, sys_malloc, 0xbdb18f83, u64);
FUNCTION(sysPrxForUser, sys_memalign, 0x318f17e1, u64, u64);
FUNCTION(sysPrxForUser, sys_free, 0xf7f7fb20, u64);
FUNCTION(sysPrxForUser, sys_qsort, 0xc4fd6121, void*, u64, u64, const u32*);
FUNCTION(sysPrxForUser, sys_random, 0x71a8472a, void*, u64);
FUNCTION(sysPrxForUser, is_stack, 0x4f7172c9, const void*);
FUNCTION(sysPrxForUser, v_printf, 0xfa7f693d, T, const u64*);
FUNCTION(sysPrxForUser, v_sprintf, 0x791b9219, char*, T, const u64*);
FUNCTION(sysPrxForUser, v_snprintf, 0x0618936b, char*, u64, T, const u64*);
FUNCTION(sysPrxForUser, lwcond_signal_to, 0x52aadadf, void*, u64);
FUNCTION(cellNetCtl, net_start, 0xbd5a59fc, void);
FUNCTION(cellNetCtl, net_end, 0x105ee2cb, void);
FUNCTION(cellNetCtl, net_state, 0x8b3eba69, u32*);
FUNCTION(cellNetCtl, net_info, 0x1e585b5d, s32, void*);
FUNCTION(cellNetCtl, net_nat, 0x3a12865f, void*);
FUNCTION(cellNetCtl, net_add, 0x0ce13c6b, const u32*, void*, u32*);
FUNCTION(cellNetCtl, net_remove, 0x901815c3, u32);
FUNCTION(cellNetCtl, net_dialog, 0x04459230, const void*);
FUNCTION(cellNetCtl, net_dialog_abort, 0x71d53210, void);
FUNCTION(cellNetCtl, net_dialog_end, 0x0f1f13d3, void*);
FUNCTION(sys_io, mouse_start, 0xc9030138, u32);
FUNCTION(sys_io, mouse_end, 0xe10183ce, void);
FUNCTION(sys_io, mouse_info, 0x5baf30fb, void*);
FUNCTION(sys_io, mouse_data, 0x3138e632, u32, void*);
FUNCTION(sys_io, mouse_list, 0x6bd131f0, u32, void*);
FUNCTION(sys_io, mouse_raw, 0xa328cc35, u32, void*);
FUNCTION(sys_io, mouse_clear, 0x3ef66b95, u32);
FUNCTION(sys_fs, fs_access, 0x06e681ed, T, s32);
FUNCTION(sys_fs, fs_free, 0xaa3b4bcd, T, u32*, u64*);
FUNCTION(sys_fs, aio_start, 0xdb869f20, T);
FUNCTION(sys_fs, aio_end, 0x9f951810, T);
FUNCTION(sys_fs, aio_read, 0xc1c507e7, void*, s32*, const u32*);
FUNCTION(sys_fs, aio_write, 0x4cef342e, void*, s32*, const u32*);
FUNCTION(sys_fs, aio_cancel, 0x7f13fc8c, s32);
FUNCTION(cellSysutil, cache_mount, 0x1e7bff94, void*);
FUNCTION(cellSysutil, cache_clear, 0x744c1544, void);
FUNCTION(cellSysutil, disc_register, 0xdfdd302e, const u32*, const u32*);
FUNCTION(cellSysutil, disc_unregister, 0xedc34e1a, void);
FUNCTION(cellSysutil, screens, 0x75bbb672, u32);
FUNCTION(cellSysutil, screen_info, 0x1e930eef, u32, u32, void*);
FUNCTION(cellSysutil, screen_register, 0x8e8bc444, u32, const u32*, void*);
FUNCTION(cellSysutil, screen_unregister, 0x7871bed4, u32);
FUNCTION(cellSysutil, screen_kind, 0xcfdf24bb, u32, u32);
// as many arguments as one likes: from the ninth on they lie on the stack, and have to be handed on (as in saves.c)
#undef WISH
#define WISH(library, name, id) \
    __asm__(".section .ps3.ids." #library ",\"a\"\n .long " #id "\n" \
            ".section .ps3.slots." #library ",\"aw\"\n slot_" #name ": .long 0\n" \
            ".section .opd,\"aw\"\n .align 3\n" #name ": .quad ." #name ",.TOC.@tocbase,0\n" \
            ".text\n." #name ": mflr 0\n std 0,16(1)\n stdu 1,-160(1)\n std 2,40(1)\n ld 0,272(1)\n std 0,112(1)\n ld 0,280(1)\n std 0,120(1)\n" \
            " lis 12,slot_" #name "@ha\n lwz 12,slot_" #name "@l(12)\n lwz 11,0(12)\n lwz 2,4(12)\n mtctr 11\n bctrl\n ld 2,40(1)\n addi 1,1,160\n ld 0,16(1)\n mtlr 0\n blr\n")
s32 sys_printf(T, ...);
s32 sys_sprintf(char*, T, ...);
s32 sys_snprintf(char*, u64, T, ...);
WISH(sysPrxForUser, sys_printf, 0x9f04f7af);
WISH(sysPrxForUser, sys_sprintf, 0xa1f9eafe);
WISH(sysPrxForUser, sys_snprintf, 0x06574237);

static char room[256], other[256];
static void texts(void)
{
    say_number("length", (u64)str_len("seven!!") * 10 + (u64)str_len(""));
    say_number("same", str_cmp("abc", "abc") == 0 && str_ncmp("abcd", "abce", 3) == 0 && str_ncasecmp("HeLLo", "hEllO!", 5) == 0);
    say_number("smaller", str_cmp("abc", "abd") < 0 && str_cmp("ab", "abc") < 0 && str_ncmp("abc\0x", "abc\0y", 9) == 0 && str_cmp("a", "\xE9") < 0);
    say_number("larger", str_cmp("b", "abc") > 0 && str_ncasecmp("Z", "a", 1) > 0 && mem_cmp("a\0c", "a\0b", 3) > 0);
    say_number("gives its first back", str_cpy(room, "one") == (s64)room && str_cat(room, " two") == (s64)room && str_ncat(room, " three", 4) == (s64)room);
    say(room);
    say("\n");
    mem_set(room, 'x', 20);
    str_ncpy(room, "ab", 5); // filled with zeros, and no more than that
    say_number("filled", room[1] == 'b' && !room[2] && !room[4] && room[5] == 'x');
    str_ncpy(room, "abcdef", 3); // no zero then
    say_number("cut", room[2] == 'c' && !room[3] && room[5] == 'x');
    str_cpy(room, "0123456789");
    mem_move(room + 2, room, 6);
    say(room);
    say("\n");
    mem_cpy(room, "ABC", 3);
    say(room);
    say("\n");
    say_number("where", (u64)(str_chr(room, '2') - (s64)room) * 1000 + (u64)(str_rchr(room, '2') - (s64)room) * 10 + (str_chr(room, 'q') == 0));
    say_number("the end counts", (u64)(str_chr(room, 0) - (s64)room) * 100 + (u64)(mem_chr(room, '9', 10) - (s64)room) * 10 + (mem_chr(room, '9', 9) == 0));
    char letters[5] = { (char)to_lower('Q'), (char)to_lower('['), (char)to_upper('q'), (char)to_upper('{'), 0 };
    say(letters);
    say("\n");
}
static void numbers(void)
{
    sys_printf("%d %i %u %x %X %o %c%c %s\n", -5, 7, 4000000000u, 0xBEEFu, 0xBEEFu, 8, 'o', 'k', "text");
    sys_printf("%5d|%-5d|%05d|%+d|%#x\n", 42, 42, 42, 42, 255);
    sys_printf("%s %d %d %d %d %d %d %d %d\n", "nine", 1, 2, 3, 4, 5, 6, 7, 8);
    sys_printf("%ld %llx %hd %hhu %.3f %8.2f %g %e\n", -5000000000l, 0x123456789ABCDEFul, 70000, 300, 3.14159, -2.5, 0.0001, 12345.0);
    sys_printf("%.3s %*d %-*d| %5s %% %q\n", "abcdef", 6, 12, 6, 12, "ab");
    say_number("counted", (u64)sys_sprintf(room, "%s-%d", "a", 12));
    say(room);
    say("\n");
    mem_set(other, 'x', 20);
    say_number("would be", (u64)sys_snprintf(other, 6, "%s", "much too long"));
    say(other);
    say_number("|", (u64)other[6]);
    say_number("not one letter", (u64)sys_snprintf(other, 0, "%d", 12345));
    const u64 list[4] = { (u64)"list", 12, 0x3FF8000000000000ul, 'z' };
    v_printf("%s %d %.1f %c\n", list);
    say_number("counted", (u64)v_sprintf(room, "%s%d", list) * 10 + (u64)v_snprintf(other, 4, "%s", list));
    say(room);
    say(" ");
    say(other);
    say("\n");
    put_char('p');
    console_write("ut\nnot this", 3);
}

static const u8 *first_of_all, *behind_all;
static u32 strayed;
static int by_first(const u8* a, const u8* b)
{
    if (a < first_of_all || b < first_of_all || a >= behind_all || b >= behind_all) strayed = 1;
    return a[0] - b[0];
}
static s32 by_value(const u32* a, const u32* b) { return *a < *b ? -1 : *a > *b; }
static void memory(void)
{
    static u64 piece[64];
    u32 fine = 1;
    for (u32 k = 0; k < 64; k++)
    {
        const u64 size = 1 + k * 977;
        piece[k] = k % 3 ? (u64)sys_malloc(size) : (u64)sys_memalign(16ul << k % 9, size);
        if (!piece[k] || piece[k] % (k % 3 ? 16 : 16ul << k % 9)) fine = 0;
        mem_set((void*)piece[k], (s32)k, size);
    }
    for (u32 k = 0; k < 64; k++) // none lies in another
        for (u64 j = 0; j < 1 + k * 977; j += 97)
            if (((u8*)piece[k])[j] != k) fine = 0;
    say_number("pieces", fine);
    const u64 large = (u64)sys_malloc(5000000);
    *(volatile u8*)(large + 4999999) = 1;
    for (u32 k = 0; k < 64; k += 2) sys_free(piece[k]);
    for (u32 k = 1; k < 64; k += 2) sys_free(piece[k]);
    sys_free(large);
    sys_free(0);
    say_number("used again", (u64)sys_malloc(5000000) == large);
    say_number("too large", (u64)sys_malloc(0x40000000));
    static u32 v[1000];
    u32 seed = 1;
    for (u32 k = 0; k < 1000; k++) v[k] = (seed = seed * 1103515245 + 12345) >> 16 & 1023;
    const Function f = function_of((void*)by_value);
    sys_qsort(v, 1000, 4, f.w);
    u32 sorted = 1;
    for (u32 k = 1; k < 1000; k++) sorted &= v[k - 1] <= v[k];
    say_number("sorted", sorted);
    // every order of up to four things of three bytes; what lies before and behind them has to stay, and isn't looked at
    static u8 few[18];
    u32 good = 1;
    const Function g = function_of((void*)by_first);
    for (u32 n = 0; n <= 4; n++)
        for (u32 way = 0; way < 1u << 2 * n; way++)
        {
            u32 before = 0, after = 0;
            memset(few, 255, sizeof few);
            first_of_all = few + 3, behind_all = few + 3 + 3 * n;
            for (u32 k = 0; k < n; k++) few[3 + 3 * k] = way >> 2 * k & 3, few[4 + 3 * k] = few[3 + 3 * k] + 7, before += 1u << 4 * few[3 + 3 * k];
            sys_qsort(few + 3, n, 3, g.w);
            for (u32 k = 0; k < n; k++)
            {
                after += 1u << 4 * (few[3 + 3 * k] & 3);
                if (few[4 + 3 * k] != few[3 + 3 * k] + 7 || (k && few[3 * k] > few[3 + 3 * k])) good = 0;
            }
            if (before != after || few[0] != 255 || few[3 + 3 * n] != 255) good = 0;
        }
    say_number("few sorted", good && !strayed);
    u8 r[32] = { 0 };
    say_hex("random", (u32)sys_random(r, 32));
    u32 different = 0;
    for (u32 k = 1; k < 32; k++) different += r[k] != r[k - 1];
    say_number("all sorts of", different > 24);
    say_number("on the stack", (u64)is_stack(r) * 10 + (u64)is_stack(v));
}

static volatile u32 aio_done, aio_first, news[4], told;
static volatile s32 aio_error, aio_id;
static u64 aio_got;
typedef struct { s32 file; u64 where; u32 memory; u64 size, own; } Later;
static void on_done(Later* about, s32 error, s32 id, u64 size)
{
    if (!aio_done++) aio_first = (u32)about->own;
    aio_error |= error;
    aio_id = id;
    aio_got += size;
}
static void files(void)
{
    s32 f, id, second;
    u64 blocks, n;
    u32 block;
    say_hex("not there", (u32)fs_access("/dev_hdd0/later", 0));
    say_hex("start", (u32)aio_start("/dev_hdd0"));
    fs_open("/dev_hdd0/later", 01102, &f, 0, 0);
    say_hex("there", (u32)fs_access("/dev_hdd0/later", 0) | (u32)fs_access("/dev_hdd0", 0));
    const Function done = function_of((void*)on_done);
    str_cpy(room, "written later");
    static Later w, r, none;
    w = (Later){ f, 3, (u32)(u64)room, 13, 1 }, r = (Later){ f, 5, (u32)(u64)other, 6, 2 }, none = (Later){ 99, 0, 0, 0, 0 };
    mem_set(other, 0, 20);
    say_hex("wished", (u32)aio_write(&w, &id, done.w) | (u32)aio_read(&r, &second, done.w));
    say_number("one after the other", (u64)(second - id));
    say_hex("no such file", (u32)aio_read(&none, &second, done.w));
    while (aio_done < 2) call(141, 1000);
    say_number("first", aio_first * 100 + (u32)aio_got);
    say_hex("fine", (u32)aio_error);
    say(other);
    say("\n");
    fs_read(f, room, 1, &n); // (its own place is where it was: at the beginning)
    say_number("the place stays", n == 1 && room[0] == 0);
    aio_read(&r, &id, done.w), aio_read(&r, &second, done.w);
    say_hex("not this one", (u32)aio_cancel(second));
    call(141, 100000);
    say_number("done", aio_done);
    say_hex("too late", (u32)aio_cancel(id));
    fs_close(f);
    say_hex("end", (u32)aio_end("/dev_hdd0") | call(814, "/dev_hdd0/later"));
    say_hex("free", (u32)fs_free("/dev_hdd0", &block, &blocks));
    say_number("GiB", block * blocks >> 30);
    static struct { char id[32], path[1055]; u32 reserved; } cache;
    str_cpy(cache.id, "MADEUP001");
    say_hex("a cache", (u32)cache_mount(&cache));
    say(cache.path);
    say("\n");
    str_cpy(room, cache.path);
    str_cat(room, "/thing");
    fs_open(room, 01101, &f, 0, 0);
    fs_close(f);
    say_hex("once more", (u32)cache_mount(&cache));
    say_hex("still there", (u32)fs_access(room, 0));
    say_hex("empty", (u32)cache_clear());
    say_hex("gone", (u32)fs_access(room, 0));
    str_cpy(cache.id, "../x");
    say_hex("a bad name", (u32)cache_mount(&cache));
}

static void on_news(u64 what, u64 parameter, u64 argument)
{
    if (told < 4) news[told] = (u32)what + (u32)(parameter + argument);
    told++;
}
static void connections(void)
{
    static u32 at[4];
    static u8 info[12 + 127 * 5], screen[456];
    say_hex("before", (u32)net_state(at));
    say_hex("start", (u32)net_start());
    say_hex("twice", (u32)net_start());
    at[0] = 9;
    say_hex("state", (u32)net_state(at));
    say_number("is", at[0]);
    say_hex("cable", (u32)net_info(4, at));
    say_hex("address", (u32)net_info(16, at));
    say_hex("no such thing", (u32)net_info(99, at));
    say_hex("nat", (u32)net_nat(info));
    say_hex("handler", (u32)net_add(0, 0, at));
    say_hex("away", (u32)net_remove(at[0]));
    say_hex("really", (u32)net_remove(at[0]));
    const Function f = function_of((void*)on_news);
    util_register(0, f.w, 0);
    const u64 wish[2] = { 16, 0 };
    u64 result[2] = { 16, 0 };
    say_hex("dialog", (u32)net_dialog(wish) | (u32)net_dialog_abort());
    util_check();
    say_hex("closed", (u32)net_dialog_end(result));
    util_check();
    say_hex("no network", (u32)(result[1] >> 32));
    say_number("told", told);
    for (u32 k = 0; k < 3; k++) say_hex("news", news[k]);
    say_hex("end", (u32)net_end());
    say_hex("no mouse yet", (u32)mouse_data(0, info));
    say_hex("start", (u32)mouse_start(2));
    say_hex("info", (u32)mouse_info(info));
    say_number("mice", info[3] * 10u + info[7]);
    say_hex("nothing", (u32)mouse_data(0, info));
    say_number("nor so", mouse_list(1, info) == mouse_data(0, info) && mouse_raw(0, info) == mouse_data(0, info) && mouse_clear(0) == mouse_data(0, info));
    say_hex("end", (u32)mouse_end());
    say_number("screens", (u64)screens(0) * 10 + (u64)screens(1));
    say_hex("the first", (u32)screen_info(0, 0, screen));
    say_number("ways", screen[4] * 10u + screen[5]);
    say_hex("no second", (u32)screen_info(1, 0, screen));
    say_hex("nobody pulls it out", (u32)screen_register(0, f.w, 0) | (u32)screen_unregister(0) | (u32)screen_kind(0, 0) | (u32)disc_register(f.w, f.w) | (u32)disc_unregister());
}

static u64 light[3];
static u32 light_cond[2];
static volatile u32 where, woken;
static void light_waits(u64 bit)
{
    lw_lock(light, 0);
    where |= (u32)bit;
    if (!lwcond_wait(light_cond, 0)) woken |= (u32)bit;
    lw_unlock(light);
}
static void this_one(void)
{
    static const struct { u32 protocol, recursive; char name[8]; } attributes = { 1, 0x20, "l" };
    lw_create(light, &attributes);
    lwcond_create(light_cond, light, 0);
    const u64 a = start_thread(light_waits, 1, 900), b = start_thread(light_waits, 2, 900);
    while (where != 3) call(141, 100);
    call(141, 1000);
    say_hex("this one", (u32)lwcond_signal_to(light_cond, b));
    join(b);
    say_number("woken", woken);
    say_hex("it doesn't wait", (u32)lwcond_signal_to(light_cond, b));
    lwcond_signal(light_cond);
    join(a);
    say_number("woken", woken);
}

static int test(int argc, char** argv)
{
    (void)argc;
    (void)argv;
    texts();
    numbers();
    memory();
    files();
    connections();
    this_one();
    return 0;
}
