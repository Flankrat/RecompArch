// SPDX-License-Identifier: GPL-3.0-or-later
// High-level replacement for the GameCube controller library (PAD), for games that read
// GameCube controllers (Sonic Riders: Zero Gravity). When the recipe lists these functions,
// they are replaced: a controller is reported for every connected host gamepad, with its
// state from pad_status.cpp. A game whose game_addrs.txt doesn't list them talks to the
// serial interface instead, which has the same controllers (runtime/hw/si.cpp).
#include "pad_status.h"
#include "gc_adapter.h"
#include "gc_mapping.h"
#include "../config.h"
#include "../cpu/cpu.h"
#include "../game.h"
#include "../game_addrs.h"
#include "../hw/hw.h"
#include "../kernel/memory.h"
#include "../log.h"
#include "../platform/input.h"

#include <algorithm>
#include <cstring>
#include <unordered_map>

namespace
{
bool s_motor[4] = {};   // rumble state per port, as the game set it
}

PadType Gamepad_Type(int index)
{
    // The player's GameCube port (controllerType) and Wii Remote (wiimoteType) are set apart,
    // as in Dolphin; one device each, so this says which of the two the game gets.
    int t = g_config.controllerType[index & 3];
    int w = g_config.wiimoteType[index & 3];
    if (t == 2 || t == 3) w = t, t = 0;   // (set before the two were apart: the Wii Remote's)
    // a GameCube game: its port only (it has no Wii Remotes)
    if (g_isGameCube)
    {
        if (t == 4 || t == 6 || t == 7) return PadType::None;   // none, or a GBA on the link cable (hw/si.cpp)
        return PadType::GameCube;   // auto, made from the PC controller, or a real one on the adapter
    }
    // a Wii game: a Wii Remote chosen for the player wins; then a GameCube controller chosen
    // for the port; then auto. Auto: a Wii Remote, which every Wii game takes, unless its
    // recipe says players use a GameCube controller (GameInfo::gameCubeController, Brawl).
    // Linking PADRead says nothing: Metroid Prime 3 calls it but plays only with the remote,
    // and showed "Communications with the Wii Remote have been interrupted" when Auto went by it.
    if (w == 3) return PadType::RealWiiRemote;
    if (w == 2) return PadType::WiiRemote;
    if (t == 1 || t == 5) return PadType::GameCube;   // (5: a real one, on the adapter: Gamepad_FromAdapter)
    const GameInfo* game = Game_Current();
    bool gcGame = game && game->gameCubeController;
    if (w == 4) return gcGame && t == 0 ? PadType::GameCube : PadType::None;
    // (auto with the port set to None or a GBA: no controller, as before the two were apart)
    if (t == 4 || t == 6 || t == 7) return PadType::None;
    return gcGame ? PadType::GameCube : PadType::WiiRemote;
}

bool Gamepad_FromAdapter(int index)
{
    if (Gamepad_Scripted()) return false;   // (a TAS plays with its own input)
    int t = g_config.controllerType[index & 3];
    if (t == 5) return true;
    return t == 0 && Gamepad_Type(index) == PadType::GameCube && GcAdapter_PortConnected(index & 3);
}

// One port's PADStatus from the adapter's controller, as the PAD library makes it: sticks and
// triggers measured from where they rested when it was plugged in (its origin), as signed
// values for the sticks (the SDK's PADClamp is the game's own business)
static bool FillFromAdapter(int chan, uint8_t raw[PADST_SIZE])
{
    GcAdapterPad now, origin;
    memset(raw, 0, PADST_SIZE);
    if (!GcAdapter_Read(chan, now, origin))
    {
        raw[PADST_ERR] = (uint8_t)GCPAD_ERR_NO_CONTROLLER;
        return false;
    }
    auto rel = [](uint8_t v, uint8_t o) { return (uint8_t)(int8_t)std::clamp((int)v - (int)o, -128, 127); };
    raw[PADST_BUTTON] = (uint8_t)(now.buttons >> 8);
    raw[PADST_BUTTON + 1] = (uint8_t)now.buttons;
    raw[PADST_STICK_X] = rel(now.x, origin.x);
    raw[PADST_STICK_Y] = rel(now.y, origin.y);
    raw[PADST_SUBSTICK_X] = rel(now.cx, origin.cx);
    raw[PADST_SUBSTICK_Y] = rel(now.cy, origin.cy);
    raw[PADST_TRIGGER_L] = (uint8_t)std::max(0, (int)now.l - (int)origin.l);
    raw[PADST_TRIGGER_R] = (uint8_t)std::max(0, (int)now.r - (int)origin.r);
    raw[PADST_ERR] = (uint8_t)GCPAD_ERR_NONE;
    return true;
}

