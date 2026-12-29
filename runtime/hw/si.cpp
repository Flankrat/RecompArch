// SPDX-License-Identifier: GPL-2.0-or-later
// The Game Boy Advance part (from "the GBA link cable" to the end of GbaEmuLink::Run) is ported from Dolphin, commit 44f6a70,
// GPL-2.0-or-later: Source/Core/Core/HW/SI/SI_DeviceGBA.cpp (GBASockServer, CSIDevice_GBA; Copyright 2009 Dolphin Emulator Project),
// SI_DeviceGBAEmu.cpp (CSIDevice_GBAEmu; Copyright 2021 Dolphin Emulator Project) and SI_Device.cpp (SIDevice_GetGBATransferTime;
// Copyright 2009 Dolphin Emulator Project). Modified for RecompArch: our sockets instead of SFML's, the guest's time base and scheduler
// instead of CoreTiming (a jump of the time base isn't sent on as time that passed), a waiting connection that has gone again takes no
// port, no save states, NetPlay or movies. The rest of the file is RecompArch's own code.
//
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
//
// A port can also hold a Game Boy Advance on a link cable (controller type "GBA (TCP)"):
// Dolphin's CSIDevice_GBA (SI_DeviceGBA.cpp, GPL-2.0-or-later). The GBA is another emulator
// (mGBA's "Connect to Dolphin", VBA-M's GameCube link) connected over TCP to port 0xd6ba
// ("dolphin gba", the link's bytes) and 0xc10c ("clock", how much console time passed, so
// it keeps pace). Each command goes to it, and its answer is taken once the time the real
// cable would take has passed: the transfer stays started (TSTART) until then, as Dolphin's
// "SITransferPending".
//
// Or the integrated GBA (controller type "gba_emu"): Dolphin's CSIDevice_GBAEmu
// (SI_DeviceGBAEmu.cpp), a GBA emulated in the program with mGBA (hw/gba_core.h), driven the same
// way: each command goes to it with the console's time, and its answer is taken after the
// transfer time; between commands it is kept in step about every millisecond.
#include "hw.h"
#include "../config.h"
#include "../input/pad_status.h"
#include "../input/gc_adapter.h"
#include "../input/gc_mapping.h"
#include "../input/gba_mapping.h"
#include "gba_core.h"
#include "../log.h"
#include "../platform/input.h"
#include "../platform/net.h"
#include "../cpu/cpu.h"
#include "../kernel/scheduler.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>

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

// ---- the GBA link cable (Dolphin's GBASockServer / CSIDevice_GBA)

enum : uint8_t { CMD_STATUS = 0x00, CMD_READ_GBA = 0x14, CMD_WRITE_GBA = 0x15, CMD_RESET = 0xFF };

// Connections the waiter took, for the GBA ports to pick up in turn (Dolphin's
// GBAConnectionWaiter: a thread accepting on both ports)
std::mutex s_gbaLock;
std::deque<TcpSocket*> s_waitingSocks, s_waitingClocks;
std::atomic<bool> s_gbaWaiting{ false };

// A connection put in the queue. One for each of the four ports waits at most: with every new one the
// longest waiting is closed.
void Wait(std::deque<TcpSocket*>& q, TcpSocket* s)
{
    std::lock_guard g(s_gbaLock);
    q.push_back(s);
    while (q.size() > 4)
    {
        Tcp_Close(q.front());
        q.pop_front();
    }
}

