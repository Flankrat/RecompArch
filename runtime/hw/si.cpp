// SPDX-License-Identifier: GPL-2.0-only
// Serial Interface: the four GameCube controller ports, with a standard GameCube controller
// in each port whose host gamepad is set to (or defaults to) GameCube. Modelled on Dolphin's
// SI.cpp and SI_DeviceGCController.cpp.
//
// The game's PAD library talks to the controllers two ways: a command through the 128-byte
// I/O buffer (SICOMCSR TSTART: ID 0x00/0xFF, origin 0x41, recalibrate 0x42, direct read
// 0x40), and polling (SIPOLL): the hardware sends each enabled channel's output command every
// few lines and latches the 8-byte answer into SICxINBUFH/L, setting RDST. PADRead reads those.
// Before this, every port answered "no response", so a GameCube game whose recipe has no
// PADRead (any made on the player's PC) saw no controllers at all; the PAD stand-ins in
// input/pad_hle.cpp still take over when the recipe does have them.
#include "hw.h"
#include "../config.h"
#include "../input/pad_status.h"
#include "../input/gc_adapter.h"
#include "../input/gc_mapping.h"
#include "../log.h"
#include "../platform/input.h"

#include <cstring>

namespace
{
struct Channel
{
    uint32_t out = 0, inHi = 0, inLo = 0;
    uint8_t mode = 3;            // analog mode the game set (how the low word is packed)
    bool rumble = false;
};
Channel s_ch[4];
uint32_t s_poll = 0, s_comcsr = 0, s_sr = 0, s_exiClock = 0;
uint8_t s_buf[128];

enum : uint32_t
{
    CSR_TSTART = 1u << 0, CSR_RDSTINTMSK = 1u << 27, CSR_RDSTINT = 1u << 28, CSR_COMERR = 1u << 29,
    CSR_TCINTMSK = 1u << 30, CSR_TCINT = 1u << 31,
    SR_WR = 1u << 31,
};
// per channel, in SISR: channel 0 is the top byte
uint32_t SrBit(int ch, int bit) { return 1u << (24 - 8 * ch + bit); }
enum { SR_UNRUN = 0, SR_OVRUN = 1, SR_COLL = 2, SR_NOREP = 3, SR_WRST = 4, SR_RDST = 5 };

bool Connected(int ch)
{
    // a real controller on the GameCube adapter is in the port while it's plugged into the adapter
    if (Gamepad_FromAdapter(ch)) return GcAdapter_PortConnected(ch);
    return GcMapping_PortConnected(ch) && Gamepad_Type(ch) == PadType::GameCube;
}

// The controller's state as the hardware reports it: buttons, then unsigned sticks centred
// on 0x80, triggers, analog A/B (built from the same mapping PADRead uses).
struct Raw { uint16_t buttons; uint8_t x, y, cx, cy, l, r, a, b; };
Raw ReadPad(int ch)
{
    // the adapter's controller as it is: its raw values (the game's PAD library measures them
    // from the origin it asked for, below), no analog A/B
    GcAdapterPad now, origin;
    if (Gamepad_FromAdapter(ch) && GcAdapter_Read(ch, now, origin))
        return Raw{ now.buttons, now.x, now.y, now.cx, now.cy, now.l, now.r, 0, 0 };
    GamepadState pad;
    Gamepad_Poll(ch, pad);
    uint8_t st[PADST_SIZE];
    PadStatus_Fill(pad, true, st);
    GcMapping_Override(ch, st);   // a port the player mapped (Options > Controllers)
    Raw r;
    r.buttons = (uint16_t)((st[PADST_BUTTON] << 8) | st[PADST_BUTTON + 1]);
    r.x = (uint8_t)(0x80 + (int8_t)st[PADST_STICK_X]);
    r.y = (uint8_t)(0x80 + (int8_t)st[PADST_STICK_Y]);
    r.cx = (uint8_t)(0x80 + (int8_t)st[PADST_SUBSTICK_X]);
    r.cy = (uint8_t)(0x80 + (int8_t)st[PADST_SUBSTICK_Y]);
    r.l = st[PADST_TRIGGER_L];
    r.r = st[PADST_TRIGGER_R];
    r.a = st[PADST_ANALOG_A];
    r.b = st[PADST_ANALOG_B];
    return r;
}

// The 8 bytes of a poll / direct read: [buttons | USE_ORIGIN, stick X, stick Y] and a low
// word packed by analog mode (Dolphin's CSIDevice_GCController::GetData).
void GetData(int ch, uint32_t& hi, uint32_t& lo)
{
    Raw p = ReadPad(ch);
    hi = ((uint32_t)(p.buttons | 0x0080) << 16) | ((uint32_t)p.x << 8) | p.y;
    switch (s_ch[ch].mode)
    {
    case 1: lo = (p.b >> 4) | ((p.a >> 4) << 4) | (p.r << 8) | (p.l << 16) | ((p.cy >> 4) << 24) | ((uint32_t)(p.cx >> 4) << 28); break;
    case 2: lo = p.b | (p.a << 8) | ((p.r >> 4) << 16) | ((p.l >> 4) << 20) | ((p.cy >> 4) << 24) | ((uint32_t)(p.cx >> 4) << 28); break;
    case 3: lo = p.r | (p.l << 8) | (p.cy << 16) | ((uint32_t)p.cx << 24); break;
    case 4: lo = p.b | (p.a << 8) | (p.cy << 16) | ((uint32_t)p.cx << 24); break;
    default: lo = (p.b >> 4) | ((p.a >> 4) << 4) | ((p.r >> 4) << 8) | ((p.l >> 4) << 12) | (p.cy << 16) | ((uint32_t)p.cx << 24); break;
    }
}

void UpdateInterrupts()
{
    bool rdst = false;
    for (int ch = 0; ch < 4; ch++) rdst |= (s_sr & SrBit(ch, SR_RDST)) != 0;
    s_comcsr = rdst ? (s_comcsr | CSR_RDSTINT) : (s_comcsr & ~CSR_RDSTINT);
    bool irq = ((s_comcsr & CSR_RDSTINT) && (s_comcsr & CSR_RDSTINTMSK)) ||
               ((s_comcsr & CSR_TCINT) && (s_comcsr & CSR_TCINTMSK));
    PI_SetInterrupt(INT_CAUSE_SI, irq);
}

// A command through the I/O buffer: the answer replaces the request; -1 = nobody there.
int RunBuffer(int ch, int len)
{
    if (!Connected(ch)) return -1;
    switch (s_buf[0])
    {
    case 0x00: case 0xFF:   // ID / reset: a standard GameCube controller (0x090000)
        s_buf[0] = 0x09; s_buf[1] = 0x00; s_buf[2] = 0x00;
        return 3;
    case 0x40:   // direct read
    {
        uint32_t hi, lo;
        GetData(ch, hi, lo);
        for (int i = 0; i < 4; i++) { s_buf[i] = (uint8_t)(hi >> (24 - 8 * i)); s_buf[4 + i] = (uint8_t)(lo >> (24 - 8 * i)); }
        return 8;
    }
    case 0x41: case 0x42:   // origin / recalibrate: the resting position (centred sticks)
    {
        uint8_t origin[10] = { 0, 0, 0x80, 0x80, 0x80, 0x80, 0, 0, 0, 0 };
        // a real controller on the adapter: where its sticks and triggers rested when it was
        // plugged in (as the real controller answers; the game measures from it)
        GcAdapterPad now, o;
        if (Gamepad_FromAdapter(ch) && GcAdapter_Read(ch, now, o))
        {
            origin[2] = o.x; origin[3] = o.y; origin[4] = o.cx; origin[5] = o.cy;
            origin[6] = o.l; origin[7] = o.r;
        }
        memcpy(s_buf, origin, sizeof(origin));
        return 10;
    }
    case 0x1D:   // game ID for adapters: no answer
        return 0;
    default:
        LOG_WARN("SI: unknown command {:02x} on channel {} ({} bytes)", s_buf[0], ch, len);
        return 0;
    }
}

// SISR WR: each channel's output register goes to its controller (rumble, analog mode).
void SendCommands()
{
    for (int ch = 0; ch < 4; ch++)
    {
        uint32_t out = s_ch[ch].out;
        if (((out >> 16) & 0xFF) != 0x40) continue;
        bool on = (out & 0xFF) == 1 && g_config.rumble && Gamepad_RumbleAllowed();
        if (on != s_ch[ch].rumble)
        {
            s_ch[ch].rumble = on;
            if (Gamepad_FromAdapter(ch)) GcAdapter_SetRumble(ch, on);   // the real controller's motor
            else Pad_SetRumble(ch, on ? 30000 : 0, on ? 20000 : 0);
        }
        bool polled = (s_poll >> (7 - ch)) & 1;   // EN0 is bit 7
        if (!polled) s_ch[ch].mode = (uint8_t)((out >> 8) & 0xFF);
    }
}
}  // namespace

