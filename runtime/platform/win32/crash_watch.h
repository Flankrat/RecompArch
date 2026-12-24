// SPDX-License-Identifier: GPL-3.0-or-later
// Windows: the report of a crash is written by a second process, not by the one that crashed.
//
// In the crashed program any lock may be held for ever: by the thread that crashed, or by one that is
// stopped while its memory is copied. MiniDumpWriteDump called from inside got stuck on such a lock in
// 3 of 4 crashes while a game was being opened (its file stayed at 0 bytes, and no report was written);
// memory from a damaged or full heap, a new thread while the loader's lock is held, and a loaded file's
// name can hang in the same way.
//
// So each program (the hub, and each game it plays) starts itself once more at its own start, with
// --crash-watch: a process that sleeps until the program crashes or ends. They share a piece of memory:
//   program, as it runs: what a report says about this session (CrashReport's state: game, folders...)
//   program, on a crash: which thread, the exception and its registers. Nothing is allocated, no thread
//                        is started and no lock is taken; it sets an event and waits
//   watcher:             reads the stack from outside, writes report.txt and stack.txt, then the
//                        minidump (with a time limit), then sets an event
//   program:             now a thread of its own adds what only the program knows: the game's functions
//                        on the stack, the console's state, the crash's lines in the log. It may hang:
//                        the watcher waits kDetailsMs for it
//   watcher:             writes report.txt again with those, ends the program, and tells the player when
//                        no hub does
// A program that ends with an error code of Windows' own and never came to its crash handler (a damaged
// heap, __fastfail) gets a report too, without a stack.
#pragma once
#include <string>
#include <windows.h>

// First thing in main: true when this process is a watcher and has done its work (exit with code)
bool CrashWatch_Main(int argc, char** argv, int& code);
// Starts the watcher of this process; false (logged) when it can't: reports are then written from inside
bool CrashWatch_Start();

// On the thread that crashed, or is about to end the program (ep null, why says what for). details: runs
// on a new thread once the report is on disk; it calls CrashWatch_Details with what it has to add.
// Doesn't return when the watcher took over; false when there is none or it didn't answer.
bool CrashWatch_Crashed(EXCEPTION_POINTERS* ep, const char* why, void (*details)());
// For details: the stack the watcher read, innermost first (count of frames), and the report's folder
int CrashWatch_Frames(void** out, int max);
std::string CrashWatch_ReportDir();
// "what <the report's first line>", "gpu <text>", "frame <address in hex> <name>" lines, then "guest" and
// the rest of the text: the console's state
void CrashWatch_Details(const std::string& text);
// Whether the calling thread is the one that adds the details (when it crashes too, it says so with
// CrashWatch_DetailsDone and waits for the end)
bool CrashWatch_IsDetailsThread();
void CrashWatch_DetailsDone();
