// SPDX-License-Identifier: MIT (cores/xbox/LICENSE)
/* recomparch_xbox_check: shows that the original Xbox core builds (the pinned compiler and the
   xboxrecomp runtime libraries) without any game. Prints a line and exits.

   (Until batch 8 it also read port 1 through the pad bridge when the bridge started it in a
   game's place; the bridge is retired: games get their controllers from the hub child's host,
   host/family.c, which recomparch_xbox_family_compile builds.) */
#include <stdio.h>
#ifdef _WIN32
#include <windows.h>
#endif

#include "xinput_xbox.h"

#ifndef _WIN32
void xbox_kernel_init(void);   /* (xboxrecomp kernel.h) */
/* What a game's recompiled code provides (xboxrecomp.h): none here, so nothing is found */
typedef void (*recomp_func_t)(void);
recomp_func_t recomp_lookup(uint32_t xbox_va) { (void)xbox_va; return 0; }
recomp_func_t recomp_lookup_manual(uint32_t xbox_va) { (void)xbox_va; return 0; }
#endif

int main(void)
{
    /* (the input layer stays linked in: a game's program reads its controllers through it; on
     * Linux the kernel too, with everything it reaches, as a game's boot links it: batch 11) */
    DWORD (*volatile get)(DWORD, XBOX_INPUT_STATE *) = xbox_InputGetState;
#ifndef _WIN32
    void (*volatile kernel)(void) = xbox_kernel_init;
    if (!kernel) return 1;
#endif
    printf("RecompArch Xbox core: xboxrecomp libraries linked%s\n", get ? "" : " (no input layer)");
    return 0;
}
