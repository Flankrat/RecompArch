// SPDX-License-Identifier: GPL-3.0-or-later
// The host's side of family.h that needs nothing else of the runtime: checking a family's
// table before trusting it, picking the family for a game, starting it in the right order, and
// passing the hub's lifecycle commands (pause, resume, stop, reload-config) to whichever family
// is playing. Kept apart from family_host.cpp (which uses the rest of the runtime: log, audio,
// controllers) so recomparch_family_test can drive it with a made-up family and host.
#pragma once

#include "family/family.h"

#include <cstddef>
#include <cstdint>
#include <string>

// Whether a family's table can be used by this host: the same RA_FAMILY_ABI, a table at least
// as big as version 1's, a name, every required function (probe, open, start, pause, state,
// stop), and settings rows that make sense (Family_CheckSettings). Empty: fine; else why not,
// in words for the log.
std::string Family_Check(const RaFamily* family);
// A family's settings rows: each has a key (unique, letters/digits/_ only), a label, a known
// page, a known type, a default; a choice row has choices and its default among them; a
// number row has min <= default <= max. Empty: fine; else the first problem.
std::string Family_CheckSettings(const RaFamily* family);

// The first family in `list` that passes Family_Check and whose probe says the game is its
// own; nullptr if none. Families that fail the check are skipped, with the reason in *why
// (when given), one line each.
const RaFamily* Family_Pick(const RaFamily* const* list, size_t count, const RaHost* host,
                            const RaGameInfo* game, std::string* why = nullptr);

// Opens the game with the family, makes it the one the hub's commands go to, calls
// `beforeStart` (the host starts its own services there: the hub's pipe, hotkeys...), then
// starts it. Returns only if open or start failed (error set) or start returned (a family
// that runs the game on another thread and gives the main thread back, or whose game is over);
// if a Family_Stop is under way then, once that is done too.
// refusal: set when the
// family wouldn't open the game (a file it doesn't know, an encrypted one, one that isn't
// supported yet): the sentence it gave, for the player. That is an answer, not a fault of the
// program; it stays empty when anything else went wrong.
bool Family_Launch(const RaFamily* family, const RaHost* host, const RaGameInfo* game,
                   void (*beforeStart)(void* ctx), void* ctx, std::string& error, std::string* refusal = nullptr);

// The family playing now and its game. Until a game is open, `fallback` (set once by the
// program: the GameCube/Wii family, the only one there was before family.h) takes the
// commands, so a command that arrives early behaves as it did before.
void Family_SetFallback(const RaFamily* family);
void Family_SetActive(const RaFamily* family, RaGame* game);
const RaFamily* Family_Active();
RaGame* Family_ActiveGame();

// How long a family's stop() may take before the program ends without it (a console's library may
// need 5 s: it waits for its game's thread)
constexpr uint32_t kFamilyStopLimitMs = 6000;
// Called by Family_Stop before the family's own stop(), while the game still runs (runtime/save_guard.h)
void Family_SetBeforeStop(void (*call)());
// Called by Family_Reset before the family's own reset(). False: it isn't reset (the hub then restarts the game)
void Family_SetBeforeReset(bool (*call)());

// The hub's lifecycle commands, for the family playing now
void Family_Pause(bool paused);
void Family_TogglePause();
bool Family_Paused();
// Stop: the family saves what it must; the caller ends the process afterwards. False: the family says that it
// isn't through (its console didn't come to its end in the time it gives it), so it may still be saving
bool Family_Stop();
// Stop and the end of the program for a caller that can't wait (the window's thread: the game may
// need it to finish): Family_Stop on a thread of its own, then `end`, once. A family that hangs
// in its stop doesn't keep the program open: `end` comes after limitMs at the latest. A family whose stop
// says that it isn't through gets the rest of that time too. stopped: whether
// the family was through; false when the time ran out, so what it was still saving may be lost.
void Family_StopThenEnd(void (*end)(bool stopped), uint32_t limitMs);
// The hub saved settings: the family takes what can change while playing
void Family_ApplySettings();
// Reset to power-on: false if the family can't (the hub then restarts the game)
bool Family_Reset();
// A point of the game area (u, v: 0..1 across it, v down) on the picture in it, which is the largest rectangle of the
// shape `aspect` (width / height) that fits, centred, as the compositor draws it: x, y 0..1 across the picture, y
// down. False: beside the picture, or there is none
bool Family_PicturePoint(float u, float v, int areaW, int areaH, float aspect, float& x, float& y);

// The crash handler is about to write its report: the playing family's on_crash (if it has
// one) flushes its log or notes what the console was doing (family.h: no allocations, no locks)
void Family_OnCrash();
