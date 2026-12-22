// SPDX-License-Identifier: MIT (recipes/x360/LICENSE)
// Sonic Free Riders without a Kinect sensor: the race. RecompArch's own code (kinect.h).
//
// In a race the game turns each player's skeleton (and the depth camera's picture) into a body
// record, and about 25 small "detectors" read that record and answer the game's questions:
// is the rider jumping, crouching, kicking, braking, turning a trick, reaching for a ring...
// Each detector is called as detect(detector, source, results): the source leads to the
// player's body record, and the answer is bits in the results' current entry
// ([results] + [results+8] * 84; flags at +4 and +20) plus 1 (yes), 2 (the opposite) or 0.
//
// Two ways to play, RECOMP_FR_RACE:
//   pad (default)   every detector is answered here from the host's race actions (RaMotionRace),
//                   as a pad player's would be; the skeleton is still posed and the depth picture
//                   still drawn (the player's silhouette on screen).
//   body            the game's own detectors read the host's posed skeleton and drawn depth, as
//                   they would a player's; only what a posed body can't do well is answered
//                   here (below: "always"). Tested Dec 21 (run b9k_r7): the game reads the drawn
//                   picture (its lean follows the stick, both ways) but a 25-degree posed lean
//                   moves its pixel counts by only ~17% (a lean of 0.17 of the 3.5 it allows), and
//                   the resting pose reads as "side" and "brake" all the time. Kept for work on
//                   the poses (and for a real sensor's way of playing).
// Always (both ways):
//   steering        steer_direct: the lean skips the game's ten-sample smoothing (822C63E8,
//                   called from 822C6200 and 822C8958), made for a noisy sensor; it lags.
//   reach           a reach the right stick asks for is added to the detectors' final answer
//                   (822A8AB0), so the rider reaches for side rings at any moment (the game's
//                   own rider-state filters drop many reaches).
//   hold hands      tag race: both players holding LT (822C8D88), when the posed hands don't
//                   already do it.
//   On your Gear!   the pre-race body measurements (822B72E0, state +2408: 2..6) are skipped:
//                   they want poses a posed body has no reason to make.
// In-game checks (logged): the bike trick's hand (rider +1613: 1 the right, 2 the left) and the
// turn that made it; which racer is which player.
// A real Kinect (batch 13: the host's RA_BODY_SENSOR, SensorBody()): none of the above; the
// game's own detectors, steering filter and body measurements run as on a console (the race
// actions from the host are empty then).
#include <rex/ppc/hook.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "kinect.h"

using namespace fr;

