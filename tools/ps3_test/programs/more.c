// SPDX-License-Identifier: GPL-3.0-or-later
// Memory put aside for libraries, message dialogs, and the graphics library's less usual functions. What it should print: more.txt.
#include "ps3.h"
#define FUNCTION(library, name, id, ...) s64 name(__VA_ARGS__); WISH(library, name, id)
typedef const void* P;
FUNCTION(cellSysutil, dialog, 0x7603d3db, u32, P, P, u64);
FUNCTION(cellSysutil, dialog1, 0xf81eca25, u32, P, P, u64);
FUNCTION(cellSysutil, dialog_error, 0x3e22cb4b, u32, P, u64);
FUNCTION(cellSysutil, dialog_abort, 0x62b0f803, void);
FUNCTION(cellSysutil, dialog_close, 0x20543730, float);
FUNCTION(cellSysutil, bar_text, 0x9d6af72a, u32, P);
FUNCTION(cellSysutil, bar_reset, 0x7bc2c8a8, u32);
FUNCTION(cellSysutil, bar_more, 0x94862702, u32, u32);
FUNCTION(cellGcmSys, gcm_fifo, 0xcaabd992, u32);
FUNCTION(cellGcmSys, gcm_fifo_size, 0x9ba451e4, u32, u32);
FUNCTION(cellGcmSys, gcm_default_list, 0xbc982946, void);
FUNCTION(cellGcmSys, gcm_time, 0x5a41c10f, u32);
FUNCTION(cellGcmSys, gcm_value, 0x99d397ac, u32, u32);
FUNCTION(cellGcmSys, gcm_value_in, 0xa6b180ac, u32, u32);
FUNCTION(cellGcmSys, gcm_time_in, 0x2ad4951b, u32, u32);
FUNCTION(cellGcmSys, gcm_report, 0x9a0159af, u32);
FUNCTION(cellGcmSys, gcm_report_in, 0x8572bce2, u32, u32);
FUNCTION(cellGcmSys, gcm_pitch, 0x055bd74d, u32);
FUNCTION(cellGcmSys, gcm_zcull, 0xd34a420d, u32);
FUNCTION(cellGcmSys, gcm_bind_zcull, 0x9dc04436, u32);
FUNCTION(cellGcmSys, gcm_no_tile, 0xbd6d60d9, u32);
FUNCTION(cellGcmSys, gcm_debug, 0x51c9d62b, u32);
FUNCTION(cellGcmSys, gcm_beat_often, 0xffe0160e, u32);
FUNCTION(cellGcmSys, gcm_second_often, 0x4d7ce993, u32);
FUNCTION(cellGcmSys, gcm_error_handler, 0xd01b570d, P);
FUNCTION(cellGcmSys, gcm_second_handler, 0xdc494430, P);
FUNCTION(cellGcmSys, gcm_field, 0xc8f3bd09, void);
FUNCTION(cellGcmSys, gcm_beat_time, 0xe44874f3, void);
FUNCTION(cellGcmSys, gcm_unmap, 0xefd00f54, u32);
FUNCTION(cellGcmSys, gcm_unmap_offset, 0xdb23e867, u32);
FUNCTION(cellGcmSys, gcm_map_flags, 0x626e8518, u32, u32, u32, u32);
FUNCTION(cellGcmSys, gcm_local, 0xdb769b32, u32*, u32*);
FUNCTION(cellGcmSys, gcm_most, 0xfb81c03e, void);
FUNCTION(cellGcmSys, gcm_reserve, 0xa7ede268, u32);
FUNCTION(cellGcmSys, gcm_unreserve, 0x3b9bd5bd, u32);
FUNCTION(cellGcmSys, gcm_flip_command, 0x21397818, u32, u32);
FUNCTION(cellGcmSys, gcm_flip_label, 0xd8f88e1a, u32, u32, u32, u32);

static void memory(void)
{
    u32 before[2], after[2], box, at, other;
    call(352, before);
    say_hex("put aside", call(324, &box, 0x450000));
    call(352, after);
    say_hex("taken", before[1] - after[1]);
    say_hex("from it", call(350, 0x300000, box, 0x400, &at));
    *(volatile u32*)(u64)(at + 0x2FFFFC) = 5;
    say_hex("small pages", call(350, 0x20000, box, 0x200, &other));
    say_hex("too much", call(350, 0x100000, box, 0x400, &other));
    say_hex("no such one", call(350, 0x100000, 12345, 0x400, &other));
    say_hex("in use", call(325, box));
    say_hex("free", call(349, at) | call(349, at + 0x300000));
    say_hex("away", call(325, box));
    say_hex("really", call(325, box));
    say_hex("less than one", call(324, &box, 0x8000));
    say_hex("more than all", call(324, &box, 0x20000000));
    call(352, after);
    say_number("all back", before[1] == after[1]);
}

