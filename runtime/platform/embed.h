// SPDX-License-Identifier: GPL-2.0-only
// A game drawn inside the hub's window through shared textures (Windows): what the two
// processes share, and how each side opens it.
//
// The game runs in a process of its own (ui/hub_game.h), so a game that crashes or hangs never
// takes the hub with it. Its picture used to reach the hub's window as a child window of
// another process, which Windows layers over everything the hub draws (the hub's menus dropped
// down behind the game) and whose input queue it joins with the hub's (a busy game froze the
// hub). Now the game keeps a window that is never shown and renders each frame into one of
// two textures shared with the hub; the hub copies the newest into a texture of its own and
// draws it in its layout, under its menus and notices. GNOME's retro-gtk runs libretro cores
// the same way (a runner process, video and input through shared memory).
//
//   hub:  creates the block and the frame event (Embed_Create), starts the game with
//         --embed <name>; each frame writes the game area's size, the keyboard focus and the
//         cursor, and takes the newest frame when the event says one is ready
//   game: opens them (Embed_Open); renders into the shared textures at the area's size
//         (gx/video_d3d11.cpp), sets the event after each frame; its window answers
//         Window_ClientSize / Window_Focused / Window_Cursor from the block
#pragma once

#include <atomic>
#include <cstdint>
#include <string>

constexpr uint32_t kEmbedMagic = 0x52414542;   // 'RAEB'
constexpr uint32_t kEmbedVersion = 1;
constexpr int kEmbedBuffers = 2;               // the game draws into the one the hub isn't reading

struct EmbedShared
{
    uint32_t magic = kEmbedMagic, version = kEmbedVersion;
    // the hub's graphics card (its DXGI adapter LUID): shared textures open only on the card
    // that made them, so the game makes its device there
    uint32_t adapterLow = 0;
    int32_t adapterHigh = 0;

    // hub -> game
    std::atomic<uint32_t> areaW{ 0 }, areaH{ 0 };   // the game area in the hub's window, in pixels
    std::atomic<uint32_t> focused{ 0 };             // the game has the keyboard (and rumble)
    std::atomic<uint32_t> cursorIn{ 0 };            // the cursor is over the game area
    std::atomic<float> cursorU{ 0 }, cursorV{ 0 };  // where, 0..1 across the area
    std::atomic<int32_t> cursorX{ 0 }, cursorY{ 0 };// and in screen pixels (changes only when it moves)

    // game -> hub
    std::atomic<uint32_t> generation{ 0 };          // the textures were made again (new size): reopen them
    std::atomic<uint32_t> texW{ 0 }, texH{ 0 };     // their size
    std::atomic<uint32_t> latest{ 0 };              // the texture with the newest finished frame
    std::atomic<uint64_t> frames{ 0 };              // frames finished so far
    // the game's VSync setting (Graphics > VSync): the hub's window shows the frames, so the
    // hub presents synced to the display (1) or at once (0), as the game's swap chain did
    std::atomic<uint32_t> vsync{ 1 };
    // when the newest frame was finished (QueryPerformanceCounter, the same clock in every
    // process): the hub logs how long frames take from there to its present
    std::atomic<uint64_t> frameQpc{ 0 };
};

// The names of the shared things, from the block's base name: the textures carry the generation
// they were made in, so a texture of an older size is never opened by mistake
std::string Embed_TextureName(const std::string& base, uint32_t generation, int index);

// hub: makes the block and the frame event under a new name (returned; "" on failure)
std::string Embed_Create(EmbedShared** block);
// game: opens the hub's (false: not there)
bool Embed_Open(const std::string& base, EmbedShared** block);
// game: a frame is ready; hub: waits for one up to ms, also waking for the window's messages
// (true: a frame came)
void Embed_SignalFrame();
bool Embed_WaitFrame(uint32_t ms);
// both: lets go of the block and the event
void Embed_Close();
// game: stops drawing for the hub, before its window is made, and tells the hub (which then
// lets go of its side, ui/hub_game.h): a backend other than Direct3D 11 (Vulkan, OpenGL) plays
// in a window of its own, as the shared textures are Direct3D 11's. The block stays mapped
// (other threads may still be reading it) but is no longer used: Embed_Active is false after.
void Embed_Leave();
// game: whether it draws for the hub this way (--embed), and the base name
bool Embed_Active();
const std::string& Embed_Name();
EmbedShared* Embed_Block();
