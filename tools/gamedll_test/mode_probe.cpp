// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_gamedll_probe (Windows only): a tiny, valid library for recomparch_gamedll_test. When it
// is loaded, its DllMain writes down the loading thread's error mode (GetThreadErrorMode) in an
// exported variable. The test loads it through Platform_LoadLibraryQuiet (runtime/platform/
// quiet_load.h) and reads the variable: it must hold SEM_FAILCRITICALERRORS, the mode that keeps
// Windows' "Bad Image" box away. A valid library never raises a box, so this check works the same
// whatever error mode the test process inherited, and a quiet_load.h without its SetThreadErrorMode
// is caught without any box on the screen.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

// the thread's error mode while the loader ran DllMain; ~0 until then
extern "C" __declspec(dllexport) DWORD recomparch_probe_mode = ~0u;

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) recomparch_probe_mode = GetThreadErrorMode();   // (the loading thread)
    return TRUE;
}
