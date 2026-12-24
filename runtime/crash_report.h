// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Crash reports: one folder per time the program ended abnormally, with everything that
// helps to find out why and that can be shared: what happened, the program and game
// versions, the computer (system, processor, memory, graphics card), the settings, the log
// and, for a crash of the program itself on Windows, a small minidump (thread stacks and
// registers, no other memory; the player's folder and name taken out: minidump_private.h). No game
// data goes in: the game's memory dumps
// (hang_dump/) stay where they are and are only named in the report.
//
// Reports go to crash_reports/<program>_<date>_<time>_<kind>/ next to the log:
//   crash     the program itself faulted (access violation, illegal instruction, ...)
//   fatal     an error the program can't go on from (FATAL: the game's own OSPanic/OSFatal,
//             a recompiler gap, ...)
//   hang      no new frame for a few seconds (the watchdog); the game keeps running
//   unclean   the previous session ended without the program noticing (killed, power
//             loss, closed from the task manager): found at the next start, from its log
//   build     building a game's code failed (the hub, report_send.h): with the build's log
//   version   the player sent which version of an unsupported disc they have (the hub)
//   report    the player's own report about a game ("Report a problem with this game...")
//
// With a game, a report also says which version of its disc is installed (disc.txt:
// install/verify.h Install_Fingerprint) and, when a build has noted it (tools/layout_report.py),
// where that version's code is (layout.txt: addresses, sizes and checksums, no code). After a
// crash: the call chain with each frame's file and, in the game's code, the game function
// (stack.txt), which Sentry turns into a stack trace (report_send.cpp).
#include "install/releases.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>

// First thing at startup, before the log is opened (the previous session's log is copied
// into its report before it is overwritten): reports sessions of this program that ended
// without a clean exit, then marks this one as running.
void CrashReport_SessionStart(const std::filesystem::path& userDir);
// For a process that writes reports on request but isn't a game session (the Android app,
// whose games run in a process of their own): where reports go, without SessionStart's
// session marker or its look for earlier sessions (the game process does those itself).
void CrashReport_SetUserDir(const std::filesystem::path& userDir);
// This run's log, when it isn't the usual one next to the program (--log): reports copy it.
void CrashReport_SetLogPath(const std::filesystem::path& path);
// Only which game it is, by its title (a cartridge game: its console, report_names.h) and ID: known before its console opens it, so a crash in
// there names it, and all that a report has about a game whose console doesn't call SetGame.
void CrashReport_SetGameName(const GameRelease& release);
// (Every text of a report, the copied logs and settings too, has the ID in place of such a game's title and
// folder, which are the player's file name.)
// The game being played, for the reports (after Region_Select): its name as above, where it is
// installed, its settings and its build's notes.
void CrashReport_SetGame(const GameRelease& release, const std::string& dataDir);
// A clean exit: called by Platform_ExitProcess / Platform_Terminate, and after a report
// was written for a crash or fatal error.
void CrashReport_SessionEnd();
// The call chain at a crash, from the platform's crash handler (before CrashReport_Write):
// pc is where it happened, frames the return addresses its stack walk found (frames before
// pc, the handler's own, are left out when pc is among them).
void CrashReport_SetHostFrames(uintptr_t pc, void* const* frames, int count);
// The console's state as a report shows it (the running thread's registers and its callers): lines
std::string CrashReport_GuestState();
// Writes a report and returns its folder (empty if it could not be written). what: one
// line (the error). Without a minidump: that one is only written from outside (CrashReport_CleanDump).
std::filesystem::path CrashReport_Write(const char* kind, const std::string& what);

// ---- The report of another process, by the one that watches it (platform/win32/crash_watch.h)
// What the crashed program itself knows, as far as it could still say it
struct CrashReportOutside
{
    uint32_t framesShown = 0;
    std::string guest;                        // the console's state: lines
    std::map<uintptr_t, std::string> names;   // code addresses: the game's functions there
};
// Takes over that process' session (the text Platform_CrashState was given there)
void CrashReport_TakeState(const std::string& state);
// Whether that session had ended by itself: the program crashed on its way out
bool CrashReport_Closing();
// Makes the report's folder with report.txt and stack.txt (the frames: CrashReport_SetHostFrames)
std::filesystem::path CrashReport_Begin(const char* kind, const std::string& what, const CrashReportOutside& about);
// Takes the player's names out of a minidump, the installed cartridge games' among them; false: it must not be
// kept (it can't be cleaned, or stop became true: it took too long). After CrashReport_Begin
bool CrashReport_CleanDump(const std::filesystem::path& file, const std::atomic<bool>& stop);
// All of it: report.txt again, the logs and settings; dumped: minidump.dmp is there
void CrashReport_Finish(const std::filesystem::path& dir, const char* kind, const std::string& what, const CrashReportOutside& about,
                        bool dumped);
