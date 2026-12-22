// SPDX-License-Identifier: GPL-3.0-or-later
#include "stack_reserve.h"

#include <algorithm>
#include <windows.h>

bool StackReserve_Set(size_t bytes)
{
    ULONG_PTR low = 0, high = 0;
    GetCurrentThreadStackLimits(&low, &high);
    ULONG now = 0;
    SetThreadStackGuarantee(&now);   // (0 asks what is kept now)
    ULONG want = (ULONG)std::min<size_t>(bytes, (high - low) / 8);
    return want <= now || SetThreadStackGuarantee(&want);
}

// Windows calls a program's TLS callbacks on every thread that starts in the process, also on the ones
// other libraries start: the only place that reaches the threads of a console family's library.
static void NTAPI OnThread(void*, DWORD reason, void*)
{
    if (reason == DLL_PROCESS_ATTACH || reason == DLL_THREAD_ATTACH) StackReserve_Set(kThreadStackReserve);
}

// The linker's list of TLS callbacks is every .CRT$XL? section in alphabetical order, between the C
// runtime's XLA and XLZ. (The two /INCLUDEs: nothing refers to either name, so both would be dropped.)
#pragma comment(linker, "/INCLUDE:_tls_used")
#pragma comment(linker, "/INCLUDE:g_stackReserveCallback")
#pragma const_seg(".CRT$XLM")
extern "C" extern const PIMAGE_TLS_CALLBACK g_stackReserveCallback;
extern "C" const PIMAGE_TLS_CALLBACK g_stackReserveCallback = OnThread;
#pragma const_seg()
