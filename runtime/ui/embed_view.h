// SPDX-License-Identifier: GPL-2.0-only
// The hub's side of a game drawn inside its window through shared textures (platform/embed.h):
// makes the shared block before the game starts, then each hub frame tells the game its area,
// focus and cursor and takes its newest frame, which the hub draws as an image in its layout.
#pragma once

#include <string>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11ShaderResourceView;

// Before starting the game: the block's name for its --embed ("" when it can't be made: the game
// then goes inside the hub's window as a child window, as before)
std::string EmbedView_Begin(ID3D11Device* device, ID3D11DeviceContext* ctx);
// The game ended (or never started): everything let go
void EmbedView_End();
bool EmbedView_Active();
// Once per hub frame, before drawing: the game area (pixels), whether the game has the keyboard,
// and the cursor (over the area: where, 0..1; its screen position)
void EmbedView_Update(int areaW, int areaH, bool focused, bool cursorIn, float u, float v, int screenX, int screenY);
// The newest game frame, copied into the hub's own texture (nullptr until the first one); its size
ID3D11ShaderResourceView* EmbedView_Frame(int& width, int& height);
// Seconds since the game last finished a frame (0 before the first: it is starting)
double EmbedView_SecondsSinceFrame();
// Waits up to ms for the game's next frame, waking for the window's messages too (true: one came)
bool EmbedView_WaitFrame(unsigned ms);
// The game's VSync setting: how the hub presents while it plays (1 synced, 0 at once)
int EmbedView_VSync();
// Frames the hub has shown of the game, and how long a frame took on average from the game
// finishing it to the hub presenting it, in ms (for the log and the latency check)
void EmbedView_Presented();
