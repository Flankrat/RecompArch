// SPDX-License-Identifier: GPL-3.0-or-later
// Save data through the console's own functions for it. "all" goes through every way there is (saves.txt); the other arguments are for
// the tests that end the program in between. What the structures mean: PSL1GHT's sysutil/save.h.
#include "ps3.h"
#define FUNCTION(library, name, id, ...) s64 name(__VA_ARGS__); WISH(library, name, id)
typedef const void* P;
FUNCTION(cellSysutil, auto_load2, 0xfbd5c856, u32, P, u32, P, P, P, u32, u64);
FUNCTION(cellSysutil, auto_save2, 0x8b7ed64b, u32, P, u32, P, P, P, u32, u64);
FUNCTION(cellSysutil, auto_load, 0xc22c79b5, u32, P, u32, P, P, P, u32);
FUNCTION(cellSysutil, auto_save, 0xf8a175ec, u32, P, u32, P, P, P, u32);
FUNCTION(cellSysutil, fixed_load2, 0x2a8eada2, u32, P, P, P, P, P, u32, u64);
FUNCTION(cellSysutil, fixed_save2, 0x2aae9ef5, u32, P, P, P, P, P, u32, u64);
FUNCTION(cellSysutil, fixed_load, 0x50183b44, u32, P, P, P, P, P, u32);
FUNCTION(cellSysutil, fixed_save, 0x41bc2ca1, u32, P, P, P, P, P, u32);
FUNCTION(cellSysutil, list_load2, 0x1dfbfdd6, u32, P, P, P, P, P, u32, u64);
FUNCTION(cellSysutil, list_save2, 0x2de0d663, u32, P, P, P, P, P, u32, u64);
FUNCTION(cellSysutil, list_load, 0xef5a353d, u32, P, P, P, P, P, u32);
FUNCTION(cellSysutil, list_save, 0x3dbd2314, u32, P, P, P, P, P, u32);
FUNCTION(cellSysutil, fixed_delete, 0xced17573, P, P, P, P, u32, u64);
FUNCTION(cellSysutil, delete1, 0xa4ed7dfe, u32);
FUNCTION(cellSysutil, delete2, 0xedadd797, u32);
FUNCTION(cellSysutil, overlay, 0xe7fa820b, u32);
FUNCTION(cellSysutil, get_overlay, 0xb96f2f5d, void);
// nine and ten arguments: from the ninth on they lie on the stack, 112 bytes above its end, and have to be handed on
#define LONG_WISH(library, name, id) \
    __asm__(".section .ps3.ids." #library ",\"a\"\n .long " #id "\n" \
            ".section .ps3.slots." #library ",\"aw\"\n slot_" #name ": .long 0\n" \
            ".section .opd,\"aw\"\n .align 3\n" #name ": .quad ." #name ",.TOC.@tocbase,0\n" \
            ".text\n." #name ": mflr 0\n std 0,16(1)\n stdu 1,-160(1)\n std 2,40(1)\n ld 0,272(1)\n std 0,112(1)\n ld 0,280(1)\n std 0,120(1)\n" \
            " lis 12,slot_" #name "@ha\n lwz 12,slot_" #name "@l(12)\n lwz 11,0(12)\n lwz 2,4(12)\n mtctr 11\n bctrl\n ld 2,40(1)\n addi 1,1,160\n ld 0,16(1)\n mtlr 0\n blr\n")
#undef WISH
#define WISH LONG_WISH
FUNCTION(cellSysutil, user_auto_load, 0xcdc6aefd, u32, u32, P, u32, P, P, P, u32, u64);
FUNCTION(cellSysutil, user_auto_save, 0x52aac4fa, u32, u32, P, u32, P, P, P, u32, u64);
FUNCTION(cellSysutil, list_auto_load, 0x21425307, u32, u32, P, P, P, P, P, u32, u64);
FUNCTION(cellSysutil, list_auto_save, 0x4dd03a4e, u32, u32, P, P, P, P, P, u32, u64);
FUNCTION(cellSysutil, user_list_auto_load, 0x248bd1d8, u32, u32, u32, P, P, P, P, P, u32, u64);
FUNCTION(cellSysutil, user_list_auto_save, 0x0e091c36, u32, u32, u32, P, P, P, P, P, u32, u64);
FUNCTION(cellSysutil, user_fixed_load, 0x6e7264ed, u32, u32, P, P, P, P, P, u32, u64);
FUNCTION(cellSysutil, user_fixed_save, 0x40b34847, u32, u32, P, P, P, P, P, u32, u64);
FUNCTION(cellSysutil, user_list_load, 0x39dd8425, u32, u32, P, P, P, P, P, u32, u64);
FUNCTION(cellSysutil, user_list_save, 0x0f03cfb0, u32, u32, P, P, P, P, P, u32, u64);

typedef struct { s32 result; u32 progress; s32 missing; u32 message, user; } Result;
typedef struct { u32 what, reserved, type; u8 id[16]; u32 name, offset, size, room, memory; } FileWish;
typedef struct { char title[128], subtitle[128], detail[1024]; u32 no_copies, level; char list[8]; u8 reserved[256]; } Texts;

static u8 work[4096];
static struct { u32 folders, files, reserved[6], size, memory; } buffer = { 8, 8, { 0 }, sizeof work, 0 };
static const char prefix[] = "TEST00001-";
static struct { u32 sort, order, prefix, reserved; } settings;
static Function f_status, f_file, f_list, f_fixed, f_done;

static const char* folder;  // the one the game chooses
static const char* title;
static char content[4096];
static u32 length, step, quiet, with_icon, again, answer, focus, offered, user_seen, at_once;
static const char* file = "DATA.BIN";
static void second_one(void);
static u32 length_of(const char* t)
{
    u32 n = 0;
    while (t[n]) n++;
    return n;
}
static void copy(char* to, const char* from) { memcpy(to, from, length_of(from) + 1); }

static void on_status(Result* r, const u32* in, u32* out)
{
    static Texts texts;
    user_seen = r->user;
    if (at_once) second_one();
    if (!quiet)
    {
        say(in[1] ? "  new " : "  there ");
        say((const char*)in + 32); // its folder
        if (!in[1])
        {
            say(" \"");
            say((const char*)in + 64);
            say("\"");
        }
        const u8* e = (const u8*)(u64)in[409];
        for (u32 k = 0; k < in[408]; k++, e += 56)
        {
            say(" ");
            say((const char*)e + 40);
            const char type[3] = { ':', (char)('0' + ((const u32*)e)[0]), 0 };
            say(type);
            const char size[3] = { ',', (char)('0' + ((const u32*)e)[3] % 10), 0 };
            say(size);
        }
        say("\n");
    }
    if (title)
    {
        copy(texts.title, title);
        copy(texts.subtitle, "some words");
        copy(texts.detail, "more words");
        copy(texts.list, "LISTED");
        texts.level = 2;
        out[0] = (u32)(u64)&texts;
        out[1] = again;
    }
    r->result = (s32)answer;
    if (answer == (u32)-5) r->message = (u32)(u64)"not today";
}
static void on_save(Result* r, const u32* in, FileWish* w)
{
    (void)in;
    w->what = 1;
    if (step == 0 && with_icon)
    {
        w->type = 2;
        w->memory = (u32)(u64)"not really a picture", w->size = 20;
    }
    else if (step <= 1)
    {
        step = 1;
        w->type = 0; // a protected one
        w->name = (u32)(u64)file;
        w->memory = (u32)(u64)content, w->size = w->room = length;
    }
    else r->result = 1;
    step++;
}
static void on_load(Result* r, const u32* in, FileWish* w)
{
    if (step++) return r->result = 1, length = in[0], (void)0;
    w->what = 0;
    w->type = 0;
    w->name = (u32)(u64)"DATA.BIN";
    w->memory = (u32)(u64)content, w->room = sizeof content;
}
static void second_one(void) // while the first isn't through yet
{
    at_once = 0;
    say_hex("  a second at once", (u32)auto_save2(0, "TEST00001-E", 0, &buffer, f_status.w, f_file.w, 0, 0));
}
static void on_list(Result* r, const u32* in, u32* out) // (all of them, for the player to choose)
{
    static u32 fresh[4];
    (void)r;
    say_number("  listed", in[0] * 10 + in[1]);
    out[0] = focus, out[2] = in[1], out[3] = in[2];
    fresh[1] = (u32)(u64)folder;
    if (offered) out[4] = (u32)(u64)fresh;
}
static void on_fixed(Result* r, const u32* in, u32* out)
{
    (void)r;
    const char* const first = (const char*)(u64)in[2];
    if (in[1]) say("  first "), say(first), say(" "), say(first + 32), say("\n");
    out[0] = (u32)(u64)folder;
}
static void on_done(Result* r, const u32* in)
{
    (void)r;
    say_hex("  done", in[0]);
    say((const char*)(in + 1));
    say("\n");
}

static void ready(const char* name, const char* text, const char* what)
{
    folder = name, title = what, step = 0;
    if (!text) return memset(content, 0, sizeof content), (void)0;
    copy(content, text);
    length = length_of(text);
}
static void loaded(const char* how, u32 e)
{
    say(how);
    if (e) return say_hex("", e);
    content[length] = 0;
    say(" read: ");
    say(content);
    say("\n");
}

static void every_way(void)
{
    const char *const a = "TEST00001-A", *const b = "TEST00001-B", *const c = "TEST00001-C";
    say_hex("nothing to load", (u32)auto_load2(0, a, 0, &buffer, f_status.w, f_file.w, 0, 0));
    f_file = function_of((void*)on_save);
#define SAVE(name, text, what, how, call) (ready(name, text, what), f_file = function_of((void*)on_save), say_hex(how, (u32)call))
#define LOAD(name, how, call) (ready(name, 0, 0), f_file = function_of((void*)on_load), loaded(how, (u32)call))
    with_icon = 1;
    SAVE(a, "first", "The first", "auto_save2", auto_save2(0, a, 0, &buffer, f_status.w, f_file.w, 0, 0x1234));
    say_hex("its own number", user_seen);
    with_icon = 0;
    LOAD(a, "auto_load2", auto_load2(0, a, 0, &buffer, f_status.w, f_file.w, 0, 0));
    SAVE(b, "second", "The second", "auto_save", auto_save(0, b, 0, &buffer, f_status.w, f_file.w, 0));
    LOAD(b, "auto_load", auto_load(0, b, 0, &buffer, f_status.w, f_file.w, 0));
    settings.sort = 1, settings.order = 1; // by title, going up
    SAVE(a, "third", 0, "fixed_save2", fixed_save2(0, &settings, &buffer, f_fixed.w, f_status.w, f_file.w, 0, 0));
    LOAD(a, "fixed_load2", fixed_load2(0, &settings, &buffer, f_fixed.w, f_status.w, f_file.w, 0, 0));
    settings.order = 0; // going down
    SAVE(b, "4th", 0, "fixed_save", fixed_save(0, &settings, &buffer, f_fixed.w, f_status.w, f_file.w, 0));
    LOAD(b, "fixed_load", fixed_load(0, &settings, &buffer, f_fixed.w, f_status.w, f_file.w, 0));
    SAVE(b, "fifth", 0, "list_auto_save", list_auto_save(0, 0, &settings, &buffer, f_fixed.w, f_status.w, f_file.w, 0, 0x55));
    say_hex("its own number", user_seen);
    LOAD(b, "list_auto_load", list_auto_load(0, 0, &settings, &buffer, f_fixed.w, f_status.w, f_file.w, 0, 0));
    // the player would choose: a new one where there is one, otherwise what stands first, or last
    offered = 1;
    SAVE(c, "sixth", "The sixth", "list_save2", list_save2(0, &settings, &buffer, f_list.w, f_status.w, f_file.w, 0, 0));
    offered = 0, focus = 2;
    settings.order = 0;
    LOAD(0, "list_load2", list_load2(0, &settings, &buffer, f_list.w, f_status.w, f_file.w, 0, 0));
    focus = 1;
    LOAD(0, "list_load", list_load(0, &settings, &buffer, f_list.w, f_status.w, f_file.w, 0));
    SAVE(0, "6b", 0, "list_save", list_save(0, &settings, &buffer, f_list.w, f_status.w, f_file.w, 0));
    again = 2; // everything that was in it goes first, the picture too
    SAVE(a, "seventh", "The seventh", "user_auto_save", user_auto_save(0, 1, a, 0, &buffer, f_status.w, f_file.w, 0, 0x99));
    say_hex("its own number", user_seen);
    again = 0, with_icon = 1;
    LOAD(a, "user_auto_load", user_auto_load(0, 1, a, 0, &buffer, f_status.w, f_file.w, 0, 0));
    SAVE(b, "8", 0, "user_fixed_save", user_fixed_save(0, 1, &settings, &buffer, f_fixed.w, f_status.w, f_file.w, 0, 0));
    with_icon = 0;
    LOAD(b, "user_fixed_load", user_fixed_load(0, 1, &settings, &buffer, f_fixed.w, f_status.w, f_file.w, 0, 0));
    SAVE(b, "9", 0, "user_list_auto_save", user_list_auto_save(0, 1, 0, &settings, &buffer, f_fixed.w, f_status.w, f_file.w, 0, 0x77));
    say_hex("its own number", user_seen);
    LOAD(b, "user_list_auto_load", user_list_auto_load(0, 1, 0, &settings, &buffer, f_fixed.w, f_status.w, f_file.w, 0, 0));
    SAVE(0, "10", 0, "user_list_save", user_list_save(0, 1, &settings, &buffer, f_list.w, f_status.w, f_file.w, 0, 0));
    LOAD(0, "user_list_load", user_list_load(0, 1, &settings, &buffer, f_list.w, f_status.w, f_file.w, 0, 0));
    // what goes wrong leaves everything as it was
    answer = (u32)-5;
    SAVE(a, "never", 0, "auto_save2", auto_save2(0, a, 0, &buffer, f_status.w, f_file.w, 0, 0));
    answer = 0;
    SAVE("..", "never", "x", "auto_save2", auto_save2(0, "..", 0, &buffer, f_status.w, f_file.w, 0, 0));
    SAVE("a/b", "never", "x", "auto_save2", auto_save2(0, "a/b", 0, &buffer, f_status.w, f_file.w, 0, 0));
    SAVE(".TEST", "never", "x", "auto_save2", auto_save2(0, ".TEST", 0, &buffer, f_status.w, f_file.w, 0, 0)); // names with a dot in front, behind, in the middle
    SAVE("TEST.", "never", "x", "auto_save2", auto_save2(0, "TEST.", 0, &buffer, f_status.w, f_file.w, 0, 0));
    SAVE("TE.ST", "never", "x", "auto_save2", auto_save2(0, "TE.ST", 0, &buffer, f_status.w, f_file.w, 0, 0));
    file = ".DATA";
    SAVE(a, "never", 0, "auto_save2", auto_save2(0, a, 0, &buffer, f_status.w, f_file.w, 0, 0));
    file = "DATA.";
    SAVE(a, "never", 0, "auto_save2", auto_save2(0, a, 0, &buffer, f_status.w, f_file.w, 0, 0));
    file = "DATA.BIN", at_once = 1;
    SAVE("TEST00001-D", "never", 0, "auto_save2", auto_save2(0, "TEST00001-D", 0, &buffer, f_status.w, f_file.w, 0, 0)); // a new one without texts
    LOAD(a, "auto_load2", auto_load2(0, a, 0, &buffer, f_status.w, f_file.w, 0, 0));
    folder = c;
    say_hex("delete", (u32)fixed_delete(&settings, &buffer, f_fixed.w, f_done.w, 0, 0));
    say_hex("not twice", (u32)fixed_delete(&settings, &buffer, f_fixed.w, f_done.w, 0, 0));
    say_number("from a list", (u64)(delete1(0) * 10 + delete2(0)));
    overlay(1);
    say_number("over the game", (u64)get_overlay());
}

static int test(int argc, char** argv)
{
    const char* const k = "TEST00001-K";
    buffer.memory = (u32)(u64)work;
    settings.prefix = (u32)(u64)prefix;
    f_status = function_of((void*)on_status), f_list = function_of((void*)on_list), f_fixed = function_of((void*)on_fixed), f_done = function_of((void*)on_done);
    f_file = function_of((void*)on_load);
    if (argc < 2) return 1;
    if (argv[1][0] == 'a' && argv[1][2] == 'l') return every_way(), 0; // all
    quiet = argv[1][0] != 's';
    if (argv[1][0] == 's') SAVE(k, argc > 2 ? argv[2] : "x", "A save", "auto_save2", auto_save2(0, k, 0, &buffer, f_status.w, f_file.w, 0, 0));
    else if (argv[1][0] == 'l')
    {
        ready(k, 0, 0);
        const u32 e = (u32)auto_load2(0, k, 0, &buffer, f_status.w, f_file.w, 0, 0);
        if (e) return say_hex("load", e), 0;
        content[length] = 0;
        say("read: "), say(content), say("\n");
    }
    else if (argv[1][0] == 'a') // always: 4096 times the same letter, the next time the next one
    {
        say("begin\n");
        for (u32 n = 0;; n++)
        {
            ready(k, "", "A save");
            memset(content, 'a' + (int)(n % 26), sizeof content);
            length = sizeof content;
            f_file = function_of((void*)on_save);
            if (auto_save2(0, k, 0, &buffer, f_status.w, f_file.w, 0, 0)) return 2;
        }
    }
    else // whole: is it one of these?
    {
        ready(k, 0, 0);
        const u32 e = (u32)auto_load2(0, k, 0, &buffer, f_status.w, f_file.w, 0, 0);
        u32 same = 0;
        while (same < length && content[same] == content[0]) same++;
        if (e || (same != length && !(length == 5 && content[0] == 'b' && content[4] == 'n'))) return say_hex("not whole", e), 0; // ("begin" was the first)
        say_number("whole:", length);
    }
    return 0;
}