namespace {

// ---------------------------------------------------------------- which way, which player
enum class Mode { body, pad };
Mode RaceMode() {
  static const Mode m = [] {
    const char* v = std::getenv("RECOMP_FR_RACE");
    const Mode mode = v && std::strcmp(v, "body") == 0 ? Mode::body : Mode::pad;
    if (Emulating())
      Logf(RA_LOG_INFO, "Free Riders: race actions from the %s (RECOMP_FR_RACE=%s)",
           mode == Mode::pad ? "controls, answered directly" : "posed body, read by the game", mode == Mode::pad ? "pad" : "body");
    return mode;
  }();
  return m;
}
// (a real Kinect's skeletons: the game's own detectors, never the controls; batch 13)
bool PadMode() { return Emulating() && !SensorBody() && RaceMode() == Mode::pad; }

// The body record a detector's source leads to: [source] is the player's object, whose
// vtable's second entry returns its record (in the game's race objects simply "return
// object+4", 82918418, read here without a call).
u32 RecordOf(PPCContext& ctx, u8* base, u32 source) {
  if (!source) return 0;
  const u32 object = Load32(base, source);
  if (!object) return 0;
  const u32 vtable = Load32(base, object);
  const u32 method = vtable ? Load32(base, vtable + 4) : 0;
  if (!method) return 0;
  if (method == 0x82918418u) return Load32(base, object + 4);
  const u32 r = CallGuest(ctx, base, method, object);
  return r == 0xFFFFFFFFu ? 0 : r;
}

// The player (0 or 1: whose controller) a body record is: the record leads to its skeleton, and
// the host gives the second controller's skeleton the tracking id 2 (the first's is 1, or a
// relay racer's).
u32 PlayerOfRecord(u8* base, u32 record) {
  if (PlayersInFrame() < 2 || !record) return 0;
  const u32 skeleton = Load32(base, record + kRecordSkeleton);
  return skeleton && Load32(base, skeleton + 4) == 2 ? 1 : 0;
}
u32 PlayerOfSource(PPCContext& ctx, u8* base, u32 source) { return PlayerOfRecord(base, RecordOf(ctx, base, source)); }

// The player who rides a rider (0 or 1), or -1 for a computer's: the rider's racer ([rider+1680])
// has its kind at +108 (0 or 3: a player on this console) and its detector group at +3220, whose
// +324 is the same source the detectors are asked with; that leads to the player's body record.
int PlayerOfRider(PPCContext& ctx, u8* base, u32 rider) {
  const u32 racer = rider ? Load32(base, rider + 1680) : 0;
  if (!racer) return -1;
  const u32 kind = Load32(base, racer + 108);
  if (kind != 0 && kind != 3) return -1;
  const u32 group = Load32(base, racer + 3220);
  const u32 source = group ? Load32(base, group + 324) : 0;
  const u32 record = RecordOf(ctx, base, source);
  const u32 player = PlayerOfRecord(base, record);
  static u32 seen[4] = {};
  const u32 index = Load32(base, rider + 2364) & 3;
  if (seen[index] != (record | player)) {
    seen[index] = record | player;
    Logf(RA_LOG_INFO, "Free Riders: racer %u is player %u (kind %u, screen %d, group 0x%08X, body record 0x%08X)", index,
         player + 1, kind, int32_t(Load32(base, racer + 2460)), group, record);
  }
  return int(player);
}

u32 Entry(u8* base, u32 results) { return Load32(base, results) + Load32(base, results + 8) * 84; }

}  // namespace

// ---------------------------------------------------------------- steering: no smoothing for a posed lean
// The lean source's update (822C6200, source) and the steering detector (822C8958, detector,
// source, results) each run the lean through the game's ten-sample filter (822C63E8: filter
// object in r3, the new sample in f1, the smoothed value back in f1 and at filter +40). Made for
// a sensor's noise; for a lean that comes straight from a control (steer_direct) it only adds
// lag, so the filter's answer is the sample itself there. In pad mode the lean source's record
// also gets its lean from the controls first: the depth view's left / right pixel counts at
// record +640 / +644 (the game leans right by 640/644 - 1 when +640 is larger, left by 644/640 - 1
// the other way, up to 3.5).
namespace {
thread_local u32 t_directFilter = 0;   // the filter of the lean being worked out now, or 0
thread_local u32 t_leanSource = 0;     // the lean source being updated now (pad mode), or 0
bool SteerDirect(u32 player) {
  const FrameRace f = RaceFrame();
  return f.r[std::min<u32>(player, RA_MOTION_PLAYERS - 1)].steer_direct != 0;
}
struct DirectScope {
  u32 was;
  explicit DirectScope(u32 filter) : was(t_directFilter) { t_directFilter = filter; }
  ~DirectScope() { t_directFilter = was; }
};
}  // namespace

REX_EXTERN(__imp__sub_822C6200);
REX_EXTERN(__imp__sub_822C8958);
REX_EXTERN(__imp__sub_822C63E8);
REX_EXTERN(__imp__sub_82918418);

REX_HOOK_RAW(sub_822C6200) {
  const u32 source = ctx.r3.u32;
  if (!Emulating() || !Racing(base) || !source) return __imp__sub_822C6200(ctx, base);
  const bool direct = SteerDirect(PlayerOfSource(ctx, base, source));
  DirectScope scope(direct ? source + 4 : 0);
  const u32 wasSource = t_leanSource;
  t_leanSource = PadMode() ? source : 0;
  __imp__sub_822C6200(ctx, base);
  t_leanSource = wasSource;
  // (now and then: the lean the game worked out from the depth picture's pixel counts, and the
  // controls' lean, to see that the drawn picture steers)
  static u32 calls = 0;
  if (++calls % 120 == 1) {
    const u32 record = RecordOf(ctx, base, source);
    const FrameRace f = RaceFrame();
    const u32 p = PlayerOfRecord(base, record);
    Logf(RA_LOG_INFO, "Free Riders: lean P%u: depth counts +640 %.1f / +644 %.1f, smoothed %.3f, controls %.2f%s", p + 1,
         record ? LoadF(base, record + 640) : 0.0f, record ? LoadF(base, record + 644) : 0.0f, LoadF(base, source + 4 + 40),
         f.r[p].lean, direct ? " (direct)" : "");
  }
}

