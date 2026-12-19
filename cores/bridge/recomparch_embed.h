/* SPDX-License-Identifier: MIT (cores/bridge/LICENSE) */
/* RecompArch's "render to the main window" for the programs of other cores (Xbox: cores/xbox;
 * Xbox 360 later): how such a program draws its picture inside the hub's window.
 *
 * RecompArch's hub shows a game inside its own window through two Direct3D 11 textures shared
 * between processes (runtime/platform/embed.h, the GameCube/Wii games use it the same way): the
 * hub makes a small block of shared memory and an event; the game makes the two textures at the
 * size of the hub's game area, draws each frame into the one the hub isn't reading, and sets the
 * event. The hub copies the newest into its own texture and draws it under its menus. This
 * header is that protocol for C programs that can't use RecompArch's GPL code: the block's
 * layout and the names, plus the game side's small helpers. Plain data, no code of the hub.
 *
 * The bridge (runtime/external.cpp) puts the block's base name in the program's environment
 * (RA_EMBED_ENV). Names, all in this sign-in session's namespace ("Local\..."):
 *   <base>-block            the block (a file mapping of sizeof(RaEmbedShared))
 *   <base>-frame            an auto-reset event: set after each finished frame
 *   <base>-tex-<gen>-<i>    texture i (0..RA_EMBED_BUFFERS-1) of generation gen: an NT handle
 *                           name (IDXGIResource1::CreateSharedHandle), DXGI_FORMAT_R8G8B8A8_UNORM,
 *                           render target + shader resource, with a keyed mutex; both sides
 *                           take key 0 (it is a lock between them)
 *
 * The game side, per frame: if the area (areaW x areaH) changed, make new textures at that size
 * (texW/texH set, latest = 0, then generation + 1 LAST: a new generation is what makes the hub
 * open them); draw into texture (latest + 1) % RA_EMBED_BUFFERS under its keyed mutex (the hub
 * holds it only while it copies; give up the frame after ~100 ms rather than wait), letterboxed
 * to the picture's shape at the textures' full size; then ra_embed_publish().
 * The textures must be made on the hub's graphics card (adapterLow/adapterHigh, a DXGI LUID).
 *
 * The layout below must stay the same as runtime/platform/embed.h's EmbedShared (C++ atomics of
 * the same sizes); runtime/platform/win32/embed.cpp checks every offset at compile time. */
#ifndef RECOMPARCH_EMBED_H
#define RECOMPARCH_EMBED_H

#include <stdint.h>

#define RA_EMBED_ENV "RECOMP_EMBED"
#define RA_EMBED_MAGIC 0x52414542u   /* 'RAEB' */
#define RA_EMBED_VERSION 1u
#define RA_EMBED_BUFFERS 2

typedef struct RaEmbedShared
{
    uint32_t magic, version;          /* RA_EMBED_MAGIC, RA_EMBED_VERSION */
    uint32_t adapterLow;              /* the hub's graphics card: its DXGI adapter LUID */
    int32_t adapterHigh;

    /* hub -> game */
    volatile uint32_t areaW, areaH;   /* the game area in the hub's window, in pixels */
    volatile uint32_t focused;        /* the game has the keyboard (and rumble) */
    volatile uint32_t cursorIn;       /* the cursor is over the game area */
    volatile float cursorU, cursorV;  /* where, 0..1 across the area */
    volatile int32_t cursorX, cursorY;/* and in screen pixels */

    /* game -> hub */
    volatile uint32_t generation;     /* the textures were made again (new size): reopen them */
    volatile uint32_t texW, texH;     /* their size */
    volatile uint32_t latest;         /* the texture with the newest finished frame */
    volatile uint64_t frames;         /* frames finished so far */
    volatile uint32_t vsync;          /* the hub presents synced to the display (1) or at once */
    uint32_t pad0;
    volatile uint64_t frameQpc;       /* QueryPerformanceCounter when the newest frame was done */
} RaEmbedShared;

/* ---- the game program's side (C and C++), Windows. The hub's side defines RA_EMBED_DATA_ONLY:
 * it needs only the layout above. */
#if defined(_WIN32) && !defined(RA_EMBED_DATA_ONLY)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct RaEmbed
{
    RaEmbedShared* block;
    HANDLE map, frame_event;
    char base[160];
} RaEmbed;

/* Opens the hub's block and frame event named by RA_EMBED_ENV; 0 when the program wasn't
 * started for the hub's window (or they aren't there, or are another version) */
static inline int ra_embed_open(RaEmbed* e)
{
    const char* base = getenv(RA_EMBED_ENV);
    char name[200];
    memset(e, 0, sizeof(*e));
    if (!base || !*base || strlen(base) >= sizeof(e->base)) return 0;
    snprintf(name, sizeof(name), "%s-block", base);
    e->map = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, name);
    snprintf(name, sizeof(name), "%s-frame", base);
    e->frame_event = OpenEventA(EVENT_MODIFY_STATE | SYNCHRONIZE, FALSE, name);
    if (e->map)
        e->block = (RaEmbedShared*)MapViewOfFile(e->map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(RaEmbedShared));
    if (!e->block || !e->frame_event || e->block->magic != RA_EMBED_MAGIC || e->block->version != RA_EMBED_VERSION)
    {
        if (e->block) UnmapViewOfFile(e->block);
        if (e->map) CloseHandle(e->map);
        if (e->frame_event) CloseHandle(e->frame_event);
        memset(e, 0, sizeof(*e));
        return 0;
    }
    strcpy(e->base, base);
    return 1;
}

/* The NT handle name of texture index of generation gen, as UTF-16 (the names are ASCII) */
static inline void ra_embed_texture_name(const RaEmbed* e, uint32_t gen, int index, wchar_t* out, size_t n)
{
    char name[200];
    size_t i;
    snprintf(name, sizeof(name), "%s-tex-%u-%d", e->base, gen, index);
    for (i = 0; i + 1 < n && name[i]; i++) out[i] = (wchar_t)(unsigned char)name[i];
    out[i] = 0;
}

/* The texture to draw the next frame into: not the newest, which the hub may be copying */
static inline int ra_embed_next(const RaEmbed* e)
{
    return (int)((e->block->latest + 1) % RA_EMBED_BUFFERS);
}

/* New textures of w x h are made and named for generation gen: tell the hub (gen LAST) */
static inline void ra_embed_textures_made(RaEmbed* e, uint32_t gen, uint32_t w, uint32_t h)
{
    e->block->texW = w;
    e->block->texH = h;
    e->block->latest = 0;
    MemoryBarrier();
    e->block->generation = gen;
}

/* The frame in texture index is done and its keyed mutex let go: it is the newest now, and the
 * hub is woken. vsync: whether the hub should present it synced to the display. */
static inline void ra_embed_publish(RaEmbed* e, int index, int vsync)
{
    LARGE_INTEGER qpc;
    QueryPerformanceCounter(&qpc);
    e->block->vsync = vsync ? 1u : 0u;
    e->block->frameQpc = (uint64_t)qpc.QuadPart;
    e->block->latest = (uint32_t)index;
    MemoryBarrier();
    InterlockedIncrement64((volatile LONG64*)&e->block->frames);
    SetEvent(e->frame_event);
}
#endif /* _WIN32 && !RA_EMBED_DATA_ONLY */

#endif /* RECOMPARCH_EMBED_H */
