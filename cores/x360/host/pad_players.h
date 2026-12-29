// SPDX-License-Identifier: MIT (cores/x360/LICENSE)
// Which player each of the hub's four controller ports is for an Xbox 360 game.
//
// THE RULE. Each port is the player of its number, as the hub shows it, but somebody is always player 1, because many
// games listen only to player 1 (and ReXGlue signs in only that one):
//   - Player 1 is port 1. Without a controller there, the controllers that are there take the players in the order of
//     their ports, without a gap: with controllers on ports 2 and 3 they are players 1 and 2.
//   - A place whose controller was used is kept, so nobody's player changes in the middle of play. A controller that
//     comes to port 1 meanwhile isn't shown to the game until it is used. Then it is player 1; who was that before gets
//     the place of their port's number, or the next free one.
//   - A used controller goes away: its place is kept for a moment (kMoment), as it may come back. But a controller that
//     comes at a port where none was beside player 1's is taken for player 1's, moved there (while port 1 isn't
//     player 1, for any other player's, too). After the moment, whoever presses something is player 1.
//   - "Used" is a button, a trigger or a stick pushed far. A port mapped to the keyboard always has a controller.
#pragma once

#include <cstdint>

namespace recomparch {

class PadPlayers {
 public:
  static constexpr int kPorts = 4;
  static constexpr uint64_t kMoment = 15000;   // milliseconds

  // `there` and `used`: a bit for each port that has a controller, and whose controller is used now.
  // The answer: a bit for each port that isn't the player any more that it was
  unsigned Update(unsigned there, unsigned used, uint64_t ms) {
    const unsigned moved = there & ~there_ & ~beside_;
    int before[kPorts];
    for (int p = 0; p < kPorts; p++) {
      before[p] = seat_[p];
      if (Has(there_, p) && !Has(there, p)) gone_[p] = ms;
    }
    there_ = there;
    used &= there;

    // who is player 1
    int first = first_;
    if (first < 0 || !Has(used_, first)) {
      if (there) first = Lowest(there);
    } else if (first != 0 && Has(used, 0)) {
      first = 0;
    } else if (!Has(there, first)) {
      if (moved) first = Lowest(moved);
      else if (used && ms - gone_[first] >= kMoment) first = Lowest(used);
    }
    if (first < 0) return 0;   // (no controller yet)
    if (first != first_) {
      if (first_ >= 0) used_ &= ~(1u << first_);
      first_ = first;
      beside_ = 0;
    }

    // the others: a place that isn't used is given anew each time
    for (int p = 0; p < kPorts; p++) {
      if (p != first && !Has(there, p) && ms - gone_[p] >= kMoment) used_ &= ~(1u << p);
      if (!Has(used_, p)) seat_[p] = -1;
    }
    seat_[first] = 0;
    for (int p = 1; p < kPorts; p++) {   // (port 1 is player 1 or not shown)
      if (!Has(there, p) || seat_[p] >= 0) continue;
      int seat = p;
      if (first != 0 || Holder(p) >= 0) {
        // (one that comes takes the place of one that is away: the same controller at another port)
        const bool replaces = first != 0 && Has(moved, p);
        for (seat = 1; Holder(seat) >= 0 && !(replaces && !Has(there, Holder(seat))); seat++) {}
        if (const int away = Holder(seat); away >= 0) seat_[away] = -1, used_ &= ~(1u << away);
      }
      seat_[p] = seat;
    }

    unsigned changed = 0;
    for (int p = 0; p < kPorts; p++) {
      if (seat_[p] >= 0 && Has(used, p)) used_ |= 1u << p;
      if (before[p] >= 0 && seat_[p] != before[p]) changed |= 1u << p;
    }
    if (Has(there, first)) beside_ |= there & ~(1u << first);
    return changed;
  }

  // The port that is this player (0 is player 1), or -1: no controller
  int PortOf(int player) const {
    const int port = player < 0 || player >= kPorts ? -1 : Holder(player);
    return port >= 0 && Has(there_, port) ? port : -1;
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
  // The port that has this place, there or away; -1: nobody
  int Holder(int seat) const {
    for (int p = 0; p < kPorts; p++)
      if (seat_[p] == seat) return p;
    return -1;
  }

  int first_ = -1;                        // the port that is player 1; -1: none yet
  int seat_[kPorts] = {-1, -1, -1, -1};   // the player each port is; -1: none
  uint64_t gone_[kPorts] = {};            // when its controller went away
  unsigned used_ = 0;                     // the ports whose controller was used as the player they are
  unsigned beside_ = 0;                   // the ports that had a controller while player 1 had one
  unsigned there_ = 0;
};

}  // namespace recomparch
