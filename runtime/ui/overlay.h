// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// In-game notices (Dear ImGui) drawn over the game: the interpreter-fallback notice
// (cpu/discovered.h) that tells the player to rebuild the game's code, notices.h's (achievements,
// ...), Display > Show frame rate and Show graphics statistics. Settings, controllers and the
// rest are in the hub's window, which stays open while the game plays (ui/hub_game.h), as
// Dolphin's main window does; nothing here takes input.
//
// Backend-neutral: this builds the frame's ImGui draw data; each game backend renders it with
// ImGui's renderer for its API over the picture it presents (Direct3D 11: imgui_impl_dx11,
// Vulkan: imgui_impl_vulkan, OpenGL: imgui_impl_opengl3; an Xbox or Xbox 360 game's pictures:
// family/compositor.cpp and compositor_vulkan.cpp, the same way), as Dolphin draws its on-screen
// display with ImGui on every backend (VideoCommon/OnScreenUI.cpp). Pictures (an achievement's
// badge) are ImGui-managed textures, so every renderer makes them itself. A build without ImGui
// (Android) has none: the notices are only logged.
#ifndef RECOMP_HAS_OVERLAY
inline bool Overlay_Ready() { return false; }
#else
struct ImDrawData;

// Starts the overlay for the game window (ImGui's context, fonts, style and platform backend);
// false during TAS runs (no notices over their screenshots), and then the backend starts no
// ImGui renderer. After its renderer is started the backend calls Overlay_SetReady.
bool Overlay_Begin(void* window);
void Overlay_SetReady();
bool Overlay_Ready();   // started (never during TAS runs)
// Render thread, once per presented frame: the draw data to render over a w x h target, or
// nullptr when nothing is shown this frame. rendererNewFrame: the backend's
// ImGui_Impl<API>_NewFrame.
ImDrawData* Overlay_Frame(float w, float h, void (*rendererNewFrame)());
#endif
