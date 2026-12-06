// SPDX-License-Identifier: MIT (cores/xbox/LICENSE)
/* recomparch_xbox_check: shows that the original Xbox core builds (MSVC and the xboxrecomp
   runtime libraries) without any game. Prints a line and exits.

   Started by RecompArch's pad bridge (RECOMP_PAD_BRIDGE set; the bridge's test,
   RECOMP_BRIDGE_TEST, gives port 1 a known state), it also reads port 1 through xboxrecomp's
   input layer, which reaches the bridge through host/pad_bridge.c as a game's does, prints it,
   and sends it a rumble the bridge logs. */
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>

#include "recomparch_pad_bridge.h"
#include "xinput_xbox.h"

int main(void)
{
    XBOX_INPUT_STATE st;
    XBOX_VIBRATION v = { 1234, 5678 };
    DWORD r = 1;
    int i;
    printf("RecompArch Xbox core: xboxrecomp libraries linked\n");
    if (!getenv(RA_BRIDGE_ENV)) return 0;
    xbox_InputInit();
    /* (the bridge's first update may still be on its way) */
    for (i = 0; i < 100; i++) {
        memset(&st, 0, sizeof(st));
        r = xbox_InputGetState(0, &st);
        if (r == ERROR_SUCCESS && st.dwPacketNumber) break;
        Sleep(10);
    }
    if (r != ERROR_SUCCESS) {
        printf("pad bridge: port 1 not connected (%lu)\n", (unsigned long)r);
        return 3;
    }
    printf("pad bridge: port 1 buttons %04X A %d lx %d ly %d ltrigger %d\n", st.Gamepad.wButtons,
           st.Gamepad.bAnalogButtons[XBOX_BUTTON_A], st.Gamepad.sThumbLX, st.Gamepad.sThumbLY,
           st.Gamepad.bAnalogButtons[XBOX_BUTTON_LTRIGGER]);
    printf("pad bridge: port 2 %s\n", xbox_InputGetState(1, &st) == ERROR_SUCCESS ? "connected" : "not connected");
    xbox_InputSetState(0, &v);
    Sleep(100);   /* (the bridge sees it) */
    fflush(stdout);
    return 0;
}