void StartGbaWaiter()
{
    if (s_gbaWaiting.exchange(true)) return;   // (once)
    std::thread([] {
        TcpListener* server = Tcp_Listen(0xd6ba);
        TcpListener* clock = Tcp_Listen(0xc10c);
        if (!server || !clock)
        {
            LOG_WARN("GBA link: can't listen on TCP ports {} and {} (in use?)", 0xd6ba, 0xc10c);
            Tcp_CloseListener(server);
            Tcp_CloseListener(clock);
            return;
        }
        LOG_INFO("GBA link: waiting for GBAs on TCP ports {} and {}", 0xd6ba, 0xc10c);
        for (;;)   // (for the program's life, as Dolphin's while a GBA port is in use)
        {
            if (TcpSocket* c = Tcp_Accept(server))
            {
                Wait(s_waitingSocks, c);
                // (a program that connects again and again doesn't fill the log)
                if (static int told = 0; told < 100 && ++told) LOG_INFO("GBA link: a GBA connected");
            }
            if (TcpSocket* c = Tcp_Accept(clock)) Wait(s_waitingClocks, c);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }).detach();
}

TcpSocket* NextFrom(std::deque<TcpSocket*>& q)
{
    std::lock_guard g(s_gbaLock);
    while (!q.empty())
    {
        TcpSocket* s = q.front();
        q.pop_front();
        // (one that has gone again meanwhile doesn't take a port; nothing was asked yet, so there is
        // nothing to lose in what it sent)
        uint8_t early[16];
        if (Tcp_Recv(s, early, sizeof(early), 0) >= 0) return s;
        Tcp_Close(s);
    }
    return nullptr;
}

// The time the real cable takes for a command and its answer, in timebase ticks (Dolphin's
// SIDevice_GetGBATransferTime: the GameCube sends at 250 kbit/s, the GBA at 115.2 kbit/s,
// plus the stop bits)
uint64_t GbaTransferTime(uint8_t cmd)
{
    uint64_t gcBytes = 1, gbaBytes = 1;
    switch (cmd)
    {
    case CMD_RESET: case CMD_STATUS: gbaBytes = 3; break;
    case CMD_READ_GBA: gbaBytes = 5; break;
    case CMD_WRITE_GBA: gcBytes = 5; break;
    default: gbaBytes = 0; break;
    }
    const uint64_t stopBitsNs = 4000 + 14000;   // (Dolphin's GC_STOP_BIT_NS + GBA_STOP_BIT_NS)
    return gbaBytes * 8 * TB_FREQ / 115200 + gcBytes * 8 * TB_FREQ / 250000 + stopBitsNs * TB_FREQ / 1000000000ull;
}

struct GbaLink
{
    TcpSocket* client = nullptr;
    TcpSocket* clock = nullptr;
    uint64_t lastSlice = 0;
    bool booted = false;
    enum { SendCommand, WaitTransferTime, ReceiveResponse } next = SendCommand;
    uint8_t lastCmd = 0;
    uint64_t sent = 0;

    void Disconnect()
    {
        if (client) LOG_INFO("GBA link: a GBA disconnected");
        Tcp_Close(client);
        Tcp_Close(clock);
        client = clock = nullptr;
        lastSlice = 0;
        booted = false;
    }

    // tells the GBA how much console time passed since the last command, in GBA cycles
    // (16.78 MHz), so the two run at the same pace (the first time: a 60th of a second)
    void ClockSync()
    {
        if (!clock && !(clock = NextFrom(s_waitingClocks))) return;
        const uint64_t now = Timebase_Now();
        uint64_t slice = lastSlice == 0 ? TB_FREQ / 60 : now - lastSlice;
        if (slice > TB_FREQ) slice = TB_FREQ / 60;   // (the game set its time base: a jump, not time passed)
        lastSlice = now;
        const uint32_t t = (uint32_t)(slice * 16777216 / TB_FREQ);
        const uint8_t b[4] = { (uint8_t)(t >> 24), (uint8_t)(t >> 16), (uint8_t)(t >> 8), (uint8_t)t };
        if (Tcp_Send(clock, b, 4) < 0)
        {
            Tcp_Close(clock);
            clock = nullptr;
        }
    }

    bool Connect()
    {
        if (!client) client = NextFrom(s_waitingSocks);
        return client != nullptr;
    }

    // the command goes out: all 5 bytes of a write, else just the command byte
    void Send(const uint8_t* buf)
    {
        if (!Connect()) return;
        if (Tcp_Send(client, buf, buf[0] == CMD_WRITE_GBA ? 5 : 1) < 0) Disconnect();
    }

    // its answer (0: none). Once the GBA has answered (it booted), wait up to a second for
    // each answer, as Dolphin does, so a GBA running a little behind isn't taken for absent.
    int Receive(uint8_t* buf, int bytes)
    {
        if (!client) return 0;
        uint8_t got[5] = {};
        int n = Tcp_Recv(client, got, (size_t)bytes, booted ? 1000 : 0);
        if (n < 0)
        {
            Disconnect();
            return 0;
        }
        if (n == 0)
        {
            booted = false;
            return 0;
        }
        booted = true;
        memcpy(buf, got, 5);
        return n;
    }

    // drops answers that came too late for the command they were for
    void Flush()
    {
        if (!client) return;
        uint8_t b;
        while (Tcp_Recv(client, &b, 1, 0) > 0) {}
    }

    // Dolphin's CSIDevice_GBA::RunBuffer: >0 the answer's length, 0 not yet (ask again after
    // the transfer time), -1 no answer
    int Run(uint8_t* buf)
    {
        switch (next)
        {
        case SendCommand:
            ClockSync();
            if (!Connect()) return -1;
            Flush();
            Send(buf);
            lastCmd = buf[0];
            sent = Timebase_Now();
            next = WaitTransferTime;
            return 0;
        case WaitTransferTime:
            if (Timebase_Now() - sent < GbaTransferTime(lastCmd)) return 0;
            next = ReceiveResponse;
            [[fallthrough]];
        case ReceiveResponse:
        {
            int bytes = 1;
            if (lastCmd == CMD_RESET || lastCmd == CMD_STATUS) bytes = 3;
            else if (lastCmd == CMD_READ_GBA) bytes = 5;
            const int n = Receive(buf, bytes);
            next = SendCommand;
            return n == 0 ? -1 : n;
        }
        }
        return -1;
    }
};
GbaLink s_gba[4];
int s_evtTransfer = -1;   // "SI transfer pending": a GBA transfer asks again

bool IsGba(int ch) { return g_config.controllerType[ch & 3] == 6; }
bool IsGbaEmu(int ch) { return g_config.controllerType[ch & 3] == 7; }

// ---- the integrated GBA (Dolphin's CSIDevice_GBAEmu)

// how often a GBA is brought up to the console's time between commands: a millisecond
uint64_t GbaSyncInterval() { return TB_FREQ / 1000; }
int s_evtGbaSync[4] = { -1, -1, -1, -1 };

struct GbaEmuLink
{
    int port = 0;
    GbaCore* core = nullptr;
    enum { SendCommand, WaitTransferTime, ReceiveResponse } next = SendCommand;
    uint8_t lastCmd = 0;
    uint64_t sent = 0;
    uint16_t keys = 0;   // the GBA's buttons, as the last poll found them

    // the port's GBA, started the first time (Dolphin starts it with the device), and its
    // millisecond sync scheduled
    bool Ensure()
    {
        if (core) return true;
        core = GbaCores::Get(port, Timebase_Now());
        if (!core) return false;
        Sched_ScheduleIn(s_evtGbaSync[port], GbaSyncInterval());
        return true;
    }

    // Dolphin's OnEvent: the GBA runs up to now (+ ahead: the transfer time of another GBA's
    // command), and the next sync is scheduled
    void OnSync(uint64_t ahead)
    {
        if (!core) return;
        core->SyncJoybus(Timebase_Now() + ahead, keys);
        Sched_ScheduleIn(s_evtGbaSync[port], ahead + GbaSyncInterval());
    }

    // Dolphin's CSIDevice_GBAEmu::RunBuffer: >0 the answer's length, 0 not yet, -1 no answer
    int Run(uint8_t* buf);
};
GbaEmuLink s_gbaEmu[4];

template <int P> void GbaSyncEvent(uint64_t userdata, int64_t) { s_gbaEmu[P].OnSync(userdata); }

void RegisterGbaSync()
{
    if (s_evtGbaSync[0] >= 0) return;
    s_evtGbaSync[0] = Sched_RegisterEvent("GBA1 sync", GbaSyncEvent<0>);
    s_evtGbaSync[1] = Sched_RegisterEvent("GBA2 sync", GbaSyncEvent<1>);
    s_evtGbaSync[2] = Sched_RegisterEvent("GBA3 sync", GbaSyncEvent<2>);
    s_evtGbaSync[3] = Sched_RegisterEvent("GBA4 sync", GbaSyncEvent<3>);
    for (int i = 0; i < 4; i++) s_gbaEmu[i].port = i;
}

int GbaEmuLink::Run(uint8_t* buf)
{
    if (!Ensure()) return -1;
    switch (next)
    {
    case SendCommand:
    {
        lastCmd = buf[0];
        sent = Timebase_Now();
        const uint64_t transfer = GbaTransferTime(lastCmd);
        core->SendJoybusCommand(sent, transfer, buf, keys);
        // this GBA's next sync after the transfer; the other integrated GBAs brought up to the
        // end of the transfer at once, so all stay in step (as Dolphin)
        Sched_Cancel(s_evtGbaSync[port]);
        Sched_ScheduleIn(s_evtGbaSync[port], transfer + GbaSyncInterval());
        for (int i = 0; i < 4; i++)
        {
            if (i == port || !IsGbaEmu(i) || !s_gbaEmu[i].core) continue;
            Sched_Cancel(s_evtGbaSync[i]);
            Sched_ScheduleIn(s_evtGbaSync[i], 0, transfer);
        }
        next = WaitTransferTime;
        [[fallthrough]];
    }
    case WaitTransferTime:
        if (Timebase_Now() - sent < GbaTransferTime(lastCmd)) return 0;
        next = ReceiveResponse;
        [[fallthrough]];
    case ReceiveResponse:
    {
        next = SendCommand;
        const int n = core->GetJoybusResponse(buf);
        return n == 0 ? -1 : n;
    }
    }
    return -1;
}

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

void FinishTransfer(int ch, int got)
{
    s_comcsr &= ~(CSR_TSTART | CSR_COMERR);
    if (got < 0)
    {
        s_comcsr |= CSR_COMERR;
        s_sr |= SrBit(ch, SR_NOREP);
    }
    s_comcsr |= CSR_TCINT;
}

// The transfer of SICOMCSR TSTART (Dolphin's RunSIBuffer): a controller answers at once; a
// GBA when its answer can have come over the cable, the transfer staying started until then
void RunTransfer()
{
    if (!(s_comcsr & CSR_TSTART)) return;
    int ch = (s_comcsr >> 1) & 3;
    if (IsGba(ch) || IsGbaEmu(ch))
    {
        int got;
        if (IsGbaEmu(ch))
        {
            RegisterGbaSync();
            got = s_gbaEmu[ch].Run(s_buf);
        }
        else
        {
            StartGbaWaiter();
            got = s_gba[ch].Run(s_buf);
        }
        if (got == 0)
        {
            if (s_evtTransfer < 0)
                s_evtTransfer = Sched_RegisterEvent("SI transfer pending", [](uint64_t, int64_t) {
                    RunTransfer();
                    UpdateInterrupts();
                });
            const uint8_t cmd = IsGbaEmu(ch) ? s_gbaEmu[ch].lastCmd : s_gba[ch].lastCmd;
            Sched_ScheduleIn(s_evtTransfer, std::max<uint64_t>(GbaTransferTime(cmd), 1));
            return;
        }
        // (the log: the first time each port's GBA answers, with its ID)
        static bool told[4] = {};
        if (got >= 3 && !told[ch] && (s_buf[0] == 0x00 || s_buf[0] == 0x04))
        {
            told[ch] = true;
            LOG_INFO("GBA link: the GBA in port {} answers (ID {:02x}{:02x}, status {:02x})", ch + 1, s_buf[0], s_buf[1], s_buf[2]);
        }
        FinishTransfer(ch, got);
        return;
    }
    int outLen = (int)((((s_comcsr >> 16) & 0x7F) - 1) & 0x7F) + 1;   // 0 means 128
    FinishTransfer(ch, RunBuffer(ch, outLen));   // (the transfer completes at once)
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
            else Pad_SetRumble(ch, Gamepad_RumbleStrength(on ? 30000 : 0), Gamepad_RumbleStrength(on ? 20000 : 0));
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
        if (IsGba(ch) || IsGbaEmu(ch))
        {
            // a GBA has no answer to polling (Dolphin's DataResponse::NoData): error
            // status, but nobody missing. The integrated GBA's buttons are read now (Dolphin's
            // CSIDevice_GBAEmu::GetData).
            if (IsGbaEmu(ch)) s_gbaEmu[ch].keys = GbaPad_Keys(ch);
            s_ch[ch].inHi |= 0xC0000000;
            continue;
        }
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
    off &= 0xFC;   // (word registers)
    if (off >= 0x80)
    {
        // the I/O buffer, big-endian
        const uint8_t* b = s_buf + (off - 0x80);
        return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
    }
    if (off < 0x30)
    {
        // per channel: output command, then the answer's high and low words
        const int ch = (int)(off / 12);
        switch (off % 12)
        {
        case 0: return s_ch[ch].out;
        case 4:
        case 8:
            // the answer read: no longer new
            s_sr &= ~SrBit(ch, SR_RDST);
            UpdateInterrupts();
            return off % 12 == 4 ? s_ch[ch].inHi : s_ch[ch].inLo;
        default: return 0;
        }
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
    off &= 0xFC;
    if (off >= 0x80)
    {
        uint8_t* b = s_buf + (off - 0x80);
        b[0] = (uint8_t)(v >> 24);
        b[1] = (uint8_t)(v >> 16);
        b[2] = (uint8_t)(v >> 8);
        b[3] = (uint8_t)v;
        return;
    }
    if (off < 0x30)
    {
        Channel& c = s_ch[off / 12];
        switch (off % 12)
        {
        case 0: c.out = v; break;
        case 4: c.inHi = v; break;
        case 8: c.inLo = v; break;
        default: break;
        }
        return;
    }
    switch (off)
    {
    case 0x30: s_poll = v; break;
    case 0x34:
    {
        // the channel, the lengths and the two interrupt masks take the written value; TCINT and
        // RDSTINT written as 1 are acknowledged; TSTART starts a transfer unless one is running
        const uint32_t writable = (3u << 1) | (0x7Fu << 8) | (0x7Fu << 16) | CSR_RDSTINTMSK | CSR_TCINTMSK;
        s_comcsr = (s_comcsr & ~writable) | (v & writable);
        if (v & CSR_TCINT) s_comcsr &= ~CSR_TCINT;
        if (v & CSR_RDSTINT) s_comcsr &= ~CSR_RDSTINT;
        if ((v & CSR_TSTART) && !(s_comcsr & CSR_TSTART))
        {
            s_comcsr |= CSR_TSTART;
            RunTransfer();
        }
        UpdateInterrupts();
        break;
    }
    case 0x38:
    {
        // the error bits of each channel written as 1 clear; WR sends the output commands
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

void SI_Init()
{
    // a GBA port: the link waits for GBAs from the start, as Dolphin's (the game asks what is in
    // each port once as it starts, and only a GBA connected by then is seen then)
    for (int ch = 0; ch < 4; ch++)
    {
        if (IsGba(ch)) StartGbaWaiter();
        // an integrated GBA starts with the game (Dolphin's device does), so it has booted by
        // the time the game looks for it
        if (IsGbaEmu(ch))
        {
            RegisterGbaSync();
            s_gbaEmu[ch].Ensure();
        }
    }
}

// the DI registers are in hw/di.cpp
