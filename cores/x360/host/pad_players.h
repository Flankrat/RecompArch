// SPDX-License-Identifier: MIT (cores/x360/LICENSE)
// Which player each of the hub's four controller ports is for an Xbox 360 game.
//
// THE RULE. Each port is the player of its number, as the hub shows it, but somebody is always player 1, because many
// games listen only to player 1 (and ReXGlue signs in only that one):
//   - Player 1 is port 1. Without a controller there at the start it is the first port that has one, and it stays so
//     until a controller on port 1 is used; until then the game doesn't see that one.
//   - Player 1's controller goes away: when it was never used, the first port that has a controller takes over at once.
//     When it was used, the others keep their places for a moment (kMoment), as it may come back. But a controller that
//     comes at a port where none was beside player 1's is taken for player 1's, moved there. After the moment, whoever
//     presses something is player 1.
//   - "Used" is a button, a trigger or a stick pushed far. A port mapped to the keyboard always has a controller.
#pragma once

#include <cstdint>

namespace recomparch {

class PadPlayers {
 public:
  static constexpr int kPorts = 4;
  static constexpr uint64_t kMoment = 15000;   // milliseconds

  // `there` and `used`: a bit for each port that has a controller, and whose controller is used now.
  // True when another port became player 1.
  bool Update(unsigned there, unsigned used, uint64_t ms) {
    const unsigned came = there & ~there_;
    const int before = first_;
    there_ = there;
    used &= there;
    if (first_ < 0) {
      Take(Lowest(there));
    } else if (first_ != 0 && (used & 1u)) {
      Take(0);
    } else if (!Has(there, first_)) {
      if (!away_) away_ = true, since_ = ms;
      const unsigned moved = came & ~beside_;
      if (moved) Take(Lowest(moved));
      else if (!first_used_) Take(Lowest(there));
      else if (ms - since_ >= kMoment && used) Take(Lowest(used));
    }
    if (first_ >= 0 && Has(there, first_)) {
      away_ = false;
      beside_ |= there & ~(1u << first_);
      if (Has(used, first_)) first_used_ = true;
    }
    return first_ != before;
  }

  // The port that is this player (0 is player 1), or -1: no controller
  int PortOf(int player) const {
    if (player < 0 || player >= kPorts) return -1;
    if (player == 0) return first_ >= 0 && Has(there_, first_) ? first_ : -1;
    return player != first_ && Has(there_, player) ? player : -1;
  }

  // A bit for each player who has a controller
  unsigned Players() const {
    unsigned mask = 0;
    for (int p = 0; p < kPorts; p++)
      if (PortOf(p) >= 0) mask |= 1u << p;
    return mask;
  }

 private:
  static bool Has(unsigned ports, int port) { return (ports >> port) & 1u; }
  static int Lowest(unsigned ports) {
    for (int p = 0; p < kPorts; p++)
      if (Has(ports, p)) return p;
    return -1;
  }
  void Take(int port) { first_ = port, first_used_ = false, away_ = false, beside_ = 0; }

  int first_ = -1;            // the port that is player 1; -1: none yet
  bool first_used_ = false;   // its controller was used
  bool away_ = false;         // its controller is gone, since since_
  uint64_t since_ = 0;
  unsigned beside_ = 0;       // the ports that had a controller while player 1 had one
  unsigned there_ = 0;
};

}  // namespace recomparch
