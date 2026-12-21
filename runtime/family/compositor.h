// SPDX-License-Identifier: GPL-3.0-or-later
// The compositor: the host's side of RaHost.present() (family/family.h). A console family that
// renders on its own (the original Xbox's software rasteriser, later the Xbox 360's Direct3D 12
// or Vulkan renderer) hands each finished frame to present(); the compositor shows it where the
// player looks: inside the hub's window through the shared textures (platform/embed.h, the same
// path a GameCube/Wii game's renderer uses), or in this process's own window when the game isn't
// drawn inside the hub (Display > Render to the main window off, or the shared textures can't be
// made on this computer). The picture is scaled to fit and keeps its shape (black bars), and
// the newest frame always wins: present() only copies the frame and returns, a thread of the
// compositor draws whatever is newest when the display is ready, and a frame that is replaced
// before it was drawn is dropped, never queued. So a slow display never slows the game down.
//
// What it shows today (Windows, Direct3D 11):
//   RA_FRAME_CPU_BGRA8      pixels in memory (copied during present())
//   RA_FRAME_D3D11_NT       a Direct3D 11 texture shared by an NT handle (opened on the
//                           compositor's device; its keyed mutex is taken when it has one)
//   RA_FRAME_D3D12_FENCED   a Direct3D 12 image shared by an NT handle with a shared fence (the
//                           Xbox 360, batch 7): opened on the compositor's device (Direct3D 11.4
//                           shared fences, Windows 10 1703+), the GPU waits for the family's
//                           fence, copies, and signals the family's release fence
//   RA_FRAME_VULKAN_EXPORTED with RA_HANDLE_D3D_SHARED handles (the Xbox 360 on Vulkan, batch
//                           7b): Direct3D 11 textures and fences the family made on this card and
//                           the Vulkan driver imported; read exactly as RA_FRAME_D3D12_FENCED
// Answered RA_ERR_UNSUPPORTED on Windows: Vulkan frames with opaque handles (Direct3D 11 can't
// open them).
// Linux (compositor_vulkan.cpp, batch 11): Vulkan, in the game's own window (no drawing inside
// the hub's window on Linux yet), the same rules:
//   RA_FRAME_CPU_BGRA8      pixels in memory (copied during present())
//   RA_FRAME_VULKAN_EXPORTED with RA_HANDLE_OPAQUE_FD: images and timeline semaphores another
//                           Vulkan device on the same graphics card exported as file descriptors
//                           (the Xbox 360 on Vulkan): imported, waited for, copied, released
// Android (compositor_vulkan.cpp too, batch 12): the same Vulkan compositor, drawing into the
// app's game surface (platform/android/window.cpp; a new surface whenever the app comes back
// from the background), and one more kind:
//   RA_FRAME_VULKAN_EXPORTED with RA_HANDLE_AHARDWAREBUFFER: images this compositor made itself
//                           for the family (Compositor_FrameTargets: AHardwareBuffers, Android's
//                           own kind of shared image, which every Vulkan phone driver imports,
//                           and two timeline semaphores shared as file descriptors); waited for,
//                           copied, released as the others
#pragma once

#include "family/family.h"

#include <cstdint>

// Starts it, once, before the family starts its game: the window (hidden when drawing inside
// the hub), the device, the shared textures and the drawing thread. False: it can't show
// pictures on this computer (logged); present() then answers RA_ERR_UNSUPPORTED.
bool Compositor_Start();
bool Compositor_Started();
// RaHost.present(): see family.h "Pictures"
int Compositor_Present(const RaFrame* frame);
// Frames drawn so far (for the status line's fps)
uint64_t Compositor_FramesShown();
// The graphics card it draws with (Windows: the adapter's LUID, 8 bytes; RaHost.setting
// "adapter_luid"). False: not started, or not known on this system.
bool Compositor_AdapterLuid(uint8_t luid[8]);
// RaHost.frame_targets (family.h revision 4): images (and the two fences) for a family's own GPU
// device to draw its frames into, made by the compositor in a kind it can always read. Android:
// AHardwareBuffers (RA_OK); elsewhere, or when this phone's driver can't share timeline
// semaphores, RA_ERR_UNSUPPORTED (the family then makes and exports its own)
int Compositor_FrameTargets(const RaFrameTargetRequest* request, RaFrameTargets* out);
