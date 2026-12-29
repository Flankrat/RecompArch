// SPDX-License-Identifier: MIT (recipes/x360/LICENSE)
// Sonic Free Riders' menus: the parts of kinect_nui.cpp's rules that need neither the game nor its
// toolkit, so that a test can run them (tools/motion_test). RecompArch's own code.
//
// Guest memory comes in as `mem`: Load8, Load32 (address) and Store8 (address, value).
#pragma once

#include <cstdint>

namespace fr {

// Game frames since a noted one. Another thread may note a frame that began after `now` was read:
// that is none, not four thousand million.
inline uint32_t FramesSince(uint32_t now, uint32_t noted) {
  return int32_t(now - noted) < 0 ? 0 : now - noted;
}

// Whose controller moves which of the game's two players, for the host's motion frame: `portOf(player)` is the port
// (0..3) that is this player (cores/x360/host/game_host.h PlayerPort), or -1.
template <class Tick, class PortOf>
void SetPadPorts(Tick& tick, const PortOf& portOf) {
  int player = 0;
  for (auto& to : tick.pad_port) {
    const int port = portOf(player++);
    to = port < 0 ? 0xFFFFFFFFu : uint32_t(port) + 1;   // (family.h RA_MOTION_NO_PAD)
  }
}

// The menu page: the menu manager's list (+80 .. +84, 8 bytes each) holds the picture's parts;
// the page itself is the (first) one of type 6 (+344). 0: none now.
template <class Mem>
uint32_t MenuPage(const Mem& mem, uint32_t menus) {
  if (!menus) return 0;
  const uint32_t end = mem.Load32(menus + 84);
  for (uint32_t at = mem.Load32(menus + 80), n = 0; at && at != end && n < 64; at += 8, n++)
    if (const uint32_t part = mem.Load32(at); part && mem.Load32(part + 344) == 6) return part;
  return 0;
}

// Runs a menu item's update (`update`) with the item's ring (+284) listening for words, and makes the
// ring as deaf (+389) again as it was. Choosing an item closes its page inside that update and frees the
// ring, and the memory may already be something else's: nothing is written then. `menus`: the menu
// manager while it is updating, else 0 (then only the item itself says whether it still has the ring).
template <class Mem, class Update>
void WithRingListening(const Mem& mem, uint32_t menus, uint32_t item, Update update) {
  const uint32_t ring = mem.Load32(item + 284), page = MenuPage(mem, menus);
  const uint8_t deaf = mem.Load8(ring + 389);
  mem.Store8(ring + 389, 0);
  update();
  if (MenuPage(mem, menus) == page && mem.Load32(item + 284) == ring) mem.Store8(ring + 389, deaf);
}

}  // namespace fr
