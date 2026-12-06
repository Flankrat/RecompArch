// SPDX-License-Identifier: MIT (cores/xbox/LICENSE)
/* The original Xbox games' controllers from RecompArch's pad bridge (cores/bridge/
 * recomparch_pad_bridge.h).
 *
 * xboxrecomp's input layer (src/input/xinput_device.c) reads the PC's controllers with
 * XInputGetState and rumbles them with XInputSetState. This file defines those two functions in
 * the game's program itself: the linker takes a function from the program's own objects before
 * it looks in a library (xinput.lib), so xboxrecomp's calls land here, without changing
 * xboxrecomp. While RecompArch bridges (RECOMP_PAD_BRIDGE set), the four controllers come from
 * the bridge: mapped in RecompArch's Options > Controllers > Xbox Controllers, any device, the
 * Black and White buttons on LB and RB as xboxrecomp reads them. Started any other way, or
 * when the bridge stops, these pass the calls on to Windows' own XInput (xinput1_4.dll, as
 * before).
 *
 * Commands: Stop is done by the bridge (it closes this program's window); this program has no
 * fullscreen to toggle. */
#include <windows.h>
#include <xinput.h>

#include "recomparch_pad_bridge.h"

typedef DWORD(WINAPI *XInputGetStateFn)(DWORD, XINPUT_STATE *);
typedef DWORD(WINAPI *XInputSetStateFn)(DWORD, XINPUT_VIBRATION *);

/* Windows' own XInput, loaded the first time it is needed */
static XInputGetStateFn s_realGet;
static XInputSetStateFn s_realSet;
static void load_real_xinput(void)
{
    static int tried;
    HMODULE m;
    if (tried) return;
    tried = 1;
    m = LoadLibraryW(L"xinput1_4.dll");
    if (!m) m = LoadLibraryW(L"xinput9_1_0.dll");
    if (!m) return;
    s_realGet = (XInputGetStateFn)(void *)GetProcAddress(m, "XInputGetState");
    s_realSet = (XInputSetStateFn)(void *)GetProcAddress(m, "XInputSetState");
}

DWORD WINAPI XInputGetState(DWORD dwUserIndex, XINPUT_STATE *pState)
{
    RaBridge *b = ra_bridge_open();
    if (b && ra_bridge_alive(b)) {
        RaBridgePadState s;
        if (!pState) return ERROR_BAD_ARGUMENTS;
        if (!ra_bridge_read(b, dwUserIndex, &s)) return ERROR_DEVICE_NOT_CONNECTED;
        ZeroMemory(pState, sizeof(*pState));
        pState->dwPacketNumber = s.packet;
        pState->Gamepad.wButtons = s.buttons;
        pState->Gamepad.bLeftTrigger = s.lt;
        pState->Gamepad.bRightTrigger = s.rt;
        pState->Gamepad.sThumbLX = s.lx;
        pState->Gamepad.sThumbLY = s.ly;
        pState->Gamepad.sThumbRX = s.rx;
        pState->Gamepad.sThumbRY = s.ry;
        return ERROR_SUCCESS;
    }
    load_real_xinput();
    return s_realGet ? s_realGet(dwUserIndex, pState) : ERROR_DEVICE_NOT_CONNECTED;
}

DWORD WINAPI XInputSetState(DWORD dwUserIndex, XINPUT_VIBRATION *pVibration)
{
    RaBridge *b = ra_bridge_open();
    if (b && ra_bridge_alive(b)) {
        if (!pVibration || dwUserIndex >= RA_BRIDGE_PORTS) return ERROR_BAD_ARGUMENTS;
        ra_bridge_rumble(b, dwUserIndex, pVibration->wLeftMotorSpeed, pVibration->wRightMotorSpeed);
        return ERROR_SUCCESS;
    }
    load_real_xinput();
    return s_realSet ? s_realSet(dwUserIndex, pVibration) : ERROR_DEVICE_NOT_CONNECTED;
}