// The record reader the race objects share ("return object+4"): in pad mode, while a lean
// source is being updated, the record it hands out carries the controls' lean.
REX_HOOK_RAW(sub_82918418) {
  const u32 object = ctx.r3.u32;
  __imp__sub_82918418(ctx, base);
  const u32 source = t_leanSource, record = ctx.r3.u32;
  if (!source || !record || Load32(base, source) != object) return;
  const FrameRace f = RaceFrame();
  const float lean = std::clamp(f.r[PlayerOfRecord(base, record)].lean, -1.0f, 1.0f) * 3.5f;
  StoreF(base, record + 640, 1.0f + std::max(lean, 0.0f));
  StoreF(base, record + 644, 1.0f + std::max(-lean, 0.0f));
}

REX_HOOK_RAW(sub_822C8958) {
  const u32 detector = ctx.r3.u32, source = ctx.r4.u32;
  if (!Emulating() || !Racing(base) || !detector) return __imp__sub_822C8958(ctx, base);
  const bool direct = SteerDirect(PlayerOfSource(ctx, base, source));
  DirectScope scope(direct ? detector + 72 : 0);
  __imp__sub_822C8958(ctx, base);
}

REX_HOOK_RAW(sub_822C63E8) {
  const u32 filter = ctx.r3.u32;
  const double sample = ctx.f1.f64;
  __imp__sub_822C63E8(ctx, base);
  if (!t_directFilter || filter != t_directFilter) return;
  StoreF(base, filter + 40, float(sample));
  ctx.f1.f64 = sample;
}

// ---------------------------------------------------------------- reach at any moment
// The detector group's update (822A8AB0, group): after the detectors and the game's rider-state
// filters, a reach the controls ask for is added to the group's final entry
// ([group+16] + [group+28] * 84, +4: left 0xA0000000, right 0xC0000000). The group's source
// is at +0x194.
REX_EXTERN(__imp__sub_822A8AB0);
REX_HOOK_RAW(sub_822A8AB0) {
  const u32 group = ctx.r3.u32;
  __imp__sub_822A8AB0(ctx, base);
  if (!Emulating() || !group || !Racing(base)) return;
  const u32 source = Load32(base, group + 0x194);
  if (!source) return;
  const FrameRace f = RaceFrame();
  const RaMotionRace& r = f.r[PlayerOfSource(ctx, base, source)];
  if (r.reach && !r.raise_hands)
    OrBits(base, Load32(base, group + 16) + Load32(base, group + 28) * 84 + 4, r.reach < 0 ? 0xA0000000u : 0xC0000000u);
}

// ---------------------------------------------------------------- holding hands (tag race)
// 822C8D88 (detector, source, results) asks whether the team's first two racers ([83E52FDC]:
// +20 count, +36 / +40 the racers) hold hands: each ready (racer +108 at 0 or 3) and one's hand
// near the other's. The answer: +20 bit 0x200 of the entry, 1, and kept at the detector's +76.
// The posed hands reach for each other while LT is held; if the game doesn't see them meet,
// both players holding LT is the answer.
REX_EXTERN(__imp__sub_822C8D88);
REX_HOOK_RAW(sub_822C8D88) {
  const u32 detector = ctx.r3.u32, results = ctx.r5.u32;
  if (!Emulating() || SensorBody() || !Racing(base)) return __imp__sub_822C8D88(ctx, base);
  if (!PadMode()) {
    __imp__sub_822C8D88(ctx, base);
    if (ctx.r3.u32 == 1) return;   // (the posed hands met)
  }
  const auto ready = [&](u32 index) {
    const u32 team = Load32(base, 0x83E52FDCu);
    if (!team || int32_t(Load32(base, team + 20)) <= int32_t(index)) return false;
    const u32 first = Load32(base, team + 36), end = Load32(base, team + 40);
    if (end <= first || (end - first) / 4 <= index) return false;
    const u32 racer = Load32(base, first + index * 4);
    if (!racer) return false;
    const u32 state = Load32(base, racer + 108);
    return state == 0 || state == 3;
  };
  const FrameRace f = RaceFrame();
  u32 result = 2;
  if (PlayersInFrame() >= 2 && f.r[0].hold_hands && f.r[1].hold_hands && ready(0) && ready(1)) {
    OrBits(base, Entry(base, results) + 20, 0x200);
    result = 1;
  }
  Store32(base, detector + 76, result);
  ctx.r3.u64 = result;
}