// Polling, once per video field (Dolphin: SystemTimers at the SI poll rate): latch each
// controller's answer and flag new data (RDST), or "no response".
void SI_Poll()
{
    for (int ch = 0; ch < 4; ch++)
    {
        if (Connected(ch))
        {
            uint32_t hi, lo;
            GetData(ch, hi, lo);
            s_ch[ch].inHi = hi & 0x3FFFFFFF;
            s_ch[ch].inLo = lo;
            s_sr |= SrBit(ch, SR_RDST);
        }
        else
        {
            s_sr |= SrBit(ch, SR_NOREP);
            s_ch[ch].inHi = 0xC0000000;   // ERRSTAT | ERRLATCH
        }
    }
    UpdateInterrupts();
}

uint32_t SI_Read32(uint32_t off)
{
    off &= 0xFC;   // (word registers: an unaligned offset near 0xFF would read past s_buf)
    if (off >= 0x80)
    {
        const uint8_t* p = s_buf + (off - 0x80);
        return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
    }
    if (off < 0x30)
    {
        int ch = off / 12, reg = off % 12;
        if (reg == 0) return s_ch[ch].out;
        s_sr &= ~SrBit(ch, SR_RDST);   // reading the answer clears "new data"
        UpdateInterrupts();
        return reg == 4 ? s_ch[ch].inHi : s_ch[ch].inLo;
    }
    switch (off)
    {
    case 0x30: return s_poll;
    case 0x34: return s_comcsr;
    case 0x38: return s_sr;
    case 0x3C: return s_exiClock;
    default: return 0;
    }
}

