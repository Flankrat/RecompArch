// SPDX-License-Identifier: GPL-3.0-or-later
// Free Look, as Dolphin's (VideoCommon/FreeLookCamera.cpp, Core/FreeLookManager.cpp): a camera
// of the player's own, moved and turned with its controls (the "FreeLook" controller kind,
// Controllers > Free Look), multiplied into every 3D scene's projection so the game's world is
// seen from elsewhere. Only perspective projections, 3D, are moved; the HUD and menus, drawn
// with orthographic ones, stay as they are (as Dolphin's VertexShaderManager::LoadProjectionMatrix).
//
// Settings (config.h): freeLook (on / off, also the "Toggle Free Look" hotkey) and
// freeLookControl, Dolphin's three camera types:
//   0 Six Axis      every move and turn is relative to the camera as it is (a fly-through)
//   1 First Person  turns are pitch and yaw only, moves along where the camera looks
//   2 Orbital       turns the world around its centre; forward / backward zoom in and out
// Test aid: RECOMP_FREELOOK="x,y,z,pitch,yaw,roll" turns Free Look on and moves the camera by
// that much (world units; radians) once, at the first frame, for screenshots that check it.
#pragma once

struct ControllerKind;

// The Free Look controls (one port, the keyboard by default, as Dolphin's FreeLook controller)
const ControllerKind& FreeLook_Kind();

// Reads the controls and moves the camera: once per frame shown, on the GX thread (the time
// since the last call scales every move, as Dolphin's UpdateInput)
void FreeLook_Update();

// Whether Free Look is on (the setting)
bool FreeLook_Active();

// The field-of-view multipliers (Dolphin's GetFieldOfViewMultiplier): the projection's x scale
// and offset are multiplied by x, its y ones by y. 1, 1 while Free Look is off.
void FreeLook_FovMultiplier(float& x, float& y);

// proj = proj * view: the camera's view in a perspective projection (row-major, column
// vectors: clip = proj * position, as the vertex shader's VSConstants::proj). Nothing while off.
void FreeLook_ApplyView(float proj[4][4]);

// The "Toggle Free Look" hotkey
void FreeLook_Toggle();
