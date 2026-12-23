// SPDX-License-Identifier: GPL-3.0-or-later
// The library recomparch_gamedll_test opens, and damages copies of (tools/gamedll_test/main.cpp).
// Some data makes it a few pages long, so that a copy can be cut in many places.
// On Windows it also notes the error mode of the thread that loads it, while Windows loads it.
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define SHOWN extern "C" __declspec(dllexport)
static DWORD s_modeAtLoad = 0;
BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) s_modeAtLoad = GetThreadErrorMode();
    return TRUE;
}
SHOWN unsigned long RecompSample_ModeAtLoad() { return s_modeAtLoad; }
#else
#define SHOWN extern "C" __attribute__((visibility("default")))
#endif

SHOWN unsigned char RecompSample_Data[20000] = { 1, 2, 3 };
SHOWN int RecompSample_Answer() { return 42; }
