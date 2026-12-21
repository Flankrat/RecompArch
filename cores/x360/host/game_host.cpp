// SPDX-License-Identifier: MIT (cores/x360/LICENSE)
// The host for a game's own code (game_host.h). Compiled into the object library both builds of
// a game link (templates/CMakeLists.txt.in), so it holds no ReXGlue or Windows code.
#include "game_host.h"

#include <atomic>

namespace recomparch::x360 {
namespace {
std::atomic<const RaHost*> g_gameHost{nullptr};
}

const RaHost* GameHost() { return g_gameHost.load(std::memory_order_acquire); }

const RaHost* GameMotionHost() {
  const RaHost* h = GameHost();
  // (a host older than revision 2 has no motion entries: the table ends before them)
  if (!h || !RA_HAS_FIELD(RaHost, h, motion_depth) || !h->motion_tick || !h->motion_depth) return nullptr;
  return h;
}

void SetGameHost(const RaHost* host) { g_gameHost.store(host, std::memory_order_release); }

void GameLog(RaLogLevel level, const char* text) {
  if (const RaHost* h = GameHost()) h->log(h, level, "x360", text);
}

}  // namespace recomparch::x360
