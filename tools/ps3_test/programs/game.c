// SPDX-License-Identifier: GPL-3.0-or-later
// cellGame, cellGameExec and cellSysutil's texts: what every game asks first (which game am I, my PARAM.SFO,
// my folders), then a folder of game data made, renamed, checked again and deleted. Run with --game on a disc
// folder that the test makes (tools/tests/test_ps3_system.py: a PARAM.SFO and USRDIR/data.txt) and /dev_hdd0.
// With the argument "hdd" only the first part, for a game on the console's disk, which then tries to delete itself.
#include "ps3.h"

#define FUNCTION(library, name, id, ...) s64 name(__VA_ARGS__); WISH(library, name, id)
// cellGame and cellGameExec only here, so the other programs' lists of libraries stay as they were
LIBRARY(cellGame);
LIBRARY(cellGameExec);
FUNCTION(cellGame, game_boot_check, 0xf52639ea, u32*, u32*, void*, char*);
FUNCTION(cellGame, game_data_check, 0xdb9819f3, u32, const char*, void*);
FUNCTION(cellGame, game_permit, 0x70acec67, char*, char*);
FUNCTION(cellGame, game_create, 0x42a2e133, const void*, char*, char*);
FUNCTION(cellGame, game_text, 0x3a5d726a, s32, char*, u32);
FUNCTION(cellGame, game_number, 0xb7a45caf, s32, s32*);
FUNCTION(cellGame, game_set_text, 0xdaa5cd20, s32, const char*);
FUNCTION(cellGame, game_size, 0xef9d42d5, s32*);
FUNCTION(cellGame, game_delete, 0xb367c6e3, const char*);
FUNCTION(cellGame, game_error_dialog, 0xb0a1f8c6, s32, s32, const char*);
FUNCTION(cellGameExec, game_boot_info, 0xf6acd0bc, u32*, char*, u32*);
FUNCTION(cellGameExec, game_exit_value, 0x38579ec9, u32);
FUNCTION(cellSysutil, util_text, 0x938013a0, s32, char*, u32);
FUNCTION(cellSysutil, disc_callbacks, 0xf8115d69, const void*, const void*);
FUNCTION(cellSysutil, no_disc_callbacks, 0x21fc0c71, void);

static void say_text(const char* what, const char* text)
{
    say(what);
    say(" [");
    say(text);
    say("]\n");
}
static void say_size(const s32* s)
{
    say_number("free KB", (u64)s[0]);
    say_number("size KB", (u64)(s64)s[1] & 0xFFFFFFFF);
    say_number("system KB", (u64)s[2]);
}