// ---------------------------------------------------------------- "On your Gear!"
// The race's preparation (822B72E0, race: state at +2408; 0 start, 1 wait for the sensor,
// 2..6 the gear's body measurements, 7 done, 8 racing): the measurements are skipped.
REX_EXTERN(__imp__sub_822B72E0);
REX_HOOK_RAW(sub_822B72E0) {
  const u32 race = ctx.r3.u32;
  __imp__sub_822B72E0(ctx, base);
  if (!Emulating() || SensorBody() || !race) return;   // (a real Kinect does the measurements)
  const u32 state = Load32(base, race + 2408);
  if (state >= 2 && state <= 6) {
    Store32(base, race + 2408, 7);
    Logf(RA_LOG_INFO, "Free Riders: race preparation's body measurement %u skipped", state);
  }
}

// ---------------------------------------------------------------- the bike's air trick (and its check)
// The rider's air update (822BFC58, rider): while taking off (+1602 == 1) the game latches the
// hand a rider raised at +1613 and a bike (gear kind 1: [[rider+1680]+3212]+364) takes its trick
// from that hand alone: 1 is the RIGHT hand, 2 the LEFT. (The arms-up detector 822C8650 compares
// heights in the body record, whose joints lie 16 bytes apart in the Kinect's order: right
// shoulder +128, elbow +144, wrist +160 raised in that order give +4 bit 0x80, which is latched as
// 1; left +64, +80, +96 give 0x40, latched as 2.) Hand 1 counts as a turn of +110 degrees, 2 as
// -110. The host raises a hand for a turn of the stick past 50 degrees since the take-off
// (bike_trick_hand: 1 for a turn the positive way). In pad mode the hand is set here.
// Also here: the take-off is told to the host (it opens the player's air-trick window).
REX_EXTERN(__imp__sub_822BFC58);
REX_HOOK_RAW(sub_822BFC58) {
  const u32 rider = ctx.r3.u32;
  if (!Emulating() || !rider || !Racing(base)) return __imp__sub_822BFC58(ctx, base);
  const u32 racer = Load32(base, rider + 1680);
  const u32 state = racer ? Load32(base, racer + 3212) : 0;
  const u32 gear = state ? Load32(base, state + 364) : 0;
  const u8 before = Load8(base, rider + 1613), wasUp = Load8(base, rider + 1602);
  const int player = PlayerOfRider(ctx, base, rider);
  if (player < 0) return __imp__sub_822BFC58(ctx, base);   // (a computer's rider)
  const FrameRace f = RaceFrame();
  const RaMotionRace& r = f.r[player];
  // (the host's turn since the take-off is this take-off's only once it has heard of it, a sensor
  // frame later: its air-trick window is open then. Before that it is still the last jump's turn,
  // and any circle of the stick since would have made the trick.)
  static bool heard[RA_MOTION_PLAYERS] = {};
  if (wasUp != 1) heard[player] = false;
  else if (r.air_trick_window) heard[player] = true;
  if (PadMode() && gear == 1 && wasUp == 1 && heard[player] && before == 0 && r.bike_trick_hand)
    Store8(base, rider + 1613, u8(r.bike_trick_hand));
  __imp__sub_822BFC58(ctx, base);
  if (wasUp == 0 && Load8(base, rider + 1602) == 1) {
    AddEvent(u32(player), RA_MOTION_EVENT_TAKEOFF);
    Logf(RA_LOG_INFO, "Free Riders: P%d takes off (gear kind %u)", player + 1, gear);
  }
  const u8 after = Load8(base, rider + 1613);
  if (after != before && after)
    Logf(RA_LOG_INFO, "Free Riders: P%d air trick hand %u (%s) latched (gear kind %u, posed hand %u, stick turn since take-off %.0f deg)",
         player + 1, after, after == 1 ? "right" : "left", gear, r.bike_trick_hand, r.turn_since_takeoff_degrees);
}

