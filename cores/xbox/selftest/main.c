// SPDX-License-Identifier: MIT (cores/xbox/LICENSE)
/* recomparch_xbox_check: shows that the original Xbox core builds (the pinned compiler and the
   xboxrecomp runtime libraries) without any game. Prints a line and exits.

   (Until batch 8 it also read port 1 through the pad bridge when the bridge started it in a
   game's place; the bridge is retired: games get their controllers from the hub child's host,
   host/family.c, which recomparch_xbox_family_compile builds.) */
#include <stdio.h>
#include <windows.h>

#include "xinput_xbox.h"

int main(void)
{
    /* (the input layer stays linked in: a game's program reads its controllers through it) */
    DWORD (*volatile get)(DWORD, XBOX_INPUT_STATE *) = xbox_InputGetState;
    printf("RecompArch Xbox core: xboxrecomp libraries linked%s\n", get ? "" : " (no input layer)");
    return 0;
}
