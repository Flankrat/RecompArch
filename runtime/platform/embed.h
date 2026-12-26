// SPDX-License-Identifier: GPL-3.0-or-later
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
constexpr uint32_t kEmbedVersion = 2;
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

    std::atomic<uint64_t> hubWindow{ 0 };           // the hub's window (HWND): a console's second screen opens on another monitor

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
// game: stops drawing for the hub and tells the hub (which then lets go of its side,
// ui/hub_game.h): a backend that can't use the shared textures on this computer (Vulkan or
// OpenGL without the import extensions, or on another card than the hub's) plays in a window
// of its own; the game window, made hidden for the hub, is shown as one (Window_StandAlone).
// The block stays mapped (other threads may still be reading it) but is no longer used:
// Embed_Active is false after.
void Embed_Leave();
// game: whether it draws for the hub this way (--embed), and the base name
bool Embed_Active();
const std::string& Embed_Name();
EmbedShared* Embed_Block();

#ifdef _WIN32
// ---------------------------------------------------------------- game: the shared textures
// (platform/win32/embed_textures.cpp) Direct3D 11 textures with an NT handle and a keyed mutex,
// named for the hub to open (Embed_TextureName), kEmbedBuffers of them at the hub's game area
// size. Direct3D 11 draws into them itself (gx/video_d3d11.cpp); Vulkan and OpenGL import them
// (Vulkan: VK_KHR_external_memory_win32, taking the keyed mutex in its submits with
// VK_KHR_win32_keyed_mutex) or, OpenGL, draw into a plain texture of this module's own D3D11
// device registered through WGL_NV_DX_interop2 (which refuses shared, keyed-mutex textures),
// copied on that device into the shared one under its keyed mutex (Embed_CopyInterop). Both
// processes take key 0: it is a lock between them.
struct ID3D11Device;
struct ID3D11Texture2D;
struct IDXGIKeyedMutex;
struct IDXGIAdapter;
struct EmbedTexture
{
    ID3D11Texture2D* tex = nullptr;
    IDXGIKeyedMutex* mutex = nullptr;
    void* handle = nullptr;   // the named NT handle (open while the texture lives)
};
// The hub's graphics card (its LUID in the block): the adapter (nullptr: any; Release it), and
// its LUID's 8 bytes as Vulkan and OpenGL report a device's (false: the hub gave none)
IDXGIAdapter* Embed_HubAdapter();
bool Embed_HubLuid(uint8_t luid[8]);
// (Re)makes the textures at w x h under a new generation's names and tells the hub: on device,
// or with nullptr on a Direct3D 11 device of this module's own on the hub's card (Vulkan,
// OpenGL: they only import them). false: they couldn't be made (logged).
bool Embed_MakeTextures(ID3D11Device* device, uint32_t w, uint32_t h);
void Embed_ReleaseTextures();
// OpenGL (WGL_NV_DX_interop2): the D3D11 device Embed_MakeTextures(nullptr, ...) made them on
// (ID3D11Device*), and a plain texture of that device at their size (ID3D11Texture2D*, made
// with them; nullptr before), which OpenGL registers and draws into
void* Embed_OwnDevice();
void* Embed_InteropTexture();
// That texture copied into shared texture index under its keyed mutex, on the own device
// (false: the hub didn't let go of it within ms; nothing copied)
bool Embed_CopyInterop(int index, uint32_t ms);
const EmbedTexture& Embed_Texture(int index);
uint32_t Embed_TexturesWidth();
uint32_t Embed_TexturesHeight();
uint32_t Embed_TexturesGeneration();   // 0: none made yet
// The texture to draw the next frame into: not the newest, which the hub may be copying
int Embed_NextTexture();
// That frame is done and its lock let go: it is the newest now, the hub is woken. vsync: the
// game's VSync setting (the hub presents with it)
void Embed_Publish(int index, bool vsync);
#endif