// BOOL PADInit(void): nothing to set up
PPC_OVERRIDE(PADInit)
{
    static bool logged = false;
    if (!logged) { logged = true; LOG_INFO("PAD: GameCube controllers come from the host gamepads"); }
    ctx.r[3] = 1;
}

// Writes one port's PADStatus where the game reads it. A game that pages its memory with the
// MMU (g_mmuGame: Dolphin says MMU, or it set up a page table) reads a virtual address through
// its page table (cpu/cpu.cpp ppc_mmu_translate), so the bytes go to the physical page it
// maps there, not to the plain-RAM fake VMEM at that address, which its code never sees:
// Rogue Squadron III's status buffer at 7F813B98 is such a page (its menus didn't move
// although LOGPAD showed the buttons written). Byte by byte, as a page can end inside it.
static void WriteStatus(PPCContext& ctx, uint32_t ea, const uint8_t raw[PADST_SIZE])
{
    for (uint32_t i = 0; i < PADST_SIZE; i++)
        Write8(g_mmuGame ? ppc_mmu_ea(ctx, g_base, ea + i, 1) : ea + i, raw[i]);
}

// u32 PADRead(PADStatus status[4]): fills all four ports; returns a bit per port that
// answered (port 1 = 0x80000000)
PPC_OVERRIDE(PADRead)
{
    uint32_t st = ctx.r[3];
    // PADStatus[4] has to be in RAM (cached 0x8, uncached 0xC). Anything else means the
    // recipe's "PADRead" is another PAD function called without a pointer: Midway Arcade
    // Treasures' experimental recipe named PADInit (80031498) PADRead, and its PADInit call
    // left r3 = f5fff3e0: the writes below crashed the program at start (RECOMPARCH-Q).
    // Nothing is written then; the game's real PADRead runs its own code (hw/si.cpp answers).
    // A game's virtual memory counts too: Rogue Squadron III passes a buffer at 7F813B98, in the
    // 0x7E000000-0x7FFFFFFF range of the games that page memory in (refusing it left its
    // controller unread); WriteStatus puts the bytes where its page table says.
    // On the Wii, MEM2 counts too (cached 0x9, uncached 0xD): Mario Kart Wii's buffer is at
    // 9025F1B0, and refusing it left its GameCube controller ports unread (the top nibble test
    // was 0x8 / 0xC only).
    const bool inVmem = st >= FAKE_VMEM_ADDR && st + 4 * PADST_SIZE <= FAKE_VMEM_ADDR + FAKE_VMEM_SIZE;
    if (st && !inVmem && ((st & 0xA0000000u) != 0x80000000u || !PhysRangeOk(st & 0x3FFFFFFF, 4 * PADST_SIZE)))
    {
        static bool logged = false;
        if (!logged)
        {
            logged = true;
            LOG_WARN("PAD: \"PADRead\" was called with {:08x}, not a place in RAM: the recipe's PADRead is likely "
                     "another function (game_addrs.txt); its call is left alone",
                     st);
        }
        ctx.r[3] = 0;
        return;
    }
    uint32_t answered = 0;
    for (int chan = 0; chan < 4; chan++)
    {
        // a real controller on the GameCube adapter: as it is, no mapping
        if (Gamepad_FromAdapter(chan))
        {
            uint8_t raw[PADST_SIZE];
            bool on = FillFromAdapter(chan, raw);
            if (st)
                WriteStatus(ctx, st + chan * PADST_SIZE, raw);
            if (on) answered |= 0x80000000u >> chan;
            continue;
        }
        GamepadState pad;
        // only controllers set to (or defaulting to) GameCube are plugged into a port
        bool connected = GcMapping_PortConnected(chan) && Gamepad_Type(chan) == PadType::GameCube;
        if (connected) Gamepad_Poll(chan, pad);   // (TAS input too)
        uint8_t raw[PADST_SIZE];
        PadStatus_Fill(pad, connected, raw);
        // a port the player mapped (Options > Controllers) reads through its mapping
        if (connected) GcMapping_Override(chan, raw);
        // no analog A/B, as the SDK's PADRead hands them over in the controller's standard
        // mode (PAD_MODE_3, which games keep): it sends the triggers and C-stick in full and no
        // A/B pressure, and the PAD library's status-making for that mode writes 0 for both. A
        // standard controller has no pressure-sensitive A/B anyway. Dolphin's GCPad sets them
        // to 0xFF, but its SI device drops them in mode 3 (hw/si.cpp GetData does the same for
        // a game that reads the hardware). Teen Titans ignored B while analog B was 0xFF.
        raw[PADST_ANALOG_A] = raw[PADST_ANALOG_B] = 0;
        if (st)
            WriteStatus(ctx, st + chan * PADST_SIZE, raw);
        if (connected) answered |= 0x80000000u >> chan;
        // test aid: RECOMP_LOGPAD=1 logs each port's buttons and main stick whenever they
        // change for a call site (what the game is given; compare with what it does). Each
        // call site (LR) by itself: a game that reads the pads in two places (Rogue Squadron
        // III) shows both.
        static const bool logPad = getenv("RECOMP_LOGPAD") != nullptr;
        if (logPad && connected)
        {
            static std::unordered_map<uint64_t, uint32_t> last;   // (lr, port) -> buttons and stick
            uint32_t now = (uint32_t)(raw[PADST_BUTTON] << 24 | raw[PADST_BUTTON + 1] << 16 | raw[PADST_STICK_X] << 8 |
                                      raw[PADST_STICK_Y]);
            auto [it, fresh] = last.try_emplace((uint64_t)ctx.lr << 2 | (uint64_t)chan, now);
            if (fresh || it->second != now)
            {
                it->second = now;
                LOG_INFO("PAD {}: buttons {:04x}, stick {} {}, analog A {} B {} (status at {:08x}, lr {:08x})", chan + 1,
                         now >> 16, (int8_t)raw[PADST_STICK_X], (int8_t)raw[PADST_STICK_Y], raw[PADST_ANALOG_A],
                         raw[PADST_ANALOG_B], st, (uint32_t)ctx.lr);
            }
        }
    }
    ctx.r[3] = answered;
}

