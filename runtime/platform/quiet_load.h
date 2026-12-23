// SPDX-License-Identifier: GPL-3.0-or-later
// Loading a library without a Windows message box (header only, so the tests and the console
// families can use it without linking more).
//
// When a library file is damaged or half written (a build that was stopped, a copy that ran out of
// room), Windows' loader doesn't only fail: it shows its own box, "Bad Image ... is either not designed
// to run on Windows or it contains an error", and the load waits until somebody clicks it away. A
// game's program that is started from the hub then hangs behind a box the player didn't ask for, and a
// test run with no one at the PC hangs until its time runs out. With SEM_FAILCRITICALERRORS set for
// the calling thread the loader gives the error back instead (ERROR_BAD_EXE_FORMAT, 193), and our
// own message says what to do ("build it again"). The thread's earlier mode is put back afterwards, so
// nothing else changes (Crash_Init sets the same for the whole process, but only once the game starts,
// which is after its code library is loaded).
#pragma once

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

// LoadLibraryExW without the loader's boxes. On failure GetLastError() still gives the loader's error.
inline HMODULE Platform_LoadLibraryQuiet(const wchar_t* path, DWORD flags = 0)
{
    DWORD old = 0;
    const BOOL set = SetThreadErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX, &old);
    HMODULE lib = LoadLibraryExW(path, nullptr, flags);
    const DWORD error = GetLastError();   // (before SetThreadErrorMode can change it)
    if (set) SetThreadErrorMode(old, nullptr);
    SetLastError(error);
    return lib;
}
#endif
