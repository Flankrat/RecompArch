/* SPDX-License-Identifier: MIT (cores/bridge/LICENSE) */
/* RecompArch's pad bridge: how a game of another core (Xbox 360: cores/x360, Xbox: cores/xbox)
 * gets its controllers from RecompArch.
 *
 * Those games run in their own programs, which can't contain RecompArch's GPL code (see
 * runtime/external.h). So RecompArch's own process stays up while such a game plays (the
 * "bridge"): it reads the PC's controllers with its controller mappings (Options >
 * Controllers > Xbox Controllers: any device, keyboard, combinations, profiles) and writes four
 * finished Xbox controllers into this block of shared memory, about every 4 ms. The game's
 * program reads them as it would read XInput, and writes its rumble back. This header is the
 * whole interface between the two: plain data, no code of either side.
 *
 * The block is a named shared memory object (Windows: a file mapping) whose name the bridge
 * puts in the game program's environment (RA_BRIDGE_ENV). A program started without it reads
 * its controllers itself, as before.
 *
 * Each pad is written as a "seqlock": the bridge makes seq odd, writes the pad, then makes it
 * even again; a reader copies the pad and tries again if seq was odd or changed meanwhile, so
 * it never sees half of an update. The bridge also counts heartbeat up on every update; a game
 * that sees it stand still for half a second treats the pads as gone (the bridge crashed).
 *
 * Buttons use XInput's bits (the same as the Xbox 360's and as ReXGlue's PadButton): */
#ifndef RECOMPARCH_PAD_BRIDGE_H
#define RECOMPARCH_PAD_BRIDGE_H

#include <stdint.h>
#include <string.h>

#define RA_BRIDGE_ENV "RECOMP_PAD_BRIDGE"
#define RA_BRIDGE_MAGIC 0x50424152u   /* "RABP" */
#define RA_BRIDGE_VERSION 1u
#define RA_BRIDGE_PORTS 4

/* XInput's button bits */
#define RA_PAD_DPAD_UP 0x0001
#define RA_PAD_DPAD_DOWN 0x0002
#define RA_PAD_DPAD_LEFT 0x0004
#define RA_PAD_DPAD_RIGHT 0x0008
#define RA_PAD_START 0x0010
#define RA_PAD_BACK 0x0020
#define RA_PAD_LEFT_THUMB 0x0040
#define RA_PAD_RIGHT_THUMB 0x0080
#define RA_PAD_LEFT_SHOULDER 0x0100
#define RA_PAD_RIGHT_SHOULDER 0x0200
#define RA_PAD_GUIDE 0x0400
#define RA_PAD_A 0x1000
#define RA_PAD_B 0x2000
#define RA_PAD_X 0x4000
#define RA_PAD_Y 0x8000

/* Commands from the bridge to the game (hotkeys, the hub's menu), see RaBridge.command */
#define RA_CMD_NONE 0u
#define RA_CMD_FULLSCREEN 1u   /* toggle fullscreen */

/* One controller's state, as XInput's XINPUT_GAMEPAD with a connected flag */
typedef struct RaBridgePadState
{
    uint32_t connected;   /* 0: no controller in this port */
    uint32_t packet;      /* changes whenever the state does */
    uint16_t buttons;     /* RA_PAD_* bits */
    uint8_t lt, rt;       /* triggers 0..255 */
    int16_t lx, ly;       /* sticks -32768..32767, up is positive */
    int16_t rx, ry;
} RaBridgePadState;

typedef struct RaBridgePad
{
    volatile uint32_t seq;                      /* odd while the bridge writes state */
    RaBridgePadState state;                     /* written by the bridge */
    volatile uint16_t rumble_low, rumble_high;  /* written by the game: motor speeds 0..65535 */
} RaBridgePad;

typedef struct RaBridge
{
    uint32_t magic;                  /* RA_BRIDGE_MAGIC */
    uint32_t version;                /* RA_BRIDGE_VERSION */
    volatile uint32_t heartbeat;     /* the bridge adds one on every update */
    volatile uint32_t command;       /* RA_CMD_*: the last command */
    volatile uint32_t command_seq;   /* the bridge adds one after setting command */
    RaBridgePad pad[RA_BRIDGE_PORTS];
} RaBridge;

/* ---- the game program's side (C and C++). Windows only: the Xbox programs are Windows
 * programs (Linux has no bridge yet; its programs read controllers themselves). The bridge
 * defines RA_BRIDGE_DATA_ONLY: it needs only the layout above. */