static volatile s32 answered;
static volatile u64 with;
static void on_answer(s32 button, u64 argument) { answered = button, with = argument; }
static void wait_for_it(const char* what)
{
    u32 turns = 0;
    answered = 99;
    while (answered == 99 && turns++ < 300) util_check(), call(141, 16683);
    say(what);
    say_hex("", (u32)answered);
}
static void dialogs(void)
{
    const Function f = function_of((void*)on_answer);
    say_hex("ok", (u32)dialog(1 | 32, "Fine.", f.w, 0x123456789A));
    say_hex("one at a time", (u32)dialog(1 | 32, "More", f.w, 0));
    wait_for_it("answer");
    say_number("argument", with == 0x123456789A);
    dialog(1 | 16, "Really?", f.w, 0);
    wait_for_it("yes");
    dialog1(1 | 16 | 256, "Really delete?", f.w, 0);
    wait_for_it("no");
    say_hex("error", (u32)dialog_error(0x80010005, f.w, 7));
    wait_for_it("seen");
    dialog(1 | 4096 | 128, "Loading", f.w, 0);
    say_hex("bar", (u32)(bar_text(0, "half") | bar_more(0, 50) | bar_reset(0)));
    say_hex("no second", (u32)bar_more(1, 50));
    wait_for_it("nobody answers");
    say_hex("closed", (u32)dialog_close(500.f));
    wait_for_it("no button");
    say_hex("closed already", (u32)dialog_close(0));
    dialog(1 | 32, "Gone", f.w, 0);
    say_hex("abort", (u32)dialog_abort());
    say_hex("aborted already", (u32)dialog_abort());
    dialog(1 | 32, "Gone", 0, 0); // nobody wants to know
    wait_for_it("nobody is told");
}

static u32 context, io;
static void put(u32 method, u32 value)
{
    u32* const c = (u32*)(u64)context;
    u32* const at = (u32*)(u64)c[2];
    at[0] = 1 << 18 | method, at[1] = value;
    c[2] += 8;
}
static void run(void)
{
    u32 offset;
    gcm_offset(((u32*)(u64)context)[2], &offset);
    gcm_control()[0] = offset;
    while (gcm_control()[1] != offset) call(141, 50);
}
static void graphics(void)
{
    static const u32 widths[10] = { 1, 0x200, 0x201, 0x501, 0xA01, 2560, 5120, 0xE001, 0x10001, 0xC01 };
    u32 address, size, offset;
    call(348, 0x300000, 0x400, &io);
    say_hex("ways to begin", (u32)(gcm_fifo(1) | gcm_fifo_size(0x8000, 0x4000)));
    gcm_init(&context, 0x20000, 0x100000, io);
    const u32 first = context;
    for (u32 k = 0; k < 10; k++) say_hex("tiled", (u32)gcm_pitch(widths[k]));
    say_hex("nothing to do", (u32)(gcm_zcull(0) | gcm_bind_zcull(0) | gcm_no_tile(0) | gcm_debug(1) | gcm_beat_often(1) | gcm_second_often(1) | gcm_error_handler(0) | gcm_second_handler(0)));
    say_number("field", (u64)gcm_field());
    gcm_local(&address, &size);
    say_hex("its memory", address);
    // memory opened to it and closed again
    say_hex("open", (u32)gcm_map_flags(io + 0x100000, 0x500000, 0x200000, 0));
    say_hex("there", (u32)gcm_address(0x600004, &address) | (address != io + 0x200004));
    say_hex("closed", (u32)gcm_unmap(io + 0x100000));
    say_hex("gone", (u32)gcm_offset(io + 0x100000, &offset));
    gcm_map_flags(io + 0x100000, 0x500000, 0x200000, 0);
    say_hex("by offset", (u32)gcm_unmap_offset(0x500000));
    say_hex("not twice", (u32)gcm_unmap_offset(0x500000));
    const u32 most = (u32)gcm_most();
    gcm_reserve(0x100000);
    say_hex("reserved", most - (u32)gcm_most());
    gcm_unreserve(0x100000);
    say_number("and back", (u32)gcm_most() == most);
    // reports: the time, and whether something was seen
    put(0x1800, 1 << 24 | 0x10);
    run();
    call(141, 2000);
    put(0x17C8, 1);
    put(0x1800, 1 << 24 | 0x20);
    run();
    const s64 between = gcm_time(2) - gcm_time(1);
    say(between > 1900000 && between < 2400000 ? "two thousandths of a second\n" : "wrong time\n");
    say_number("nothing seen", (u64)(gcm_value(1, 2) + gcm_value_in(2, 0)));
    say_number("the same", gcm_time_in(2, 0) == gcm_time(2) && gcm_report_in(2, 0) == gcm_report(2));
    // commands written elsewhere, then back to the usual list
    static u32 own[4];
    context = (u32)(u64)own;
    gcm_default_list();
    say_number("the usual list", context == first);
    // a picture that waits for a label
    gcm_buffer(0, 0x100000, 256, 64, 16);
    gcm_buffer(1, 0x110000, 256, 64, 16);
    gcm_label(9)[0] = 0;
    gcm_reset_status();
    say_hex("when it is time", (u32)gcm_flip_label(context, 1, 9, 77));
    gcm_offset(((u32*)(u64)context)[2], &offset);
    gcm_control()[0] = offset;
    call(141, 40000);
    say_number("not yet", gcm_status());
    gcm_label(9)[0] = 77;
    call(141, 40000);
    say_number("now", 1 - gcm_status());
    gcm_reset_status();
    say_hex("and the other", (u32)gcm_flip_command(context, 0));
    run();
    call(141, 20000);
    say_number("shown", 1 - gcm_status());
    say_hex("no such picture", (u32)gcm_flip_label(context, 8, 9, 0));
    const s64 ago = system_time() - gcm_beat_time();
    say(ago >= 0 && ago < 16700 ? "a beat\n" : "wrong time\n");
}
static int test(int argc, char** argv)
{
    (void)argc;
    (void)argv;
    memory();
    dialogs();
    graphics();
    return 0;
}