void SI_Write32(uint32_t off, uint32_t v)
{
    off &= 0xFC;   // (as SI_Read32)
    if (off >= 0x80)
    {
        uint8_t* p = s_buf + (off - 0x80);
        p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
        return;
    }
    if (off < 0x30)
    {
        int ch = off / 12, reg = off % 12;
        if (reg == 0) s_ch[ch].out = v;
        else if (reg == 4) s_ch[ch].inHi = v;
        else s_ch[ch].inLo = v;
        return;
    }
    switch (off)
    {
    case 0x30: s_poll = v; break;
    case 0x34:   // SICOMCSR
    {
        // channel, lengths and masks are written; interrupt bits are write-1-to-clear
        const uint32_t keep = 0x06 | 0x7F00 | 0x7F0000 | CSR_RDSTINTMSK | CSR_TCINTMSK;
        s_comcsr = (s_comcsr & ~keep) | (v & keep);
        if (v & CSR_TCINT) s_comcsr &= ~CSR_TCINT;
        if (v & CSR_RDSTINT) s_comcsr &= ~CSR_RDSTINT;
        if (v & CSR_TSTART)
        {
            int ch = (s_comcsr >> 1) & 3;
            int outLen = (int)((((s_comcsr >> 16) & 0x7F) - 1) & 0x7F) + 1;   // 0 means 128
            int got = RunBuffer(ch, outLen);
            s_comcsr &= ~(CSR_TSTART | CSR_COMERR);
            if (got < 0)
            {
                s_comcsr |= CSR_COMERR;
                s_sr |= SrBit(ch, SR_NOREP);
            }
            s_comcsr |= CSR_TCINT;   // the transfer completes at once
        }
        UpdateInterrupts();
        break;
    }
    case 0x38:   // SISR: error bits are write-1-to-clear; WR sends the output registers
    {
        for (int ch = 0; ch < 4; ch++)
            for (int bit : { SR_UNRUN, SR_OVRUN, SR_COLL, SR_NOREP })
                if (v & SrBit(ch, bit)) s_sr &= ~SrBit(ch, bit);
        if (v & SR_WR)
        {
            SendCommands();
            for (int ch = 0; ch < 4; ch++) s_sr &= ~SrBit(ch, SR_WRST);
        }
        break;
    }
    case 0x3C: s_exiClock = v; break;
    default: break;
    }
}

void SI_Init() {}

// the DI registers are in hw/di.cpp