static int test(int argc, char** argv)
{
    static char dir[32], path[128], usr[128], text[160];
    static s32 size[3];
    u32 type = 9, attributes = 9, value = 9;
    s32 number = 0;

    // before anything: how was this program started?
    say_hex("boot info", (u32)game_boot_info(&type, dir, &value));
    say_number("type", type);
    say_text("folder", dir);
    say_number("value", value);
    say_hex("boot check", (u32)game_boot_check(&type, &attributes, size, dir));
    say_number("type", type);
    say_number("attributes", attributes);
    say_size(size);
    say_text("folder", dir);
    if (argc > 1 && argv[1][0] == 'h') // a game on the console's disk: its size is counted
    {
        say_hex("title id", (u32)game_text(100, text, sizeof text));
        say_text("is", text);
        say_hex("size", (u32)game_size(&number));
        say_number("KB", (u64)number);
        say_hex("permit", (u32)game_permit(path, usr));
        say_text("content", path);
        say_text("usrdir", usr);
        say_hex("delete itself", (u32)game_delete("TESTHDD01"));
        say_hex("in small letters", (u32)game_delete("testhdd01"));
        return 0;
    }

    // its PARAM.SFO
    static const s32 texts[] = { 0, 1, 3, 4, 2, 100, 101, 105, 106 };
    for (unsigned k = 0; k < sizeof texts / sizeof texts[0]; k++)
    {
        text[0] = '?', text[1] = 0;
        say_hex("text", (u32)game_text(texts[k], text, sizeof text));
        say_text("is", text);
    }
    say_hex("cut to 4", (u32)game_text(0, text, 4));
    say_text("is", text);
    say_hex("no such text", (u32)game_text(107, text, sizeof text));
    for (s32 id = 102; id <= 104; id++)
    {
        say_hex("number", (u32)game_number(id, &number));
        say_number("is", (u64)number);
    }
    say_hex("no such number", (u32)game_number(99, &number));
    say_hex("size", (u32)game_size(&number));
    say_number("KB", (u64)(s64)number & 0xFFFFFFFF);
    say_hex("permit", (u32)game_permit(path, usr));
    say_text("content", path);
    say_text("usrdir", usr);
    say_hex("no more texts after it", (u32)game_text(100, text, sizeof text));
    say_hex("nor a second permit", (u32)game_permit(path, usr));

    // the disc's own file, by the path the game was given
    s32 f = -1;
    u64 got = 0;
    for (int k = 0; usr[k]; k++) path[k] = usr[k], path[k + 1] = 0;
    const char* const name = "/data.txt";
    int at = 0;
    while (path[at]) at++;
    for (int k = 0; name[k]; k++) path[at + k] = name[k], path[at + k + 1] = 0;
    say_hex("open", (u32)fs_open(path, 0, &f, 0, 0));
    memset(text, 0, sizeof text);
    fs_read(f, text, 40, &got);
    fs_close(f);
    say_text("read", text);

    // game data: not there yet, made, renamed, there
    say_hex("data check", (u32)game_data_check(3, "TESTDATA1", size));
    say_size(size);
    say_hex("set text too early", (u32)game_set_text(0, "x"));
    static struct { char title[128], id[10], reserved0[2], version[6], reserved1[66]; } init = { "Data of the test", "TEST00001", "", "01.00", "" };
    say_hex("create", (u32)game_create(&init, path, usr));
    say_text("content", path);
    say_text("usrdir", usr);
    say_hex("set text", (u32)game_set_text(0, "Renamed data"));
    say_hex("set text no such", (u32)game_set_text(100, "TEST99999"));
    for (int k = 0; usr[k]; k++) path[k] = usr[k], path[k + 1] = 0;
    at = 0;
    while (path[at]) at++;
    for (int k = 0; name[k]; k++) path[at + k] = name[k], path[at + k + 1] = 0;
    say_hex("write", (u32)fs_open(path, 01102, &f, 0, 0));
    fs_close(f);
    say_hex("permit", (u32)game_permit(path, usr));
    say_text("content", path);
    say_hex("data check", (u32)game_data_check(3, "TESTDATA1", size));
    say_size(size);
    say_hex("title", (u32)game_text(0, text, sizeof text));
    say_text("is", text);
    say_hex("title id", (u32)game_text(100, text, sizeof text));
    say_text("is", text);
    say_hex("version", (u32)game_text(101, text, sizeof text));
    say_text("is", text);
    say_hex("parental level", (u32)game_number(102, &number));
    say_number("is", (u64)number);
    say_hex("create when there", (u32)game_create(&init, path, usr));
    say_hex("permit", (u32)game_permit(path, usr));

    // names that would lead out of /dev_hdd0/game, deleting, a game's error dialog
    say_hex("bad name", (u32)game_data_check(3, "../x", size));
    say_hex("empty name", (u32)game_data_check(3, "", size));
    say_hex("bad type", (u32)game_data_check(7, "TESTDATA1", size));
    static const char* const bad[] = { "..", "", ".", "../x", "A/B" };
    for (unsigned k = 0; k < sizeof bad / sizeof bad[0]; k++) say_hex("delete a bad name", (u32)game_delete(bad[k]));
    say_hex("delete another game", (u32)game_delete("OTHERGAME"));
    say_hex("open again", (u32)game_data_check(3, "TESTDATA1", 0));
    say_hex("delete", (u32)game_delete("TESTDATA1"));
    say_hex("nothing left of it", (u32)game_text(100, text, sizeof text));
    say_hex("delete again", (u32)game_delete("TESTDATA1"));
    say_hex("data check", (u32)game_data_check(3, "TESTDATA1", size));
    say_hex("permit without data", (u32)game_permit(path, usr));
    say_text("content", path);
    say_hex("disc check", (u32)game_data_check(1, 0, 0));
    say_hex("error dialog", (u32)game_error_dialog(2, 100, "TESTDATA1"));

    // the rest: the value for the next program, the player's name, the disc's callbacks, bad addresses
    say_hex("exit value", (u32)game_exit_value(7));
    say_hex("nickname", (u32)util_text(0x0113, text, 128));
    say_text("is", text);
    say_hex("user name cut", (u32)util_text(0x0131, text, 3));
    say_text("is", text);
    say_hex("no such setting", (u32)util_text(0x0999, text, 128));
    say_hex("disc callbacks", (u32)(disc_callbacks((void*)test, (void*)test) | no_disc_callbacks()));
    type = 9;
    say_hex("bad address", (u32)game_boot_check(&type, &attributes, size, (char*)0x10));
    say_number("nothing written", type);
    say_hex("bad address", (u32)game_boot_info((u32*)0x10, dir, 0));
    return 0;
}