// ---------------------------------------------------------------- pad mode: the detectors answered
// Each answer below is what the game's detector would give for a body doing that action. The
// result bits are the game's (learned from FRR's documentation); the actions are the host's
// RaMotionRace for the player the source leads to, as of this game frame.
namespace {
struct Ask {
  PPCContext& ctx;
  u8* base;
  u32 detector, source, results;
  const RaMotionRace& r;
  u32 crouchFrames;
  u32 entry() const { return Entry(base, results); }
  void bits4(u32 b) const { OrBits(base, entry() + 4, b); }
  void bits20(u32 b) const { OrBits(base, entry() + 20, b); }
};
}  // namespace

// How often each detector said "yes" in a race, logged every ten seconds (the proof that a
// race action registers, whichever way it was answered).
namespace {
struct YesCount {
  const char* name;
  std::atomic<u32> n{0};
};
YesCount g_yes[32];
std::atomic<u32> g_yesUsed{0};
void CountYes(YesCount*& slot, const char* name) {
  if (!slot) {
    const u32 i = g_yesUsed.fetch_add(1);
    if (i >= 32) return;
    g_yes[i].name = name;
    slot = &g_yes[i];
  }
  slot->n.fetch_add(1);
}
void LogYes() {
  static auto last = std::chrono::steady_clock::now();
  const auto now = std::chrono::steady_clock::now();
  if (now - last < std::chrono::seconds(10)) return;
  last = now;
  char line[480];
  int len = std::snprintf(line, sizeof(line), "Free Riders: race detectors said yes (last 10 s):");
  bool any = false;
  for (u32 i = 0; i < std::min<u32>(g_yesUsed.load(), 32); i++)
    if (const u32 n = g_yes[i].n.exchange(0); n && len < int(sizeof(line)) - 24)
      len += std::snprintf(line + len, sizeof(line) - len, " %s %u", g_yes[i].name, n), any = true;
  if (any) Logf(RA_LOG_INFO, "%s", line);
}
}  // namespace

