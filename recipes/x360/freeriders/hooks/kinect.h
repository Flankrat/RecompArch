// SPDX-License-Identifier: MIT (recipes/x360/LICENSE)
// Sonic Free Riders without a Kinect sensor: what the hook files share (kinect_nui.cpp: the
// Kinect library, the menus' voice words and dialogs, the system panels; kinect_race.cpp: the
// race). RecompArch's own code.
//
// The game links the Kinect library ("NUI") into itself, so there is nothing to emulate
// underneath it: the hooks answer the library's own functions. Everything a sensor would see is
// made by the host's motion service (runtime/family/family.h, RaHost.motion_tick): a posed
// skeleton for each player, a depth picture drawn from it, the menu words the pad buttons stand
// in for, and the race actions. The hooks know the game (its addresses, offsets and bit values);
// the host knows none of that. Facts about the game (addresses, structure offsets, bit values)
// were learned from Free Riders Recompiled's documentation and are restated here in our own
// words; no code of it is used (this folder is MIT, FRR is GPL).
//
// Without the host (the game's own program) or with RECOMP_FR_KINECT=0
// every hook runs the game's original function: the game behaves as before (no sensor).
#pragma once

#include <rex/ppc/call.h>
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>
#include <rex/memory/mapped_ptr.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>

#include "game_host.h"

