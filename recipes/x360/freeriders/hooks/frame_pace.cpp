// SPDX-License-Identifier: MIT (recipes/x360/LICENSE)
// Sonic Free Riders at the speed it was made for. RecompArch's own code.
//
// The game counts time in pictures: a race step is a whole number of sixtieths of a second, one at
// the least, for each picture it shows. So it must never show more than one picture for each
// vertical blank of the console (60 a second).
//
// Its Direct3D library sees to that by itself while the present interval is one: the picture's flip
// is queued for the next blank, and the GPU waits for the flip before it draws on. But the game's
// main loop (82211798) sets the interval to "immediate" whenever a pass took more than 16660
// microseconds, and back to one after a quick pass. On the console a slow pass is a picture that
// missed its blank, and showing it at once only makes up for that. Here a pass can count as slow
// while the game keeps up, and each picture let through "immediately" is one too many: 75 to 85 a
// second, a game 1.3 times too fast (Dec 22 2026: the race clock gained 8 s in 6 s).
//
// So "immediate" is given to Direct3D as what it means on the console: an interval of one, with the
// library's own threshold for late pictures at 100 percent. A picture that missed its blank is
// shown at once, and any other waits for the blank. No clock of our own: the beat is the console's
// vertical blank, so the pictures stay even on a display of any rate. RECOMP_FR_PACE=0 turns it
// off; RECOMP_FR_PACE_LOG=1 logs the counts every ten seconds.
#include <rex/chrono.h>
#include <rex/ppc/hook.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>

#include "kinect.h"

using namespace fr;

namespace {
// Direct3D's device
constexpr u32 kInterval = 13808;        // the present interval
constexpr u32 kPresentFlags = 12028;    // bits 23..29: the immediate threshold, percent
constexpr u32 kVblanks = 16760;         // vertical blanks so far
constexpr u32 kPresents = 16776;        // pictures handed over by the game
constexpr u32 kFlips = 16784;           // pictures shown
constexpr u32 kThresholdShift = 23;
constexpr u32 kThresholdMask = 0x7Fu << kThresholdShift;

constexpr u32 kIntervalOne = 1;
constexpr u32 kIntervalImmediate = 0x80000000;

constexpr u32 kFlipTime = 23596;        // when the last one was shown (time base)

constexpr u32 kFrameClock = 0x83E53810; // the step in sixtieths: +4 fixed (0: measured), +40 in use
constexpr u32 kLoopClock = 0x83E52EDC;  // +4: the last pass, microseconds

bool EnvOn(const char* name, bool otherwise) {
  const char* v = std::getenv(name);
  return v && *v ? *v != '0' : otherwise;
}
bool PaceOn() {
  static const bool on = EnvOn("RECOMP_FR_PACE", true);
  return on;
}
bool LogOn() {
  static const bool on = EnvOn("RECOMP_FR_PACE_LOG", false);
  return on;
}

std::atomic<u32> s_immediate{0};   // times the game asked for "immediate" since the last line

// From handing a picture over to its flip, for the pictures flipped since the last line
struct Delay {
  u32 handed[16] = {};   // time base at Present, by the picture's number
  u32 flip = 0, count = 0, most = 0;
  uint64_t sum = 0;
  void Note(u32 presents, u32 flips, u32 flipTime, u32 now) {
    if (flips != flip && presents - flips < 16) {
      const u32 ticks = flipTime - handed[flips % 16];
      if (flip && ticks < 50000000u) sum += ticks, count++, most = std::max(most, ticks);
      flip = flips;
    }
    handed[(presents + 1) % 16] = now;
  }
};

void LogCounts(u8* base, u32 device) {
  static Delay delay;
  delay.Note(Load32(base, device + kPresents), Load32(base, device + kFlips), Load32(base, device + kFlipTime),
             u32(rex::Clock::QueryGuestTickCount()));
  using Clock = std::chrono::steady_clock;
  static Clock::time_point since{};
  static u32 vblanks = 0, presents = 0, flips = 0;
  const auto now = Clock::now();
  const double seconds = std::chrono::duration<double>(now - since).count();
  if (seconds < 10.0) return;
  const u32 v = Load32(base, device + kVblanks), p = Load32(base, device + kPresents),
            f = Load32(base, device + kFlips), late = s_immediate.exchange(0);
  if (since != Clock::time_point{}) {
    const u32 loop = Load32(base, kLoopClock);
    const double kTicksPerMs = double(rex::Clock::GetGuestTickFrequency()) / 1000.0;
    Logf(RA_LOG_INFO,
         "pace: %.2f s, %.2f blanks/s, %.2f presents/s, %.2f flips/s, %u ahead, %u times late; "
         "step %.2f (fixed %.2f), last pass %u us; hand-over to flip %.1f ms, at most %.1f",
         seconds, (v - vblanks) / seconds, (p - presents) / seconds, (f - flips) / seconds, p - f,
         late, LoadF(base, kFrameClock + 40), LoadF(base, kFrameClock + 4), loop ? Load32(base, loop + 4) : 0,
         delay.count ? delay.sum / kTicksPerMs / delay.count : 0.0, delay.most / kTicksPerMs);
  }
  delay.sum = delay.count = delay.most = 0;
  since = now;
  vblanks = v;
  presents = p;
  flips = f;
}
}  // namespace

// SetRenderState(present interval): r3 the device, r4 the interval
REX_EXTERN(__imp__sub_824E8218);
REX_HOOK_RAW(sub_824E8218) {
  const u32 device = ctx.r3.u32;
  const bool immediate = ctx.r4.u32 == kIntervalImmediate;
  if (immediate) ++s_immediate;
  if (PaceOn()) {
    const u32 flags = Load32(base, device + kPresentFlags) & ~kThresholdMask;
    Store32(base, device + kPresentFlags, flags | (immediate ? 100u << kThresholdShift : 0u));
    if (immediate) ctx.r4.u64 = kIntervalOne;
  }
  __imp__sub_824E8218(ctx, base);
}

// Present: r3 the device
REX_EXTERN(__imp__sub_824E65A0);
REX_HOOK_RAW(sub_824E65A0) {
  if (LogOn()) LogCounts(base, ctx.r3.u32);
  __imp__sub_824E65A0(ctx, base);
}
