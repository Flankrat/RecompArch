// SPDX-License-Identifier: MIT (cores/x360/LICENSE)
// The host for a game's own code (game_host.h). Compiled into the object library both builds of
// a game link (templates/CMakeLists.txt.in), so it holds no ReXGlue or Windows code.
#include "game_host.h"
#include "pad_players.h"

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>

namespace recomparch::x360 {
namespace {
std::atomic<const RaHost*> g_gameHost{nullptr};
std::mutex g_padsLock;   // (the game's threads and ReXGlue's read the pads)
PadPlayers g_players;

bool ReadPad(int port, RaPad& p) {
  const RaHost* h = GameHost();
  p = RaPad{};
  p.struct_size = sizeof(p);
  return h && port >= 0 && port < PadPlayers::kPorts && h->pad(h, uint32_t(port), &p) == RA_OK && p.connected;
}

// (half way: no worn stick rests there)
bool Pushed(int stick) { return stick > 16000 || stick < -16000; }
}

const RaHost* GameHost() { return g_gameHost.load(std::memory_order_acquire); }

const RaHost* GameMotionHost() {
  const RaHost* h = GameHost();
  // (a host older than revision 2 has no motion entries: the table ends before them)
  if (!h || !RA_HAS_FIELD(RaHost, h, motion_depth) || !h->motion_tick || !h->motion_depth) return nullptr;
  return h;
}

void SetGameHost(const RaHost* host) { g_gameHost.store(host, std::memory_order_release); }

unsigned LookAtPads() {
  const RaHost* h = GameHost();
  if (!h) return 0;
  std::lock_guard lock(g_padsLock);
  unsigned there = 0, used = 0;
  RaPad p;
  for (int port = 0; port < PadPlayers::kPorts; port++) {
    if (!ReadPad(port, p)) continue;
    there |= 1u << port;
    if (p.buttons || p.lt > 64 || p.rt > 64 || Pushed(p.lx) || Pushed(p.ly) || Pushed(p.rx) || Pushed(p.ry)) used |= 1u << port;
  }
  const auto now = std::chrono::steady_clock::now().time_since_epoch();
  const int before = g_players.PortOf(0);
  const unsigned changed = g_players.Update(there, used, uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(now).count()));
  // (the game stops a player's motors at the port that is the player now: none may go on running where the player was)
  for (int port = 0; port < PadPlayers::kPorts; port++)
    if (changed >> port & 1u) h->rumble(h, uint32_t(port), 0, 0);
  if (const int first = g_players.PortOf(0); first >= 0 && first != before)
    GameLog(RA_LOG_INFO, ("controllers: port " + std::to_string(first + 1) + " is player 1").c_str());
  return g_players.Players();
}

int PlayerPort(int player) {
  std::lock_guard lock(g_padsLock);
  return g_players.PortOf(player);
}

bool PlayerPad(int player, RaPad& pad) { return ReadPad(PlayerPort(player), pad); }

void GameLog(RaLogLevel level, const char* text) {
  if (const RaHost* h = GameHost()) h->log(h, level, "x360", text);
}

}  // namespace recomparch::x360
