#pragma once
// In-game notices (Dear ImGui) drawn over the game: the interpreter-fallback notice
// (cpu/discovered.h) that tells the player to rebuild the game's code. Settings, controllers
// and the rest are in the hub's window, which stays open while the game plays (ui/hub_game.h),
// as Dolphin's main window does; nothing here takes input.
//
// Drawn with ImGui's Direct3D 11 backend (overlay.cpp). The Vulkan and OpenGL renderers
// (gfx_vulkan.cpp, gfx_opengl.cpp) have none yet: there the notices are only logged.
#if defined(RECOMP_GFX_VULKAN) || defined(RECOMP_GFX_OPENGL)
inline bool Overlay_Ready() { return false; }
inline void Overlay_Render(float, float) {}
#else
#include <d3d11.h>

void Overlay_Init(void* window, ID3D11Device* device, ID3D11DeviceContext* ctx);
bool Overlay_Ready();   // initialised (never during TAS runs)
// Render thread, once per presented frame, with the target (w x h) bound.
void Overlay_Render(float w, float h);
#endif