namespace fr {

// (u8, u16, u32, u64: ReXGlue's, rex/types.h)

// ---- guest memory (big-endian words at guest addresses)
inline u8* Host(u8* base, u32 address) { return rex::memory::GuestPtr(base, address); }
inline u32 Load32(u8* base, u32 address) {
  u32 v;
  std::memcpy(&v, Host(base, address), 4);
  return __builtin_bswap32(v);
}
inline void Store32(u8* base, u32 address, u32 value) {
  value = __builtin_bswap32(value);
  std::memcpy(Host(base, address), &value, 4);
}
inline u8 Load8(u8* base, u32 address) { return *Host(base, address); }
inline void Store8(u8* base, u32 address, u8 value) { *Host(base, address) = value; }
inline u16 Load16(u8* base, u32 address) {
  u16 v;
  std::memcpy(&v, Host(base, address), 2);
  return __builtin_bswap16(v);
}
inline void Store16(u8* base, u32 address, u16 value) {
  value = __builtin_bswap16(value);
  std::memcpy(Host(base, address), &value, 2);
}
inline float LoadF(u8* base, u32 address) {
  const u32 v = Load32(base, address);
  float f;
  std::memcpy(&f, &v, 4);
  return f;
}
inline void StoreF(u8* base, u32 address, float f) {
  u32 v;
  std::memcpy(&v, &f, 4);
  Store32(base, address, v);
}
inline void OrBits(u8* base, u32 address, u32 bits) { Store32(base, address, Load32(base, address) | bits); }

// ---- the game's globals (Sonic Free Riders, USA/Europe disc, title 5345084D)
constexpr u32 kKinectBox = 0x83E52F88;   // -> the Kinect manager ("KinnectNuiBox")
constexpr u32 kRaceFlag = 0x83E52F8C;    // nonzero while a race (or a menu over one) runs
constexpr u32 kInput = 0x83E52FB8;       // -> the input object (voice word at +5440)
constexpr u32 kSoundOwner = 0x83E52E18;  // -> what the menus play their sounds through
constexpr u32 kTitleHeap = 0x83E5160C;   // -> the game's allocator (vtable +16: allocate)
constexpr u32 kSceneManager = 0x83E52E24;   // -> the scene manager (+8740 the scene: 1 the menus,
                                            //    2 a race, 3 the story)
constexpr u32 kTeamMode = 0x83E515E7;    // byte: 0 normal, 2 tag race, 3 relay race
constexpr u32 kRelayRace = 0x83E53160;   // -> the relay's state in a race (+452: 3 at the gate, 5 racing)
constexpr u32 kTwoPlayerMenu = 0x83E515FB;  // byte: the menu page is one both players use
// Kinect manager offsets
constexpr u32 kBoxPlayers = 120;         // four words: -> the body record of each of the game's players
                                         //   (0: nobody), in the order they came to play
constexpr u32 kRecordSkeleton = 768;     // body record: -> its skeleton in the last frame (+4 the tracking id)
// The skeleton part of the Kinect manager (its update 82438D80 copies each frame to its +16 and
// lists the tracked skeletons with 82438EB0): its +7740 / +7744 hold the slot numbers of the
// tracked skeletons (-1: none). The list has no bound: a third tracked skeleton is written to
// +7748 and a fourth to +7752, the skeleton thread's stop flag (K4).
constexpr u32 kSkelTracked = 7740;
constexpr u32 kSkelStopFlag = 7752;
constexpr u32 kSensorOwner = 0x83E52E1C;   // -> what keeps the skeletons and who they are
constexpr u32 kIdentity = 7808 + 244;      // its identity state for each of the six skeletons:
                                           //   0 not asked, 1 asked, 2 known

inline bool Racing(u8* base) { return Load32(base, kRaceFlag) != 0; }

// ---- whether the hooks stand in for the sensor (decided once, at the first Kinect call)
// True inside the hub child with a host that has the motion service, unless RECOMP_FR_KINECT=0.
bool Emulating();
const RaHost* Motion();   // the host (only when Emulating())

// ---- what the last sensor frame gave (written by NuiSkeletonGetNextFrame's hook, read by the
// menus and the race on other threads). The race actions are made at the sensor's 30 frames a
// second but read at the game's 60: the one-frame actions (a jump, a kick's press and release,
// a stance switch, a power skill, a paddle stroke, an item shake) are kept until the game's next
// input update has taken them, so each is seen for exactly one game frame (FrameRace).
struct FrameRace {
  RaMotionRace r[RA_MOTION_PLAYERS]{};
  u32 crouchFrames[RA_MOTION_PLAYERS]{};   // game frames the crouch has been held
  u32 frame = 0;                           // the game frame these are for
};
// The sensor side: a new frame's actions (one-frame actions are added up until taken).
void PublishRace(const RaMotionRace race[RA_MOTION_PLAYERS], u32 players);
// The game side, once per game frame (the input update): this frame's actions.
void TakeRaceFrame();
FrameRace RaceFrame();      // (a copy; any thread)
u32 PlayersInFrame();       // 1 or 2: skeletons the last sensor frame had
// The last skeleton frame came from a real sensor (the host's RA_BODY_SENSOR: a Kinect the
// player chose for the game, batch 13; a webcam's RA_BODY_CAMERA is not one: its race actions
// still come from the host). Then the game's own detectors, its race preparation's
// body measurements and its own steering filter run untouched, as on a console: nothing is
// answered from the controls.
bool SensorBody();
bool SetSensorBody(bool on);   // (the skeleton hook, per frame; returns what it was)

// Something happened in the game that the host's posing wants to know (RA_MOTION_EVENT_* bits):
// told to it with the next sensor frame.
void AddEvent(u32 player, u32 bits);

// One game frame passed (the input update): the frame count the menus' "seen lately" checks use.
u32 GameFrame();

// Log helpers (to the host's log, category x360)
void Logf(RaLogLevel level, const char* format, ...) __attribute__((format(printf, 2, 3)));

// Calls a guest function at an address (resolved through ReXGlue's function table) with up to 8
// integer arguments on this thread's registers, by the console's calling convention; returns
// its r3 (0xFFFFFFFF when no function is there). Every register comes back as it was.
template <typename... A>
u32 CallGuest(PPCContext& ctx, u8* base, u32 address, A... args) {
  static_assert(sizeof...(A) <= 8, "up to eight arguments");
  PPCFunc* fn = rex::ppc::ResolveFunction(address);
  if (!fn) return 0xFFFFFFFFu;
  return rex::ppc::Call<u32>(ctx, base, *fn, static_cast<u32>(args)...);
}

}  // namespace fr