// the BOOL the SDK hands back on success
constexpr uint32_t kBoolSuccess = 1;

// BOOL PADReset(u32 mask): the host pads need no reset, so it simply succeeds
// (PADReset and PADRecalibrate: nothing to reset)
PPC_OVERRIDE(PADReset)
{
    ctx.r[3] = kBoolSuccess;
}

// BOOL PADRecalibrate(u32 mask): nothing to calibrate on a host pad; succeeds as well
PPC_OVERRIDE(PADRecalibrate)
{
    ctx.r[3] = kBoolSuccess;
}

// void PADControlMotor(s32 chan, u32 command): ports 0..3 only; command 1 starts the motor
// (commands: 0 stop, 1 rumble, 2 hard stop)
PPC_OVERRIDE(PADControlMotor)
{
    const uint32_t rawChannel = ctx.r[3];
    const int chan = static_cast<int>(rawChannel);
    const bool channelInRange = chan >= 0 && chan <= 3;
    if (!channelInRange) return;
    bool on = ctx.r[4] == 1 && g_config.rumble && Gamepad_RumbleAllowed();
    if (s_motor[chan] != on)
    {
        s_motor[chan] = on;
        if (Gamepad_FromAdapter(chan)) GcAdapter_SetRumble(chan, on);   // the real controller's motor
        else Pad_SetRumble(chan, Gamepad_RumbleStrength(on ? 30000 : 0), Gamepad_RumbleStrength(on ? 20000 : 0));
    }
}
