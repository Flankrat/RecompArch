// SPDX-License-Identifier: MIT
// Host program of an original Xbox game (cores/xbox): finds the game's folder, sets up its log,
// and runs the boot (boot.c) in this program's own process. Players play the game from
// RecompArch's hub, inside its own program (the console family library, family.c; batches 6-8
// of the Xbox cores plan, Dec 2026); this program is the core's standalone entry, a developer's
// tool (RECOMP_DEV_OWN_PROGRAM=1 in the hub starts it) with xboxrecomp's own window and
// controllers.
//
// Based on xboxrecomp's templates/new-game/src/main.c (github.com/sp00nznet/xboxrecomp,
// v0.18.0, Copyright (c) 2026 sp00nz, MIT licence). RecompArch's changes, under the same
// licence (cores/xbox/LICENSE): the game folder comes from the command line instead of
// constants, output goes to a log file next to the program, and the window title is the
// recipe's (RX_TITLE, set by cores/xbox/game.cmake).
//
//   <program> [--game <folder with default.xbe>]
// Without --game: the current folder if it holds default.xbe (RecompArch's launcher starts
// the program there), else game/<release id> next to the program or the repo (RX_RELEASE).
// Environment: RECOMP_CONSOLE=1 logs to a console instead of <program>.log; RECOMP_MUTE=1
// plays no sound (test runs).

#include <windows.h>
#include <mmsystem.h>   /* waveOutSetVolume (RECOMP_MUTE) */
#pragma comment(lib, "winmm.lib")
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "boot.h"
#include "xk_host.h"

/* the game's folder and its executable (find_game_dir) */
static char s_game_dir[MAX_PATH];
static char s_xbe_path[MAX_PATH];

static BOOL has_xbe(const char *dir)
{
    char p[MAX_PATH];
    snprintf(p, sizeof(p), "%s\\default.xbe", dir);
    return GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES;
}

/* --game <dir>, else the current folder, else game/<release> next to the exe or one or two
 * folders up (out/cores/xbox/ in the repo: <repo>/game/<release>) */
static BOOL find_game_dir(void)
{
    char exe[MAX_PATH], *slash;
    int i;
    for (i = 1; i + 1 < __argc; i++)
        if (strcmp(__argv[i], "--game") == 0) {
            snprintf(s_game_dir, sizeof(s_game_dir), "%s", __argv[i + 1]);
            goto found;
        }
    if (has_xbe(".")) {
        GetCurrentDirectoryA(sizeof(s_game_dir), s_game_dir);
        goto found;
    }
    GetModuleFileNameA(NULL, exe, sizeof(exe));
    if ((slash = strrchr(exe, '\\')) != NULL) *slash = 0;
    {
        static const char *const ups[] = { "", "\\..", "\\..\\..", "\\..\\..\\.." };
        for (i = 0; i < 4; i++) {
            snprintf(s_game_dir, sizeof(s_game_dir), "%s%s\\game\\%s", exe, ups[i], RX_RELEASE);
            if (has_xbe(s_game_dir)) goto found;
        }
    }
    return FALSE;
found:
    snprintf(s_xbe_path, sizeof(s_xbe_path), "%s\\default.xbe", s_game_dir);
    return TRUE;
}

/* stdout and stderr into <program>.log next to the program (a WIN32 program has no
 * console); RECOMP_CONSOLE=1 keeps them on a console instead */
static void open_log(void)
{
    char log[MAX_PATH], *dot;
    if (getenv("RECOMP_CONSOLE")) {
        AllocConsole();
        freopen("CONOUT$", "w", stdout);
        freopen("CONOUT$", "w", stderr);
        return;
    }
    GetModuleFileNameA(NULL, log, sizeof(log));
    if ((dot = strrchr(log, '.')) != NULL) *dot = 0;
    strncat(log, ".log", sizeof(log) - strlen(log) - 1);
    freopen(log, "w", stdout);
    freopen(log, "a", stderr);
}

/* ── WinMain ───────────────────────────────────────────────── */

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance,
                   LPSTR lpCmdLine, int nCmdShow)
{
    int booted;

    (void)hInstance;
    (void)hPrevInstance;
    (void)lpCmdLine;
    (void)nCmdShow;

    open_log();
    /* RECOMP_MUTE=1: silent, for test runs. Since Windows Vista, waveOutSetVolume on no
     * particular device sets this program's audio session volume, which the APU's XAudio2
     * (or waveOut) output plays through, so the whole program is muted from here on. */
    /* (--mute on the command line is the same: a muted hub passes it, runtime/external.cpp) */
    for (int a = 1; a < __argc; a++)
        if (strcmp(__argv[a], "--mute") == 0) _putenv("RECOMP_MUTE=1");
    if (getenv("RECOMP_MUTE") && getenv("RECOMP_MUTE")[0] == '1') {
        /* The toolkit's APU opens no audio device at all under RECOMP_MUTE=1 (patches/0004) but
         * still mixes, and logs the mix's loudest sample every 3 s (patches/0005);
         * this stays as a second belt for anything else that plays. */
        waveOutSetVolume(NULL, 0);
        printf("[host] muted (RECOMP_MUTE)\n");   /* (stdout: the log's start; stderr appends) */
    }

    booted = find_game_dir() ? ra_xbox_boot_load(s_game_dir, 1) : RA_XBOX_BOOT_NO_XBE;
    if (booted == RA_XBOX_BOOT_NO_XBE) {
        MessageBoxA(NULL, "Cannot find the game: no default.xbe.\n\n"
                    "Install the game with RecompArch's launcher, or start this program with "
                    "--game <folder of the installed game>.",
                    RX_TITLE, MB_ICONERROR);
        return 1;
    }
    if (booted != RA_XBOX_BOOT_OK) {
        MessageBoxA(NULL, "Failed to initialize Xbox memory layout.\n"
                    "The required virtual address range may be unavailable.",
                    RX_TITLE, MB_ICONERROR);
        return 1;
    }
    xk_host_on_end(ra_xbox_boot_icall_dump);
    return ra_xbox_boot_run(NULL);
}

/* Console entry point (for debugging -- lets you see printf output) */
int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    return WinMain(GetModuleHandle(NULL), NULL, GetCommandLineA(), SW_SHOW);
}