#if defined(_WIN32) && !defined(RA_BRIDGE_DATA_ONLY)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdlib.h>

/* The bridge's block, or NULL when the program wasn't started with one (then it reads its
 * controllers itself). Maps it once; later calls return the same pointer. */
static inline RaBridge* ra_bridge_open(void)
{
    static RaBridge* s_bridge;
    static int s_tried;
    if (s_tried) return s_bridge;
    s_tried = 1;
    const char* name = getenv(RA_BRIDGE_ENV);
    if (!name || !*name) return NULL;
    HANDLE h = OpenFileMappingA(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, name);
    if (!h) return NULL;
    RaBridge* b = (RaBridge*)MapViewOfFile(h, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(RaBridge));
    /* (the mapping stays: its handle is kept open on purpose for the program's lifetime) */
    if (!b || b->magic != RA_BRIDGE_MAGIC || b->version != RA_BRIDGE_VERSION)
    {
        if (b) UnmapViewOfFile(b);
        CloseHandle(h);
        return NULL;
    }
    s_bridge = b;
    return b;
}

/* Whether the bridge is still updating the block: its heartbeat moved within the last half
 * second (checked at most every 100 ms) */
static inline int ra_bridge_alive(RaBridge* b)
{
    static uint32_t s_beat;
    static ULONGLONG s_seen, s_checked;
    ULONGLONG now = GetTickCount64();
    if (now - s_checked >= 100)
    {
        uint32_t beat = b->heartbeat;
        if (beat != s_beat || s_seen == 0)
        {
            s_beat = beat;
            s_seen = now;
        }
        s_checked = now;
    }
    return now - s_seen < 500;
}

/* Copies a port's state (seqlock read); returns 0 when no controller is there or the bridge
 * stopped */
static inline int ra_bridge_read(RaBridge* b, unsigned port, RaBridgePadState* out)
{
    if (!b || port >= RA_BRIDGE_PORTS || !ra_bridge_alive(b)) return 0;
    RaBridgePad* p = &b->pad[port];
    for (int tries = 0; tries < 1000; tries++)
    {
        uint32_t s1 = p->seq;
        MemoryBarrier();
        RaBridgePadState copy;
        memcpy(&copy, (const void*)&p->state, sizeof(copy));
        MemoryBarrier();
        if ((s1 & 1) == 0 && p->seq == s1)
        {
            *out = copy;
            return copy.connected != 0;
        }
        YieldProcessor();
    }
    return 0;
}

/* Sets a port's rumble (the bridge drives the motors of the device the port is mapped to) */
static inline void ra_bridge_rumble(RaBridge* b, unsigned port, uint16_t low, uint16_t high)
{
    if (!b || port >= RA_BRIDGE_PORTS) return;
    b->pad[port].rumble_low = low;
    b->pad[port].rumble_high = high;
}

/* The next command the bridge sent since the last call (RA_CMD_NONE: none). Keeps its own
 * position, so call it from one place. */
static inline uint32_t ra_bridge_take_command(RaBridge* b)
{
    static uint32_t s_seen;
    static int s_started;
    if (!b) return RA_CMD_NONE;
    uint32_t seq = b->command_seq;
    if (!s_started)
    {
        /* (commands sent before the game looked are old news) */
        s_started = 1;
        s_seen = seq;
        return RA_CMD_NONE;
    }
    if (seq == s_seen) return RA_CMD_NONE;
    s_seen = seq;
    MemoryBarrier();
    return b->command;
}
#elif !defined(RA_BRIDGE_DATA_ONLY)
/* Elsewhere (Linux, later Android) there is no bridge yet: the same calls, which find none, so
 * a program built there reads its controllers itself, as when it wasn't started by RecompArch
 * (Dec 19 2026: lets the Xbox 360 core build on Linux). */
#include <stddef.h>
static inline RaBridge* ra_bridge_open(void) { return NULL; }
static inline int ra_bridge_read(RaBridge* b, unsigned port, RaBridgePadState* out)
{
    (void)b; (void)port; (void)out;
    return 0;
}
static inline void ra_bridge_rumble(RaBridge* b, unsigned port, uint16_t low, uint16_t high)
{
    (void)b; (void)port; (void)low; (void)high;
}
static inline uint32_t ra_bridge_take_command(RaBridge* b)
{
    (void)b;
    return RA_CMD_NONE;
}
#endif /* _WIN32 && !RA_BRIDGE_DATA_ONLY */

#endif /* RECOMPARCH_PAD_BRIDGE_H */