// FR_DETECTOR(address, name) { ... return result; }: in pad mode the body answers (an Ask `a`),
// otherwise the game's own detector runs. Either way a "yes" is counted under `name`.
#define FR_DETECTOR(address, name)                                                            \
  static u32 Answer_##address(const Ask& a);                                                 \
  REX_EXTERN(__imp__sub_##address);                                                          \
  REX_HOOK_RAW(sub_##address) {                                                              \
    static YesCount* yes = nullptr;                                                          \
    if (!Emulating() || !Racing(base)) return __imp__sub_##address(ctx, base);               \
    if (!PadMode()) {                                                                        \
      __imp__sub_##address(ctx, base);                                                       \
    } else {                                                                                 \
      const u32 detector = ctx.r3.u32, source = ctx.r4.u32, results = ctx.r5.u32;           \
      const u32 player = PlayerOfSource(ctx, base, source);                                  \
      const FrameRace f = RaceFrame();                                                       \
      const Ask a{ctx, base, detector, source, results, f.r[player], f.crouchFrames[player]}; \
      ctx.r3.u64 = Answer_##address(a);                                                      \
    }                                                                                        \
    if (ctx.r3.u32 == 1) CountYes(yes, name);                                                \
    LogYes();                                                                                \
  }                                                                                          \
  static u32 Answer_##address(const Ask& a)

// jump: on the frame A is let go (+88 / +92 of the detector: the jump's direction, -1 on the
// jump frame, 1 otherwise)
FR_DETECTOR(822C9050, "jump") {
  Store32(a.base, a.detector + 88, a.r.jump ? 0xFFFFFFFFu : 1u);
  Store32(a.base, a.detector + 92, a.r.jump ? 0xFFFFFFFFu : 1u);
  if (!a.r.jump) return 2;
  a.bits4(0x200);
  return 1;
}
// crouch: A held for six game frames
FR_DETECTOR(822C8778, "crouch") {
  if (!a.r.crouch) return 2;
  if (a.crouchFrames < 6) return 0;
  a.bits4(0x7000);
  return 1;
}
// charge: A held
FR_DETECTOR(822CB840, "charge") {
  if (!a.r.crouch) return 0;
  a.bits4(0x7000);
  return 1;
}
// arms up: both hands raised
FR_DETECTOR(822C8650, "arms-up") {
  if (!a.r.raise_hands) return 2;
  a.bits4(0x100000C0);
  a.bits20(0x120);
  return 1;
}
// fly skill: A held
FR_DETECTOR(822C9180, "fly") {
  if (!a.r.fly) return 2;
  a.bits4(0x40000);
  return 1;
}
// the board's speed-up (two detectors): leaning forward
FR_DETECTOR(822C9A80, "speed-up") {
  if (a.r.lean_forward < 0.65f) return 0;
  a.bits4(0x8000);
  return 1;
}
FR_DETECTOR(822CAF48, "speed-up2") {
  if (a.r.lean_forward < 0.65f) return 0;
  a.bits4(0x8000);
  return 1;
}
// side (both hands in front: brake / grab ready); a "no" stops crouch and jump being filtered
FR_DETECTOR(822CA6B0, "side") {
  if (a.r.brake_grab) {
    a.bits4(0x400000);
    return 1;
  }
  a.bits20(0x2000);
  return 2;
}
// brake (+80 of the entry: strength, percent; harder with the stick)
FR_DETECTOR(822C9BF0, "brake") {
  if (!a.r.brake_grab) {
    Store8(a.base, a.entry() + 80, 0);
    return 2;
  }
  Store8(a.base, a.entry() + 80, u8(std::min(100.0f, std::fabs(a.r.stick_y) * 100.0f)));
  a.bits4(0x00400100);
  return 1;
}
// grab (poles, rails): full strength; the detector keeps the time held at +72
FR_DETECTOR(822CB0B8, "grab") {
  StoreF(a.base, a.detector + 72, a.r.grab_held_seconds);
  if (!a.r.brake_grab) {
    Store8(a.base, a.entry() + 80, 0);
    return 2;
  }
  Store8(a.base, a.entry() + 80, 100);
  a.bits4(0x100);
  return 1;
}
// kick dash (two detectors): the foot comes up on X's press, the dash fires on its release
static u32 Kick(const Ask& a) {
  if (a.r.kick_start) {
    a.bits4(0x00C00000);
    return 0;
  }
  if (a.r.kick_release) {
    a.bits4(0x01400000);
    return 1;
  }
  return 2;
}
FR_DETECTOR(822CA518, "kick") { return Kick(a); }
FR_DETECTOR(822CBD28, "kick2") { return Kick(a); }
// power skills (two detectors): left 0x80000, right 0x100000
static u32 Power(const Ask& a) {
  const u32 b = (a.r.power_left ? 0x80000u : 0) | (a.r.power_right ? 0x100000u : 0);
  if (!b) return 0;
  a.bits4(b);
  return 1;
}
FR_DETECTOR(822CA810, "power") { return Power(a); }
FR_DETECTOR(822CBF30, "power2") { return Power(a); }
// stance (regular / goofy): the entry's +72; the source's +104 the stance, +96 / +100 the front
// and back foot's joint descriptions (8218B518 / 8218B4F8)
FR_DETECTOR(822CAC90, "stance") {
  if (!a.r.stance_switch) return 0;
  const u32 e = a.entry();
  const u32 goofy = Load32(a.base, e + 72) == 0 ? 1 : 0;
  Store32(a.base, e + 72, goofy);
  Store32(a.base, a.source + 104, goofy);
  Store32(a.base, a.source + 96, goofy ? 0x8218B4F8u : 0x8218B518u);
  Store32(a.base, a.source + 100, goofy ? 0x8218B518u : 0x8218B4F8u);
  a.bits4(0x200000);
  return 2;
}
// trick turn: the total turn in degrees at +56, bit 0x800
FR_DETECTOR(822C9938, "trick") {
  StoreF(a.base, a.entry() + 56, a.r.trick_turn_degrees);
  a.bits4(0x800);
  return 1;
}
// reach for side rings (two detectors): the right stick left / right, not up
static u32 Reach(const Ask& a) {
  if (!a.r.reach || a.r.raise_hands) return 2;
  const bool left = a.r.reach < 0;
  a.bits4(left ? 0x20000000u : 0x40000000u);
  a.bits20(left ? 0x20000u : 0x40000u);
  return 1;
}
FR_DETECTOR(822C9E90, "reach") { return Reach(a); }
FR_DETECTOR(822CB340, "reach2") { return Reach(a); }
// items (RT): hammer, over throw, under swing, under throw, inflator
FR_DETECTOR(822CC2D0, "hammer") {
  if (!a.r.item) return 0;
  a.bits20(0x1);
  return 1;
}
FR_DETECTOR(822CC590, "over-throw") {
  if (!a.r.item) return 0;
  Store8(a.base, a.detector + 72, 255);
  Store32(a.base, a.detector + 76, 1);
  a.bits20(0x8);
  return 1;
}
FR_DETECTOR(822CCD98, "under-swing") {
  if (!a.r.item) return 0;
  Store32(a.base, a.detector + 76, 1);
  a.bits20(0x10);
  return 1;
}
FR_DETECTOR(822CD068, "under-throw") {
  if (!a.r.item) return 0;
  Store32(a.base, a.detector + 72, 0);
  a.bits20(0x2);
  return 1;
}
FR_DETECTOR(822CDDB0, "inflator") {
  if (!a.r.item) return 0;
  Store8(a.base, a.detector + 72, 255);
  a.bits20(0x400);
  return 1;
}
// shaking an item: each shake (every third of a second while RT is held)
FR_DETECTOR(822CC8F0, "shake") {
  if (!a.r.item) return 2;
  if (!a.r.shake) return 0;
  a.bits20(0x44);
  return 1;
}
// wiping the screen (RT with the right stick): the wipe's spot at +76 / +78 (whole units around
// the centre) moves with the stick
FR_DETECTOR(822CDEE0, "wipe") {
  if (!a.r.item) return 0;
  a.bits20(0x10000);
  const auto move = [&](u32 offset, float axis, float limit) {
    const float next = std::clamp(float(int16_t(Load16(a.base, a.detector + offset))) - axis * 14.0f, -limit, limit);
    Store16(a.base, a.detector + offset, u16(int16_t(next)));
  };
  move(78, a.r.wipe_y, 640.0f);
  move(76, -a.r.wipe_x, 480.0f);
  return 0;
}
// lever and handle gear: the left stick (+82 / +83 of the entry, percent)
FR_DETECTOR(822CD638, "lever") {
  if (a.r.stick_x == 0) return 0;
  const u32 e = a.entry();
  Store8(a.base, e + 82, u8(int8_t(a.r.stick_x * 100.0f)));
  if (!Load8(a.base, e + 82)) return 0;
  a.bits20(0x1000);
  return 1;
}
FR_DETECTOR(822CD960, "handle") {
  const u32 e = a.entry();
  if (a.r.stick_x == 0) {
    Store8(a.base, e + 83, 0);
    return 0;
  }
  Store8(a.base, e + 83, u8(int8_t(a.r.stick_x * 100.0f)));
  if (!Load8(a.base, e + 83)) return 0;
  a.bits20(0x4000);
  return 1;
}
// front curve gear: the lean (+81, percent; also what a train pole reads to move along it)
FR_DETECTOR(822CD3F0, "front-curve") {
  const u32 e = a.entry();
  Store8(a.base, e + 81, u8(int8_t(-a.r.lean * 100.0f)));
  if (Load8(a.base, e + 81)) a.bits20(0x800);
  return 0;
}
// swimming: a paddle stroke every half second while X is held
FR_DETECTOR(822CE118, "swim") {
  if (!a.r.paddle) return 0;
  a.bits20(0x80);
  return 1;
}
